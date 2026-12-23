// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details

#include "Luau/AstQuery.h"
#include "Luau/BuiltinDefinitions.h"
#include "Luau/Common.h"
#include "Luau/Frontend.h"
#include "Luau/Scope.h"
#include "Luau/TypeInfer.h"
#include "Luau/Type.h"
#include "Luau/VisitType.h"

#include "Fixture.h"

#include "doctest.h"

using namespace Luau;


LUAU_FASTFLAG(DebugLuauForceOldSolver)
LUAU_FASTFLAG(LuwuDestructuring)

TEST_SUITE_BEGIN("TypeInferLoops");

TEST_CASE_FIXTURE(Fixture, "for_loop")
{
    CheckResult result = check(R"(
        local q
        for i=0, 50, 2 do
            q = i
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);

    if (!FFlag::DebugLuauForceOldSolver)
    {
        // Luau cannot see that the loop must always run at least once, so we
        // think that q could be nil.
        CHECK("number?" == toString(requireType("q")));
    }
    else
        CHECK("number" == toString(requireType("q")));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "iteration_no_table_passed")
{
    // This test may block CI if forced to run outside of DCR.
    if (FFlag::DebugLuauForceOldSolver)
        return;

    ScopedFastFlag sff{FFlag::DebugLuauForceOldSolver, false};
    CheckResult result = check(R"(

type Iterable = typeof(setmetatable(
    {},
    {}::{
        __iter: (self: Iterable) -> (any, number) -> (number, string)
    }
))

local t: Iterable

for a, b in t do end
)");


    LUAU_REQUIRE_ERROR_COUNT(1, result);
    GenericError* ge = get<GenericError>(result.errors[0]);
    REQUIRE(ge);
    CHECK_EQ("__iter metamethod must return (next[, table[, state]])", ge->message);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "iteration_regression_issue_69967")
{
    if (FFlag::DebugLuauForceOldSolver)
        return;

    CheckResult result = check(R"(
        type Iterable = typeof(setmetatable(
            {},
            {}::{
                __iter: (self: Iterable) -> () -> (number, string)
            }
        ))

        local t: Iterable

        for a, b in t do end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "iteration_regression_issue_69967_alt")
{
    if (FFlag::DebugLuauForceOldSolver)
        return;

    CheckResult result = check(R"(
        type Iterable = typeof(setmetatable(
            {},
            {}::{
                __iter: (self: Iterable) -> () -> (number, string)
            }
        ))

        local t: Iterable
        local x, y

        for a, b in t do
            x = a
            y = b
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    if (!FFlag::DebugLuauForceOldSolver)
    {
        // It's possible for the loop body to execute 0 times.
        CHECK("number?" == toString(requireType("x")));
        CHECK("string?" == toString(requireType("y")));
    }
    else
    {
        CHECK_EQ("number", toString(requireType("x")));
        CHECK_EQ("string", toString(requireType("y")));
    }
}

TEST_CASE_FIXTURE(BuiltinsFixture, "for_in_loop")
{
    CheckResult result = check(R"(
        local n
        local s
        for i, v in pairs({ "foo" }) do
            n = i
            s = v
            print(i, v)
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);

    if (!FFlag::DebugLuauForceOldSolver)
    {
        CHECK("number?" == toString(requireType("n")));
        CHECK("string?" == toString(requireType("s")));
        CHECK_EQ("number", toString(requireTypeAtPosition({6, 18})));
        CHECK_EQ("string", toString(requireTypeAtPosition({6, 21})));
    }
    else
    {
        CHECK("number" == toString(requireType("n")));
        CHECK("string" == toString(requireType("s")));
    }
}

TEST_CASE_FIXTURE(BuiltinsFixture, "for_in_loop_with_next")
{
    CheckResult result = check(R"(
        local n
        local s
        for i, v in next, { "foo" } do
            n = i
            s = v
            print(i, v)
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);

    if (!FFlag::DebugLuauForceOldSolver)
    {
        CHECK("number?" == toString(requireType("n")));
        CHECK("string?" == toString(requireType("s")));
        CHECK_EQ("number", toString(requireTypeAtPosition({6, 18})));
        CHECK_EQ("string", toString(requireTypeAtPosition({6, 21})));
    }
    else
    {
        CHECK("number" == toString(requireType("n")));
        CHECK("string" == toString(requireType("s")));
    }
}
TEST_CASE_FIXTURE(BuiltinsFixture, "for_in_loop_with_next_and_multiple_elements")
{
    CheckResult result = check(R"(
        local n
        local s
        for i, v in next, { "foo", "bar" } do
            n = i
            s = v
            print(i, v)
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);

    if (!FFlag::DebugLuauForceOldSolver)
    {
        CHECK("number?" == toString(requireType("n")));
        CHECK("string?" == toString(requireType("s")));
        CHECK_EQ("number", toString(requireTypeAtPosition({6, 18})));
        CHECK_EQ("string", toString(requireTypeAtPosition({6, 21})));
    }
    else
    {
        CHECK("number" == toString(requireType("n")));
        CHECK("string" == toString(requireType("s")));
    }
}

TEST_CASE_FIXTURE(Fixture, "for_in_with_an_iterator_of_type_any")
{
    CheckResult result = check(R"(
        local it: any
        local a, b
        for i, v in it do
            a, b = i, v
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(Fixture, "for_in_loop_should_fail_with_non_function_iterator")
{
    CheckResult result = check(R"(
        local foo = "bar"
        for i, v in foo do
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);

    CHECK_EQ("Cannot call a value of type string", toString(result.errors[0]));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "for_in_with_just_one_iterator_is_ok")
{
    CheckResult result = check(R"(
        local function keys(dictionary)
            local new = {}
            local index = 1

            for key in pairs(dictionary) do
                new[index] = key
                index = index + 1
            end

            return new
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "for_in_loop_with_zero_iterators_dcr")
{
    ScopedFastFlag sff{FFlag::DebugLuauForceOldSolver, false};

    CheckResult result = check(R"(
        function no_iter() end
        for key in no_iter() do end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    auto err = get<GenericError>(result.errors[0]);
    REQUIRE(err);
    CHECK_EQ("for..in loops require at least one value to iterate over.  Got zero", err->message);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "for_in_with_a_custom_iterator_should_type_check")
{
    CheckResult result = check(R"(
        local function range(l, h): () -> number
            return function()
                return l
            end
        end

        for n: string in range(1, 10) do
            print(n)
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
}

TEST_CASE_FIXTURE(Fixture, "for_in_loop_on_error")
{
    CheckResult result = check(R"(
        function f(x)
            gobble.prop = x.otherprop
        end

        local p
        for _, part in i_am_not_defined do
            p = part
            f(part)
            part.thirdprop = false
        end
    )");

    // Luwu: the third is the first use of `part`, which has no type because of `i_am_not_defined` (NoTypeUse)
    if (!FFlag::DebugLuauForceOldSolver)
    {
        LUAU_REQUIRE_ERROR_COUNT(3, result);
        CHECK(get<NoTypeUse>(result.errors[2]));
    }
    else
    {
        LUAU_REQUIRE_ERROR_COUNT(2, result);
    }

    TypeId p = requireType("p");
    if (!FFlag::DebugLuauForceOldSolver)
        CHECK_EQ("*error-type*?", toString(p));
    else
        CHECK_EQ("*error-type*", toString(p));
}

TEST_CASE_FIXTURE(Fixture, "for_in_loop_on_non_function")
{
    CheckResult result = check(R"(
        local bad_iter = 5

        for a in bad_iter() do
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);

    REQUIRE(get<CannotCallNonFunction>(result.errors[0]));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "for_in_loop_error_on_factory_not_returning_the_right_amount_of_values")
{
    // Spurious duplicate errors
    DOES_NOT_PASS_NEW_SOLVER_GUARD();

    CheckResult result = check(R"(
        local function hasDivisors(value: number, table)
            return false
        end

        function prime_iter(state, index)
            while hasDivisors(index, state) do
                index += 1
            end

            state[index] = true
            return index
        end

        function primes1()
            return prime_iter, {}
        end

        function primes2()
            return prime_iter, {}, ""
        end

        function primes3()
            return prime_iter, {}, 2
        end

        for p in primes1() do print(p) end -- mismatch in argument count

        for p in primes2() do print(p) end -- mismatch in argument types, prime_iter takes {}, number, we are given {}, string

        for p in primes3() do print(p) end -- no error
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);

    CountMismatch* acm = get<CountMismatch>(result.errors[0]);
    REQUIRE(acm);
    CHECK_EQ(acm->context, CountMismatch::Arg);
    CHECK_EQ(2, acm->expected);
    CHECK_EQ(1, acm->actual);

    TypeMismatch* tm = get<TypeMismatch>(result.errors[1]);
    REQUIRE(tm);
    CHECK_EQ(getBuiltins()->numberType, tm->wantedType);
    CHECK_EQ(getBuiltins()->stringType, tm->givenType);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "for_in_loop_error_on_iterator_requiring_args_but_none_given")
{
    // CLI-116496
    DOES_NOT_PASS_NEW_SOLVER_GUARD();

    CheckResult result = check(R"(
        function prime_iter(state, index)
            return 1
        end

        for p in prime_iter do print(p) end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);

    CountMismatch* acm = get<CountMismatch>(result.errors[0]);
    REQUIRE(acm);
    CHECK_EQ(acm->context, CountMismatch::Arg);
    CHECK_EQ(2, acm->expected);
    CHECK_EQ(0, acm->actual);
}

TEST_CASE_FIXTURE(Fixture, "for_in_loop_with_incompatible_args_to_iterator")
{
    ScopedFastFlag _{FFlag::DebugLuauForceOldSolver, false};

    CheckResult result = check(R"(
        function my_iter(state: string, index: number)
            return state, index
        end

        local my_state = {}
        local first_index = "first"

        -- Type errors here.  my_state and first_index cannot be passed to my_iter
        for a, b in my_iter, my_state, first_index do
        end
    )");

    // TODO, CLI-177651: The rough bidirectional rule with for-in loops ought to be:
    //
    //  for a, b in c, d, e
    //  end
    //
    //  c => (A, B) -> (A, B)
    //  d <= A
    //  e <= B
    //  ---
    //  a => A
    //  b => B
    //
    // That would give us the nice errors here of `my_state </: string` and `first_index </: number`
    LUAU_REQUIRE_ERROR_COUNT(1, result);

    CHECK(get<TypeMismatch>(result.errors[0]));
    CHECK(Location{{9, 20}, {9, 27}} == result.errors[0].location);
}

TEST_CASE_FIXTURE(Fixture, "for_in_loop_with_custom_iterator")
{
    CheckResult result = check(R"(
        function primes()
            return function (state: number) end,  2
        end

        for p, q in primes do
            q = ""
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);

    TypeMismatch* tm = get<TypeMismatch>(result.errors[0]);
    REQUIRE(tm);
    CHECK_EQ(getBuiltins()->numberType, tm->wantedType);
    CHECK_EQ(getBuiltins()->stringType, tm->givenType);
}

TEST_CASE_FIXTURE(Fixture, "while_loop")
{
    CheckResult result = check(R"(
        local i
        while true do
            i = 8
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);

    if (!FFlag::DebugLuauForceOldSolver)
        CHECK("number?" == toString(requireType("i")));
    else
        CHECK("number" == toString(requireType("i")));
}

TEST_CASE_FIXTURE(Fixture, "repeat_loop")
{
    CheckResult result = check(R"(
        local i
        repeat
            i = 'hi'
        until true
    )");

    LUAU_REQUIRE_NO_ERRORS(result);

    if (!FFlag::DebugLuauForceOldSolver)
        CHECK("string?" == toString(requireType("i")));
    else
        CHECK("string" == toString(requireType("i")));
}

TEST_CASE_FIXTURE(Fixture, "repeat_loop_condition_binds_to_its_block")
{
    CheckResult result = check(R"(
        repeat
            local x = true
        until x
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "symbols_in_repeat_block_should_not_be_visible_beyond_until_condition")
{
    CheckResult result = check(R"(
        repeat
            local x = true
        until x

        print(x)
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "varlist_declared_by_for_in_loop_should_be_free")
{
    CheckResult result = check(R"(
        local T = {}

        function T.f(p)
            for i, v in pairs(p) do
                T.f(v)
            end
        end
    )");

    if (!FFlag::DebugLuauForceOldSolver)
    {
        LUAU_REQUIRE_ERROR_COUNT(1, result);
        auto err = get<TypeMismatch>(result.errors[0]);
        CHECK(err != nullptr);
    }
    else
    {
        LUAU_REQUIRE_NO_ERRORS(result);
    }
}

TEST_CASE_FIXTURE(BuiltinsFixture, "iter_constraint_before_loop_body")
{
    CheckResult result = check(R"(
        local T = {
    	    fields = {},
        }

        function f()
            for u, v in pairs(T.fields) do
                T.fields[u] = nil
            end
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "rbxl_place_file_crash_for_wrong_constraints")
{
    CheckResult result = check(R"(
local VehicleParameters = {
    -- These are default values in the case the package structure is broken
	StrutSpringStiffnessFront = 28000,
}

local function updateFromConfiguration()
	for property, value in pairs(VehicleParameters) do
        VehicleParameters[property] = value
	end
end
)");
    LUAU_REQUIRE_NO_ERRORS(result);
}


TEST_CASE_FIXTURE(BuiltinsFixture, "properly_infer_iteratee_is_a_free_table")
{
    // In this case, we cannot know the element type of the table {}.  It could be anything.
    // We therefore must initially ascribe a free typevar to iter.
    CheckResult result = check(R"(
        for iter in pairs({}) do
            iter:g().p = true
        end
    )");

    if (!FFlag::DebugLuauForceOldSolver)
    {
        // In the new solver, we infer iter: unknown and so we warn on use of its properties.
        LUAU_REQUIRE_ERROR_COUNT(1, result);
        CHECK(get<UnknownProperty>(result.errors[0]));
        CHECK(Location{{2, 12}, {2, 18}} == result.errors[0].location);
    }
    else
        LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "correctly_scope_locals_while")
{
    CheckResult result = check(R"(
        while true do
            local a = 1
        end

        print(a) -- oops!
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);

    UnknownSymbol* us = get<UnknownSymbol>(result.errors[0]);
    REQUIRE(us);
    CHECK_EQ(us->name, "a");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "trivial_ipairs_usage")
{
    CheckResult result = check(R"(
        local next, t, s = ipairs({1, 2, 3})
    )");

    LUAU_REQUIRE_NO_ERRORS(result);

    REQUIRE_EQ("({number}, number) -> (number?, number)", toString(requireType("next")));
    REQUIRE_EQ("{number}", toString(requireType("t")));
    REQUIRE_EQ("number", toString(requireType("s")));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "ipairs_produces_integral_indices")
{
    CheckResult result = check(R"(
        local key
        for i, e in ipairs({}) do key = i end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);

    if (!FFlag::DebugLuauForceOldSolver)
        CHECK("number?" == toString(requireType("key")));
    else
        REQUIRE_EQ("number", toString(requireType("key")));
}

TEST_CASE_FIXTURE(Fixture, "for_in_loop_where_iteratee_is_free")
{
    // This code doesn't pass typechecking.  We just care that it doesn't crash.
    (void)check(R"(
        --!nonstrict
        function _:_(...)
        end

        repeat
            if _ then
            else
                _ = ...
            end
        until _

        for _ in _() do
        end
    )");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "unreachable_code_after_infinite_loop")
{
    {
        CheckResult result = check(R"(
            function unreachablecodepath(a): number
                while true do
                    if a then return 10 end
                end
                -- unreachable
            end
            unreachablecodepath(4)
        )");

        LUAU_REQUIRE_ERROR_COUNT(0, result);
    }

    {
        CheckResult result = check(R"(
            function reachablecodepath(a): number
                while true do
                    if a then break end
                    return 10
                end

                print("x") -- correct error
            end
            reachablecodepath(4)
        )");

        LUAU_REQUIRE_ERRORS(result);
        CHECK(get<FunctionExitsWithoutReturning>(result.errors[0]));
    }

    {
        CheckResult result = check(R"(
            function unreachablecodepath(a): number
                repeat
                    if a then return 10 end
                until false

                -- unreachable
            end
            unreachablecodepath(4)
        )");

        LUAU_REQUIRE_ERROR_COUNT(0, result);
    }

    {
        CheckResult result = check(R"(
            function reachablecodepath(a, b): number
                repeat
                    if a then break end

                    if b then return 10 end
                until false

                print("x") -- correct error
            end
            reachablecodepath(4)
        )");

        LUAU_REQUIRE_ERRORS(result);
        CHECK(get<FunctionExitsWithoutReturning>(result.errors[0]));
    }

    {
        CheckResult result = check(R"(
            function unreachablecodepath(a: number?): number
                repeat
                    return 10
                until a ~= nil

                -- unreachable
            end
            unreachablecodepath(4)
        )");

        LUAU_REQUIRE_ERROR_COUNT(0, result);
    }
}

TEST_CASE_FIXTURE(BuiltinsFixture, "loop_typecheck_crash_on_empty_optional")
{
    // CLI-116498 Sometimes you can iterate over tables with no indexers.
    if (!FFlag::DebugLuauForceOldSolver)
        return;

    CheckResult result = check(R"(
        local t = {}
        for _ in t do
            for _ in assert(missing()) do
            end
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
}

TEST_CASE_FIXTURE(Fixture, "fuzz_fail_missing_instantitation_follow")
{
    // Just check that this doesn't assert
    check(R"(
        --!nonstrict
        function _(l0:number)
        return _
        end
        for _ in _(8) do
        end
    )");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "for_in_with_generic_next")
{
    CheckResult result = check(R"(
        for k: number, v: number in next, {1, 2, 3} do
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(Fixture, "loop_iter_basic")
{
    CheckResult result = check(R"(
        local t: {string} = {}
        local key
        for k: number in t do
        end
        for k: number, v: string in t do
        end
        for k, v in t do
            key = k
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);

    // The old solver just infers the wrong type here.
    // The right type for `key` is `number?`
    if (!FFlag::DebugLuauForceOldSolver)
    {
        TypeId keyTy = requireType("key");
        CHECK("number?" == toString(keyTy));
    }
    else
        CHECK("number" == toString(requireType("key")));
}

TEST_CASE_FIXTURE(Fixture, "loop_iter_trailing_nil")
{
    // CLI-116498 Sometimes you can iterate over tables with no indexers.
    DOES_NOT_PASS_NEW_SOLVER_GUARD();

    CheckResult result = check(R"(
        local t: {string} = {}
        local extra
        for k, v, e in t do
            extra = e
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(0, result);
    CHECK("nil" == toString(requireType("extra")));
}

TEST_CASE_FIXTURE(Fixture, "loop_iter_no_indexer_strict")
{
    // CLI-116498 Sometimes you can iterate over tables with no indexers.
    DOES_NOT_PASS_NEW_SOLVER_GUARD();

    CheckResult result = check(R"(
        local t = {}
        for k, v in t do
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(Fixture, "loop_iter_no_indexer_nonstrict")
{
    CheckResult result = check(Mode::Nonstrict, R"(
        local t = {}
        for k, v in t do
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(0, result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "loop_iter_metamethod_nil")
{
#if 0 // CLI-116499 Free types persisting until typechecking time.
    if (FFlag::DebugLuauForceOldSolver)
        return;

    CheckResult result = check(R"(
        local t = setmetatable({}, { __iter = function(o) return next, nil end, })
        for k: number, v: string in t do
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(toString(result.errors[0]) == "Type 'nil' could not be converted into '{- [a]: b -}'");
#endif
}

TEST_CASE_FIXTURE(BuiltinsFixture, "loop_iter_metamethod_not_enough_returns")
{
#if 0 // CLI-116500
    if (FFlag::DebugLuauForceOldSolver)
        return;

    CheckResult result = check(R"(
        local t = setmetatable({}, { __iter = function(o) end })
        for k: number, v: string in t do
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(
        result.errors[0] == TypeError{
                                Location{{2, 36}, {2, 37}},
                                GenericError{"__iter must return at least one value"},
                            }
    );
#endif
}

TEST_CASE_FIXTURE(BuiltinsFixture, "loop_iter_metamethod_ok")
{
#if 0 // CLI-116500
    if (FFlag::DebugLuauForceOldSolver)
        return;

    CheckResult result = check(R"(
        local t = setmetatable({
            children = {"foo"}
        }, { __iter = function(o) return next, o.children end })
        for k: number, v: string in t do
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(0, result);
#endif
}

TEST_CASE_FIXTURE(BuiltinsFixture, "loop_iter_metamethod_ok_with_inference")
{
#if 0 // CLI-116500
    if (FFlag::DebugLuauForceOldSolver)
        return;

    CheckResult result = check(R"(
        local t = setmetatable({
            children = {"foo"}
        }, { __iter = function(o) return next, o.children end })

        local a, b
        for k, v in t do
            a = k
            b = v
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK(toString(requireType("a")) == "number");
    CHECK(toString(requireType("b")) == "string");
#endif
}

TEST_CASE_FIXTURE(Fixture, "for_loop_lower_bound_is_string")
{
    CheckResult result = check(R"(
        for i: unknown = 1, 10 do end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(Fixture, "for_loop_lower_bound_is_string_2")
{
    CheckResult result = check(R"(
        for i: never = 1, 10 do end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ("Expected this to be unreachable, but got 'number'", toString(result.errors[0]));
}

TEST_CASE_FIXTURE(Fixture, "for_loop_lower_bound_is_string_3")
{
    CheckResult result = check(R"(
        for i: number | string = 1, 10 do end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "cli_68448_iterators_need_not_accept_nil")
{
    // CLI-116500
    if (!FFlag::DebugLuauForceOldSolver)
        return;

    CheckResult result = check(R"(
        local function makeEnum(members)
            local enum = {}
            for _, memberName in ipairs(members) do
                enum[memberName] = memberName
            end
            return enum
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    // HACK (CLI-68453): We name this inner table `enum`. For now, use the
    // exhaustive switch to see past it.
    CHECK(toString(requireType("makeEnum"), {true}) == "<a>({a}) -> { [a]: a }");
}

TEST_CASE_FIXTURE(Fixture, "iterate_over_free_table")
{
    CheckResult result = check(R"(
        function print(x) end

        function dump(tbl)
            print(tbl.whatever)
            for k, v in tbl do
                print(k)
                print(v)
            end
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "dcr_iteration_explore_raycast_minimization")
{
    CheckResult result = check(R"(
        local testResults = {}
        for _, testData in pairs(testResults) do
        end

        table.insert(testResults, {})
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "dcr_iteration_minimized_fragmented_keys_1")
{
    CheckResult result = check(R"(
        local function rawpairs(t)
            return next, t, nil
        end

        local function getFragmentedKeys(tbl)
            local _ = rawget(tbl, 0)
            for _ in rawpairs(tbl) do
            end
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "dcr_iteration_minimized_fragmented_keys_2")
{
    CheckResult result = check(R"(
        local function getFragmentedKeys(tbl)
            local _ = rawget(tbl, 0)
            for _ in next, tbl, nil do
            end
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "dcr_iteration_minimized_fragmented_keys_3")
{
    CheckResult result = check(R"(
        local function getFragmentedKeys(tbl)
            local _ = rawget(tbl, 0)
            for _ in pairs(tbl) do
            end
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "dcr_iteration_fragmented_keys")
{
    CheckResult result = check(R"(
        local function isIndexKey(k, contiguousLength)
            return true
        end

        local function getTableLength(tbl)
            local length = 1
            local value = rawget(tbl, length)
            while value ~= nil do
                length += 1
                value = rawget(tbl, length)
            end
            return length - 1
        end

        local function rawpairs(t)
            return next, t, nil
        end

        local function getFragmentedKeys(tbl)
            local keys = {}
            local keysLength = 0
            local tableLength = getTableLength(tbl)
            for key, _ in rawpairs(tbl) do
                if not isIndexKey(key, tableLength) then
                    keysLength = keysLength + 1
                    keys[keysLength] = key
                end
            end
            return keys, keysLength, tableLength
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "dcr_xpath_candidates")
{
    // CLI-116500
    if (!FFlag::DebugLuauForceOldSolver)
        return;

    CheckResult result = check(R"(
        type Instance = {}
        local function findCandidates(instances: { Instance },  path: { string })
            for _, name in ipairs(path) do
            end
            return {}
        end

        local canditates = findCandidates({}, {})
        for _, canditate in ipairs(canditates) do end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "dcr_iteration_on_never_gives_never")
{
    if (FFlag::DebugLuauForceOldSolver)
        return;

    CheckResult result = check(R"(
        local iter: never
        local ans
        for xs in iter do
            ans = xs
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);

    if (!FFlag::DebugLuauForceOldSolver)
        CHECK("nil" == toString(requireType("ans")));
    else
        CHECK(toString(requireType("ans")) == "never");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "iterate_over_properties")
{
    // CLI-116498 - Sometimes you can iterate over tables with no indexer.
    DOES_NOT_PASS_NEW_SOLVER_GUARD();

    CheckResult result = check(R"(
        local function f()
            local t = { p = 5, q = "hello" }
            for k, v in t do
                return k, v
            end

            error("")
        end

        local k, v = f()
    )");

    LUAU_REQUIRE_NO_ERRORS(result);

    CHECK_EQ("unknown", toString(requireType("k")));
    CHECK_EQ("unknown", toString(requireType("v")));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "iterate_over_properties_nonstrict")
{
    CheckResult result = check(R"(
        --!nonstrict
        local function f()
            local t = { p = 5, q = "hello" }
            for k, v in t do
                return k, v
            end

            error("")
        end

        local k, v = f()
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "pairs_should_not_retroactively_add_an_indexer")
{
    CheckResult result = check(R"(
        --!strict
        local prices = {
            hat = 1,
            bat = 2,
        }
        print(prices.wwwww)
        for _, _ in pairs(prices) do
        end
        print(prices.wwwww)
    )");

    if (!FFlag::DebugLuauForceOldSolver)
    {
        // We regress a little here: The old solver would typecheck the first
        // access to prices.wwwww on a table that had no indexer, and the second
        // on a table that does.
        LUAU_REQUIRE_ERROR_COUNT(0, result);
    }
    else
        LUAU_REQUIRE_ERROR_COUNT(1, result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "lti_fuzzer_uninitialized_loop_crash")
{
    CheckResult result = check(R"(
        for l0=_,_ do
            return _()
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(3, result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "iterate_array_of_singletons")
{
    CheckResult result = check(R"(
        --!strict
        type Direction = "Left" | "Right" | "Up" | "Down"
        local Instructions: { Direction } = { "Left", "Down" }

        for _, step in Instructions do
            local dir: Direction = step
            print(dir)
        end
    )");

    if (!FFlag::DebugLuauForceOldSolver)
        LUAU_REQUIRE_NO_ERRORS(result);
    else
        LUAU_REQUIRE_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "iter_mm_results_are_lvalue")
{
    CheckResult result = check(R"(
        local foo = setmetatable({}, {
            __iter = function()
                return pairs({1, 2, 3})
            end,
        })

        for k, v in foo do
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "forin_metatable_no_iter_mm")
{
    ScopedFastFlag sff{FFlag::DebugLuauForceOldSolver, false};

    CheckResult result = check(R"(
        local t = setmetatable({1, 2, 3}, {})

        for i, v in t do
            print(i, v)
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);

    CHECK_EQ("number", toString(requireTypeAtPosition({4, 18})));
    CHECK_EQ("number", toString(requireTypeAtPosition({4, 21})));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "forin_metatable_iter_mm")
{
    ScopedFastFlag sff{FFlag::DebugLuauForceOldSolver, false};

    CheckResult result = check(R"(
        type Iterable<T...> = typeof(setmetatable({}, {} :: {
            __iter: (Iterable<T...>) -> () -> T...
        }))

        for i, v in {} :: Iterable<...number> do
            print(i, v)
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);

    CHECK_EQ("number", toString(requireTypeAtPosition({6, 18})));
    CHECK_EQ("number", toString(requireTypeAtPosition({6, 21})));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "iteration_preserves_error_suppression")
{
    ScopedFastFlag v1{FFlag::DebugLuauForceOldSolver, false};

    CheckResult result = check(R"(
        function first(x: any)
            for k, v in pairs(x) do
                print(k, v)
            end
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);

    CHECK("*error-type* | ~nil" == toString(requireTypeAtPosition({3, 22})));
    CHECK("any" == toString(requireTypeAtPosition({3, 25})));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "tryDispatchIterableFunction_under_constrained_loop_should_not_assert")
{
    CheckResult result = check(R"(
local function foo(Instance)
    for _, Child in next, Instance:GetChildren() do
    end
end
    )");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "for_in_surprising_iterator")
{
    CheckResult result = check(R"(
function broken(): (...() -> ())
    return function() end, function() end
end

for p in broken() do print(p) end
    )");

    LUAU_REQUIRE_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "for_in_require")
{
    ScopedFastFlag sff{FFlag::DebugLuauForceOldSolver, false};

    LUAU_REQUIRE_NO_ERRORS(check(R"(
        for _ in require do
        end
    )"));
}

TEST_CASE_FIXTURE(Fixture, "oss_1480")
{
    LUAU_REQUIRE_NO_ERRORS(check(R"(
        type Part = { Parent: Part? }
        type Instance = Part

        local part = {} :: Part

        local currentParent: Instance? = part.Parent
        while currentParent ~= nil do
            currentParent = currentParent.Parent
        end
    )"));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "oss_1413")
{
    LUAU_REQUIRE_NO_ERRORS(check(R"(
        local function KahanSum(values: {number}): number
            local sum: number = 0
            local compensator: number = 0
            for _, value in values do
                local y = value - compensator
                local t = sum + y
                compensator = (t - sum) - y
                sum = t
            end
            return sum
        end
    )"));

    LUAU_REQUIRE_NO_ERRORS(check(R"(
        local function HistogramString(values: {number})
            local histogram = {}
            values = table.clone(values)
            table.sort(values)

            local count = #values
            local range = (count - 1)

            local digitIndex = range // 2 + 1
            while digitIndex < count and values[digitIndex] == 0 do
                digitIndex = count - ((count - digitIndex) // 2)
            end
        end
    )"));

    LUAU_REQUIRE_NO_ERRORS(check(R"(
        local function fun1()
            local foo = 1
            local bar = foo - foo + foo
            while false do
                foo = bar
            end
        end
        local function fun2()
            local foo = 1
            while false do
                local bar = foo - foo + foo
                foo = bar
            end
        end
    )"));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "while_loop_error_in_body")
{
    if (FFlag::DebugLuauForceOldSolver)
        return;

    LUAU_REQUIRE_NO_ERRORS(check(R"(
        local function foo()
            local x = ""
            while math.random () > 0.5 do
                x = nil
                error("why did you make x nil tho")
            end
            return x
        end
    )"));

    CHECK_EQ("() -> string", toString(requireType("foo")));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "while_loop_assign_different_type")
{
    ScopedFastFlag _{FFlag::DebugLuauForceOldSolver, false};

    LUAU_REQUIRE_NO_ERRORS(check(R"(
        local function takesString(_: string) end
        local function takesNil(_: nil) end
        local function foo()
            local x = ""
            takesString(x)
            while math.random () > 0.5 do
                x = nil
                takesNil(x)
            end
            return x
        end
    )"));

    CHECK_EQ("() -> string?", toString(requireType("foo")));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "repeat_loop_assignment")
{
    LUAU_REQUIRE_NO_ERRORS(check(R"(
        local x = nil
        repeat
            x = 42
        until math.random() > 0.5
        local y = x
    )"));

    CHECK_EQ("number", toString(requireType("y")));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "repeat_loop_assignment_with_break")
{
    LUAU_REQUIRE_NO_ERRORS(check(R"(
        local x = nil
        repeat
            x = 42
        until math.random() > 0.5
        local y = x
    )"));

    CHECK_EQ("number", toString(requireType("y")));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "repeat_unconditionally_fires_error")
{
    LUAU_REQUIRE_NO_ERRORS(check(R"(
        local x = nil
        repeat
            x = 42
        until true
        -- `x` should unconditionally be `number` here as the assignment
        -- above will _always_ run.
        local y = x
    )"));

    CHECK_EQ("number", toString(requireType("y")));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "repeat_is_linearish")
{
    if (FFlag::DebugLuauForceOldSolver)
        return;

    LUAU_REQUIRE_NO_ERRORS(check(R"(
        local x = nil
        if math.random () > 0.5 then
            x = ""
            repeat
                error("spooky scary error")
            until true
        end
        -- The repeat in the above branch unconditionally fires the error, so
        -- this should _always_ be `nil`
        local y = x
    )"));

    CHECK_EQ("nil", toString(requireType("y")));
}

TEST_CASE_FIXTURE(Fixture, "ensure_local_in_loop_does_not_escape")
{
    LUAU_REQUIRE_NO_ERRORS(check(R"(
        local x = 42
        repeat
            local x = ""
        until true
        -- The local inside the loop should have no effect on the local
        -- outside the loop.
        local y = x
    )"));

    CHECK_EQ("number", toString(requireType("y")));
}

TEST_CASE_FIXTURE(Fixture, "oss_1851_union_of_many_strings")
{
    LUAU_REQUIRE_NO_ERRORS(check(R"(
--!strict
type union = "1" | "2" | "3" | "4" | "5" | "6" | "7" | "8" | "9"

local example: { [union]: number } = {}

for key in example do
end
    )"));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "any_type_in_for_loop_should_propagate")
{
    CheckResult result = check(R"(
        --!strict
        function my_iter(): any
            return {}
        end

        for index: number, value: string in my_iter() do
            print(index, value)
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);

    CHECK("number" == toString(requireTypeAtPosition(Position{7, 18})));
    CHECK("string" == toString(requireTypeAtPosition(Position{7, 25})));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "explicit_types_in_for_loop_should_propagate")
{
    CheckResult result = check(R"(
        --!strict
        function my_iter(): {[number]: string}
            return {}
        end

        for index: number, value: string in my_iter() do
            print(index, value)
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);

    CHECK("number" == toString(requireTypeAtPosition(Position{7, 18})));
    CHECK("string" == toString(requireTypeAtPosition(Position{7, 25})));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "incorrect_type_annotation_types_in_loop_should_propagate_with_errors")
{
    CheckResult result = check(R"(
        --!strict
        function my_iter(): any
            return {}
        end
        for index: number, value: string in my_iter() do
            index = ""
            print(index)
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);

    auto err = get<TypeMismatch>(result.errors[0]);
    REQUIRE(err);
    CHECK_EQ("number", toString(err->wantedType));
    CHECK_EQ("string", toString(err->givenType));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "for_in_loop_annotations_apply_to_function_expressions")
{
    CheckResult result = check(R"(
        --!strict
        function my_iter(): any
            return {}
        end

        local function takesString(s: string) end

        for index: number in my_iter() do
            takesString(index)
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);

    auto err = get<TypeMismatch>(result.errors[0]);
    REQUIRE(err);
    CHECK_EQ("string", toString(err->wantedType));
    CHECK_EQ("number", toString(err->givenType));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "for_in_loop_annotations_apply_inside_lambdas")
{
    CheckResult result = check(R"(
        --!strict
        function my_iter(): any
            return {}
        end

        for index: number in my_iter() do
            local fn = function()
                index = ""
            end
            fn()
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);

    auto err = get<TypeMismatch>(result.errors[0]);
    REQUIRE(err);
    CHECK_EQ("number", toString(err->wantedType));
    CHECK_EQ("string", toString(err->givenType));
}


TEST_CASE_FIXTURE(BuiltinsFixture, "for_in_over_a_generic_array_gives_values_that_fit_its_element_type")
{
    DOES_NOT_PASS_OLD_SOLVER_GUARD();

    // The value is `T & ~nil`. Reducing that with `intersect`, which can't reduce over a generic, left it unreduced, and
    // `table.insert` reported a generic bounds mismatch with an empty lower bound.
    CheckResult result = check(R"(
        local function filter<T>(inner: { T })
            local kept = {}
            for _, value in inner do
                table.insert(kept, value)
            end
            return kept
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("<T>({T}) -> {T & ~nil}", toString(requireType("filter")));
}

// Luwu: a table filled with `table.insert` is iterated once the inserts are solved, with its element type settled on what
// was inserted. Upstream iterates it before the call is solved (the call waits for its table argument's expected type)
// and binds the loop's variables to the error type.
TEST_CASE_FIXTURE(BuiltinsFixture, "iterating_a_table_filled_by_table_insert")
{
    CheckResult result = check(R"(
        --!strict
        local t = {}
        for i = 1, 3 do
            table.insert(t, { name = "a", id = i })
        end
        for k, e in t do
            local key: number = k
            local name: string = e.name
        end

        local single = {}
        table.insert(single, { name = "b" })
        for _, s in single do
            local id: number = s.name
        end
    )");

    // Only the real mistake, at the use: `s.name` is a string
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 14);
    CHECK_EQ(toString(requireTypeAtPosition({8, 33})), "{ id: number, name: string }");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "iterating_a_table_filled_by_table_insert_reports_mistakes_where_they_are")
{
    CheckResult result = check(R"(
        --!strict
        local t = {}
        table.insert(t, { name = "a" })
        for _, e in t do
            local n: number = e.name
            local missing = e.nope
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ(result.errors[0].location.begin.line, 5);
    CHECK_EQ(result.errors[1].location.begin.line, 6);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "iterating_a_table_that_the_loop_inserts_into")
{
    // The insert depends on the loop's variable, so the iteration can't wait for it; this must still check
    CheckResult result = check(R"(
        --!strict
        local t = {}
        table.insert(t, 1)
        for _, v in t do
            if v < 10 then
                table.insert(t, v + 1)
            end
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

// Luwu: a local given a table in both branches of an `if` is a union of the two table types after it. Iterating it
// gives the union of their keys and values instead of the error type.
TEST_CASE_FIXTURE(BuiltinsFixture, "iterating_a_union_of_indexed_tables")
{
    ScopedFastFlag sff{FFlag::DebugLuauForceOldSolver, false};

    CheckResult result = check(R"(
        --!strict
        type R = { p: boolean }
        type S = { q: number }
        local data: { R }
        if math.random() > 0.5 then
            data = {}
        else
            data = { { p = true } }
        end
        for i, r in data do
            local index: number = i
            local p: boolean = r.p
        end

        local function f(t: { R } | { [string]: S })
            for k, v in t do
                local key: number | string = k
                local wrong: R = v
            end
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 18);
    const TypeMismatch* mismatch = get<TypeMismatch>(result.errors[0]);
    REQUIRE(mismatch);
    CHECK_EQ("R | S", toString(mismatch->givenType));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "a_function_in_a_for_in_header_returns_its_own_values")
{
    CheckResult result = check(R"(
        --!strict
        local function listdir(path: string, filter: (path: string) -> boolean): { string }
            return {}
        end

        local function collect(target: string, into: { string })
            if target == "" then
                return
            end
            for _, path in listdir(target, function(p: string): boolean
                return p ~= "skip"
            end) do
                table.insert(into, path)
            end
        end

        local function wrong(target: string): number
            for _, path in listdir(target, function(p: string): boolean
                return 1
            end) do
            end
            return 0
        end
    )");

    // each function's `return` is checked against its own return type: only `return 1` in `wrong`'s filter is wrong
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 19);
    CHECK(get<TypeMismatch>(result.errors[0]));
}

// Luwu: a loop binding more variables than its iteratee produces names the code it iterates over and the counts,
// instead of upstream's "next() does not return enough values".
static std::string loopVariablesMessage(const CheckResult& result)
{
    REQUIRE(result.errors.size() == 1);
    const LoopVariableMistake* error = get<LoopVariableMistake>(result.errors[0]);
    REQUIRE(error);
    CHECK(error->message.back() != '.');
    return error->message;
}

// Luwu: the quick fix on a loop variable error replaces `range` with `replacement`
static void checkLoopVariablesFix(const TypeError& error, const std::string& title, const Location& range, const std::string& replacement)
{
    const LoopVariableMistake* mistake = get<LoopVariableMistake>(error);
    REQUIRE(mistake);
    REQUIRE(mistake->fix);
    CHECK_EQ(mistake->fix->title, title);
    CHECK_EQ(mistake->fix->range, range);
    CHECK_EQ(mistake->fix->replacement, replacement);
}

static bool contains(const std::string& message, const std::string& part)
{
    return message.find(part) != std::string::npos;
}

TEST_CASE_FIXTURE(BuiltinsFixture, "for_in_extra_value_names_the_iterator_call")
{
    if (FFlag::DebugLuauForceOldSolver)
        return;

    CheckResult result = check(R"(
        type Stream = { messages: (Stream) -> () -> (number, string) }
        local function go(stream: Stream)
            for index, key, value in stream:messages() do
            end
        end
    )");

    std::string message = loopVariablesMessage(result);
    CHECK(contains(message, "Did you intend to bind loop variable #3 'value'?"));
    CHECK(contains(message, "'stream:messages()' only produces 2 values"));
    CHECK_EQ(result.errors[0].location, Location{{3, 28}, {3, 33}});
    checkLoopVariablesFix(result.errors[0], "Remove 'value'", Location{{3, 26}, {3, 33}}, "");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "for_in_extra_values_name_each_variable")
{
    if (FFlag::DebugLuauForceOldSolver)
        return;

    CheckResult result = check(R"(
        local function each(path: string): () -> string?
            return nil :: any
        end
        for a, b, c in each("log.txt") do
        end
    )");

    std::string message = loopVariablesMessage(result);
    CHECK(contains(message, "loop variables #2 'b' and #3 'c'?"));
    CHECK(contains(message, "'each(\"log.txt\")' only produces one value"));
    CHECK_EQ(result.errors[0].location, Location{{4, 15}, {4, 19}});
    checkLoopVariablesFix(result.errors[0], "Remove 'b' and 'c'", Location{{4, 13}, {4, 19}}, "");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "for_in_extra_placeholder_suggests_dropping_it")
{
    if (FFlag::DebugLuauForceOldSolver)
        return;

    CheckResult result = check(R"(
        type Pipe = { lines: (Pipe) -> () -> string? }
        local function go(stdout: Pipe)
            for _, line in stdout:lines() do
            end
        end
    )");

    std::string message = loopVariablesMessage(result);
    CHECK(contains(message, "Did you mean 'for line in stdout:lines()' without the placeholder?"));
    CHECK(contains(message, "'stdout:lines()' only produces one value"));
    CHECK_EQ(result.errors[0].location, Location{{3, 16}, {3, 17}});
    checkLoopVariablesFix(result.errors[0], "Remove the placeholder", Location{{3, 16}, {3, 19}}, "");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "for_in_extra_placeholders_keep_the_named_variables")
{
    if (FFlag::DebugLuauForceOldSolver)
        return;

    CheckResult result = check(R"(
        local t: { [string]: number } = {}
        for _, _, k, v in next, t do
        end
    )");

    std::string message = loopVariablesMessage(result);
    CHECK(contains(message, "Did you mean 'for k, v in next, t' without the placeholders?"));
    CHECK(contains(message, "'next, t' only produces 2 values"));
    CHECK_EQ(result.errors[0].location, Location{{2, 12}, {2, 16}});
    checkLoopVariablesFix(result.errors[0], "Remove the placeholders", Location{{2, 12}, {2, 18}}, "");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "for_in_extra_placeholders_apart_keep_the_variable_between")
{
    if (FFlag::DebugLuauForceOldSolver)
        return;

    CheckResult result = check(R"(
        local t: { [string]: number } = {}
        for _, k, _, v in next, t do
        end
    )");

    CHECK(contains(loopVariablesMessage(result), "Did you mean 'for k, v in next, t' without the placeholders?"));
    checkLoopVariablesFix(result.errors[0], "Remove the placeholders", Location{{2, 12}, {2, 19}}, "k");

    // the variable between is written back by name, which would drop its annotation
    CheckResult annotated = check(R"(
        local t: { [string]: number } = {}
        for _, k: string, _, v in next, t do
        end
    )");

    CHECK(contains(loopVariablesMessage(annotated), "Did you mean 'for k, v in next, t' without the placeholders?"));
    const LoopVariableMistake* mistake = get<LoopVariableMistake>(annotated.errors[0]);
    REQUIRE(mistake);
    CHECK_FALSE(mistake->fix);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "for_in_extra_placeholder_fix_removes_its_annotation")
{
    if (FFlag::DebugLuauForceOldSolver)
        return;

    CheckResult first = check(R"(
        local t: { [string]: number } = {}
        for _: string, k: string, v: number in next, t do
        end
    )");
    checkLoopVariablesFix(first.errors[0], "Remove the placeholder", Location{{2, 12}, {2, 23}}, "");

    CheckResult last = check(R"(
        type Pipe = { lines: (Pipe) -> () -> string? }
        local function go(stdout: Pipe)
            for line: string, _: number in stdout:lines() do
            end
        end
    )");
    REQUIRE(last.errors.size() == 1);
    checkLoopVariablesFix(last.errors[0], "Remove the placeholder", Location{{3, 28}, {3, 39}}, "");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "for_in_extra_index_suggests_dropping_it")
{
    if (FFlag::DebugLuauForceOldSolver)
        return;

    for (const char* index : {"i", "j", "idx", "index", "Index", "Jndex", "line_index", "lineIdx"})
    {
        CAPTURE(index);
        CheckResult result = check(R"(
            type Pipe = { lines: (Pipe) -> () -> string? }
            local function go(stdout: Pipe)
                for )" + std::string(index) + R"(, line in stdout:lines() do
                end
            end
        )");

        std::string message = loopVariablesMessage(result);
        // `index` itself is quoted on its own, not as "the index 'index'"
        std::string named = std::string(index) == "index" || std::string(index) == "Index" ? "'" : "index '";
        CHECK(contains(message, "Did you mean 'for line in stdout:lines()' without the " + named + std::string(index) + "'?"));
        CHECK(contains(message, "'stdout:lines()' doesn't produce an index"));
        CHECK_EQ(result.errors[0].location.begin, Position{3, 20});
        unsigned int lineStart = 22 + unsigned(strlen(index));
        checkLoopVariablesFix(result.errors[0], "Remove the " + named + std::string(index) + "'", Location{{3, 20}, {3, lineStart}}, "");
    }
}

TEST_CASE_FIXTURE(BuiltinsFixture, "for_in_extra_key_suggests_dropping_it")
{
    if (FFlag::DebugLuauForceOldSolver)
        return;

    CheckResult result = check(R"(
        type Pipe = { lines: (Pipe) -> () -> string? }
        local function go(stdout: Pipe)
            for key, binding in stdout:lines() do
            end
        end
    )");

    std::string message = loopVariablesMessage(result);
    CHECK(contains(message, "Did you mean 'for binding in stdout:lines()' without the key?"));
    CHECK(contains(message, "'stdout:lines()' only produces one value"));
    CHECK_EQ(result.errors[0].location, Location{{3, 16}, {3, 19}});
    checkLoopVariablesFix(result.errors[0], "Remove the key", Location{{3, 16}, {3, 21}}, "");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "for_in_extra_value_after_a_key_names_the_extra_variable")
{
    if (FFlag::DebugLuauForceOldSolver)
        return;

    CheckResult result = check(R"(
        local counts: { [string]: number } = {}
        for key, count, extra in counts do
        end
    )");

    std::string message = loopVariablesMessage(result);
    CHECK(contains(message, "Did you intend to bind loop variable #3 'extra'?"));
    CHECK_EQ(result.errors[0].location, Location{{2, 24}, {2, 29}});
    checkLoopVariablesFix(result.errors[0], "Remove 'extra'", Location{{2, 22}, {2, 29}}, "");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "for_in_extra_values_name_the_kind_of_table")
{
    if (FFlag::DebugLuauForceOldSolver)
        return;

    CheckResult result = check(R"(
        local function kinds(animals: { string }, counts: { [string]: number }, mixed: { name: string, [number]: string })
            for i, animal, extra in animals do end
            for key, count, extra in counts do end
            for i, v, extra in mixed do end
            local config = setmetatable({ name = "x" }, { __iter = function(self): () -> string? return nil :: any end })
            for _, value in config do end
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(4, result);
    CHECK(contains(toString(result.errors[0]), "Iterating over array 'animals'"));
    CHECK(contains(toString(result.errors[1]), "Iterating over map 'counts'"));
    CHECK(contains(toString(result.errors[2]), "Iterating over table 'mixed'"));
    CHECK(contains(toString(result.errors[3]), "Iterating over record 'config'"));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "for_in_extra_value_over_a_table_with_an_indexer")
{
    if (FFlag::DebugLuauForceOldSolver)
        return;

    CheckResult result = check(R"(
        type Scores = { [string]: number }
        local scores: Scores = {}
        for name, score, rank in scores do
        end
    )");

    std::string message = loopVariablesMessage(result);
    CHECK(contains(message, "loop variable #3 'rank'?"));
    CHECK(contains(message, "map 'scores' only produces 2 values"));
    CHECK_EQ(result.errors[0].location, Location{{3, 25}, {3, 29}});
    checkLoopVariablesFix(result.errors[0], "Remove 'rank'", Location{{3, 23}, {3, 29}}, "");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "for_in_extra_placeholder_through_iter_metamethod")
{
    if (FFlag::DebugLuauForceOldSolver)
        return;

    CheckResult result = check(R"(
        local bag = setmetatable({}, { __iter = function(self): () -> number?
            return nil :: any
        end })
        for _, item in bag do
        end
    )");

    std::string message = loopVariablesMessage(result);
    CHECK(contains(message, "Did you mean 'for item in bag' without the placeholder?"));
    CHECK(contains(message, "only produces one value"));
}

// Luwu Destructuring (rfcs/destructuring.md): the suggestion quotes a pattern as written, not its hidden local
TEST_CASE_FIXTURE(BuiltinsFixture, "for_in_extra_placeholder_quotes_a_pattern_as_written")
{
    if (FFlag::DebugLuauForceOldSolver)
        return;

    ScopedFastFlag destructuring{FFlag::LuwuDestructuring, true};

    CheckResult unnamed = check(R"(
        local t: { [string]: { a: number } } = {}
        for _, .{ a }, c in t do
        end
    )");
    CHECK(contains(loopVariablesMessage(unnamed), "Did you mean 'for .{ a }, c in t' without the placeholder?"));
    checkLoopVariablesFix(unnamed.errors[0], "Remove the placeholder", Location{{2, 12}, {2, 15}}, "");

    CheckResult named = check(R"(
        local t: { [string]: { a: number, b: number } } = {}
        for _, row.{a, b as total}, c in t do
        end
    )");
    CHECK(contains(loopVariablesMessage(named), "Did you mean 'for row.{a, b as total}, c in t' without the placeholder?"));
    checkLoopVariablesFix(named.errors[0], "Remove the placeholder", Location{{2, 12}, {2, 15}}, "");

    // a pattern over several lines doesn't fit in the message, so the error names the extra variable instead
    CheckResult multiline = check(R"(
        local t: { [string]: { a: number } } = {}
        for _, .{
            a
        }, c in t do
        end
    )");
    CHECK(contains(loopVariablesMessage(multiline), "Did you intend to bind loop variable #3 'c'?"));
    checkLoopVariablesFix(multiline.errors[0], "Remove 'c'", Location{{4, 9}, {4, 12}}, "");
}

// Luwu Destructuring (rfcs/destructuring.md): a fix that removes a pattern removes all of it
TEST_CASE_FIXTURE(BuiltinsFixture, "for_in_loop_variable_fixes_cover_whole_patterns")
{
    if (FFlag::DebugLuauForceOldSolver)
        return;

    ScopedFastFlag destructuring{FFlag::LuwuDestructuring, true};

    // The pattern's hidden local also gets a "has no type" error.
    CheckResult extra = check(R"(
        local t: { [string]: { a: number } } = {}
        for k, v, .{ a } in t do
        end
    )");
    LUAU_REQUIRE_ERROR_COUNT(2, extra);
    CHECK(contains(toString(extra.errors[1]), "Did you intend to bind loop variable #3 '.{ a }'?"));
    checkLoopVariablesFix(extra.errors[1], "Remove '.{ a }'", Location{{2, 16}, {2, 24}}, "");

    CheckResult between = check(R"(
        local t: { [string]: { a: number } } = {}
        for _, .{ a }, _, c in next, t do
        end
    )");
    CHECK(contains(loopVariablesMessage(between), "Did you mean 'for .{ a }, c in next, t' without the placeholders?"));
    checkLoopVariablesFix(between.errors[0], "Remove the placeholders", Location{{2, 12}, {2, 24}}, ".{ a }");

    CheckResult multiline = check(R"(
        local t: { [string]: { a: number } } = {}
        for k, v, .{
            a
        } in t do
        end
    )");
    LUAU_REQUIRE_ERROR_COUNT(2, multiline);
    CHECK(contains(toString(multiline.errors[1]), "Did you intend to bind loop variable #3?"));
    checkLoopVariablesFix(multiline.errors[1], "Remove loop variable #3", Location{{2, 16}, {4, 9}}, "");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "for_in_forgotten_index_suggests_a_placeholder")
{
    if (FFlag::DebugLuauForceOldSolver)
        return;

    CheckResult result = check(R"(
        type Animal = { name: string }
        local function speak(animals: { Animal })
            for animal in animals do
                print(animal.name)
            end
        end
    )");

    // the loop's error replaces the field errors the index would get as an element
    std::string message = loopVariablesMessage(result);
    CHECK(contains(message, "Did you mean 'for _, animal in animals'?"));
    CHECK(contains(message, "Iterating over 'animals' produces an index in front of each 'animal'"));
    CHECK_EQ(result.errors[0].location, Location{{3, 16}, {3, 22}});
    checkLoopVariablesFix(result.errors[0], "Add a placeholder for the index", Location{{3, 16}, {3, 16}}, "_, ");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "for_in_forgotten_index_through_ipairs_a_field_or_the_type_name")
{
    if (FFlag::DebugLuauForceOldSolver)
        return;

    CheckResult result = check(R"(
        type Animal = { name: string }
        type Zoo = { entries: { Animal }, boxes: { Animal } }
        local function speak(zoo: Zoo, herd: { Animal })
            for entry in zoo.entries do
                print(entry.name)
            end
            for box in zoo.boxes do
                print(box.name)
            end
            for animal in herd do
                print(animal.name)
            end
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(3, result);
    CHECK(contains(toString(result.errors[0]), "Did you mean 'for _, entry in zoo.entries'?"));
    CHECK(contains(toString(result.errors[1]), "Did you mean 'for _, box in zoo.boxes'?"));
    CHECK(contains(toString(result.errors[2]), "Did you mean 'for _, animal in herd'?"));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "for_in_forgotten_key_over_a_map_suggests_a_placeholder")
{
    if (FFlag::DebugLuauForceOldSolver)
        return;

    CheckResult result = check(R"(
        type Player = { name: string }
        local function greet(players: { [number]: Player }, scores: { [string]: number }, names: { [string]: string })
            for player in pairs(players) do
                print(player.name)
            end
            for score in scores do
                print(score)
            end
            for name in names do
                print(name)
            end
        end
    )");

    // `players` has number keys, so it reads as an array; `scores` binds a string key named like its values
    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK(contains(toString(result.errors[0]), "Iterating over 'players' produces an index in front of each 'player'"));
    CHECK(contains(toString(result.errors[1]), "Did you mean 'for _, score in scores'?"));
    CHECK(contains(toString(result.errors[1]), "Iterating over 'scores' produces a key in front of each 'score'"));
    CHECK(contains(toString(result.errors[1]), "named this key variable like values of this map"));
    checkLoopVariablesFix(result.errors[1], "Add a placeholder for the key", Location{{6, 16}, {6, 16}}, "_, ");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "for_in_index_only_loops_are_fine")
{
    if (FFlag::DebugLuauForceOldSolver)
        return;

    CheckResult result = check(R"(
        type Animal = { name: string }
        local function speak(animals: { Animal }, pets: { Animal }, ids: { number })
            for i in animals do
                print(animals[i].name)
            end
            for slot in pets do
                print(pets[slot].name)
            end
            for id in ids do
                print(id)
            end
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "for_in_extra_value_from_unquotable_iteratee")
{
    if (FFlag::DebugLuauForceOldSolver)
        return;

    CheckResult result = check(R"(
        for a, b in (function(): () -> number? return nil :: any end)() do
        end
    )");

    std::string message = loopVariablesMessage(result);
    CHECK(contains(message, "loop variable #2 'b'? Its iterator only produces one value"));
    checkLoopVariablesFix(result.errors[0], "Remove 'b'", Location{{1, 13}, {1, 16}}, "");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "for_in_over_an_iterator_that_produces_nothing")
{
    if (FFlag::DebugLuauForceOldSolver)
        return;

    CheckResult result = check(R"(
        local function f(): () -> ()
            return nil :: any
        end
        for _ in f() do
        end
    )");

    // dropping the placeholder would leave no variables, so neither the message nor a fix suggests it
    CHECK(contains(loopVariablesMessage(result), "Did you intend to bind loop variable #1 '_'? Iterating over 'f()' doesn't produce any values"));
    const LoopVariableMistake* mistake = get<LoopVariableMistake>(result.errors[0]);
    REQUIRE(mistake);
    CHECK_FALSE(mistake->fix);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "for_in_loop_over_a_self_referential_metatable")
{
    // the metatable's table is the iterated type itself; checking it must not recurse forever
    LUAU_REQUIRE_ERRORS(check(R"(
        x = setmetatable(x, {})
        for _ in x do
            local y = _
        end
    )"));
}

// Luwu: a table filled with `table.insert` is iterated once the inserts are solved, with its element type settled on what
// was inserted. Upstream iterates it before the call is solved (the call waits for its table argument's expected type)
// and binds the loop's variables to the error type.
TEST_CASE_FIXTURE(BuiltinsFixture, "iterating_a_table_filled_by_table_insert")
{
    CheckResult result = check(R"(
        --!strict
        local t = {}
        for i = 1, 3 do
            table.insert(t, { name = "a", id = i })
        end
        for k, e in t do
            local key: number = k
            local name: string = e.name
        end

        local single = {}
        table.insert(single, { name = "b" })
        for _, s in single do
            local id: number = s.name
        end
    )");

    // Only the real mistake, at the use: `s.name` is a string
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 14);
    CHECK_EQ(toString(requireTypeAtPosition({8, 33})), "{ id: number, name: string }");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "iterating_a_table_filled_by_table_insert_reports_mistakes_where_they_are")
{
    CheckResult result = check(R"(
        --!strict
        local t = {}
        table.insert(t, { name = "a" })
        for _, e in t do
            local n: number = e.name
            local missing = e.nope
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ(result.errors[0].location.begin.line, 5);
    CHECK_EQ(result.errors[1].location.begin.line, 6);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "iterating_a_table_that_the_loop_inserts_into")
{
    // The insert depends on the loop's variable, so the iteration can't wait for it; this must still check
    CheckResult result = check(R"(
        --!strict
        local t = {}
        table.insert(t, 1)
        for _, v in t do
            if v < 10 then
                table.insert(t, v + 1)
            end
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_SUITE_END();
