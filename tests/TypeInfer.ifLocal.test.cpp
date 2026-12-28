// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Fixture.h"
#include "Typewriter.h"

#include "doctest.h"

#include "ScopedFlags.h"

LUAU_FASTFLAG(LuwuIfLocal)
LUAU_FASTFLAG(LuwuDestructuring)
LUAU_FASTFLAG(DebugLuauForceOldSolver)

using namespace Luau;

// Luwu If Local (rfcs/control-flow/if-local.md)
TEST_SUITE_BEGIN("TypeInferIfLocal");

TEST_CASE_FIXTURE(BuiltinsFixture, "if_local_binding_is_narrowed_to_truthy")
{
    ScopedFastFlag luwuIfLocal{FFlag::LuwuIfLocal, true};

    CheckResult result = check(R"(
        --!strict
        local function maybe(): number?
            return nil
        end

        if local n = maybe() then
            local x: number = n
        end

        if local n: number? = maybe() when n > 3 then
            local y: number = n + 1
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

// `and` written for `when` is one parse error, and the binding works as it would after `when`
TEST_CASE_FIXTURE(BuiltinsFixture, "and_before_a_condition_binding_has_no_cascade")
{
    ScopedFastFlag luwuIfLocal{FFlag::LuwuIfLocal, true};

    CheckResult result = check(R"luau(
        --!strict
        local function prefix_of(s: string): string?
            if string.sub(s, 1, 1) == "@" and const alias = string.match(s, "(@[%w%-%._]+/)") then
                return alias
            end
            return nil
        end
        print(prefix_of("@a/"))
    )luau");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(get<SyntaxError>(result.errors[0]));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "if_local_binding_type_comes_from_its_value")
{
    ScopedFastFlag luwuIfLocal{FFlag::LuwuIfLocal, true};

    CheckResult result = check(R"(
        --!strict
        local function maybe(): number?
            return nil
        end

        if local n = maybe() then
            local wrong: string = n
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 7);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "if_local_annotation_is_checked_against_the_value")
{
    ScopedFastFlag luwuIfLocal{FFlag::LuwuIfLocal, true};

    CheckResult result = check(R"(
        --!strict
        local function maybe(): number?
            return nil
        end

        if local s: string? = maybe() then
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "if_local_plain_clauses_refine_the_clauses_after_them_and_the_branch")
{
    ScopedFastFlag luwuIfLocal{FFlag::LuwuIfLocal, true};

    CheckResult result = check(R"(
        --!strict
        local function maybe(): number?
            return nil
        end

        local function f(s: string?)
            if local n = maybe() when s then
                local a: string = s
                local b: number = n
            end

            if s when #s > 0 when local n = maybe() then
                local c: string = s
                local d: number = n
            end
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "if_local_binding_is_not_visible_in_the_else_branch")
{
    ScopedFastFlag luwuIfLocal{FFlag::LuwuIfLocal, true};

    CheckResult result = check(R"(
        local function maybe(): number?
            return nil
        end

        if local n = maybe() then
        else
            print(n)
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    UnknownSymbol* unknown = get<UnknownSymbol>(result.errors[0]);
    REQUIRE(unknown);
    CHECK_EQ(unknown->name, "n");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "if_local_expression_type")
{
    ScopedFastFlag luwuIfLocal{FFlag::LuwuIfLocal, true};

    CheckResult result = check(R"(
        --!strict
        local function maybe(): number?
            return nil
        end

        local r = if const n = maybe() then n * 2 else 0
        local s = if const n = maybe() when n > 1 then tostring(n) else "none"
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("r")), "number");
    CHECK_EQ(toString(requireType("s")), "string");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "if_local_chain_refinements_hold_after_the_if_when_the_else_branch_leaves")
{
    ScopedFastFlag luwuIfLocal{FFlag::LuwuIfLocal, true};

    CheckResult result = check(R"(
        --!strict
        local function f(x: string?)
            if x when #x > 0 then
            else
                return
            end

            local y: string = x
        end

        local function maybe(): number?
            return nil
        end

        local function g(x: string?)
            if local n = maybe() when x then
                print(n)
            else
                return
            end

            local y: string = x
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "if_local_destructuring_names_are_narrowed")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDestructuring, true},
    };

    CheckResult result = check(R"(
        --!strict
        local t: { a: number?, b: string? } = { a = 1, b = nil }

        if const .{a, b} = t then
            local x: number = a
            local y: string = b
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "a_very_long_when_chain_does_not_overflow_the_stack")
{
    ScopedFastFlag luwuIfLocal{FFlag::LuwuIfLocal, true};

    std::string source = "--!strict\nlocal x: number? = nil\nif x";
    for (int i = 0; i < 20000; i++)
        source += " when x";
    source += " then\n    local y: number = x\nelse\n    local z: nil = x\nend\n";

    CheckResult result = check(source);

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "a_when_chain_makes_one_union_for_its_else_branch")
{
    ScopedFastFlag sff[] = {{FFlag::LuwuIfLocal, true}, {FFlag::DebugLuauForceOldSolver, false}};

    const size_t clauses = 1000;
    std::string source = "--!strict\nlocal x: number? = nil\nif x == 1";
    for (size_t i = 1; i < clauses; i++)
        source += " when x == 1";
    source += " then\nelse\n    local z: number? = x\nend\n";

    CheckResult result = check(source);
    LUAU_REQUIRE_NO_ERRORS(result);

    // A clause makes four types here. A union per clause would be a fifth, and each of those unions would hold the
    // members of all the unions before it.
    CHECK_LT(getMainModule()->internalTypes->types.size(), clauses * 9 / 2);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "the_else_branch_of_a_when_chain_assumes_that_some_condition_failed")
{
    ScopedFastFlag sff[] = {{FFlag::LuwuIfLocal, true}, {FFlag::DebugLuauForceOldSolver, false}};

    LUAU_REQUIRE_NO_ERRORS(check(R"(
        --!strict
        local function f(v: string | number | boolean, x: number?, y: string?)
            if type(v) ~= "string" when type(v) ~= "number" when type(v) ~= "string" then
                local rest: boolean = v
            else
                local failed: string | number = v
            end

            if x when y when x then
                local both_x: number, both_y: string = x, y
            end
        end
    )"));

    // In the else branch both values can still be nil or not because only one of the three conditions has to fail
    CheckResult result = check(R"(
        --!strict
        local function f(x: number?, y: string?)
            if x when y when x then
            else
                local a: number = x
                local b: nil = x
                local c: string = y
                local d: nil = y
            end
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(4, result);
    for (unsigned i = 0; i < 4; i++)
        CHECK_EQ(5 + i, result.errors[i].location.begin.line);

    // A nil from `maybe` also fails the chain. That says nothing about `x`.
    result = check(R"(
        --!strict
        local function maybe(): number?
            return nil
        end

        local function f(x: number?)
            if x when const n = maybe() when x then
                local a: number = x
            else
                local b: number = x
                local c: nil = x
            end
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ(10, result.errors[0].location.begin.line);
    CHECK_EQ(11, result.errors[1].location.begin.line);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "if_local_in_the_old_solver")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuIfLocal, true},
        {FFlag::DebugLuauForceOldSolver, true},
    };

    CheckResult result = check(R"(
        local function maybe(): number?
            return nil
        end

        if local n = maybe() when n then
            print(n)
        end

        local r = if const n = maybe() then n else 0
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "loop_when_chains_narrow_their_bindings_and_conditions")
{
    ScopedFastFlag luwuIfLocal{FFlag::LuwuIfLocal, true};

    CheckResult result = check(R"(
        --!strict
        local function maybe(): string?
            return nil
        end
        local xs: { number? } = {}

        while local line = maybe() when #line > 0 do
            local s: string = line
        end

        for _, v in xs when v do
            local n: number = v
        end

        for i = 1, 10 when local s = maybe() when #s > i do
            local t: string = s
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "while_local_binding_is_not_visible_after_the_loop")
{
    ScopedFastFlag luwuIfLocal{FFlag::LuwuIfLocal, true};

    CheckResult result = check(R"(
        --!strict
        local function maybe(): string?
            return nil
        end

        while local line = maybe() do
        end
        local s: string = line
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 8);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "destructured_loop_bindings_are_typed_from_the_element")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDestructuring, true},
    };

    CheckResult result = check(R"(
        --!strict
        type Person = { name: string, age: number? }
        local people: { Person } = {}

        for _, .{name, age} in people when age do
            local s: string = name
            local n: number = age
        end

        for _, p.{name} in people do
            local q: Person = p
            local wrong: number = name
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 12);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "loop_when_chains_in_the_old_solver")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuauForceOldSolver, true},
    };

    CheckResult result = check(R"(
        local function maybe(): number?
            return nil
        end

        while local n = maybe() when n do
            print(n)
        end

        for _, .{x} in {{x = 1}} when x do
            print(x)
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

// Code after the typed text. It uses nothing the typed text declares, so it stays clean whatever is typed above it.
const char* const kTypewriterAfter = R"(
local unrelated = 1
print(unrelated + 1)
)";

const char* const kTypewriterBefore = R"(local function maybe(): number?
    return nil
end
local nums = {1, 2, 3}
)";
TEST_CASE_FIXTURE(BuiltinsFixture, "typing_if_local")
{
    ScopedFastFlag luwuIfLocal{FFlag::LuwuIfLocal, true};

    checkTypewriting(*this, kTypewriterBefore, "if local n = maybe() then\n    print(n + 1)\nend", kTypewriterAfter);
    checkTypewriting(
        *this,
        kTypewriterBefore,
        "if local n = maybe() when n > 3 then\n    print(n)\nelseif const m = maybe() then\n    print(m)\nend",
        kTypewriterAfter
    );
    checkTypewriting(*this, kTypewriterBefore, "if #nums > 1 when const n = maybe() then\n    print(n)\nend", kTypewriterAfter);
    checkTypewriting(*this, kTypewriterBefore, "local s = if local n = maybe() then n else 0", kTypewriterAfter);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "typing_loop_when_chains")
{
    ScopedFastFlag luwuIfLocal{FFlag::LuwuIfLocal, true};

    checkTypewriting(*this, kTypewriterBefore, "for i = 1, 10 when i % 2 == 0 do\n    print(i)\nend", kTypewriterAfter);
    checkTypewriting(*this, kTypewriterBefore, "for _, v in nums when v > 1 when local n = maybe() do\n    print(v + n)\nend", kTypewriterAfter);
    checkTypewriting(*this, kTypewriterBefore, "while local n = maybe() when n > 1 do\n    print(n)\nend", kTypewriterAfter);
}

TEST_SUITE_END();
