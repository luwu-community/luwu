// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
// Luwu object notation: loading `.luwon` data files into a Lua state with `luwon_load`. serialization_luwon.luwu tests
// `serialization.Luwon`.
#include "Luau/Luwon.h"

#include "ScopedFlags.h"

#include "lua.h"
#include "lualib.h"
#include "luwon.h"
#include "luwuserialization.h"

#include "doctest.h"

#include <math.h>
#include <memory>
#include <string>

LUAU_FASTFLAG(LuwuNonePrimitive)
LUAU_FASTFLAG(LuwuClasses)
LUAU_FASTFLAG(LuwuTraits)
LUAU_FASTFLAG(DebugLuwuBuiltinClasses)
LUAU_FASTFLAG(DebugLuwuBundles)
LUAU_FASTFLAG(LuwuDestructuring)
LUAU_FASTFLAG(DebugLuwuSerialization)

using namespace Luau;

namespace
{

std::unique_ptr<lua_State, void (*)(lua_State*)> newState()
{
    std::unique_ptr<lua_State, void (*)(lua_State*)> state(luaL_newstate(), lua_close);
    luaL_openlibs(state.get());
    return state;
}

} // namespace

TEST_SUITE_BEGIN("LuwonLoad");

TEST_CASE("luwon_formats_numbers_like_the_vm")
{
    std::unique_ptr<lua_State, void (*)(lua_State*)> state = newState();
    lua_State* L = state.get();

    const double numbers[] = {
        0.0, -0.0, 1.0, -1.0, 0.1, 1.0 / 3.0, 100.0, 1e15, 1e21, 1e22, 123456789012345680000.0, 1e-5, 1e-6, 1e-7,
        5e-324, 1.7976931348623157e308, 9007199254740993.0, 2.5e-10, 3.14159, -123.456, INFINITY, -INFINITY, NAN,
    };

    for (double number : numbers)
    {
        lua_pushnumber(L, number);
        std::string vm = luaL_tolstring(L, -1, nullptr);
        lua_pop(L, 2);

        CHECK_MESSAGE(formatLuwonNumber(number) == vm, "formatting " << vm);
    }
}

TEST_CASE("luwon_load_pushes_the_value")
{
    ScopedFastFlag none{FFlag::LuwuNonePrimitive, true};

    std::unique_ptr<lua_State, void (*)(lua_State*)> state = newState();
    lua_State* L = state.get();

    const std::string source = R"(
const shared = { 1, 2 }
return { a = shared, b = shared, v = vector.create(1, 2, 3), empty = none }
)";
    REQUIRE(luwon_load(L, "@settings.luwon", source.data(), source.size()) == 0);
    REQUIRE(lua_istable(L, -1));
    CHECK(lua_gettop(L) == 1);

    // a const referenced twice is one table, as running the file would give
    lua_getfield(L, -1, "a");
    lua_getfield(L, -2, "b");
    CHECK(lua_rawequal(L, -1, -2));
    lua_rawgeti(L, -1, 2);
    CHECK(lua_tonumber(L, -1) == 2);
    lua_pop(L, 3);

    lua_getfield(L, -1, "v");
    CHECK(lua_isvector(L, -1));
    lua_pop(L, 1);

    lua_getfield(L, -1, "empty");
    CHECK(lua_issymnone(L, -1));
    lua_pop(L, 2);
}

TEST_CASE("luwon_load_reports_errors_with_the_chunk_name")
{
    std::unique_ptr<lua_State, void (*)(lua_State*)> state = newState();
    lua_State* L = state.get();

    const std::string source = "const x = 1\nreturn string.rep(x)";
    REQUIRE(luwon_load(L, "@settings.luwon", source.data(), source.size()) == 1);
    CHECK(std::string(lua_tostring(L, -1)) == "settings.luwon:2: Only 'vector.create', 'buffer.fromstring' and classes can be called in a data file");
}
TEST_CASE("luwon_bundles_round_trip")
{
    ScopedFastFlag flags[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuSerialization, true},
    };

    std::unique_ptr<lua_State, void (*)(lua_State*)> state = newState();
    lua_State* L = state.get();
    lua_pop(L, luaopen_serialization(L));

    const std::string source = "return { range = .(1, 10), empty = .(), one = .(nil) }";
    REQUIRE(luwon_load(L, "@bundles.luwon", source.data(), source.size()) == 0);
    int value = lua_gettop(L);

    lua_getfield(L, value, "range");
    CHECK(lua_unpackbundle(L, -1) == 2);
    CHECK(lua_tonumber(L, -1) == 10);
    lua_settop(L, value);

    // written back as bundles, through Luwon.encode
    lua_getglobal(L, "serialization");
    lua_getfield(L, -1, "Luwon");
    lua_getfield(L, -1, "encode");
    lua_createtable(L, 0, 2);
    lua_getfield(L, value, "range");
    lua_setfield(L, -2, "range");
    lua_getfield(L, value, "one");
    lua_setfield(L, -2, "one");
    REQUIRE(lua_pcall(L, 1, 1, 0) == LUA_OK);
    CHECK(std::string(lua_tostring(L, -1)) == "return { one = .(nil), range = .(1, 10) }\n");
}

TEST_SUITE_END();
