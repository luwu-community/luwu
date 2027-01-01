// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
// Luwu Integers (rfcs/integers.md): integer literals, operators, the `integer` library and the error variants in
// Analysis
#include "Fixture.h"
#include "Typewriter.h"

#include "ScopedFlags.h"
#include "doctest.h"

using namespace Luau;

LUAU_FASTFLAG(DebugLuwuUnicodeText)
LUAU_FASTFLAG(LuwuClasses)
LUAU_FASTFLAG(LuwuDestructuring)
LUAU_FASTFLAG(LuwuDoExpr)
LUAU_FASTFLAG(LuwuIfLocal)
LUAU_FASTFLAG(LuwuGenericNominals)
LUAU_FASTFLAG(LuwuNonePrimitive)
LUAU_FASTFLAG(LuwuDeclareStatements)
LUAU_FASTFLAG(DebugLuwuTryExpressions)
LUAU_FASTFLAG(DebugLuwuNestedDeclarations)
LUAU_FASTFLAG(LuauIntegerType2)
LUAU_FASTFLAG(DebugLuwuIntegers)
LUAU_FASTFLAG(DebugLuwuBuiltinClasses)
LUAU_FASTFLAG(LuwuTraits)
LUAU_FASTFLAG(DebugLuwuMatchExpressions)
LUAU_FASTFLAG(LuauAllowGlobalDeclarationToBeCalledClass)

namespace
{

// The flags the `integer` library needs, in Analysis as in the VM
struct IntegersFixture : BuiltinsFixture
{
    ScopedFastFlag sffs[9] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuauIntegerType2, true},
        {FFlag::DebugLuwuIntegers, true},
    };
};

// The integer flags without try expressions, whose result library declares `Result`
struct IntegersWithoutTryFixture : BuiltinsFixture
{
    ScopedFastFlag sffs[7] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, false},
        {FFlag::LuauIntegerType2, true},
        {FFlag::DebugLuwuIntegers, true},
    };
};

bool mentions(const TypeError& error, const std::string& text)
{
    return toString(error).find(text) != std::string::npos;
}

} // namespace

TEST_SUITE_BEGIN("TypeInferIntegers");

// The `integer` library while one of its flags is off names that flag instead of being an unknown variable
TEST_CASE_FIXTURE(IntegersWithoutTryFixture, "disabled_integer_library_names_its_flags")
{
    ScopedFastFlag off{FFlag::DebugLuwuIntegers, false};

    CheckResult result = check(R"(
        --!strict
        local n = integer.tonumber(1)
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    const UnknownSymbol* error = get<UnknownSymbol>(result.errors[0]);
    REQUIRE(error);
    CHECK_EQ(error->disabledFlags, std::vector<std::string>{"DebugLuwuIntegers"});
}

TEST_CASE_FIXTURE(IntegersFixture, "integer_literals_have_their_mode_type")
{
    CheckResult result = check(R"(
        --!strict
        local dynamic = 7int
        local i8 = 1i8
        local u8 = 2u8
        local i16 = 3i16
        local u16 = 4u16
        local i32 = 5i32
        local u32 = 6u32
        local i64 = 7_i64
        local u64 = 8u64
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("int", toString(requireType("dynamic")));
    for (const char* mode : {"i8", "u8", "i16", "u16", "i32", "u32", "i64", "u64"})
        CHECK_EQ(mode, toString(requireType(mode)));
}

TEST_CASE_FIXTURE(IntegersFixture, "every_spelling_of_a_mode_is_one_type")
{
    CheckResult result = check(R"(
        --!strict
        local literal = 5u8
        local named: integer<"u8"> = literal
        local imported: integer.u8 = named
        local nested: integer<integer.u8> = imported
        local modeObject: integer<integer.Mode<"u8">> = nested
        local either: integer<integer.u8 | "u8"> = modeObject
        local back: typeof(literal) = either
        local int: int = 7int
        local dynamic: integer.dynamic = int
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    for (const char* name : {"named", "imported", "nested", "modeObject", "either", "back"})
        CHECK_EQ("u8", toString(requireType(name)));
    CHECK_EQ("int", toString(requireType("dynamic")));
}

TEST_CASE_FIXTURE(IntegersFixture, "integer_of_something_that_isnt_a_mode")
{
    CheckResult result = check(R"(
        --!strict
        local x: integer<"u9"> = 5u8
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(Location({2, 17}, {2, 30}), result.errors[0].location);
    CHECK(mentions(result.errors[0], "u9"));
}

TEST_CASE_FIXTURE(IntegersFixture, "modes_are_disjoint")
{
    CheckResult result = check(R"(
        --!strict
        local y: integer.u8 = 5u16
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(Location({2, 30}, {2, 34}), result.errors[0].location);
    const TypeMismatch* mismatch = get<TypeMismatch>(result.errors[0]);
    REQUIRE(mismatch);
    CHECK_EQ("u8", toString(mismatch->wantedType));
    CHECK_EQ("u16", toString(mismatch->givenType));
}

TEST_CASE_FIXTURE(IntegersFixture, "integer_accepts_every_mode")
{
    CheckResult result = check(R"(
        --!strict
        local function f(x: integer): integer
            return x
        end
        f(1u8)
        f(2i64)
        f(3int)
        local either: integer.u8 | integer.i8 = 4i8
        f(either)
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(IntegersFixture, "integer_generic_binds_the_mode")
{
    CheckResult result = check(R"(
        --!strict
        local function foo<T>(a: integer<T>, b: integer<T>): integer<T>
            return a + b
        end
        local same = foo(1u8, 2u8)
        local mixed = foo(1u8, 2i64)
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ("u8", toString(requireType("same")));
    CHECK(Location({6, 22}, {6, 36}).encloses(result.errors[0].location));
    CHECK(mentions(result.errors[0], "u8"));
    CHECK(mentions(result.errors[0], "i64"));
}

TEST_CASE_FIXTURE(IntegersFixture, "integer_arithmetic_keeps_the_mode")
{
    CheckResult result = check(R"(
        --!strict
        local a = 5u8
        local sum = a + 3u8
        local quotient = 7int // 2int
        local negated = -(5i16)
        local some: integer = a
        local narrowed = some * a
        local ordered = a < 6u8
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("u8", toString(requireType("sum")));
    CHECK_EQ("int", toString(requireType("quotient")));
    CHECK_EQ("i16", toString(requireType("negated")));
    CHECK_EQ("u8", toString(requireType("narrowed")));
    CHECK_EQ("boolean", toString(requireType("ordered")));
}

TEST_CASE_FIXTURE(IntegersFixture, "integer_arithmetic_on_two_modes")
{
    CheckResult result = check(R"(
        --!strict
        local a = 5u8 + 1i8
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(Location({2, 18}, {2, 27}), result.errors[0].location);
    CHECK(mentions(result.errors[0], "u8"));
    CHECK(mentions(result.errors[0], "i8"));
}

TEST_CASE_FIXTURE(IntegersFixture, "integer_arithmetic_with_a_number")
{
    CheckResult result = check(R"(
        --!strict
        local a = 5u8 * math.pi
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(Location({2, 18}, {2, 31}), result.errors[0].location);
    CHECK(mentions(result.errors[0], "u8"));
    CHECK(mentions(result.errors[0], "number"));
    CHECK(mentions(result.errors[0], "'integer.cast(math.pi, integer.mode(5u8))'"));
}

TEST_CASE_FIXTURE(IntegersFixture, "integer_comparisons_need_one_mode")
{
    CheckResult result = check(R"(
        --!strict
        local ordered = 5u8 < 6i8
        local equal = 5u8 == 5i8
        local sameMode = 5u8 == 5u8
    )");

    // Ordering raises at runtime and equality is always false, like comparing a number and a string
    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ(Location({2, 24}, {2, 33}), result.errors[0].location);
    CHECK_EQ(Location({3, 22}, {3, 32}), result.errors[1].location);
    CHECK(get<CannotCompareUnrelatedTypes>(result.errors[0]));
    CHECK(get<CannotCompareUnrelatedTypes>(result.errors[1]));
}

TEST_CASE_FIXTURE(IntegersFixture, "unsigned_integers_cant_be_negated")
{
    CheckResult result = check(R"(
        --!strict
        local size = 5u32
        local negative = -size
        local some: integer = size
        local fine = -some
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(Location({3, 25}, {3, 30}), result.errors[0].location);
    CHECK(mentions(result.errors[0], "u32"));
    CHECK(mentions(result.errors[0], "0u32 - size"));
}

TEST_CASE_FIXTURE(IntegersFixture, "mode_limits_have_the_mode")
{
    CheckResult result = check(R"(
        --!strict
        local largest = integer.u64.max
        local smallest = integer.i8.min
        local inline = integer.dynamic.max
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("u64", toString(requireType("largest")));
    CHECK_EQ("i8", toString(requireType("smallest")));
    CHECK_EQ("int", toString(requireType("inline")));
}

TEST_CASE_FIXTURE(IntegersFixture, "integer_power_has_the_base_mode")
{
    CheckResult result = check(R"(
        --!strict
        local KIBI = 2u64 ^ 10u64
        local mixed = 2u16 ^ 3int
        local grown = 2int ^ 100int
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("u64", toString(requireType("KIBI")));
    CHECK_EQ("u16", toString(requireType("mixed")));
    CHECK_EQ("int", toString(requireType("grown")));
}

TEST_CASE_FIXTURE(IntegersFixture, "integer_power_of_literals_that_overflows_is_an_error")
{
    CheckResult result = check(R"(
        --!strict
        local wraps = 4u8 ^ 4u8
        local fits = 3u8 ^ 5u8
        local number = 2 ^ 10u64
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ(Location({2, 22}, {2, 31}), result.errors[0].location);
    CHECK(mentions(result.errors[0], "'4u8 ^ 4u8' doesn't fit in u8"));
    // a number base gets the literal it should have been
    CHECK(mentions(result.errors[1], "'2u64 ^ 10u64'"));
}

TEST_CASE_FIXTURE(IntegersFixture, "integer_library_keeps_the_mode")
{
    CheckResult result = check(R"(
        --!strict
        local added = integer.sadd(100u8, 250u8)
        local size = 4096u64
        local small = size:cast(integer.u32)
        local parsed = integer.u8(300)
        local cast = integer.cast("7", integer.i16)
        local implicit = integer.cast("7u8")
        local mode = integer.mode(5i8)
        local biggest = integer.max(1int, 2int, 3int)
        local flags = (0b0001_u8):bor(0b0100_u8)
        local shifted = flags:lshift(1int)
        local typed: integer.Mode = mode
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("u8", toString(requireType("added")));
    CHECK_EQ("u32", toString(requireType("small")));
    CHECK_EQ("u8", toString(requireType("parsed")));
    CHECK_EQ("i16", toString(requireType("cast")));
    CHECK_EQ("integer", toString(requireType("implicit")));
    CHECK_EQ("int", toString(requireType("biggest")));
    CHECK_EQ("u8", toString(requireType("flags")));
    CHECK_EQ("u8", toString(requireType("shifted")));
}

TEST_CASE_FIXTURE(IntegersFixture, "integer_library_rejects_two_modes")
{
    CheckResult result = check(R"(
        --!strict
        local added = integer.sadd(100u8, 100i8)
        local method = (1u8):sadd(2u16)
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK(Location({2, 22}, {2, 48}).encloses(result.errors[0].location));
    CHECK(Location({3, 23}, {3, 39}).encloses(result.errors[1].location));
}

TEST_CASE_FIXTURE(IntegersFixture, "typeof_narrows_an_integer_to_its_mode")
{
    CheckResult result = check(R"(
        --!strict
        local function f(x: integer)
            if typeof(x) == "u8" then
                local y: integer.u8 = x
            elseif typeof(x) == "int" then
                local z: int = x
            end
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(IntegersFixture, "integer_generic_takes_a_union_of_modes")
{
    CheckResult result = check(R"(
        --!strict
        local function f(n: integer.u64 | int)
            return integer.signum(n)
        end
        local sign = f(5u64)
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("int | u64", toString(requireType("sign")));
}

TEST_CASE_FIXTURE(IntegersFixture, "integer_library_hints_the_errors_it_raises")
{
    CheckResult result = check(R"(
        --!strict
        local cast = try integer.cast("300", integer.u8)
        local called = try integer.u8(300)
        local checked = try integer.cadd(200u8, 100u8)
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK(toString(requireType("cast")).find("Overflow") != std::string::npos);
    CHECK(toString(requireType("cast")).find("CannotBeParsed") != std::string::npos);
    CHECK(toString(requireType("called")).find("Overflow") != std::string::npos);
    CHECK(toString(requireType("checked")).find("Underflow") != std::string::npos);
}

TEST_CASE_FIXTURE(IntegersFixture, "typeof_names_of_modes_are_known_types")
{
    LintResult result = lint(R"(
        local function f(x: integer)
            return typeof(x) == "u64" or typeof(x) == "int"
        end
        return f
    )");

    for (const LintWarning& warning : result.warnings)
        CHECK_MESSAGE(warning.code != LintWarning::Code_UnknownType, warning.text);
}

TEST_CASE_FIXTURE(IntegersFixture, "integer_next_to_a_number_says_how_to_convert")
{
    CheckResult result = check(R"(
        --!strict
        local function f(n: int, small: integer.u8, count: number)
            local negative = n < 0
            local zero = 0 == small
            local next = small + 1
            local fraction = n < 0.5
            local counted = n < count
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(5, result);
    CHECK(mentions(result.errors[0], "Can't compare int with number"));
    CHECK(mentions(result.errors[0], "'n < 0int'"));
    CHECK(mentions(result.errors[1], "Can't compare number with u8"));
    CHECK(mentions(result.errors[1], "'0u8 == small'"));
    CHECK(mentions(result.errors[2], "Can't mix u8 and number with '+'"));
    CHECK(mentions(result.errors[2], "'small + 1u8'"));
    // 0.5 has no integer form, and `count` isn't a literal
    CHECK(mentions(result.errors[3], "'integer.cast(0.5, integer.mode(n))'"));
    CHECK(mentions(result.errors[4], "'integer.cast(count, integer.mode(n))' or 'integer.tonumber(n)'"));
}

TEST_CASE_FIXTURE(IntegersWithoutTryFixture, "integer_library_without_try_expressions")
{
    CheckResult result = check(R"(
        --!strict
        local added = integer.sadd(100u8, 250u8)
        local number = integer.tonumber(5int)
        local mode: integer.Mode = integer.u8
        local cast = integer.cast("7", integer.u8)
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("u8", toString(requireType("added")));
}

TEST_CASE_FIXTURE(IntegersFixture, "integer_operators_give_integers")
{
    CheckResult result = check(R"(
        --!strict
        local a = 5u8
        local b: integer = a + 3u8
        local c: int = 7int * 2int // 3int % 2int
        local d: integer = -(5i8)
        local e: boolean = a < b
        local f: boolean = 1int <= 2int
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(IntegersFixture, "integers_and_numbers_dont_mix")
{
    CheckResult result = check(R"(
        --!strict
        local a = 7int + 1
        local b = 2int ^ 3int
    )");

    // `+` with a number; `^` on two integers is fine
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(Location({2, 18}, {2, 26}).encloses(result.errors[0].location));
}

TEST_CASE_FIXTURE(IntegersFixture, "integer_library_and_methods")
{
    CheckResult result = check(R"(
        --!strict
        local size: integer.u64 = integer.cast("4096", integer.u64)
        local mode: integer.Mode = integer.mode(size)
        local small = size:cast(integer.u32)
        local flags: integer.u8 = (0b0001_u8):bor(0b0100_u8, 0b1000_u8)
        local set: boolean = flags:btest(1u8)
        local field: integer = flags:extract(1int)
        local number = integer.tonumber(size)
        local biggest = integer.max(1int, 2int, 3int)
        local overflow = Error.Overflow
        local kind: Error.Overflow<int, integer.Mode>? = nil
        local data = buffer.create(8)
        buffer.writeinteger(data, 0, size)
        local header: integer = buffer.readinteger(data, 0, integer.u64)
        print(mode, small, set, field, number, biggest, overflow, kind, header)
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(IntegersFixture, "upstream_integer_library_is_gone")
{
    CheckResult result = check(R"(
        --!strict
        local create = integer.create
        local add = integer.add
        local lt = integer.lt
    )");

    // each error names the replacement instead of suggesting a similarly spelled function
    LUAU_REQUIRE_ERROR_COUNT(3, result);
    const char* names[] = {"integer.create", "integer.add", "integer.lt"};
    for (size_t i = 0; i < 3; i++)
    {
        const LuaIntegerUse* use = get<LuaIntegerUse>(result.errors[i]);
        REQUIRE(use);
        CHECK_EQ(use->name, names[i]);
    }
}

TEST_CASE_FIXTURE(IntegersFixture, "typing_integer_code")
{
    const std::string before = "local a = 5u8\nlocal b = 2u8\ntype Small = integer.u8\n";
    const std::string after = "\nlocal after = 2\nprint(after)\n";

    checkTypewriting(*this, before, "local c = a + b * 3u8", after);
    checkTypewriting(*this, before, "local d = a:sadd(b):pow(2int)", after);
    checkTypewriting(*this, before, "local e = integer.cast(\"7\", integer.u8)", after);
    checkTypewriting(*this, before, "local f = 300u16 + 18446u16", after);
    checkTypewriting(*this, before, "local g = (a + b):cast(integer.i64)", after);
    checkTypewriting(*this, before, "local h: Small = integer.u8(255) - a", after);
}

// `Vec.from` gives a string's or a buffer's bytes as `u8` integers and copies a list's or a container's values, and
// `extend` and `prepend` take a buffer's bytes
TEST_CASE_FIXTURE(IntegersFixture, "collections_from_bytes_give_u8_containers")
{
    ScopedFastFlag collections{FFlag::DebugLuwuBuiltinClasses, true};
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
local bytes: collections.Vec<integer.u8> = collections.Vec.from("hi")
local queued: collections.VecDeque<integer.u8> = collections.VecDeque.from(buffer.create(2))
local numbers: collections.Vec<number> = collections.Vec.from({ 1, 2 })
local copied: collections.VecDeque<number> = collections.VecDeque.from(numbers)
local wrong: collections.Vec<string> = collections.Vec.from("hi")
local more = collections.Vec.from("a")
more:extend(buffer.create(2))
local ring = collections.VecDeque.from("b")
ring:prepend(buffer.create(1))
ring:extend(ring)
)");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 5);
}

// Both `from` overloads take the container's type as a second argument. With integers on, building the `collections`
// declarations replaces `from` with the overloads, so the replacement has to find the declaration.
TEST_CASE_FIXTURE(IntegersFixture, "collections_from_takes_a_type_with_integers_on")
{
    ScopedFastFlag collections{FFlag::DebugLuwuBuiltinClasses, true};
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
local bytes: collections.Vec<integer.u8> = collections.Vec.from("hi", nil)
local small = collections.Vec.from({ 1, 2 }, integer.u8)
local queued = collections.VecDeque.from(buffer.create(1), nil)
)");

    LUAU_REQUIRE_NO_ERRORS(result);
}

// Luwu Integers (rfcs/integers.md): Lua 5.3's integer functions get an error of their own in a Lua module, instead of an
// unknown property of `math`
TEST_CASE_FIXTURE(BuiltinsFixture, "lua_integer_functions_get_an_error_naming_what_to_write")
{
    const std::string source = R"(
--!strict
local a = math.tointeger(3)
local b = math.type(1)
local c = math.floor(1.5)
local d = math.maxinteger
)";
    auto check = [&](const ModuleName& name, Language language)
    {
        fileResolver.source[name] = source;
        configResolver.configFiles[name].language = language;
        return getFrontend().check(name);
    };

    CheckResult luwu = check("game/a", Language::Luwu);
    LUAU_REQUIRE_ERROR_COUNT(3, luwu);
    for (const TypeError& error : luwu.errors)
        REQUIRE(get<LuaIntegerUse>(error));
    CHECK_EQ(get<LuaIntegerUse>(luwu.errors[0])->name, "math.tointeger");
    CHECK(toString(luwu.errors[2]).find("integer.i64.max") != std::string::npos);
    CHECK_EQ(luwu.errors[2].location.begin.line, 5);

    CheckResult luau = check("game/b", Language::Luau);
    LUAU_REQUIRE_ERROR_COUNT(3, luau);
    for (const TypeError& error : luau.errors)
    {
        REQUIRE(get<LuaIntegerUse>(error));
        CHECK(toString(error).find("Lua 5.1") != std::string::npos);
    }

    // A Lua module gets the LuaIntegerUse lint instead
    CheckResult lua = check("game/c", Language::Lua);
    LUAU_REQUIRE_NO_ERRORS(lua);
}

// Luwu Text: `collections.Text` while Unicode text is off names the flag instead of a missing key
TEST_CASE_FIXTURE(IntegersFixture, "disabled_collections_text_names_its_flags")
{
    ScopedFastFlag collections{FFlag::DebugLuwuBuiltinClasses, true};
    ScopedFastFlag traits{FFlag::LuwuTraits, true};
    ScopedFastFlag unicode{FFlag::DebugLuwuUnicodeText, false};

    CheckResult result = check(R"(
local text = collections.Text()
)");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    const UnknownProperty* error = get<UnknownProperty>(result.errors[0]);
    REQUIRE(error);
    CHECK_EQ(error->key, "Text");
    CHECK_EQ(error->disabledFlags, std::vector<std::string>{"DebugLuwuUnicodeText"});
    CHECK(toString(result.errors[0]).find("'collections.Text' is currently disabled") != std::string::npos);
}

// Luwu Text: `collections.Text` takes strings, Texts and codepoints, and its bytes are a `Vec<u8>`
TEST_CASE_FIXTURE(IntegersFixture, "collections_text_is_typed_from_its_declaration")
{
    ScopedFastFlag collections{FFlag::DebugLuwuBuiltinClasses, true};
    ScopedFastFlag traits{FFlag::LuwuTraits, true};
    ScopedFastFlag unicode{FFlag::DebugLuwuUnicodeText, true};

    CheckResult result = check(R"(
local text = collections.Text("héllo", 0x21)
text:push(collections.Text(" wörld"))
local first: number?, last: number? = text:find("wö")
local size: number = #text + text:len()
local piece: collections.Text = text:sub(2, 3)
local bytes: collections.Vec<integer.u8> = text:bytes()
local made: collections.Text = ("naïve"):text()
local joined: collections.Text = text .. "x" .. 1
local front: collections.Text = "x" .. text
local back: collections.Text = collections.Text.from(bytes)
for position, character in text do
    local p: number = position
    local c: string = character
end
local popped: string? = text:pop()
local edited: collections.Text = text:splice("x", 1):set(1, "y"):extend("z", 0x41)
local drained: collections.Text = text:drain(1, 2)
local matches: number = text:count("l", 1)
local view: buffer = text:buffer()
for position: number, word: collections.Text in text:words(1, 2, "name") do end
local reserved: collections.Text = collections.Text.presized(64)
local wrong: number = text:sub(1)
text:push({})
local empty: string = text:front()
)");

    LUAU_REQUIRE_ERROR_COUNT(3, result);
    CHECK_EQ(result.errors[0].location.begin.line, 22);
    CHECK_EQ(result.errors[1].location.begin.line, 23);
    CHECK_EQ(result.errors[2].location.begin.line, 24);
}

// Luwu Text: `x is text` narrows to `collections.Text` without importing it, like `x is vec`
TEST_CASE_FIXTURE(IntegersFixture, "is_text_narrows_to_text")
{
    ScopedFastFlag collections{FFlag::DebugLuwuBuiltinClasses, true};
    ScopedFastFlag traits{FFlag::LuwuTraits, true};
    ScopedFastFlag unicode{FFlag::DebugLuwuUnicodeText, true};
    ScopedFastFlag match{FFlag::DebugLuwuMatchExpressions, true};

    CheckResult result = check(R"(
--!strict
local function f(x: unknown, y: collections.Text | string)
    if x is text then
        local t: collections.Text = x
    end
    local text = 1
    if y is text then
        local t: collections.Text = y
    else
        local s: string = y
    end
    return text
end
local same = typeof(collections.Text()) == "text"
return f, same
)");

    LUAU_REQUIRE_NO_ERRORS(result);
}

// `concat` takes a Vec or VecDeque of integers of any mode, and `buffer` one of sized integers: an `int` can be a bigint
TEST_CASE_FIXTURE(IntegersFixture, "collections_of_integers_concat_and_give_buffers")
{
    ScopedFastFlag collections{FFlag::DebugLuwuBuiltinClasses, true};
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
local bytes = collections.Vec(1u8, 2u8)
local text: string = bytes:concat(",")
local view: buffer = bytes:buffer()
local words = collections.VecDeque(3i32)
local joined: string = words:concat()
local ints = collections.Vec(1int)
local digits: string = ints:concat()
local nobytes = ints:buffer()
local tables = collections.Vec({})
local nothing = tables:concat()
)");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ(result.errors[0].location.begin.line, 8);
    CHECK(mentions(result.errors[0], "Vec<u8>"));
    CHECK_EQ(result.errors[1].location.begin.line, 10);
}

// Luwu Integers (rfcs/integers.md): `is int` and `is integer.u8` narrow to the mode, and what didn't match isn't that mode
TEST_CASE_FIXTURE(IntegersFixture, "integer_patterns_narrow_to_the_mode")
{
    // patterns check as `class.isinstance` calls
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true},
    };

    CheckResult result = check(R"(
        --!strict
        local u64 = integer.u64
        local function f(n: integer.u64 | int | number)
            if n is number then
                local _number: number = n
            elseif n is int then
                local _sign: int = integer.signum(n)
            else
                local _rest: integer.u64 = n
            end
        end
        local function g(n: integer.u8 | integer.u64)
            if n is integer.u8 then
                local _small: integer.u8 = n
            elseif n is u64 then
                local _large: integer.u64 = n
            end
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(IntegersFixture, "typing_integer_patterns")
{
    // patterns check as `class.isinstance` calls
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true},
    };

    const std::string before = "local n: integer.u8 | int = 5u8\n";
    const std::string after = "\nlocal after = 2\nprint(after)\n";

    checkTypewriting(*this, before, "local a = n is integer.u8", after);
    checkTypewriting(*this, before, "local b = n is int", after);
    checkTypewriting(*this, before, "local c = n is not integer.dynamic", after);

    // typing the mistake reports only the mistake
    for (bool autocompleteEnd : {true, false})
    {
        for (const char* text : {"match n\ncase int then\n    print(int)\ncase u8 then\n    print(u8)\nend", "match n\ncase nil | u8 then\n    print(n)\nend"})
            CHECK_EQ(typewrite(*this, before, text, after, autocompleteEnd, {"is a builtin"}), "");
    }
}

// Luwu Integers (rfcs/integers.md): `int` and the names of the sized types need `is` in a pattern, and a sized type needs
// its library too
TEST_CASE_FIXTURE(IntegersFixture, "an_integer_type_in_a_pattern_needs_is")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuDestructuring, true},
    };

    struct Case
    {
        const char* pattern;
        const char* fixed;
        const char* bound;
    };

    for (const Case& test : {
             Case{"int", "is int", "const int"},
             Case{"u8", "is integer.u8", "const u8"},
             Case{"i64", "is integer.i64", "const i64"},
             Case{"Box(int)", "Box(is int)", "Box(const int)"},
             Case{"Box(u8)", "Box(is integer.u8)", "Box(const u8)"},
             Case{"Box(Box(nil | u8))", "Box(Box(is nil | integer.u8))", nullptr},
             Case{"u8 | i8", "is integer.u8 | integer.i8", nullptr},
             Case{"nil | int", "is nil | int", nullptr},
             Case{"int | u16 | nil", "is int | integer.u16 | nil", nullptr},
         })
    {
        INFO(test.pattern);
        const std::string before = "class Box(public value: unknown) end\nlocal v: unknown = 1\nmatch v\ncase ";
        const std::string after = " then\n    print(v)\nend\n";

        // the names have a declaration even though the pattern is an error
        std::string uses = " then\n    print(" + std::string(strstr(test.pattern, "u8") ? "u8" : strstr(test.pattern, "i64") ? "i64" : "int") + ")\nend\n";
        LUAU_REQUIRE_ERROR_COUNT(1, check(before + test.pattern + uses));

        ParseResult parsed = tryParse(before + test.pattern + after);
        REQUIRE_EQ(parsed.errors.size(), 1);

        const std::vector<ParseError::Fix>& fixes = parsed.errors[0].getFixes();
        REQUIRE_EQ(fixes.size(), test.bound ? 2 : 1);
        for (size_t i = 0; i < fixes.size(); ++i)
        {
            std::string line = std::string("case ") + test.pattern;
            REQUIRE_EQ(fixes[i].range.begin.line, 3);
            unsigned int begin = fixes[i].range.begin.column;
            line.replace(begin, fixes[i].range.end.column - begin, fixes[i].replacement);
            CHECK_EQ(line, std::string("case ") + (i == 0 ? test.fixed : test.bound));
            CHECK(tryParse(before + line.substr(5) + after).errors.empty());
        }
    }

    // a declaration of the name hides the type
    ParseResult hidden = tryParse("local v, u8 = ...\nmatch v\ncase u8 then\nend\n");
    REQUIRE_EQ(hidden.errors.size(), 1);
    CHECK_NE(hidden.errors[0].getMessage().find("declared at line 1"), std::string::npos);

    for (const char* pattern : {"is int", "integer.u8", "is integer.u8", "Box(integer.u8)", "Box {u8}", "Box {int}", "u8 is integer.u8"})
    {
        CAPTURE(pattern);
        CHECK(tryParse(std::string("match ...\ncase ") + pattern + " then\nend\n").errors.empty());
    }
}

TEST_CASE_FIXTURE(IntegersFixture, "a_declared_type_named_after_a_mode_is_told_apart_from_it")
{
    CheckResult result = check(R"(
        --!strict
        class i32 end
        const n: i32 = 5i32
        const m: integer.i32 = i32()
        const record: { a: i32 } = { a = 5i32 }
    )");

    LUAU_REQUIRE_ERROR_COUNT(3, result);
    for (const TypeError& error : result.errors)
    {
        const std::string message = toString(error);
        CHECK_MESSAGE(message.find("the 'i32' defined on line 3") != std::string::npos, message);
        CHECK_MESSAGE(message.find("an integer of mode 'i32'") != std::string::npos, message);
    }
}

TEST_SUITE_END();
