// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details

#include "Fixture.h"

#include "Luau/ToString.h"
#include "doctest.h"
#include "Luau/Common.h"
#include "ScopedFlags.h"

LUAU_FASTFLAG(DebugLuauForceOldSolver)
LUAU_FASTFLAG(DebugLuwuNegationTypes)
LUAU_FASTFLAG(LuwuClasses)

using namespace Luau;

namespace
{

struct NegationFixture : Fixture
{
    TypeArena arena;

    NegationFixture()
    {
        registerHiddenTypes(getFrontend());
    }
};

struct NegationSyntaxFixture : BuiltinsFixture
{
    ScopedFastFlag flags[3] = {
        {FFlag::DebugLuwuNegationTypes, true},
        {FFlag::LuwuClasses, true},
        {FFlag::DebugLuauForceOldSolver, false},
    };
};

} // namespace

TEST_SUITE_BEGIN("Negations");

TEST_CASE_FIXTURE(NegationFixture, "negated_string_is_a_subtype_of_string")
{
    CheckResult result = check(R"(
        function foo(arg: string) end
        local a: string & Not<"Hello">
        foo(a)
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(NegationFixture, "string_is_not_a_subtype_of_negated_string")
{
    CheckResult result = check(R"(
        function foo(arg: string & Not<"hello">) end
        local a: string
        foo(a)
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
}

TEST_CASE_FIXTURE(Fixture, "cofinite_strings_can_be_compared_for_equality")
{
    CheckResult result = check(R"(
        function f(e)
            if e == 'strictEqual' then
                e = 'strictEqualObject'
            end
            if e == 'deepStrictEqual' or e == 'strictEqual' then
            elseif e == 'notDeepStrictEqual' or e == 'notStrictEqual' then
            end
            return e
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK("(string) -> string" == toString(requireType("f")));
}

TEST_CASE_FIXTURE(NegationFixture, "compare_cofinite_strings")
{
    CheckResult result = check(R"(
local u : Not<"a">
local v : "b"
if u == v then
end
)");
    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(NegationSyntaxFixture, "negated_string_is_a_subtype_of_string_syntax")
{
    CheckResult result = check(R"(
        function foo(arg: string) end
        local a: string & ~"Hello"
        foo(a)
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(NegationSyntaxFixture, "string_is_not_a_subtype_of_negated_string_syntax")
{
    CheckResult result = check(R"(
        function foo(arg: string & ~"hello") end
        local a: string
        foo(a)
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 3);
}

TEST_CASE_FIXTURE(NegationSyntaxFixture, "truthy_type")
{
    CheckResult result = check(R"(
        type Truthy = ~(false?)
        local w: Truthy = true
        local x: Truthy = false
        local y: Truthy = nil
        local z: Truthy = 0
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ(result.errors[0].location.begin.line, 3);
    CHECK_EQ(result.errors[1].location.begin.line, 4);
}

TEST_CASE_FIXTURE(NegationSyntaxFixture, "tight_binding")
{
    CheckResult result = check(R"(
        type V = ~boolean | false
        local x: V = false
        local y: V = 42
        local z: V = true
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 4);
}

TEST_CASE_FIXTURE(NegationSyntaxFixture, "string_singleton_negation")
{
    CheckResult result = check(R"(
        type T = ~"a"
        local x: T = "b" :: "b"
        x = nil
        x = 5
        x = "a"
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 5);
}

TEST_CASE_FIXTURE(NegationSyntaxFixture, "exclusion_basis_is_unknown")
{
    CheckResult result = check(R"(
        type T = ~"a"
        local b: unknown & ~"a"
        local y: T = b
        local z: T = "a"
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 4);
}

TEST_CASE_FIXTURE(NegationSyntaxFixture, "double_negation")
{
    CheckResult result = check(R"(
        type T = ~~string
        local a: T = "a"
        local b: string = a
        local c: T = 1
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 4);
}

TEST_CASE_FIXTURE(NegationSyntaxFixture, "negating_the_top_and_bottom_types")
{
    CheckResult result = check(R"(
        type Nothing = ~unknown
        type Everything = ~never
        local a: Everything = 1
        local b: Nothing = 1
        local c: ~any = 1
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 4);
}

TEST_CASE_FIXTURE(NegationSyntaxFixture, "no_structural_negation")
{
    CheckResult result = check(R"(
        type T = ~{ p: unknown }
        type U = ~(number) -> unknown
        type V = ~(string | { p: unknown })
        local t: T = 1
        local n: number = t
    )");

    LUAU_REQUIRE_ERROR_COUNT(3, result);
    CHECK_EQ(result.errors[0].location.begin.line, 1);
    CHECK_EQ(result.errors[1].location.begin.line, 2);
    CHECK_EQ(result.errors[2].location.begin.line, 3);
    for (const TypeError& error : result.errors)
        CHECK(get<UninhabitedTypeFunction>(error));
    CHECK(toString(result.errors[0]).find("Cannot perform negation on") == 0);
}

TEST_CASE_FIXTURE(NegationSyntaxFixture, "no_errortype_ice")
{
    CheckResult result = check(R"(
        type T<U> = U
        local _x: T<~T> = false
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 2);
    CHECK(get<IncorrectGenericParameterCount>(result.errors[0]));
}

TEST_CASE_FIXTURE(NegationSyntaxFixture, "negate_inner_expansion_constraint")
{
    CheckResult result = check(R"(
        type function A(ty)
            return ty
        end

        local _x: ~(A<number>) = true
        local _y: ~(A<number>) = 1
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 6);
}

TEST_CASE_FIXTURE(NegationSyntaxFixture, "a_type_function_receives_a_negation")
{
    CheckResult result = check(R"(
        type function Inner(ty)
            assert(ty:is("negation"))
            return ty:inner()
        end

        local x: Inner<~string> = "a"
        local y: Inner<~string> = 1
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 7);
}

TEST_CASE_FIXTURE(NegationSyntaxFixture, "a_type_function_can_return_a_negation_to_an_annotation")
{
    CheckResult result = check(R"(
        type function Not(ty)
            return types.negationof(ty)
        end

        type T = Not<string>
        local x: T = 1
        local y: ~T = "a"
        local z: ~T = 1
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 8);
}

TEST_CASE_FIXTURE(NegationSyntaxFixture, "negation_of_an_alias_parameter")
{
    CheckResult result = check(R"(
        type Not<T> = ~T
        local a: Not<string> = 1
        local b: Not<string> = "a"
        type Bad = Not<{ x: number }>
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ(result.errors[0].location.begin.line, 3);
    CHECK_EQ(result.errors[1].location.begin.line, 4);
    CHECK(get<UninhabitedTypeFunction>(result.errors[1]));
}

TEST_CASE_FIXTURE(NegationSyntaxFixture, "negation_of_a_function_generic")
{
    CheckResult result = check(R"(
        local function f<T>(x: T): ~T
            error("no")
        end
        type G = <T>(T) -> ~(T | nil)
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ(result.errors[0].location.begin.line, 1);
    CHECK_EQ(result.errors[1].location.begin.line, 4);
    CHECK(get<CannotNegateGeneric>(result.errors[0]));
    CHECK(get<CannotNegateGeneric>(result.errors[1]));
}

TEST_CASE_FIXTURE(NegationSyntaxFixture, "a_type_negating_itself_is_an_error")
{
    for (const char* source : {"type T = ~T", "type T = ~(T | nil)", "type T = string | ~T", "type T = { x: ~T }"})
    {
        INFO(std::string(source));
        CheckResult result = check(source);
        LUAU_REQUIRE_ERROR_COUNT(1, result);
        CHECK(get<UninhabitedTypeFunction>(result.errors[0]));
    }
}

TEST_CASE_FIXTURE(NegationSyntaxFixture, "types_negating_each_other_are_errors")
{
    CheckResult result = check(R"(
        type A = ~B
        type B = ~A
        local a: A = 1
        local b: string = a
    )");

    LUAU_REQUIRE_ERRORS(result);
    for (const TypeError& error : result.errors)
        CHECK(get<UninhabitedTypeFunction>(error));
}

TEST_CASE_FIXTURE(NegationSyntaxFixture, "a_nested_invalid_negation_is_reported_once")
{
    CheckResult result = check(R"(
        type A = { x: ~{ y: number } }
        type B = string | { ~{ y: number } }
        local function f(x: { ~{ y: number } }): ~{ z: number }
            return 1
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(4, result);
}

TEST_CASE_FIXTURE(NegationSyntaxFixture, "negation_of_a_class")
{
    CheckResult result = check(R"(
        class Cat
            name: string
        end
        class Dog
            name: string
        end

        local dog: ~Cat = Dog { name = "Rex" }
        local cat: ~Cat = Cat { name = "Tom" }
        local number: ~(Cat | Dog) = 1
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 9);
}

TEST_CASE_FIXTURE(NegationSyntaxFixture, "negation_prints_as_syntax")
{
    CheckResult result = check(R"(
        local a: ~string = 1
        local b: ~(string | number) = nil
        type Not<T> = ~T
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("~string", toString(requireType("a"), {/* exhaustive */ true}));
    CHECK_EQ("~(number | string)", toString(requireType("b"), {/* exhaustive */ true}));
    CHECK_EQ("~T", toString(requireTypeAlias("Not")));
}

TEST_CASE_FIXTURE(NegationSyntaxFixture, "refinements_reach_a_negated_annotation")
{
    CheckResult result = check(R"(
        local function take(x: ~string) end
        local function f(v: string | number)
            if type(v) ~= "string" then
                take(v)
            end
            take(v)
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 6);
}

TEST_CASE_FIXTURE(NegationSyntaxFixture, "values_that_are_not_objects_fit_a_negated_class")
{
    CheckResult result = check(R"(
        class Cat(name: string) end
        local function f(text: string, count: number, flag: boolean, word: "a")
            local a: ~Cat = text
            local b: ~Cat = count
            local c: ~Cat = flag
            local d: ~Cat = word
            local e: ~Cat = nil
            local g: ~Cat = Cat("a")
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 8);
}

TEST_SUITE_END();
