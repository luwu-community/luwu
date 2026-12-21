// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
// Luwu object notation: loading `.luwon` data files into a Lua state with `luwon_load`. serialization_luwon.luwu tests
// `serialization.Luwon`.
#include "Luau/LuwonNotation.h"

#include "ScopedFlags.h"

#include "lua.h"
#include "lualib.h"
#include "luwon.h"

#include "doctest.h"

#include <math.h>
#include <memory>
#include <string>
#include <string.h>

LUAU_FASTFLAG(LuwuNonePrimitive)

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

LUAU_FASTFLAG(LuauIntegerType2)
LUAU_FASTFLAG(DebugLuwuIntegers)

LUAU_FASTFLAG(LuwuClasses)

// Luwu Integers (rfcs/integers.md): integers in data files, computed as the VM computes them
TEST_CASE("luwon_load_reads_integers")
{
    ScopedFastFlag flags[] = {
        {FFlag::LuauIntegerType2, true},
        {FFlag::DebugLuwuIntegers, true},
        {FFlag::LuwuClasses, true},
    };

    std::unique_ptr<lua_State, void (*)(lua_State*)> state = newState();
    lua_State* L = state.get();

    const std::string source = R"(
const big = 2int ^ 80int
return {
    7u8,
    -128i8,
    0xff_u16,
    big,
    big // 2int ^ 79int,
    integer.dynamic.max,
    -integer.dynamic.max,
    1u8 + 2u8,
    250u8 + 10u8,
    18446744073709551615u64,
    -5int,
    -2int ^ 2int,
    { [3int] = 1 },
}
)";
    REQUIRE(luwon_load(L, "@n.luwon", source.data(), source.size()) == 0);

    const char* expected[] = {
        "7u8",
        "-128i8",
        "255u16",
        "1208925819614629174706176int",
        "2int",
        "integer.dynamic.max",
        "integer.dynamic.min",
        "3u8",
        "4u8",
        "18446744073709551615u64",
        "-5int",
        "-4int",
    };
    int index = 0;
    for (const char* literal : expected)
    {
        INFO(literal);
        lua_rawgeti(L, -1, ++index);
        REQUIRE(lua_pushintegerliteral(L, -1));
        CHECK(std::string(lua_tostring(L, -1)) == literal);
        lua_pop(L, 2);
    }

    // an integer key is the integer, not the number
    lua_rawgeti(L, -1, ++index);
    lua_pushparsedinteger(L, "3int", 4);
    CHECK(lua_rawget(L, -2) == LUA_TNUMBER);
    lua_pop(L, 2);
}

TEST_CASE("luwon_load_reports_integer_errors")
{
    ScopedFastFlag flags[] = {
        {FFlag::LuauIntegerType2, true},
        {FFlag::DebugLuwuIntegers, true},
        {FFlag::LuwuClasses, true},
    };

    std::unique_ptr<lua_State, void (*)(lua_State*)> state = newState();
    lua_State* L = state.get();

    const char* cases[][2] = {
        {"return { 7i }", "n.luwon:1: Luau's 'i' integer suffix isn't allowed in a data file"},
        {"return 7int + 1.5", "n.luwon:1: attempt to perform arithmetic (add) on int and number"},
        {"return 1int // 0int", "n.luwon:1: attempt to divide by zero"},
        {"return 300u8", "n.luwon:1: 300 is too large for u8"},
        {"return 10int ^ 5000int", "n.luwon:1: Integers in a data file can't have more than 4096 digits"},
        {"const a = 10int ^ 4000int\nreturn a * a", "n.luwon:2: Integers in a data file can't have more than 4096 digits"},
    };
    for (const auto& error : cases)
    {
        const char* source = error[0];
        const char* message = error[1];
        INFO(source);
        REQUIRE(luwon_load(L, "@n.luwon", source, strlen(source)) == 1);
        CHECK(std::string(lua_tostring(L, -1)) == message);
        lua_pop(L, 1);
    }
}

TEST_CASE("luwon_load_refuses_integers_without_the_feature")
{
    ScopedFastFlag flags[] = {
        {FFlag::LuauIntegerType2, true},
        {FFlag::DebugLuwuIntegers, false},
    };

    std::unique_ptr<lua_State, void (*)(lua_State*)> state = newState();
    lua_State* L = state.get();
    const char* source = "return 7u8";
    REQUIRE(luwon_load(L, "@n.luwon", source, strlen(source)) == 1);
    CHECK(std::string(lua_tostring(L, -1)) == "n.luwon:1: Integers aren't available in this runtime (FFlag DebugLuwuIntegers)");
}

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

        CHECK_MESSAGE(Serialization::formatLuwonNumber(number) == vm, "formatting " << vm);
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

TEST_SUITE_END();
