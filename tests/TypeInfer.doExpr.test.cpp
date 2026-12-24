// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Fixture.h"
#include "Typewriter.h"

#include "doctest.h"

#include "ScopedFlags.h"

LUAU_FASTFLAG(LuwuDoExpr)
LUAU_FASTFLAG(DebugLuwuTryExpressions)
LUAU_FASTFLAG(LuwuClasses)
LUAU_FASTFLAG(LuwuGenericNominals)
LUAU_FASTFLAG(DebugLuwuBuiltinClasses)
LUAU_FASTFLAG(LuwuNonePrimitive)
LUAU_FASTFLAG(LuwuDeclareStatements)
LUAU_FASTFLAG(LuwuTraits)
LUAU_FASTFLAG(DebugLuwuNestedDeclarations)
LUAU_FASTFLAG(DebugLuauForceOldSolver)

using namespace Luau;

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md)
TEST_SUITE_BEGIN("TypeInferDoExpr");

TEST_CASE_FIXTURE(BuiltinsFixture, "do_expression_type_is_the_union_of_its_gives")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    CheckResult result = check(R"(
        --!strict
        local os: string = "Windows"
        local a = do
            if os == "Windows" then
                give "C:/Temp"
            end
            give 5
        local b = do give true
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("a")), "number | string");
    CHECK_EQ(toString(requireType("b")), "boolean");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "a_do_expression_that_never_gives_is_never")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    CheckResult result = check(R"(
        --!strict
        local function maybe(): number?
            return nil
        end

        local function f(): number?
            local n = maybe() or do return nil
            local m = maybe() or return nil
            local x: number = n + m
            return x
        end

        for i = 1, 3 do
            local q = maybe() or break
            local r: number = q
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "do_expression_returns_are_the_function_s_returns")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    CheckResult result = check(R"(
        --!strict
        local function f(x: number?): string
            local n = x or return 5
            return tostring(n)
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 3);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "an_early_give_refines_the_rest_of_the_block")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    CheckResult result = check(R"(
        --!strict
        local function f(s: string?)
            local len = do
                if not s then
                    give 0
                end
                give #s
            local l: number = len
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "assignments_on_the_way_to_a_give_are_seen_after_the_expression")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    CheckResult result = check(R"(
        --!strict
        local function f(c: boolean)
            local v: string | number = 1
            local _ = do
                if c then
                    v = "s"
                    give 1
                end
                give 2
            local n: number = v
        end
    )");

    // `v` may be the string assigned on the first give's path
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 10);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "assignments_in_scopes_a_later_give_leaves_through_are_seen_after_the_expression")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    CheckResult result = check(R"(
        --!strict
        local function f(a: boolean, b: boolean)
            local v: string | number = 1
            local w: string | number = 1
            local u: string | number = 1
            local _ = do
                if a then
                    give 0
                end
                if b then
                    v = "s"
                    if a then
                        w = "t"
                        give 1
                    end
                end
                u = "r"
                give 2
            local x: number = v
            local y: number = w
            local z: number = u
        end
    )");

    // The second `give` leaves through two scopes the first one didn't
    LUAU_REQUIRE_ERROR_COUNT(3, result);
    CHECK_EQ(result.errors[0].location.begin.line, 19);
    CHECK_EQ(result.errors[1].location.begin.line, 20);
    CHECK_EQ(result.errors[2].location.begin.line, 21);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "or_give_gives_from_the_enclosing_do_expression")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    CheckResult result = check(R"(
        --!strict
        local function f(x: number?, y: string?)
            return do
                local n = x or give "none"
                const _ = y and give false
                give n + 1
        end
    )");

    // `n` is a number after the `or give`
    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("f")), "(number?, string?) -> boolean | number | string");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "the_expected_type_flows_into_give")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    CheckResult result = check(R"(
        --!strict
        type Point = { x: number, y: number }
        local p: Point = do give { x = 1, y = 2 }
        local q: "a" | "b" = do
            if p.x > 0 then
                give "a"
            end
            give "b"
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "do_expression_locals_are_scoped_to_the_block")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    CheckResult result = check(R"(
        local v = do
            local inner = 1
            give inner
        print(inner)
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    UnknownSymbol* unknown = get<UnknownSymbol>(result.errors[0]);
    REQUIRE(unknown);
    CHECK_EQ(unknown->name, "inner");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "do_expression_in_the_old_solver")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuDoExpr, true},
        {FFlag::DebugLuauForceOldSolver, true},
    };

    CheckResult result = check(R"(
        local function f(x)
            local v = x or return 1
            local w = do
                local a = 1
                give a
            return v, w
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

// An assignment in a `do` in one branch of an if-else expression is joined with the other branch for the code after
// it, as after an `if` statement
TEST_CASE_FIXTURE(BuiltinsFixture, "assigning_in_an_if_else_expression_branch_joins_after_it")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    CheckResult result = check(R"(
        --!strict
        local function f(s: string, c: boolean)
            local ok = (if c then do s = "x" give true else true) and s
            if (if typeof(s) ~= "string" then do s = tostring(s) give true else true) and s == "meow" then
                print(s)
            end
            return ok
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

// A `do` that always returns, inside a statement that always runs it, ends the code path
TEST_CASE_FIXTURE(BuiltinsFixture, "a_statement_running_a_returning_do_ends_the_code_path")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    CheckResult result = check(R"(
        --!strict
        local function meow(s: string): string
            if s == "a" then
                return s
            end
            print(do return "meow")
        end

        local function purr(s: string): string
            if s == "a" and (do return "a") then
                print(s)
            end
            return "b"
        end

        local function bark(s: string?): string
            print(s and do return "x")
        end
    )");

    // only `bark`: its `do` doesn't run when `s` is nil
    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ(result.errors[0].location.begin.line, 18);
    CHECK_EQ(result.errors[1].location.begin.line, 17);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "an_or_leave_statement_narrows_its_operand_for_the_rest_of_the_block")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    CheckResult result = check(R"(
        --!strict
        local function f(x: string?, y: number?, z: boolean?, t: { string? }): string
            x or return ""
            local s: string = x

            local n = y or return ""
            local m: number = y

            local w: boolean? = nil
            w = z or return ""
            local b: boolean = z

            for _, v in t do
                v or continue
                local u: string = v
            end

            return s
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "an_or_leave_inside_another_expression_narrows_nothing_after_it")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    // the `or` only runs when `c` is truthy, so `x` may still be nil after the statement
    CheckResult result = check(R"(
        --!strict
        local function f(x: string?, c: boolean): string
            local a = c and (x or return "")
            local s: string = x
            return s
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 4);
}

// `x and continue or break` leaves whether `x` is truthy or falsy, so no value of `x` reaches the code after it
TEST_CASE_FIXTURE(BuiltinsFixture, "an_and_leave_or_leave_statement_leaves_nothing_reachable")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    CheckResult result = check(R"(
        --!strict
        type Ok = { ok: true, out: string }
        type Err = { ok: false, err: string }

        local function run(): Ok | Err
            return { ok = false, err = "no" }
        end

        for _ = 1, 3 do
            local r = run()
            r.ok and continue or break
            local e: string = r.err
        end
    )");

    // `r` is 'never' after the statement, which the error blames on the statement rather than on the type checker
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    const UnreachableCodeUse* use = get<UnreachableCodeUse>(result.errors[0]);
    REQUIRE(use);
    CHECK(use->reason == UnreachableCodeUse::Reason::NarrowedAway);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "a_guard_narrows_its_condition_for_the_rest_of_the_block")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    CheckResult result = check(R"(
        --!strict
        local function f(x: string?, t: { string? }): string
            return "" if not x
            local s: string = x

            for _, v in t do
                continue if not v
                local u: string = v
            end

            return s
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

// Luwu try expressions: an error can leave a `try` before or after any assignment in it, so the code after the `try` sees
// the type a variable had before it and every type it was given inside
TEST_CASE_FIXTURE(BuiltinsFixture, "assignments_in_a_try_join_the_type_before_it")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuDoExpr, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    // `v` is what each program reads after its `try`
    struct Case
    {
        const char* source;
        const char* type;
    };
    const Case cases[] = {
        // one assignment, which may not have run
        {R"(
local v: number? = nil
const _ = try do
    v = risky(2)
    give risky(2)
)",
         "number?"},

        // two assignments of different types
        {R"(
local v: string | number | boolean = true
const _ = try do
    v = risky(1)
    v = tostring(risky(2))
    give risky(3)
)",
         "boolean | number | string"},

        // an assignment on a path that raises
        {R"(
local v: number | string = "start"
const _ = try do
    if risky(1) == 1 then
        v = 5
        error("no")
    end
    give risky(2)
)",
         "number | string"},

        // what a test in the block proved doesn't hold after it
        {R"(
local v: number? = if risky(1) == 1 then 1 else nil
const _ = try do
    assert(v)
    give v + risky(1)
)",
         "number?"},

        // a block that never gives
        {R"(
local v: number? = nil
for i = 1, 3 do
    const _ = try do
        v = risky(i)
        continue if i == 1
        break
end
)",
         "number?"},

        // a `try` in a `try`
        {R"(
local v: number | string | nil = nil
const _ = try do
    const _ = try do
        v = risky(1)
        give risky(1)
    v = "done"
    give risky(1)
)",
         "(number | string)?"},

        // a function in the block runs when it's called
        {R"(
local v: number? = nil
v = 1
const f = try do
    give function()
        local v = "inner"
        v = "other"
        return v
    end
)",
         "number"},

        // no assignment: the type stays narrowed
        {R"(
local v: number? = nil
v = 1
const _ = try risky(v)
)",
         "number"},
    };

    for (const Case& c : cases)
    {
        INFO(c.source);
        CheckResult result =
            check(std::string("--!strict\nlocal function risky(n: number): number\n    return n\nend\n") + c.source + "local after = v\n");
        LUAU_REQUIRE_NO_ERRORS(result);
        CHECK_EQ(toString(requireType("after")), c.type);
    }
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
TEST_CASE_FIXTURE(BuiltinsFixture, "typing_do_expressions")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    checkTypewriting(*this, kTypewriterBefore, "local a = do give 5", kTypewriterAfter);
    checkTypewriting(
        *this,
        kTypewriterBefore,
        "local a = do\n    local n = maybe()\n    if n then\n        give n * 2\n    end\n    give 0",
        kTypewriterAfter
    );
    checkTypewriting(
        *this,
        kTypewriterBefore,
        "local function f(): number?\n    local n = maybe() or do\n        print(\"none\")\n        return nil\n    return n + 1\nend",
        kTypewriterAfter
    );
    checkTypewriting(*this, kTypewriterBefore, "local a = do\n    local n = maybe() or give 0\n    give n * 2", kTypewriterAfter);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "typing_or_leave")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    checkTypewriting(*this, kTypewriterBefore, "local function f(): number?\n    local n = maybe() or return nil\n    return n + 1\nend", kTypewriterAfter);
    checkTypewriting(*this, kTypewriterBefore, "local function f(): number\n    local n = maybe()\n    n or return 0\n    return n\nend", kTypewriterAfter);
    checkTypewriting(*this, kTypewriterBefore, "local function f(): number?\n    local n = maybe() or (return nil)\n    return n + 1\nend", kTypewriterAfter);
    checkTypewriting(*this, kTypewriterBefore, "local function f(): number?\n    local n = if maybe() then 1 else return nil\n    return n\nend", kTypewriterAfter);
    checkTypewriting(*this, kTypewriterBefore, "for _, v in nums do\n    local n = maybe() or continue\n    print(v + n)\nend", kTypewriterAfter);
    checkTypewriting(*this, kTypewriterBefore, "for _, v in nums do\n    #nums >= v or continue\n    print(v)\nend", kTypewriterAfter);
    checkTypewriting(*this, kTypewriterBefore, "for _, v in nums do\n    v > 2 or v == 1 and continue\n    print(v)\nend", kTypewriterAfter);
    // UnflippedGuard and AmbiguousContinuation: nothing to report while a correct guard is typed
    checkTypewriting(
        *this,
        kTypewriterBefore,
        "for _, v in nums do\n    local n = maybe()\n    n ~= nil or continue\n    print(v + n)\nend",
        kTypewriterAfter
    );
    checkTypewriting(*this, kTypewriterBefore, "for _, v in nums do\n    local n = v;\n    -n < 0 or break\nend", kTypewriterAfter);
    checkTypewriting(*this, kTypewriterBefore, "for _, v in nums do\n    local n = maybe()\n    n and continue or break\nend", kTypewriterAfter);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "typing_guards")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    checkTypewriting(*this, kTypewriterBefore, "local function f(): number\n    local n = maybe()\n    return 0 if not n\n    return n\nend", kTypewriterAfter);
    checkTypewriting(*this, kTypewriterBefore, "local function f()\n    return if #nums > 3\n    print(1)\nend", kTypewriterAfter);
    checkTypewriting(*this, kTypewriterBefore, "for _, v in nums do\n    continue if #nums < v\n    print(v)\nend", kTypewriterAfter);
    checkTypewriting(*this, kTypewriterBefore, "for _, v in nums do\n    continue if v <= 2 and v == 1\n    print(v)\nend", kTypewriterAfter);
    // UnflippedGuard: nothing to report while a correct guard is typed
    checkTypewriting(
        *this,
        kTypewriterBefore,
        "for _, v in nums do\n    local n = maybe()\n    continue if n == nil\n    print(v + n)\nend",
        kTypewriterAfter
    );
    checkTypewriting(*this, kTypewriterBefore, "for _, v in nums do\n    local n = maybe()\n    continue if n\n    break\nend", kTypewriterAfter);
}

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): a `do` can assign wherever it sits, and later code reads that
TEST_CASE_FIXTURE(BuiltinsFixture, "a_do_expression_assigns_in_a_condition_or_beside_and_or_or")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    CheckResult result = check(R"(
        --!strict
        local ready: boolean = true
        local a: number | string = 1
        local x = if do a = "a" give true then 1 else 2
        local b: number | string = 1
        local y = ready and do b = "b" give true
        local c: number | string = 1
        local z = ready or do c = "c" give true
        local seen_a: nil = a
        local seen_b: nil = b
        local seen_c: nil = c
    )");

    // `a` was always assigned, and `b` and `c` only when the right side ran
    LUAU_REQUIRE_ERROR_COUNT(3, result);
    const char* const expected[] = {"string", "number | string", "number | string"};

    for (size_t i = 0; i < 3; ++i)
    {
        const TypeMismatch* mismatch = get<TypeMismatch>(result.errors[i]);
        REQUIRE(mismatch);
        CHECK_EQ(expected[i], toString(mismatch->givenType));
    }
}

TEST_SUITE_END();
