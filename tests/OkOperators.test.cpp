// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
// Luwu ok operators: `a ? b`, `x ?= v` and the `?.`, `?:` and `?[` chain steps
#include "Fixture.h"
#include "ParseFix.h"
#include "Typewriter.h"

#include "Luau/BytecodeBuilder.h"
#include "Luau/Compiler.h"
#include "Luau/PrettyPrinter.h"
#include "ScopedFlags.h"
#include "doctest.h"

using namespace Luau;

LUAU_FASTFLAG(LuauExportValueSyntax)
LUAU_FASTFLAG(LuwuTraits)
LUAU_FASTFLAG(DebugLuwuOkOperators)
LUAU_FASTFLAG(LuwuClasses)
LUAU_FASTFLAG(LuwuNonePrimitive)
LUAU_FASTFLAG(LuwuGenericNominals)
LUAU_FASTFLAG(LuwuDeclareStatements)
LUAU_FASTFLAG(DebugLuwuBuiltinClasses)
LUAU_FASTFLAG(DebugLuwuTryExpressions)
LUAU_FASTFLAG(DebugLuwuNestedDeclarations)
LUAU_FASTFLAG(LuwuDoExpr)
LUAU_FASTFLAG(DebugLuwuMatchExpressions)
LUAU_FASTINT(LuauRecursionLimit)

TEST_SUITE_BEGIN("OkOperators");

static AstExpr* localValue(AstStatBlock* block, size_t index)
{
    if (index >= block->body.size)
        return nullptr;

    AstStatLocal* local = block->body.data[index]->as<AstStatLocal>();
    if (!local || local->values.size != 1)
        return nullptr;

    return local->values.data[0];
}

TEST_CASE_FIXTURE(Fixture, "a_chain_wraps_its_steps")
{
    ScopedFastFlag sff{FFlag::DebugLuwuOkOperators, true};

    AstStatBlock* block = parse(R"(
        local a = x?.y.z
        local b = x?:m()?[k]
        local c = (x?.y).z
    )");
    REQUIRE(block);
    REQUIRE_EQ(block->body.size, 3);

    // `x?.y.z` is one chain: the step tests `x`, and `.y.z` is skipped when it fails
    AstExprOkChain* a = localValue(block, 0)->as<AstExprOkChain>();
    REQUIRE(a);
    AstExprIndexName* z = a->expr->as<AstExprIndexName>();
    REQUIRE(z);
    AstExprIndexName* y = z->expr->as<AstExprIndexName>();
    REQUIRE(y);
    CHECK(y->expr->is<AstExprOkStep>());

    AstExprOkChain* b = localValue(block, 1)->as<AstExprOkChain>();
    REQUIRE(b);
    AstExprIndexExpr* index = b->expr->as<AstExprIndexExpr>();
    REQUIRE(index);
    AstExprOkStep* afterCall = index->expr->as<AstExprOkStep>();
    REQUIRE(afterCall);
    CHECK(afterCall->expr->is<AstExprCall>());

    // parentheses end the chain
    AstExprIndexName* c = localValue(block, 2)->as<AstExprIndexName>();
    REQUIRE(c);
    AstExprGroup* group = c->expr->as<AstExprGroup>();
    REQUIRE(group);
    CHECK(group->expr->is<AstExprOkChain>());
}

TEST_CASE_FIXTURE(Fixture, "coalescing_binds_looser_than_or_and_groups_to_the_right")
{
    ScopedFastFlag sff{FFlag::DebugLuwuOkOperators, true};

    AstStatBlock* block = parse(R"(
        local a = x or y ? z
        local b = x ? y ? z
        local c = x ? 0.5
        local d = -x ? 1
    )");
    REQUIRE(block);

    AstExprOkCoalesce* a = localValue(block, 0)->as<AstExprOkCoalesce>();
    REQUIRE(a);
    CHECK(a->left->is<AstExprBinary>());

    AstExprOkCoalesce* b = localValue(block, 1)->as<AstExprOkCoalesce>();
    REQUIRE(b);
    CHECK(b->left->is<AstExprGlobal>());
    CHECK(b->right->is<AstExprOkCoalesce>());

    AstExprOkCoalesce* c = localValue(block, 2)->as<AstExprOkCoalesce>();
    REQUIRE(c);
    CHECK(c->right->is<AstExprConstantNumber>());

    AstExprOkCoalesce* d = localValue(block, 3)->as<AstExprOkCoalesce>();
    REQUIRE(d);
    CHECK(d->left->is<AstExprUnary>());
}

// Luwu ok operators: written against its value, `x?` is the ok test or a chain step; with a space before it, the fallback
TEST_CASE_FIXTURE(Fixture, "spacing_decides_what_a_question_mark_is")
{
    ScopedFastFlag sff{FFlag::DebugLuwuOkOperators, true};

    AstStatBlock* block = parse(R"(
        local a = x?
        local b = not x? and y?
        local c = t?.a?
        local d = x ? y
        x?= 1
    )");
    REQUIRE(block);

    CHECK(localValue(block, 0)->is<AstExprOkTest>());

    AstExprBinary* b = localValue(block, 1)->as<AstExprBinary>();
    REQUIRE(b);
    AstExprUnary* notX = b->left->as<AstExprUnary>();
    REQUIRE(notX);
    CHECK(notX->expr->is<AstExprOkTest>());
    CHECK(b->right->is<AstExprOkTest>());

    // the test is of the whole chain before it
    AstExprOkTest* c = localValue(block, 2)->as<AstExprOkTest>();
    REQUIRE(c);
    CHECK(c->expr->is<AstExprOkChain>());

    CHECK(localValue(block, 3)->is<AstExprOkCoalesce>());
}

TEST_CASE_FIXTURE(Fixture, "a_question_mark_spaced_on_one_side_is_an_error")
{
    ScopedFastFlag sff{FFlag::DebugLuwuOkOperators, true};

    matchParseError("local a = x?y", "Put spaces around '?' to give a fallback: 'x ? y'");
    matchParseError("local a = x ?y", "Put a space after '?' to give a fallback: 'x ? y'");
    matchParseError("local a = x ?.5", "Put a space after '?' to give a fallback: 'x ? y'");
    matchParseError("local a = x? .y", "Remove the space after '?': a chain step is written 'x?.'");
    matchParseError("local a = x ?.y", "Remove the space before '?': a chain step is written 'x?.'");
    matchParseError("local a = x ? .y", "Remove the spaces around '?': a chain step is written 'x?.'");
    matchParseError("local a = x ? [1]", "Remove the spaces around '?': a chain step is written 'x?['");
}

TEST_CASE("ok_operator_spacing_fixes")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag luwuOkOperators{FFlag::DebugLuwuOkOperators, true};

    checkParseFix("Replace '? .' with '?.'", "local x = a? .b", "local x = a?.b");
    checkParseFix("Fix the spaces around '?'", "local x = a?b", "local x = a ? b");
    checkParseFix("Fix the spaces around '?'", "local x = a ?b", "local x = a ? b");
    checkParseFix("Fix the spaces around '?.'", "local x = a ?.b", "local x = a?.b");
    checkParseFix("Replace '? .' with '?.'", "local x = a ? .b", "local x = a?.b");
}

TEST_CASE("ok_match_and_else_fixes")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag luwuMatchExpressions{FFlag::DebugLuwuMatchExpressions, true};
    ScopedFastFlag luwuOkOperators{FFlag::DebugLuwuOkOperators, true};

    checkParseFix("Fix the spaces around '?'", "local x = a? case is Err then 1 else 2", "local x = a ? case is Err then 1 else 2");
    checkParseFix("Remove 'else'", "local x = a ? else 5", "local x = a ? 5");
}

TEST_CASE("private_ok_field_fix")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag luwuTraits{FFlag::LuwuTraits, true};
    ScopedFastFlag luwuOkOperators{FFlag::DebugLuwuOkOperators, true};

    checkParseFix(
        "Replace 'public' with 'private'",
        R"(
        class A
            public const __ok = false
        end
    )",
        R"(
        class A
            private const __ok = false
        end
    )"
    );
}

TEST_CASE_FIXTURE(Fixture, "ok_assignments_and_chain_calls_are_statements")
{
    ScopedFastFlag sff{FFlag::DebugLuwuOkOperators, true};

    AstStatBlock* block = parse(R"(
        x ?= 1
        t[k] ?= 2
        file?:close()
    )");
    REQUIRE(block);
    REQUIRE_EQ(block->body.size, 3);

    AstStatOkAssign* assign = block->body.data[1]->as<AstStatOkAssign>();
    REQUIRE(assign);
    CHECK(assign->var->is<AstExprIndexExpr>());
    // the read of the old value is a separate node over the same children
    AstExprIndexExpr* read = assign->read->as<AstExprIndexExpr>();
    REQUIRE(read);
    CHECK(read != assign->var);
    CHECK(read->index == assign->var->as<AstExprIndexExpr>()->index);

    AstStatExpr* call = block->body.data[2]->as<AstStatExpr>();
    REQUIRE(call);
    CHECK(call->expr->is<AstExprOkChain>());
}

// Luwu ok operators: each `?` in a run counts towards the recursion limit, so a long run is an error instead of a stack
// overflow
TEST_CASE_FIXTURE(Fixture, "a_long_run_of_coalescing_reaches_the_recursion_limit")
{
    ScopedFastFlag sff{FFlag::DebugLuwuOkOperators, true};
    ScopedFastInt sfis{FInt::LuauRecursionLimit, 10};

    matchParseErrorPrefix("local a = x ? x ? x ? x ? x ? x ? x ? x ? x ? x ? x ? x", "Exceeded allowed recursion depth;");
}

// Luwu ok operators: `?=` is two tokens, so an optional type before `=` still parses as one
TEST_CASE_FIXTURE(Fixture, "an_optional_type_before_an_equals_sign_stays_a_type")
{
    ScopedFastFlag sff{FFlag::DebugLuwuOkOperators, true};

    ParseResult result = tryParse("local x: number?= 5\ntype T = number?|string\n");
    CHECK(result.errors.empty());
}

TEST_CASE_FIXTURE(Fixture, "a_chain_can_not_be_assigned_to")
{
    ScopedFastFlag sff{FFlag::DebugLuwuOkOperators, true};

    ParseResult result = tryParse("x?.y = 1\nx?.y ?= 1\n");
    CHECK_EQ(result.errors.size(), 2);
}

// Luwu ok operators: a statement that starts with a call takes the `?` after it like one that starts with a name, so the
// `?` doesn't start a statement of its own
TEST_CASE_FIXTURE(Fixture, "a_call_statement_takes_the_question_mark_after_it")
{
    ScopedFastFlag sff{FFlag::DebugLuwuOkOperators, true};

    for (const char* source : {"x ? 1\nprint(2)", "f() ? 1\nprint(2)", "t:m() ? 1\nprint(2)"})
    {
        INFO(source);
        ParseResult result = tryParse(source);
        REQUIRE_EQ(result.errors.size(), 1);
        CHECK_EQ(result.errors[0].getMessage(), "Incomplete statement: expected assignment or a function call");
        CHECK_EQ(result.errors[0].getLocation().begin, Position(0, 0));
        REQUIRE_EQ(result.root->body.size, 2);
    }
}

TEST_CASE_FIXTURE(Fixture, "ok_operators_are_gated_and_luwu_only")
{
    {
        ScopedFastFlag sff{FFlag::DebugLuwuOkOperators, false};
        matchParseError("local a = x ? 1", "attempt to use disabled Luwu feature '?' operators; enable via FFlag 'DebugLuwuOkOperators'");
    }

    ScopedFastFlag sff{FFlag::DebugLuwuOkOperators, true};

    ParseOptions luau;
    luau.language = Language::Luau;
    ParseResult result = tryParse("local a = x?.y", luau);
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.errors[0].getMessage(), "attempt to use a Luwu-only feature in a Luau module: '?' operators");
}

// Luwu ok operators: the right side of `?` takes the leave forms `or` takes, and `case` or `when` arms start a match on
// a value that isn't ok
TEST_CASE_FIXTURE(Fixture, "ok_guards_and_arms_parse")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuOkOperators, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::DebugLuwuMatchExpressions, true},
    };

    ParseResult result = tryParse(R"(
        local function f(x, r)
            local a = x ? return 1
            x ? return
            ;
            x ? (return 1, 2)
            local b = r ? case e then e
            local c = r ?
                case e is nil then 1
                case other then 2
            local d = x ? when true then 1 else 2
            for _ = 1, 2 do
                local n = x ? continue
                local m = x ? break
            end
        end
    )");
    REQUIRE(result.errors.empty());

    AstStatLocalFunction* local = result.root->body.data[0]->as<AstStatLocalFunction>();
    REQUIRE(local);
    AstStatBlock* body = local->func->body;
    REQUIRE(body->body.size >= 6);

    AstExprOkCoalesce* guard = localValue(body, 0) ? localValue(body, 0)->as<AstExprOkCoalesce>() : nullptr;
    REQUIRE(guard);
    CHECK(asOkLeave(guard));

    AstStatExpr* statement = body->body.data[1]->as<AstStatExpr>();
    REQUIRE(statement);
    CHECK(asOkLeave(statement->expr));

    for (size_t i : {3, 4, 5})
    {
        AstExpr* value = localValue(body, i);
        AstExprMatch* match = value ? value->as<AstExprMatch>() : nullptr;
        REQUIRE(match);
        CHECK(match->okPosition);
        CHECK(match->subject.declaration);
    }
}

// Luwu ok operators: a `?` inside brackets in a `match` subject takes the `case` arms before the bracket closes, and a
// statement that starts with a call takes a leave form like one that starts with a name
TEST_CASE_FIXTURE(Fixture, "ok_arms_in_brackets_and_leave_forms_after_calls_parse")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuOkOperators, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::DebugLuwuMatchExpressions, true},
    };

    ParseResult result = tryParse(R"(
        local function f(t)
            local r = match ((nil) ? case e then 1) case is number then 2 else 3
            local s = match g(t ? case e then 1) case is number then 2 else 3
            for _ = 1, 2 do
                f() ? break
                t:m() ? continue
            end
            f() ? return 1
        end
    )");
    REQUIRE(result.errors.empty());

    AstStatLocalFunction* local = result.root->body.data[0]->as<AstStatLocalFunction>();
    REQUIRE(local);
    AstStatBlock* body = local->func->body;
    REQUIRE_EQ(body->body.size, 4);

    AstExprMatch* outer = localValue(body, 0) ? localValue(body, 0)->as<AstExprMatch>() : nullptr;
    REQUIRE(outer);
    CHECK(!outer->okPosition);

    AstStatExpr* leave = body->body.data[3]->as<AstStatExpr>();
    REQUIRE(leave);
    CHECK(asOkLeave(leave->expr));
}

TEST_CASE_FIXTURE(Fixture, "ok_coalescing_takes_no_else")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuOkOperators, true},
        {FFlag::DebugLuwuMatchExpressions, true},
    };

    matchParseError("local a = x ? else 1", "Remove this 'else': 'x ? v' already gives v when x isn't ok");
    matchParseError("local a = x?\n    case e then e", "Put a space before '?' to match on a value that isn't ok: 'x ? case ...'");
}

// Luwu ok operators: `x ? case bad then v` that never uses `bad` is `x ? v`, and for a Result, `x:ok() ? v` unwraps the Ok
TEST_CASE_FIXTURE(BuiltinsFixture, "an_unused_ok_arm_binding_suggests_the_fallback")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuOkOperators, true},
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    LintResult result = lint(R"(
        local function f(x: number?, r: Result<number, string>)
            local a = x ? case bad then 0
            local b = r ? case bad then 0
            local c = x ? case used then used
            return a, b, c
        end
        return f
    )");

    std::vector<LintWarning> found;
    for (const LintWarning& warning : result.warnings)
    {
        if (warning.code == LintWarning::Code_LocalUnused)
            found.push_back(warning);
    }

    REQUIRE_EQ(found.size(), 2);
    CHECK_EQ(found[0].text, "Write 'x ? 0': the arm never uses 'bad'");
    CHECK_EQ(found[1].location.begin.line, 3);
    CHECK(found[1].text.find("use 'r:ok() ? 0' to get its value") != std::string::npos);
}

TEST_CASE("prettyPrint_ok_operators")
{
    ScopedFastFlag sff{FFlag::DebugLuwuOkOperators, true};

    std::string code = R"(
        local a = x?.y?:m()?[k]
        local b = x  ?  y ? z
        x ?= 1
        t.k  ?=  2
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    ScopedFastFlag sffs[] = {
        {FFlag::LuwuDoExpr, true},
        {FFlag::DebugLuwuMatchExpressions, true},
    };

    std::string guards = R"(
        local function f(x)
            local a = x ? return 1
            x ? (return 1, 2)
            return x ?
                case e then e
        end
    )";
    CHECK_EQ(guards, prettyPrint(guards, {}, true).code);
}

static std::string compileOkFunction(const char* source)
{
    BytecodeBuilder bcb;
    bcb.setDumpFlags(BytecodeBuilder::Dump_Code);

    CompileOptions options;
    options.optimizationLevel = 1;
    compileOrThrow(bcb, source, options);

    return bcb.dumpFunction(0);
}

// Luwu ok operators: a failed step jumps to the chain's end, moving the value it tested only when it isn't already in
// the target
TEST_CASE("OkOperatorsCompileToOkTestJumps")
{
    ScopedFastFlag sff{FFlag::DebugLuwuOkOperators, true};

    CHECK_EQ(
        "\n" + compileOkFunction(R"(
local function f(x, t)
    local a = x?.y.z
    local b = x ? t
    t.k ?= 5
    return a, b
end
)"),
        R"(
MOVE R2 R0
OKTEST R3 R2
JUMPIFNOT R3 L0
GETTABLEKS R2 R2 K0 ['y']
GETTABLEKS R2 R2 K1 ['z']
L0: MOVE R3 R0
OKTEST R4 R3
JUMPIF R4 L1
MOVE R3 R1
L1: GETTABLEKS R4 R1 K2 ['k']
OKTEST R5 R4
JUMPIF R5 L2
LOADN R4 5
SETTABLEKS R4 R1 K2 ['k']
L2: RETURN R2 2
)"
    );

    // a chain into a temporary tests the value where the chain ends up
    CHECK_EQ(
        "\n" + compileOkFunction(R"(
local function f(t)
    return t.a?.b
end
)"),
        R"(
GETTABLEKS R1 R0 K0 ['a']
OKTEST R2 R1
JUMPIFNOT R2 L0
GETTABLEKS R1 R1 K1 ['b']
L0: RETURN R1 1
)"
    );

    // a step whose value isn't in the chain's target moves it there
    CHECK_EQ(
        "\n" + compileOkFunction(R"(
local function f(t, u)
    u = t.a?.b
    return u
end
)"),
        R"(
GETTABLEKS R2 R0 K0 ['a']
OKTEST R3 R2
JUMPIFNOT R3 L0
GETTABLEKS R1 R2 K1 ['b']
RETURN R1 1
L0: MOVE R1 R2
RETURN R1 1
)"
    );

    // no constant has an `__ok`, so only nil isn't ok
    CHECK_EQ(
        "\n" + compileOkFunction(R"(
local function f()
    return 1 ? g(), nil ? 2
end
)"),
        R"(
LOADN R0 1
LOADN R1 2
RETURN R0 2
)"
    );
}

TEST_CASE_FIXTURE(BuiltinsFixture, "ok_operators_narrow_away_nil_and_none")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::DebugLuwuOkOperators, true},
    };

    CheckResult result = check(R"(
        --!strict
        type Inner = { b: number }
        local function f(t: { a: Inner? }?, n: number?, s: string?)
            local chained = t?.a?.b
            local defaulted: number = n ? 5
            local upper = s?:upper()
            return chained, defaulted, upper
        end
        local chained, defaulted, upper = f(nil, nil, nil)
        local wrong: string = (nil :: number?) ? 5
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 10);
    CHECK_EQ(toString(requireType("chained")), "number?");
    CHECK_EQ(toString(requireType("defaulted")), "number");
    CHECK_EQ(toString(requireType("upper")), "string?");
}

// Luwu ok operators: an `Err`'s `__ok` is `false`, so `?` lets only the `Ok` through and a chain gives the `Err` back.
// A `__ok` that's a function or a `boolean` narrows neither way.
TEST_CASE_FIXTURE(BuiltinsFixture, "ok_operators_narrow_away_values_whose_ok_is_false")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::DebugLuwuOkOperators, true},
    };

    CheckResult result = check(R"(
        --!strict
        class Maybe
            private function __ok(self): boolean
                return true
            end
        end
        local function f(r: Result<number, string>, m: Maybe)
            local coalesced = r ? 0
            local chained = r?.value
            local kept = m ? 0
            return coalesced, chained, kept
        end
        local coalesced, chained, kept = f(Ok(1), Maybe())
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("coalesced")), "Ok<number> | number");
    CHECK_EQ(toString(requireType("chained")), "Err<string> | number");
    CHECK_EQ(toString(requireType("kept")), "Maybe | number");
}

// Luwu ok operators: `Error` has a `private final __ok = false`. Every error narrows away like `Error.NotFound` does.
TEST_CASE_FIXTURE(BuiltinsFixture, "classes_that_implement_error_are_not_ok")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::DebugLuwuOkOperators, true},
    };

    CheckResult result = check(R"(
        --!strict
        class ParseError(const text: string) implements Error
            blame = Error.Blame.Failure
        end
        trait Coded needs Error
            code = 7
        end
        class CodedError implements Error, Coded
            blame = Error.Blame.Failure
        end
        class FatalError implements Error, Error.Uncatchable("Restart the server")
            blame = Error.Blame.Failure
        end

        local function fallbacks(
            missing: string | Error.NotFound<string>,
            parse: string | ParseError,
            anyError: string | Error,
            coded: string | CodedError,
            trait: string | Coded,
            fatal: string | FatalError
        )
            return missing ? 0, parse ? 0, anyError ? 0, coded ? 0, trait ? 0, fatal ? 0
        end
        local function numbers(a: string | Error.Fractional<number>, b: string | Error.NaN<number>, c: string | Error.Infinite<number>, d: string | Error.Negative<number>)
            return a ? 0, b ? 0, c ? 0, d ? 0
        end
        local function alone(err: ParseError, any: Error)
            return err ? 0, any ? 0
        end

        local function tested(parse: string | ParseError, anyError: string | Error)
            if parse? then
                local text: string = parse
            else
                local err: ParseError = parse
            end
            if not anyError? then
                local err: Error = anyError
                return
            end
            local text: string = anyError
        end
        local function chained(parse: string | ParseError)
            return parse?:upper()
        end
        local function assigned(parse: string | ParseError)
            parse ?= "default"
            local text: string = parse
        end
        local classValue = ParseError ? 0
        local missing, parse, anyError, coded, trait, fatal = fallbacks("", "", "", "", "", "")
        local fractional, nan, infinite, negative = numbers("", "", "", "")
        local err, any = alone(ParseError("x"), ParseError("x"))
        local upper = chained("")
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    for (const char* name : {"missing", "parse", "anyError", "coded", "trait", "fatal", "fractional", "nan", "infinite", "negative"})
    {
        CAPTURE(name);
        CHECK_EQ(toString(requireType(name)), "number | string");
    }
    CHECK_EQ(toString(requireType("err")), "number");
    CHECK_EQ(toString(requireType("any")), "number");
    CHECK_EQ(toString(requireType("upper")), "ParseError | string");
    CHECK_NE(toString(requireType("classValue")), "number");
}

// Luwu ok operators: the `__ok` of `Error` is final. Each error is reported on `implements Error` and on the member, and
// nowhere else.
TEST_CASE_FIXTURE(BuiltinsFixture, "a_class_that_implements_error_cant_declare_ok")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::DebugLuwuOkOperators, true},
    };

    const std::string final = "'__ok' is final in trait 'Error' and can't be overridden";
    const char* members[] = {
        "private __ok = false",
        "private const __ok = false",
        "private __ok: boolean",
        "private shared __ok = false",
        "private static __ok = false",
        "private function __ok(self): boolean return true end",
        "private static function __ok(): boolean return true end",
    };
    for (const char* member : members)
    {
        CAPTURE(member);
        CheckResult result = check(
            "class Bad implements Error\n"
            "    public blame = Error.Blame.Failure\n    " +
            std::string(member) + "\nend"
        );

        LUAU_REQUIRE_ERROR_COUNT(2, result);
        CHECK_EQ(toString(result.errors[0]), final);
        CHECK_EQ(toString(result.errors[1]), final);
        CHECK_EQ(result.errors[0].location.begin.line, 0);
        CHECK_EQ(result.errors[1].location.begin.line, 2);
    }

    CheckResult parameter = check("class Bad(private __ok: boolean) implements Error\n    public blame = Error.Blame.Failure\nend");
    LUAU_REQUIRE_ERROR_COUNT(2, parameter);
    CHECK_EQ(toString(parameter.errors[0]), final);
    CHECK_EQ(toString(parameter.errors[1]), final);

    // A trait that needs `Error` is reported where it declares `__ok`, and an unrelated one where the class implements both
    CheckResult needs = check(R"(
        trait Extra needs Error
            private function __ok(self): boolean
                return true
            end
        end
    )");
    LUAU_REQUIRE_ERROR_COUNT(1, needs);
    CHECK_EQ(toString(needs.errors[0]), final);
    CHECK_EQ(needs.errors[0].location.begin.line, 2);

    CheckResult unrelated = check(R"(
        trait Other
            private __ok = true
        end
        class Bad implements Error, Other
            blame = Error.Blame.Failure
        end
    )");
    LUAU_REQUIRE_ERROR_COUNT(1, unrelated);
    CHECK_EQ(toString(unrelated.errors[0]), final);
    CHECK_EQ(unrelated.errors[0].location.begin.line, 4);
}

// Luwu ok operators: `x?` is a boolean that narrows x like a truthiness test: to the ok part when it's true, and to the
// part that isn't ok when it's false
TEST_CASE_FIXTURE(BuiltinsFixture, "the_ok_test_narrows_both_ways")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::DebugLuwuOkOperators, true},
    };

    CheckResult result = check(R"(
        --!strict
        local function f(x: number?, r: Result<number, string>)
            local ok = x?
            if x? then
                local sure: number = x
            else
                local empty: nil = x
            end
            if not r? then
                local failed: Err<string> = r
                return
            end
            local value: number = r.value
            print(ok)
        end
        local ok = (nil :: number?)?
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("ok")), "boolean");
}

// Luwu ok operators: after `x ? return`, x is ok, and the arms of `x ? case ...` see only the part of x that isn't
TEST_CASE_FIXTURE(BuiltinsFixture, "ok_guards_narrow_and_arms_see_what_isnt_ok")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuOkOperators, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    CheckResult result = check(R"(
        --!strict
        local function guarded(x: number?, r: Result<number, string>)
            x ? (return)
            local sure: number = x
            r ? (return)
            local value: number = r.value
            print(sure, value)
        end
        local function arms(r: Result<number, string>)
            local failed = r ? case e then e
            return failed
        end
        local failed = arms(Ok(1))
        local function wrong(x: number?): number
            local v = x ? return "no"
            return v
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 15);
    std::string failed = toString(requireType("failed"));
    CHECK(failed.find("Ok<number>") != std::string::npos);
    CHECK(failed.find("Err<string>") != std::string::npos);
}

// Luwu ok operators: an ok value skips the arms of `x ? case ...` and is the match's value, so a return type that only
// fits the arms is an error
TEST_CASE_FIXTURE(BuiltinsFixture, "an_ok_match_value_includes_the_ok_part")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuOkOperators, true},
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    CheckResult result = check(R"(
        --!strict
        local function describe(r: Result<number, string>): string
            return r ? case _failed then "failed"
        end
        local function unwrapped(r: Result<number, string>): number | string
            return r:ok() ? case _failed then "failed"
        end
        return describe, unwrapped
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 3);
    CHECK(get<TypeMismatch>(result.errors[0]));
}

// Luwu ok operators: after `x ?= v`, x is its old value's ok part or v, and v is checked like `x = v`
TEST_CASE_FIXTURE(BuiltinsFixture, "ok_assignment_narrows_its_target")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::DebugLuwuOkOperators, true},
    };

    CheckResult result = check(R"(
        --!strict
        local count: number? = nil
        count ?= 0
        local sure: number = count
        local cache
        cache ?= {}
        local wrong: number? = nil
        wrong ?= "text"
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 8);
}

TEST_CASE_FIXTURE(Fixture, "ok_assignment_initializes_a_local")
{
    ScopedFastFlag sff{FFlag::DebugLuwuOkOperators, true};

    LintResult result = lint(R"(
        local cache
        cache ?= {}
        print(cache)
    )");

    CHECK(result.warnings.empty());
}

// Luwu ok operators with Export Values: a local cannot be assigned with `?=` above the `export function` that fills it
TEST_CASE_FIXTURE(Fixture, "ok_assignment_counts_as_an_assignment_before_an_export")
{
    ScopedFastFlag sffs[] = {{FFlag::DebugLuwuOkOperators, true}, {FFlag::LuauExportValueSyntax, true}};

    ParseResult result = tryParse(R"(
        local x
        x ?= nil
        export function x()
        end
    )");
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.errors[0].getLocation().begin.line, 2);
}

// Luwu ok operators: a condition that is only a `try` gets the `?` it's missing, or has the one inside the `try` moved out
TEST_CASE_FIXTURE(BuiltinsFixture, "try_conditions_need_an_ok_test")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::DebugLuwuOkOperators, true},
    };

    struct Case
    {
        const char* source;
        // what the message suggests, or null when the condition isn't reported
        const char* suggested;
        // the message says why the condition is wrong too
        bool explained = false;
    };
    const Case cases[] = {
        {"if try foo() then end", "if (try foo())? then", true},
        {"if (try foo()) then end", "if (try foo())? then", true},
        {"if not try foo() then end", "if not (try foo())? then", true},
        {"if x then elseif try foo() then end", "elseif (try foo())? then", true},
        {"while try foo() do end", "while (try foo())? do", true},
        {"repeat until try foo()", "until (try foo())?", true},
        {"local y = if try foo() then 1 else 2", "if (try foo())? then", true},
        {"local y = if x then 1 elseif try foo() then 2 else 3", "elseif (try foo())? then", true},
        {"if try foo() and x then end", "if (try foo())? and x then", true},
        {"if not try foo() or x == 'a' then end", "if not (try foo())? or x == \"a\" then", true},

        {"if try foo()? then end", "if (try foo())? then"},
        {"if (try foo()?) then end", "if (try foo())? then"},
        {"if not try foo()? then end", "if not (try foo())? then"},
        {"while try foo()? do end", "while (try foo())? do"},
        {"if try foo()? and x then end", "if (try foo())? and x then"},

        {"if (try foo())? then end", nullptr},
        {"if not (try foo())? then end", nullptr},
        {"if (try foo())? and x then end", nullptr},
        {"local y = try foo()?", nullptr},
        {"foo(try foo())", nullptr},
    };

    for (const Case& c : cases)
    {
        INFO(c.source);
        LintResult result = lint(std::string("local function foo(...: unknown): string\n    return 'a'\nend\nlocal x = foo()\n") + c.source);

        std::vector<std::string> found;
        for (const LintWarning& warning : result.warnings)
        {
            if (warning.code == LintWarning::Code_TryTruthiness)
                found.push_back(warning.text);
        }
        REQUIRE_EQ(found.size(), c.suggested ? 1 : 0);
        if (!c.suggested)
            continue;

        CHECK_NE(found[0].find("'" + std::string(c.suggested) + "'"), std::string::npos);
        CHECK_EQ(found[0].find("always") != std::string::npos, c.explained);
    }
}

// The lint reports these conditions without a suggestion because removing the `try` may be the right fix
TEST_CASE_FIXTURE(BuiltinsFixture, "try_conditions_without_a_call_get_no_suggestion")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuOkOperators, true},
    };

    for (const char* condition : {"try x", "try x?", "try foo() == x", "try not foo()"})
    {
        INFO(condition);
        LintResult result = lint(std::string("local function foo()\n    return 1\nend\nlocal x = foo()\nif ") + condition + " then end");

        const LintWarning* found = nullptr;
        for (const LintWarning& warning : result.warnings)
        {
            if (warning.code == LintWarning::Code_TryTruthiness)
                found = &warning;
        }
        REQUIRE(found);
        CHECK_NE(found->text.find("'" + std::string(condition) + "' is always truthy"), std::string::npos);
        CHECK_EQ(found->text.find("Did you mean"), std::string::npos);
    }
}

// `?` and chains give one value, so a call keeping only its first where the last value of a list would keep them all is
// DiscardedValues
TEST_CASE_FIXTURE(BuiltinsFixture, "coalescing_and_chains_truncate_calls_in_a_lint")
{
    ScopedFastFlag ok{FFlag::DebugLuwuOkOperators, true};

    LintResult result = lint(R"(
local function two(): (number, string)
    return 1, "a"
end
local t = { two = two }
local res: number? = nil
local function a() return res ? two() end
local function b() return res ? res ? two() end
local function c() return t?.two() end
local function d() return res ? (two()) end
local function e() return (t?.two())?.x end
local x = res ? two()
return a, b, c, d, e, x
)");

    std::vector<LintWarning> found;
    for (const LintWarning& warning : result.warnings)
        if (warning.code == LintWarning::Code_DiscardedValues)
            found.push_back(warning);

    // parentheses silence, an index uses one value anyway, and `x` takes one value
    REQUIRE_EQ(found.size(), 3);
    CHECK_EQ(
        found[0].text,
        "This call is truncated to its first value at runtime because '?' gives one value. If this is intentional, wrap 'two()' in "
        "parentheses to silence"
    );
    CHECK_EQ(found[1].location.begin.line, 7);
    CHECK(found[2].text.find("because a '?' chain gives one value") != std::string::npos);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "typing_ok_operators")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::DebugLuwuOkOperators, true},
    };
    const char* before = "local t: { a: { b: number }? }? = nil\nlocal n: number? = nil\nlocal s: string? = nil\n";
    const char* after = "\nlocal unrelated = 1\nprint(unrelated + 1)\n";

    checkTypewriting(*this, before, "local b = t?.a?.b", after);
    checkTypewriting(*this, before, "local v = n ? 1", after);
    checkTypewriting(*this, before, "n ?= 2", after);
    checkTypewriting(*this, before, "print(t?.a ? 3)", after);
    checkTypewriting(*this, before, "print(s?:upper())", after);
    checkTypewriting(*this, before, "local c = t?[\"a\"]?.b", after);
    checkTypewriting(*this, before, "local d = n? and t?", after);
    checkTypewriting(*this, before, "if n? then print(1) end", after);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "typing_ok_guards_and_arms")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::DebugLuwuOkOperators, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::DebugLuwuMatchExpressions, true},
    };
    const char* before = "local function f(n: number?)\n";
    const char* after = "\nlocal unrelated = 1\nprint(unrelated + 1)\nend\n";

    checkTypewriting(*this, before, "local v = n ? (return)", after);
    checkTypewriting(*this, before, "n ? (return)", after);
    checkTypewriting(*this, before, "local w = n ? case e then 1", after);
    checkTypewriting(*this, before, "local x = n ? when true then 1 else 2", after);
}

TEST_SUITE_END();
