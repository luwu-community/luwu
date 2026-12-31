// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/TypeInfer.h"
#include "Luau/Type.h"

#include "Fixture.h"

#include "doctest.h"

using namespace Luau;

LUAU_FASTFLAG(DebugLuauForceOldSolver)
LUAU_FASTFLAG(LuauDropUnionSubtypeReasoning)
LUAU_FASTFLAG(LuauBetterMissingPropertiesTypeError)

TEST_SUITE_BEGIN("UnionTypes");

TEST_CASE_FIXTURE(Fixture, "fuzzer_union_with_one_part_assertion")
{
    CheckResult result = check(R"(
local _ = {},nil
repeat

_,_ = if _.number == "" or _.number or _._ then
             _
      elseif _.__index == _._G then
            tostring
      elseif _ then
             _
      else
           ``,_._G

until _._
    )");
}

TEST_CASE_FIXTURE(Fixture, "return_types_can_be_disjoint")
{
    CheckResult result = check(R"(
        local count = 0
        function most_of_the_natural_numbers(): number?
            if count < 10 then
                count = count + 1
                return count
            else
                return nil
            end
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);

    const FunctionType* utv = get<FunctionType>(requireType("most_of_the_natural_numbers"));
    REQUIRE(utv != nullptr);
}

TEST_CASE_FIXTURE(Fixture, "return_types_can_be_disjoint_using_compound_assignment")
{
    CheckResult result = check(R"(
        local count = 0
        function most_of_the_natural_numbers(): number?
            if count < 10 then
                -- count = count + 1
                count += 1
                return count
            else
                return nil
            end
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);

    const FunctionType* utv = get<FunctionType>(requireType("most_of_the_natural_numbers"));
    REQUIRE(utv != nullptr);
}

TEST_CASE_FIXTURE(Fixture, "allow_specific_assign")
{
    CheckResult result = check(R"(
        local a:number|string = 22
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(Fixture, "allow_more_specific_assign")
{
    CheckResult result = check(R"(
        function f(a: number | string, b: (number | string)?)
            b = a
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(Fixture, "disallow_less_specific_assign")
{
    CheckResult result = check(R"(
        function f(a: number, b: number | string)
            a = b
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
}

TEST_CASE_FIXTURE(Fixture, "optional_arguments")
{
    CheckResult result = check(R"(
        function f(a:string, b:string?)
        end
        f("s")
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(Fixture, "optional_arguments_table")
{
    CheckResult result = check(R"(
        local a:{a:string, b:string?}
        a = {a="ok"}
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(Fixture, "optional_arguments_table2")
{
    CheckResult result = check(R"(
        local a:{a:string, b:string}
        a = {a=""}
    )");
    REQUIRE(!result.errors.empty());
}

TEST_CASE_FIXTURE(BuiltinsFixture, "error_takes_optional_arguments")
{
    CheckResult result = check(R"(
        error("message")
        error("message", 2)
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(Fixture, "error_optional_argument_enforces_type")
{
    CheckResult result = check(R"(
        error("message", "2")
    )");

    REQUIRE(result.errors.size() == 1);
}

TEST_CASE_FIXTURE(Fixture, "index_on_a_union_type_with_property_guaranteed_to_exist")
{
    CheckResult result = check(R"(
        type A = {x: number}
        type B = {x: number}

        function f(t: A | B)
            return t.x
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("(A | B) -> number", toString(requireType("f")));
}

TEST_CASE_FIXTURE(Fixture, "index_on_a_union_type_with_mixed_types")
{
    CheckResult result = check(R"(
        type A = {x: number}
        type B = {x: string}

        function f(t: A | B)
            return t.x
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("(A | B) -> number | string", toString(requireType("f")));
}

TEST_CASE_FIXTURE(Fixture, "index_on_a_union_type_works_at_arbitrary_depth")
{
    CheckResult result = check(R"(
        type A = {x: {y: {z: {thing: number}}}}
        type B = {x: {y: {z: {thing: string}}}}

        function f(t: A | B)
            return t.x.y.z.thing
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("(A | B) -> number | string", toString(requireType("f")));
}

TEST_CASE_FIXTURE(Fixture, "index_on_a_union_type_with_one_optional_property")
{
    CheckResult result = check(R"(
        type A = {x: number}
        type B = {x: number?}

        function f(t: A | B)
            return t.x
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("(A | B) -> number?", toString(requireType("f")));
}

TEST_CASE_FIXTURE(Fixture, "index_on_a_union_type_with_missing_property")
{
    CheckResult result = check(R"(
        type A = {x: number}
        type B = {}

        function f(t: A | B)
            return t.x
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);

    MissingUnionProperty* mup = get<MissingUnionProperty>(result.errors[0]);
    REQUIRE(mup);
    CHECK_EQ(
        "Key 'x' is missing from 'B' in the type 'A | B'\n\n"
        "Help (telling variants apart):\n"
        "  • Add 'x: nil' to 'B' so that checking 'x' tells the variants apart\n"
        "  • Or write the type as 'oneof<A, B>', which adds each variant's missing fields as 'nil'",
        toString(result.errors[0])
    );

    if (!FFlag::DebugLuauForceOldSolver)
        CHECK_EQ("(A | B) -> number", toString(requireType("f")));
    else
        CHECK_EQ("(A | B) -> *error-type*", toString(requireType("f")));
}

TEST_CASE_FIXTURE(Fixture, "index_on_a_union_type_with_one_property_of_type_any")
{
    CheckResult result = check(R"(
        type A = {x: number}
        type B = {x: any}

        function f(t: A | B)
            return t.x
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("(A | B) -> any", toString(requireType("f")));
}

TEST_CASE_FIXTURE(Fixture, "union_equality_comparisons")
{
    CheckResult result = check(R"(
        type A = number | string | nil
        type B = number | nil
        type C = number | boolean

        function f(a: A, b: B, c: C)
            local n = 1

            local x = a == b
            local y = a == n
            local z = a == c
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(Fixture, "optional_union_members")
{
    CheckResult result = check(R"(
        local a = { a = { x = 1, y = 2 }, b = 3 }
        type A = typeof(a)
        function f(b: A?)
            return b.a.y
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);

    CHECK_EQ("Value of type 'A?' could be nil", toString(result.errors[0]));
    CHECK_EQ("(A?) -> number", toString(requireType("f")));
}

TEST_CASE_FIXTURE(Fixture, "optional_union_functions")
{
    CheckResult result = check(R"(
        local a = {}
        function a.foo(x:number, y:number) return x + y end
        type A = typeof(a)
        function f(b: A?)
            return b.foo(1, 2)
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);

    CHECK_EQ("Value of type 'A?' could be nil", toString(result.errors[0]));
    CHECK_EQ("(A?) -> number", toString(requireType("f")));
}

TEST_CASE_FIXTURE(Fixture, "optional_union_methods")
{
    CheckResult result = check(R"(
        local a = {}
        function a:foo(x:number, y:number) return x + y end
        type A = typeof(a)
        function f(b: A?)
            return b:foo(1, 2)
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);

    CHECK_EQ("Value of type 'A?' could be nil", toString(result.errors[0]));
    CHECK_EQ("(A?) -> number", toString(requireType("f")));
}

TEST_CASE_FIXTURE(Fixture, "optional_union_follow")
{
    CheckResult result = check(R"(
        local y: number? = 2
        local x = y
        function f(a: number, b: number?, c: number?) return -a end
        return f()
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);

    auto acm = get<CountMismatch>(result.errors[0]);
    REQUIRE(acm);
    CHECK_EQ(1, acm->expected);
    CHECK_EQ(0, acm->actual);
    CHECK_FALSE(acm->isVariadic);
}

TEST_CASE_FIXTURE(Fixture, "optional_field_access_error")
{
    CheckResult result = check(R"(
        type A = { x: number }
        function f(b: A?)
            local c = b.x
            local d = b.y
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(3, result);
    CHECK_EQ("Value of type 'A?' could be nil", toString(result.errors[0]));
    CHECK_EQ("Value of type 'A?' could be nil", toString(result.errors[1]));
    CHECK_EQ("Key 'y' not found in table 'A'", toString(result.errors[2]));
}

TEST_CASE_FIXTURE(Fixture, "optional_index_error")
{
    CheckResult result = check(R"(
        type A = {number}
        function f(a: A?)
            local b = a[1]
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ("Value of type 'A?' could be nil", toString(result.errors[0]));
}

TEST_CASE_FIXTURE(Fixture, "optional_call_error")
{
    CheckResult result = check(R"(
        type A = (number) -> number
        function f(a: A?)
            local b = a(4)
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ("Value of type 'A?' could be nil", toString(result.errors[0]));
}

TEST_CASE_FIXTURE(Fixture, "optional_assignment_errors")
{
    CheckResult result = check(R"(
        type A = { x: number }
        function f(a: A?)
            a.x = 2
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ("Value of type 'A?' could be nil", toString(result.errors[0]));
}

TEST_CASE_FIXTURE(Fixture, "optional_assignment_errors_2")
{
    CheckResult result = check(R"(
        type A = { x: number } & { y: number }
        function f(a: A?)
            a.x = 2
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    auto s = toString(result.errors[0]);
    CHECK_EQ("Value of type 'A?' could be nil", s);
}

TEST_CASE_FIXTURE(Fixture, "optional_length_error")
{

    ScopedFastFlag _{FFlag::DebugLuauForceOldSolver, false};

    CheckResult result = check(R"(
        type A = {number}
        function f(a: A?)
            local b = #a
        end
    )");

    // CLI-119936: This shouldn't double error but does under the new solver.
    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ("Operator '#' could not be applied to operand of type A?; the operand could be `nil`", toString(result.errors[0]));
    CHECK_EQ("Value of type 'A?' could be nil", toString(result.errors[1]));
}

TEST_CASE_FIXTURE(Fixture, "optional_binary_operands_are_named_as_possibly_nil")
{
    ScopedFastFlag _{FFlag::DebugLuauForceOldSolver, false};

    CheckResult both = check(R"(
        local a = (nil :: any) :: number?
        local b = (nil :: any) :: number?
        local x = a + b
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, both);
    CHECK_EQ(
        "Operator '+' could not be applied to operands of types number? and number?; one or both operands could be `nil`",
        toString(both.errors[0])
    );

    CheckResult left = check(R"(
        local a = (nil :: any) :: number?
        local c = 1
        local x = a + c
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, left);
    CHECK_EQ("Operator '+' could not be applied to operands of types number? and number; the left operand could be `nil`", toString(left.errors[0]));

    CheckResult right = check(R"(
        local b = (nil :: any) :: number?
        local c = 1
        local x = c + b
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, right);
    CHECK_EQ(
        "Operator '+' could not be applied to operands of types number and number?; the right operand could be `nil`", toString(right.errors[0])
    );
}

TEST_CASE_FIXTURE(Fixture, "optional_operand_replaces_the_metamethod_note")
{
    ScopedFastFlag _{FFlag::DebugLuauForceOldSolver, false};

    // `string .. number` concatenates fine, so naming `__concat` here would send the reader after a
    // problem that does not exist; the `nil` is the whole story.
    CheckResult result = check(R"(
        local a = (nil :: any) :: string?
        local b = 1
        local x = a .. b
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(
        "Operator '..' could not be applied to operands of types string? and number; the left operand could be `nil`", toString(result.errors[0])
    );
}

TEST_CASE_FIXTURE(Fixture, "non_optional_operands_still_name_the_metamethod")
{
    ScopedFastFlag _{FFlag::DebugLuauForceOldSolver, false};

    CheckResult result = check(R"(
        local a = 1
        local b = "two"
        local x = a + b
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(
        "Operator '+' could not be applied to operands of types number and string; there is no corresponding overload for __add",
        toString(result.errors[0])
    );
}

TEST_CASE_FIXTURE(Fixture, "optional_relational_comparison_names_the_nil_operands")
{
    ScopedFastFlag _{FFlag::DebugLuauForceOldSolver, false};

    CheckResult result = check(R"(
        local a = (nil :: any) :: number?
        local b = (nil :: any) :: number?
        local x = a < b
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(
        "Types 'number?' and 'number?' cannot be compared with relational operator <; one or both operands could be `nil`",
        toString(result.errors[0])
    );
}

TEST_CASE_FIXTURE(Fixture, "optional_missing_key_error_details")
{
    CheckResult result = check(R"(
        type A = { x: number, y: number }
        type B = { x: number, y: number }
        type C = { x: number }
        type D = { x: number }

        function f(a: A | B | C | D)
            local y = a.y
            local z = a.z
        end

        function g(c: A | B | C | D | nil)
            local d = c.y
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(4, result);
    const std::string missingY =
        "Key 'y' is missing from 'C', 'D' in the type 'A | B | C | D'\n\n"
        "Help (telling variants apart):\n"
        "  • Add 'y: nil' to 'C', 'D' so that checking 'y' tells the variants apart\n"
        "  • Or write the type as 'oneof<A, B, C, D>', which adds each variant's missing fields as 'nil'";
    CHECK_EQ(missingY, toString(result.errors[0]));
    CHECK_EQ("Type 'A | B | C | D' does not have key 'z'", toString(result.errors[1]));

    CHECK_EQ("Value of type '(A | B | C | D)?' could be nil", toString(result.errors[2]));
    CHECK_EQ(missingY, toString(result.errors[3]));
}

TEST_CASE_FIXTURE(Fixture, "optional_iteration")
{
    CheckResult result = check(R"(
function foo(values: {number}?)
    local s = 0
    for _, value in values do
        s += value
    end
end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ("Value of type '{number}?' could be nil", toString(result.errors[0]));
}

TEST_CASE_FIXTURE(Fixture, "unify_unsealed_table_union_check")
{
    DOES_NOT_PASS_NEW_SOLVER_GUARD();

    CheckResult result = check(R"(
local x = { x = 3 }
type A = number?
type B = string?
local y: { x: number, y: A | B }
y = x
    )");

    LUAU_REQUIRE_NO_ERRORS(result);

    result = check(R"(
local x = { x = 3 }

local a: number? = 2
local y = {}
y.x = 2
y.y = a

y = x
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(Fixture, "unify_sealed_table_union_check")
{
    CheckResult result = check(R"(
 -- the difference between this and unify_unsealed_table_union_check is the type annotation on x
local t = { x = 3, y = true }
local x: { x: number } = t
type A = number?
type B = string?
local y: { x: number, y: A | B }
-- Shouldn't typecheck!
y = x
-- If it does, we can convert any type to any other type
y.y = 5
local oh : boolean = t.y
    )");

    LUAU_REQUIRE_ERRORS(result);
}

TEST_CASE_FIXTURE(Fixture, "error_detailed_union_part")
{
    CHECKS_WORDING_WITHOUT_HELPFUL_SUBTYPING_ERRORS()
    ScopedFastFlag sff{FFlag::LuauBetterMissingPropertiesTypeError, true};

    CheckResult result = check(R"(
type X = { x: number }
type Y = { y: number }
type Z = { z: number }

type XYZ = X | Y | Z

function f(a: XYZ)
    local b: { w: number } = a
end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);

    if (!FFlag::DebugLuauForceOldSolver)
    {
        CHECK_EQ(
            toString(result.errors[0]),
            "Expected this to be '{ w: number }', but got 'X | Y | Z'\n"
            "this is because\n    * "
            "`X` is not a subtype of `{ w: number }`\n    * "
            "`Y` is not a subtype of `{ w: number }`\n    * "
            "`Z` is not a subtype of `{ w: number }`"
        );
    }
    else
    {
        CHECK_EQ(toString(result.errors[0]), R"(Expected this to be '{ w: number }', but got 'X | Y | Z'
caused by:
  Not all union options are compatible.
required property 'w' not found in type
  'X'
expected type:
  '{ w: number }')");
    }
}

TEST_CASE_FIXTURE(Fixture, "error_detailed_union_all")
{
    CHECKS_WORDING_WITHOUT_HELPFUL_SUBTYPING_ERRORS()
    ScopedFastFlag _{FFlag::LuauDropUnionSubtypeReasoning, true};

    CheckResult result = check(R"(
        type X = { x: number }
        type Y = { y: number }
        type Z = { z: number }

        type XYZ = X | Y | Z

        local a: XYZ = { w = 4 }
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    if (!FFlag::DebugLuauForceOldSolver)
        CHECK_EQ("Expected this to be 'X | Y | Z', but got '{ w: number }'", toString(result.errors[0]));
    else
        CHECK_EQ(toString(result.errors[0]), R"(Expected this to be 'X | Y | Z', but got 'a'; none of the union options are compatible)");
}

TEST_CASE_FIXTURE(Fixture, "error_detailed_optional")
{
    CHECKS_WORDING_WITHOUT_HELPFUL_SUBTYPING_ERRORS()
    ScopedFastFlag sff{FFlag::LuauBetterMissingPropertiesTypeError, true};

    CheckResult result = check(R"(
type X = { x: number }

local a: X? = { w = 4 }
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    if (!FFlag::DebugLuauForceOldSolver)
        CHECK("required property 'x' not found in type\n  '{ w: number }'\nexpected type:\n  'X'" == toString(result.errors[0]));
    else
    {
        const std::string expected = R"(Expected this to be 'X?', but got 'a'
caused by:
  None of the union options are compatible. For example:
required property 'x' not found in type
  'a'
expected type:
  'X')";
        CHECK_EQ(expected, toString(result.errors[0]));
    }
}

// We had a bug where a cyclic union caused a stack overflow.
// ex type U = number | U
TEST_CASE_FIXTURE(Fixture, "dont_allow_cyclic_unions_to_be_inferred")
{
    CheckResult result = check(R"(
        --!strict

        function f(a, b)
            a:g(b or {})
            a:g(b)
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(Fixture, "indexing_into_a_cyclic_union_doesnt_crash")
{
    // It shouldn't be possible to craft a cyclic union, but even if we do, we
    // shouldn't blow up.

    TypeArena& arena = getFrontend().globals.globalTypes;
    unfreeze(arena);

    TypeId badCyclicUnionTy = arena.freshType(getBuiltins(), getFrontend().globals.globalScope.get());
    UnionType u;

    u.options.push_back(badCyclicUnionTy);
    u.options.push_back(arena.addType(
        TableType{
            {},
            TableIndexer{getBuiltins()->numberType, getBuiltins()->numberType},
            TypeLevel{},
            getFrontend().globals.globalScope.get(),
            TableState::Sealed
        }
    ));

    asMutable(badCyclicUnionTy)->ty.emplace<UnionType>(std::move(u));

    getFrontend().globals.globalScope->exportedTypeBindings["BadCyclicUnion"] = TypeFun{{}, badCyclicUnionTy};

    freeze(arena);

    CheckResult result = check(R"(
        function f(x: BadCyclicUnion)
            return x[0]
        end
    )");

    // this is a cyclic union of number arrays, so it _is_ a table, even if it's a nonsense type.
    // no need to generate a NotATable error here. The new solver automatically handles this and
    // correctly reports no errors.
    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "table_union_write_indirect")
{
    DOES_NOT_PASS_NEW_SOLVER_GUARD();

    CheckResult result = check(R"(
        type A = { x: number, y: (number) -> string } | { z: number, y: (number) -> string }

        function f(a: A)
            function a.y(x)
                return tostring(x * 2)
            end

            function a.y(x: string): number
                return tonumber(x) or 0
            end
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    // NOTE: union normalization will improve this message

    const std::string expected = "Expected this to be\n    "
                                 "'((number) -> string) | ((number) -> string)'"
                                 "\nbut got\n    "
                                 "'(string) -> number'"
                                 "; none of the union options are compatible";
    CHECK_EQ(expected, toString(result.errors[0]));
}

TEST_CASE_FIXTURE(Fixture, "union_true_and_false")
{
    CheckResult result = check(R"(
        function f(x : boolean)
            local y1 : (true | false) = x -- OK
            local y2 : (true | false | (string & number)) = x -- OK
            local y3 : (true | (string & number) | false) = x -- OK
            local y4 : (true | (boolean & true) | false) = x -- OK
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(Fixture, "union_of_functions")
{
    CheckResult result = check(R"(
        function f(x : (number) -> number?)
            local y : ((number?) -> number?) | ((number) -> number) = x -- OK
        end
     )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(Fixture, "union_of_generic_functions")
{
    CheckResult result = check(R"(
        function f(x : <a>(a) -> a?)
            local y : (<a>(a?) -> a?) | (<b>(b) -> b) = x -- Not OK
        end
     )");

    // TODO: should this example typecheck?
    LUAU_REQUIRE_ERRORS(result);
}

TEST_CASE_FIXTURE(Fixture, "union_of_generic_typepack_functions")
{
    CheckResult result = check(R"(
        function f(x : <a...>(number, a...) -> (number?, a...))
            local y : (<a...>(number?, a...) -> (number?, a...)) | (<b...>(number, b...) -> (number, b...)) = x -- Not OK
        end
     )");

    // TODO: should this example typecheck?
    LUAU_REQUIRE_ERRORS(result);
}

TEST_CASE_FIXTURE(Fixture, "union_of_functions_mentioning_generics")
{
    DOES_NOT_PASS_NEW_SOLVER_GUARD();

    CheckResult result = check(R"(
        function f<a,b>()
            function g(x : (a) -> a?)
                local y : ((a?) -> nil) | ((a) -> a) = x -- OK
                local z : ((b?) -> nil) | ((b) -> b) = x -- Not OK
            end
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);

    CHECK_EQ(
        toString(result.errors[0]), "Expected this to be '((b) -> b) | ((b?) -> nil)', but got '(a) -> a?'; none of the union options are compatible"
    );
}

TEST_CASE_FIXTURE(Fixture, "union_of_functions_mentioning_generic_typepacks")
{
    DOES_NOT_PASS_NEW_SOLVER_GUARD();

    CheckResult result = check(R"(
        function f<a...>()
            function g(x : (number, a...) -> (number?, a...))
                local y : ((number | string, a...) -> (number, a...)) | ((number?, a...) -> (nil, a...)) = x -- OK
                local z : ((number) -> number) | ((number?, a...) -> (number?, a...)) = x -- Not OK
            end
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);

    const std::string expected = "Expected this to be\n    "
                                 "'((number) -> number) | ((number?, a...) -> (number?, a...))'"
                                 "\nbut got\n    "
                                 "'(number, a...) -> (number?, a...)'"
                                 "; none of the union options are compatible";
    CHECK_EQ(expected, toString(result.errors[0]));
}

TEST_CASE_FIXTURE(Fixture, "union_of_functions_with_mismatching_arg_arities")
{
    DOES_NOT_PASS_NEW_SOLVER_GUARD();

    CheckResult result = check(R"(
        function f(x : (number) -> number?)
            local y : ((number?) -> number) | ((number | string) -> nil) = x -- OK
            local z : ((number, string?) -> number) | ((number) -> nil) = x -- Not OK
        end
     )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);

    const std::string expected = "Expected this to be\n    "
                                 "'((number) -> nil) | ((number, string?) -> number)'"
                                 "\nbut got\n    "
                                 "'(number) -> number?'"
                                 "; none of the union options are compatible";
    CHECK_EQ(expected, toString(result.errors[0]));
}

TEST_CASE_FIXTURE(Fixture, "union_of_functions_with_mismatching_result_arities")
{
    DOES_NOT_PASS_NEW_SOLVER_GUARD();

    CheckResult result = check(R"(
        function f(x : () -> (number | string))
            local y : (() -> number) | (() -> string) = x -- OK
            local z : (() -> number) | (() -> (string, string)) = x -- Not OK
        end
     )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);

    const std::string expected = "Expected this to be\n    "
                                 "'(() -> (string, string)) | (() -> number)'"
                                 "\nbut got\n    "
                                 "'() -> number | string'"
                                 "; none of the union options are compatible";
    CHECK_EQ(expected, toString(result.errors[0]));
}

TEST_CASE_FIXTURE(Fixture, "union_of_functions_with_variadics")
{
    DOES_NOT_PASS_NEW_SOLVER_GUARD();

    CheckResult result = check(R"(
        function f(x : (...nil) -> (...number?))
            local y : ((...string?) -> (...number)) | ((...number?) -> nil) = x -- OK
            local z : ((...string?) -> (...number)) | ((...string?) -> nil) = x -- OK
        end
     )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);

    const std::string expected = "Expected this to be\n    "
                                 "'((...string?) -> (...number)) | ((...string?) -> nil)'"
                                 "\nbut got\n    "
                                 "'(...nil) -> (...number?)'"
                                 "; none of the union options are compatible";
    CHECK_EQ(expected, toString(result.errors[0]));
}

TEST_CASE_FIXTURE(Fixture, "union_of_functions_with_mismatching_arg_variadics")
{
    CHECKS_WORDING_WITHOUT_HELPFUL_SUBTYPING_ERRORS()
    ScopedFastFlag _{FFlag::LuauDropUnionSubtypeReasoning, true};

    CheckResult result = check(R"(
        function f(x : (number) -> ())
            local y : ((number?) -> ()) | ((...number) -> ()) = x -- OK
            local z : ((number?) -> ()) | ((...number?) -> ()) = x -- Not OK
        end
     )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    if (!FFlag::DebugLuauForceOldSolver)
    {
        // clang-format off
        const std::string expected =
            "Expected this to be\n"
            "    '((...number?) -> ()) | ((number?) -> ())'\n"
            "but got\n"
            "    '(number) -> ()'\n";
        ;
        // clang-format on
        CHECK_LONG_STRINGS_EQ(expected, toString(result.errors[0]));
    }
    else
    {
        const std::string expected = R"(Expected this to be
	'((...number?) -> ()) | ((number?) -> ())'
but got
	'(number) -> ()'; none of the union options are compatible)";
        CHECK_EQ(expected, toString(result.errors[0]));
    }
}

TEST_CASE_FIXTURE(Fixture, "union_of_functions_with_mismatching_result_variadics")
{
    DOES_NOT_PASS_NEW_SOLVER_GUARD();

    CheckResult result = check(R"(
        function f(x : () -> (number?, ...number))
            local y : (() -> (...number)) | (() -> nil) = x -- OK
            local z : (() -> (...number)) | (() -> number) = x -- OK
        end
     )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);

    const std::string expected = "Expected this to be\n    "
                                 "'(() -> (...number)) | (() -> number)'"
                                 "\nbut got\n    "
                                 "'() -> (number?, ...number)'"
                                 "; none of the union options are compatible";
    CHECK_EQ(expected, toString(result.errors[0]));
}

TEST_CASE_FIXTURE(Fixture, "less_greedy_unification_with_union_types")
{
    if (FFlag::DebugLuauForceOldSolver)
        return;

    CheckResult result = check(R"(
        local function f(t): { x: number } | { x: string }
            local x = t.x
            return t
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);

    CHECK_EQ("<a>(({ read x: a } & { x: number }) | ({ read x: a } & { x: string })) -> { x: number } | { x: string }", toString(requireType("f")));
}

TEST_CASE_FIXTURE(Fixture, "less_greedy_unification_with_union_types_2")
{
    if (FFlag::DebugLuauForceOldSolver)
        return;

    CheckResult result = check(R"(
        local function f(t: { x: number } | { x: string })
            return t.x
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);

    CHECK_EQ("({ x: number } | { x: string }) -> number | string", toString(requireType("f")));
}

TEST_CASE_FIXTURE(Fixture, "union_table_any_property")
{
    CheckResult result = check(R"(
        function f(x)
            -- x : X
            -- sup : { p : { q : X } }?
            local sup = if true then { p = { q = x } } else nil
            local sub : { p : any }
            sup = nil
            sup = sub
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(Fixture, "union_function_any_args")
{
    DOES_NOT_PASS_NEW_SOLVER_GUARD();

    CheckResult result = check(R"(
        function f(sup : ((...any) -> (...any))?, sub : ((number) -> (...any)))
            sup = sub
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(Fixture, "optional_any")
{
    CheckResult result = check(R"(
        function f(sup : any?, sub : number)
            sup = sub
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(Fixture, "generic_function_with_optional_arg")
{
    DOES_NOT_PASS_NEW_SOLVER_GUARD();

    CheckResult result = check(R"(
        function f<T>(x : T?) : {T}
            local result = {}
            if x then
                result[1] = x
            end
            return result
        end
        local t : {string} = f(nil)
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(Fixture, "lookup_prop_of_intersection_containing_unions")
{
    CheckResult result = check(R"(
        local function mergeOptions<T>(options: T & ({} | {}))
            return options.variables
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);

    const UnknownProperty* unknownProp = get<UnknownProperty>(result.errors[0]);
    REQUIRE(unknownProp);

    CHECK("variables" == unknownProp->key);
}

TEST_CASE_FIXTURE(Fixture, "suppress_errors_for_prop_lookup_of_a_union_that_includes_error")
{
    ScopedFastFlag sff{FFlag::DebugLuauForceOldSolver, false};

    registerHiddenTypes(getFrontend());

    CheckResult result = check(R"(
        function f(a: err | Not<nil>)
            local b = a.foo
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "handle_multiple_optionals")
{
    CheckResult result = check(R"(
        function f(a: string??)
            if a then
                print(a:sub(1,1))
            end
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}


TEST_CASE_FIXTURE(BuiltinsFixture, "bounds_propagate_into_free_union_bounds")
{
    /*
     * When unifying 'a <: T | nil in a context where T substituted for 't, we must constrain the lower bound of 't by 'a.
     */
    CheckResult result = check(R"(
        local function unwrap<T>(a: T?): T
            if a == nil then
                error("Unexpected nil!")
            end
            return a
        end

        local b = unwrap(42)
        local c = unwrap(true)
    )");

    LUAU_CHECK_NO_ERRORS(result);

    CHECK("number" == toString(requireType("b")));
    CHECK("boolean" == toString(requireType("c")));
}

TEST_CASE_FIXTURE(Fixture, "oss_2134")
{
    LUAU_REQUIRE_NO_ERRORS(check(R"(
        local function addIndex <A, B, C> (op: ((value: A) -> B, array: {A}) -> {C})
            return function <K> (idxOp: (key: K, value: A) -> B, tbl: { [K]: A })
                return {} :: { [K]: C }
            end
        end

        local function filter <A, K> (predicate: (value: A) -> boolean, tbl: {[K]: A })
            return {} :: { A }
        end

        local function map <A, B, K> (mapper: (value: A) -> B, tbl: {[K]: A })
            return {} :: { B }
        end

        local function filterWithIndex(index: string, value: string): boolean
            return true :: boolean
        end

        local function mapWithIndex(index: string, value: string): string
            return "" :: string
        end

        local myArr = {first = "hi", second = "there", third = "what"}

        local filterTest = addIndex(filter)
        local filterResult = filterTest(filterWithIndex, myArr)

        local mapTest = addIndex(map)
        local mapResult = mapTest(mapWithIndex, myArr)
    )"));
}

TEST_CASE_FIXTURE(Fixture, "oss_2393")
{
    LUAU_REQUIRE_NO_ERRORS(check(R"(
        --!strict

        type Example<T> = {
            foo: () -> T,
            bar: (T?) -> ()
        }

        local ex = {} :: Example<string>

        local function process<T>(ref: Example<T>)
            return ref
        end

        process(ex)
    )"));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "oss_2025")
{
    LUAU_REQUIRE_NO_ERRORS(check(R"(
        type a = { property: string }

        local foo: {a} = {}
        local bar: any = {}

        local baz: a? = bar.test

        table.insert(foo, bar)
    )"));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "optional_mismatch_reasoning_names_the_optional_type")
{
    CHECKS_WORDING_WITHOUT_HELPFUL_SUBTYPING_ERRORS()
    // The subtyping test fails on the `nil` member of the union, but naming that member makes the
    // reader work backwards to figure out which type it came from. Name the optional instead.
    CheckResult result = check(R"(
        local function f(): number? return 1 end
        local a: number = f()

        local t: { n: number? } = { n = 1 }
        local u: { n: number } = t

        local v: { number? } = {}
        local w: { number } = v
    )");

    LUAU_REQUIRE_ERROR_COUNT(3, result);
    CHECK_EQ("Expected this to be 'number', but got 'number?'\n`number?` could be `nil`", toString(result.errors[0]));
    CHECK_EQ(
        "Expected this to be\n    '{ n: number }'\nbut got\n    '{ n: number? }'\naccessing `n` results in `number?` in the latter type and "
        "`number` in the former type, and `number?` could be `nil`",
        toString(result.errors[1])
    );
    CHECK_EQ(
        "Expected this to be '{number}', but got '{number?}'\nthe result of indexing is `number?` in the latter type and `number` in the former "
        "type, and `number?` could be `nil`",
        toString(result.errors[2])
    );
}

TEST_CASE_FIXTURE(BuiltinsFixture, "method_call_on_a_union_whose_members_each_have_the_method")
{
    CheckResult result = check(R"(
        --!strict
        type A = { tag: "a", name: (self: A, prefix: string) -> string, size: (self: A) -> number, put: (self: A, v: number | string) -> () }
        type B = { tag: "b", name: (self: B, prefix: string) -> string, size: (self: B) -> boolean, put: (self: B, v: number) -> () }

        local v: A | B = nil :: any
        local s = v:name("x")
        local n = v:size()
        v:put(1)
        v:put("only A takes strings")
        local f = v.name
        local unpaired = f(v, "x")
    )");

    // `put("...")` doesn't suit B's `put`. `f(v)` isn't a method call, so `f` could be A's `name` while `v` is a B.
    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ(result.errors[0].location.begin.line, 9);
    CHECK_EQ(result.errors[1].location.begin.line, 11);
    CHECK_EQ(toString(requireType("s")), "string");
    CHECK_EQ(toString(requireType("n")), "boolean | number");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "method_call_on_a_union_keeps_one_of_each_member_signature")
{
    // each member writes the same signature out, which makes copies of the same types: the result is one of them, not a
    // union of every copy
    CheckResult result = check(R"(
        --!strict
        type A = { tag: "a", info: (self: A, opts: { x: number }) -> { comments: { string }? } }
        type B = { tag: "b", info: (self: B, opts: { x: number }) -> { comments: { string }? } }
        type C = { tag: "c", info: (self: C, opts: { x: number }) -> { comments: { string }? } }

        local v: A | B | C = nil :: any
        local i = v:info({ x = 1 })
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("i")), "{ comments: {string}? }");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "or_an_empty_table_is_the_table_type")
{
    ScopedFastFlag newSolver{FFlag::DebugLuauForceOldSolver, false};

    // the empty literal is already a `{ Comment }`, so `x or {}` is just that
    CheckResult result = check(R"(
        --!strict
        type Comment = { message: string }
        local function get(): { comments: { Comment }? } return {} end
        local comments = get().comments or {}
        table.insert(comments, { message = "hi" })
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("comments")), "{Comment}");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "or_an_empty_table_fits_a_member_of_a_union_of_tables")
{
    ScopedFastFlag newSolver{FFlag::DebugLuauForceOldSolver, false};

    CheckResult result = check(R"(
        --!strict
        type Parameter = { name: string }
        type Method = { size: number }
        type A = { items: { Parameter }? }
        type B = { items: { Parameter }?, b: number }
        type C = { items: { Parameter }?, c: number }
        type D = { items: { Method }?, d: number }

        local function same(entry: A | B | C)
            for _, item in entry.items or {} do
                local same_item = item
            end
        end

        local function different(entry: A | B | D)
            for _, item in entry.items or {} do
                local either_item = item
            end
        end

        local function literal_first(entry: A | B | C, fresh: boolean)
            local items = if fresh or not entry.items then {} else entry.items
            for _, item in items do
                local last_item = item
            end
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireTypeAtPosition({11, 35})), "Parameter");
    CHECK_EQ(toString(requireTypeAtPosition({17, 37})), "Method | Parameter");
    CHECK_EQ(toString(requireTypeAtPosition({24, 35})), "Parameter");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "arrays_of_different_types_stay_apart_in_a_union")
{
    ScopedFastFlag newSolver{FFlag::DebugLuauForceOldSolver, false};

    CheckResult result = check(R"(
        --!strict
        local a: { number } = {}
        local b: { string } = {}
        local u = if math.random() > 0.5 then a else b
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("u")), "{number} | {string}");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "method_call_on_a_union_of_metatable_objects")
{
    CheckResult result = check(R"(
        --!strict
        local Reader = {}
        Reader.__index = Reader
        function Reader.read(self: Reader): string return "" end
        type Reader = setmetatable<{ path: string }, typeof(Reader)>

        local Writer = {}
        Writer.__index = Writer
        function Writer.read(self: Writer): string return "" end
        type Writer = setmetatable<{ fd: number }, typeof(Writer)>

        local function use(io: Reader | Writer): string
            return io:read()
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "method_call_on_a_union_checks_each_member_against_its_own_method")
{
    CheckResult result = check(R"(
        --!strict
        type Circle = { tag: "circle", area: (self: Shape) -> number }
        type Square = { tag: "square", area: (self: Shape) -> number }
        type Shape = Circle | Square
        local s: Shape = nil :: any
        local n = s:area()

        type A = { tag: "a", m: (self: B) -> () }
        type B = { tag: "b", m: (self: A) -> () }
        local v: A | B = nil :: any
        v:m()
    )");

    // a `self` more general than its member is fine; `A`'s `m` can't take an `A`, nor `B`'s a `B`
    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ(result.errors[0].location.begin.line, 11);
    CHECK_EQ(result.errors[1].location.begin.line, 11);
    CHECK_EQ(toString(requireType("n")), "number");
}

TEST_SUITE_END();
