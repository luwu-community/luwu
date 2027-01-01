// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
// Luwu try expressions (rfcs/control-flow/try-catch.md): the `catch` arms of a `try`, and `try const x = e then`
#include "Fixture.h"
#include "ParseFix.h"
#include "Typewriter.h"

#include "Luau/AstJsonEncoder.h"
#include "Luau/BytecodeBuilder.h"
#include "Luau/Compiler.h"
#include "Luau/PrettyPrinter.h"
#include "ScopedFlags.h"
#include "doctest.h"

using namespace Luau;

LUAU_FASTFLAG(LuauAllowGlobalDeclarationToBeCalledClass)
LUAU_FASTFLAG(LuauExportValueSyntax)
LUAU_FASTFLAG(LuauExportValueTypecheck)
LUAU_FASTFLAG(LuauSolverV2)
LUAU_FASTFLAG(LuwuClasses)
LUAU_FASTFLAG(LuwuDeclareStatements)
LUAU_FASTFLAG(LuwuDefaultArguments)
LUAU_FASTFLAG(LuwuDestructuring)
LUAU_FASTFLAG(LuwuDoExpr)
LUAU_FASTFLAG(LuwuGenericNominals)
LUAU_FASTFLAG(LuwuIfLocal)
LUAU_FASTFLAG(LuwuNonePrimitive)
LUAU_FASTFLAG(LuwuTableComprehensions)
LUAU_FASTFLAG(LuwuTraits)
LUAU_FASTFLAG(DebugLuwuBuiltinClasses)
LUAU_FASTFLAG(DebugLuwuMatchExpressions)
LUAU_FASTFLAG(DebugLuwuNestedDeclarations)
LUAU_FASTFLAG(DebugLuwuTryExpressions)

namespace
{

struct TryFlags
{
    ScopedFastFlag flags[15] = {
        {FFlag::LuauSolverV2, true},
        {FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuDefaultArguments, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::DebugLuwuTryExpressions, true},
    };
};

// The flags come first because the fixture reads them when it loads the builtin definitions
struct TryFixture : TryFlags, BuiltinsFixture
{
    std::vector<LintWarning> warnings(const std::string& source, LintWarning::Code code)
    {
        std::vector<LintWarning> result;
        for (const LintWarning& warning : lint(source).warnings)
        {
            if (warning.code == code)
                result.push_back(warning);
        }
        return result;
    }
};

const AstExprMatch* matchOf(AstStatBlock* block, size_t index)
{
    REQUIRE(index < block->body.size);
    AstStatLocal* local = block->body.data[index]->as<AstStatLocal>();
    REQUIRE(local);
    REQUIRE_EQ(local->values.size, 1);
    AstExprMatch* match = local->values.data[0]->as<AstExprMatch>();
    REQUIRE(match);
    return match;
}

std::string applyFix(const std::string& source, const LintWarning& warning, const std::string& title)
{
    for (const auto& fix : warning.fixes)
    {
        if (fix.title != title)
            continue;

        auto offsetOf = [&](Position position)
        {
            size_t offset = 0;
            for (unsigned int line = 0; line < position.line; line++)
                offset = source.find('\n', offset) + 1;
            return offset + position.column;
        };

        // the edits are in source order, so the last goes first to keep the earlier offsets right
        std::string result = source;
        for (size_t i = fix.edits.size(); i > 0; --i)
        {
            const LintWarning::Edit& edit = fix.edits[i - 1];
            size_t begin = offsetOf(edit.range.begin);
            result.replace(begin, offsetOf(edit.range.end) - begin, edit.replacement);
        }
        return result;
    }
    return "no fix has this title";
}

const char* const kRead = R"(--!strict
local function read(path: string): number ! string | Error.NotFound<string>
    if #path == 0 then
        error(Error.NotFound(path))
    end
    error("closed")
end
)";

const char* const kAfter = R"(
local unrelated = 1
print(unrelated + 1)
)";

} // namespace

TEST_SUITE_BEGIN("TryCatch");

TEST_CASE_FIXTURE(TryFixture, "a_builtin_type_in_a_catch_arm_needs_is")
{
    auto errorsOf = [&](const std::string& arm)
    {
        return tryParse("local a = try f()\n    " + arm + " then 1\n    catch is boolean then 2\n").errors;
    };

    std::vector<ParseError> errors = errorsOf("catch string");
    REQUIRE_EQ(errors.size(), 1);
    CHECK_EQ(errors[0].getLocation(), Location{{1, 10}, {1, 16}});
    CHECK_NE(errors[0].getMessage().find("'catch is string'"), std::string::npos);
    CHECK_NE(errors[0].getMessage().find("'catch const string'"), std::string::npos);
    REQUIRE_EQ(errors[0].getFixes().size(), 2);
    CHECK_EQ(errors[0].getFixes()[0].replacement, "is ");
    CHECK_EQ(errors[0].getFixes()[1].replacement, "const ");

    for (const char* arm : {"case string", "case Ok(number)", "case Err(string)", "case nil | string", "catch string | nil"})
    {
        CAPTURE(arm);
        CHECK_EQ(errorsOf(arm).size(), 1);
    }
    for (const char* arm : {"catch is string", "catch err is string", "case Ok(const string)", "case Err(is string)", "catch err when err is string"})
    {
        CAPTURE(arm);
        CHECK(errorsOf(arm).empty());
    }
}

TEST_CASE_FIXTURE(TryFixture, "catch_arms_belong_to_the_try")
{
    AstStatBlock* block = parse(R"(
local a = try f() catch err then 1
local b = try f()
    case Ok(n) then n
    catch Error.NotFound(path) then path
    catch const err is string when #err > 1 then err
    catch is number then 2
local c = match mode case is 1 then try f() catch err then 2 else 3
)");
    REQUIRE(block);
    REQUIRE_EQ(block->body.size, 3);

    const AstExprMatch* bare = matchOf(block, 0);
    CHECK(bare->subject.tried);
    REQUIRE_EQ(bare->writtenArms().size, 1);
    CHECK_EQ(bare->arms.data[0].kind, AstMatchArm::Catch);
    CHECK_EQ(bare->arms.data[0].errors, AstMatchArm::Failures);
    CHECK(bare->arms.data[0].takesEveryFailure);

    const AstExprMatch* several = matchOf(block, 1);
    REQUIRE_EQ(several->writtenArms().size, 4);
    CHECK(!several->arms.data[0].takesEveryFailure);
    CHECK_EQ(several->arms.data[0].kind, AstMatchArm::Case);
    CHECK_EQ(several->arms.data[0].errors, AstMatchArm::NoErrors);
    CHECK(several->arms.data[0].takesEveryOk);
    for (size_t i = 1; i < 4; i++)
    {
        CHECK_EQ(several->arms.data[i].kind, AstMatchArm::Catch);
        CHECK_EQ(several->arms.data[i].errors, i == 1 ? AstMatchArm::NamedErrors : AstMatchArm::TestedFailures);
    }

    const AstExprMatch* outer = matchOf(block, 2);
    CHECK(!outer->subject.tried);
    REQUIRE_EQ(outer->arms.size, 2);
    CHECK(outer->arms.data[0].value->is<AstExprMatch>());
}

TEST_CASE_FIXTURE(TryFixture, "a_when_after_a_try_is_its_arm")
{
    AstStatBlock* block = parse(R"(
local a = try f() when c then 1
local b = try f()
    when c then 1
    case is Ok(n) then n
    catch err then 2
local c = match mode case is 1 then try f() when c then 2 else 3
local d = { try f() when c then 1 }
)");
    REQUIRE(block);
    REQUIRE_EQ(block->body.size, 4);

    for (size_t i = 0; i < 2; i++)
    {
        CAPTURE(i);
        const AstExprMatch* match = matchOf(block, i);
        CHECK(match->subject.tried);
        REQUIRE_EQ(match->writtenArms().size, i == 0 ? 1 : 3);
        CHECK_EQ(match->arms.data[0].kind, AstMatchArm::When);
    }

    // as with a `case`, the `try` in an arm takes the arms after it
    const AstExprMatch* outer = matchOf(block, 2);
    CHECK_EQ(outer->arms.size, 2);
    const AstExprMatch* inner = outer->arms.data[0].value->as<AstExprMatch>();
    REQUIRE(inner);
    CHECK_EQ(inner->writtenArms().size, 1);

    const AstExprTable* table = block->body.data[3]->as<AstStatLocal>()->values.data[0]->as<AstExprTable>();
    REQUIRE(table);
    CHECK(table->items.data[0].value->is<AstExprMatch>());
}

// Counts the `try` expressions of a program that have arms
struct TryArmCounter : AstVisitor
{
    size_t withArms = 0;
    size_t withoutArms = 0;

    bool visit(AstExprTry* node) override
    {
        (node->hasArms ? withArms : withoutArms)++;
        return true;
    }

    bool visit(AstStat*) override
    {
        return true;
    }
};

TEST_CASE_FIXTURE(TryFixture, "a_when_after_a_try_in_a_condition_is_the_next_clause")
{
    ScopedFastFlag comprehensions{FFlag::LuwuTableComprehensions, true};

    const char* const clauses[] = {
        "if const r = try f() when c then end",
        "if try f() when c then end",
        "while const r = try f() when c do end",
        "local a = if const r = try f() when c then 1 else 2",
        "for _, v in try f() when v do end",
        "for i = 1, try f() when i do end",
        "for _, v in t when const r = try f(v) when c do end",
        "local a = { for _, v in try f() when v give v }",
        "local a = { for _, v in t when const r = try f(v) when c give v }",
        "local a = match mode case is 1 when const r = try f() when c then 1 else 2",
        "match mode when const r = try f() when c then end",
        "local a = match const r = try f() when c then 1 else 2",
    };
    for (const char* source : clauses)
    {
        CAPTURE(source);
        ParseResult result = tryParse(source);
        CHECK(result.errors.empty());
        TryArmCounter counter;
        result.root->visit(&counter);
        CHECK_EQ(counter.withArms, 0);
        CHECK_EQ(counter.withoutArms, 1);
    }

    const char* const arms[] = {
        "if const r = (try f() when c then 1) when c then end",
        "if g(try f() when c then 1) when c then end",
        "if const r = g(function() return try f() when c then 1 end) when c then end",
        "if const r = do local a = try f() when c then 1; give a when c then end",
        "local a = match do local b = try f() case is 1 then 1; give b case is 1 then 1 else 2",
        "for _, v in t when v do local a = try f() when c then 1 end",
        "local a = { for _, v in t when v give try f() when c then 1 }",
        "local a = if c then try f() when c then 1 else 2",
    };
    for (const char* source : arms)
    {
        CAPTURE(source);
        ParseResult result = tryParse(source);
        CHECK(result.errors.empty());
        TryArmCounter counter;
        result.root->visit(&counter);
        CHECK_EQ(counter.withArms, 1);
        CHECK_EQ(counter.withoutArms, 0);
    }
}

// A variable named `when` can still start the statement after a `try`
TEST_CASE_FIXTURE(TryFixture, "when_stays_a_name_after_a_try")
{
    for (const char* statement : {"when = 1", "when.x = 1", "when[1] = 1", "when:m()", "when, x = 1, 2"})
    {
        CAPTURE(statement);
        ParseResult result = tryParse(std::string("local a = try f()\n") + statement);
        CHECK(result.errors.empty());
        CHECK_EQ(result.root->body.size, 2);
    }
}

TEST_CASE_FIXTURE(TryFixture, "only_a_class_name_makes_an_arm_take_interrupts")
{
    struct Case
    {
        const char* arm;
        AstMatchArm::ErrorTest errors;
    };
    const Case cases[] = {
        {"catch Error.Interrupt then 1", AstMatchArm::NamedErrors},
        {"catch err is Error.Interrupt | Stopped then 1", AstMatchArm::NamedErrors},
        {"catch err is Error.Interrupt | string | nil then 1", AstMatchArm::NamedErrors},
        {"catch Error.Interrupt(reason) when reason then 1", AstMatchArm::NamedErrors},
        {"case Err(is Error.Interrupt) then 1", AstMatchArm::NamedErrors},
        {"case is Err(Error.Interrupt(reason)) then 1", AstMatchArm::NamedErrors},
        {"case is Ok | Err(is Error.Interrupt) then 1", AstMatchArm::NamedErrors},
        {"catch err then 1", AstMatchArm::Failures},
        {"catch err when err is Error.Interrupt then 1", AstMatchArm::Failures},
        {"catch err is not Error.NotFound then 1", AstMatchArm::TestedFailures},
        {"catch err implements Error then 1", AstMatchArm::TestedFailures},
        {"catch err is object then 1", AstMatchArm::TestedFailures},
        {"catch err is Error.Interrupt | object then 1", AstMatchArm::TestedFailures},
        {"catch err is string then 1", AstMatchArm::TestedFailures},
        {"case Err(err) then 1", AstMatchArm::Failures},
        {"case Err(implements Error) then 1", AstMatchArm::TestedFailures},
        {"case Err(err, is Error.Interrupt) then 1", AstMatchArm::TestedFailures},
        {"case is Err(is Error.Interrupt) | Err(is string) then 1", AstMatchArm::TestedFailures},
        {"case other then 1", AstMatchArm::Failures},
    };
    for (const Case& test : cases)
    {
        CAPTURE(test.arm);
        AstStatBlock* block = parse("local a = try f() " + std::string(test.arm));
        REQUIRE(block);
        CHECK_EQ(matchOf(block, 0)->arms.data[0].errors, test.errors);
    }

    // An interrupt passes the first arm and gets to the second.
    CHECK(parse("local a = try f() catch err then 1 catch Error.Interrupt then 2"));
}

TEST_CASE_FIXTURE(TryFixture, "catch_stays_a_name_where_no_pattern_follows")
{
    AstStatBlock* block = parse(R"(
local a = try f()
catch(1)
local b = try f()
catch = 2
local c = try f()
catch.x = 3
)");
    REQUIRE(block);
    CHECK_EQ(block->body.size, 6);
}

TEST_CASE_FIXTURE(TryFixture, "try_const_binds_the_value")
{
    AstStatBlock* block = parse(R"(
try const x = f() then
    print(x)
catch err then
    print(err)
end
try local .{ a, b } = f() then
    print(a, b)
catch is string then
end
try const x: number = f()
    when x > 1
    when const y = g(x)
then
    print(x, y)
else
    print("small")
catch is string then
end
try const x = f()
catch is string then
end
local a = try const x = f() then x catch err then 1
local b = try local x = f() when x > 1 then x else 2 catch err then 3
)");
    REQUIRE(block);
    REQUIRE_EQ(block->body.size, 6);

    const AstMatchArm::Kind kinds[4][3] = {
        {AstMatchArm::TryThen, AstMatchArm::Catch, AstMatchArm::Catch},
        {AstMatchArm::TryThen, AstMatchArm::Catch, AstMatchArm::Catch},
        {AstMatchArm::TryThen, AstMatchArm::TryElse, AstMatchArm::Catch},
        {AstMatchArm::TryThen, AstMatchArm::Catch, AstMatchArm::Catch},
    };
    for (size_t i = 0; i < 4; i++)
    {
        CAPTURE(i);
        AstStatMatch* match = block->body.data[i]->as<AstStatMatch>();
        REQUIRE(match);
        CHECK(match->subject.tried);
        REQUIRE_EQ(match->arms.size, i == 2 ? 3 : 2);
        for (size_t arm = 0; arm < match->arms.size; arm++)
            CHECK_EQ(match->arms.data[arm].kind, kinds[i][arm]);
    }
}

TEST_CASE_FIXTURE(TryFixture, "try_syntax_errors")
{
    struct Case
    {
        const char* source;
        Location location;
        const char* part;
    };
    const Case cases[] = {
        {"local a = try f() catch err then 1 catch other then 2", {{0, 35}, {0, 40}}, "never runs because the arm on line 1"},
        {"local a = try f() catch err then 1 catch is string then 2", {{0, 35}, {0, 40}}, "never runs because the arm on line 1"},
        {"try f() catch err then else end", {{0, 23}, {0, 27}}, "don't end in an 'else'"},
        {"try const x = f() then case Ok(y) then end", {{0, 28}, {0, 33}}, "'try const x = ...' handles every success in its 'then' block"},
        {"try local x = f() then case Ok(y) then end", {{0, 28}, {0, 33}}, "Remove 'local x =' to match the result with 'case Ok(...)'"},
        {"try const x = f() when x then else case Ok(y) then end", {{0, 40}, {0, 45}}, "in its 'then' and 'else' blocks"},
        {"try const x = f() when x then case Ok(y) then end", {{0, 35}, {0, 40}}, "runs only its 'then' block for a success"},
        {"try const x, y = f() then catch err then end", {{0, 11}, {0, 14}}, "binds one name"},
        {"try const x = f() then else catch err then end", {{0, 23}, {0, 27}}, "This 'else' never runs"},
        {"local a = try const x = f() when x then 1 catch err then 2", {{0, 10}, {0, 13}}, "needs an 'else' value"},
        {"match f() case 1 then catch err then end", {{0, 22}, {0, 27}}, "needs a 'try'"},
    };
    for (const Case& entry : cases)
    {
        CAPTURE(entry.source);
        ParseResult result = tryParse(entry.source);
        REQUIRE_EQ(result.errors.size(), 1);
        CHECK_MESSAGE(result.errors[0].getMessage().find(entry.part) != std::string::npos, result.errors[0].getMessage());
        CHECK_EQ(result.errors[0].getLocation(), entry.location);
    }
}

// A `try` with nothing after it yet reports only itself. The declaration on the next line is still parsed.
TEST_CASE_FIXTURE(TryFixture, "an_unfinished_try_leaves_the_next_declaration")
{
    for (const char* start : {"local a = try\n", "try\n"})
    {
        for (const char* next : {"local x = 1", "const x = 1", "local x, y = 1, 2", "local x", "local .{ x } = { x = 1 }"})
        {
            CAPTURE(start);
            CAPTURE(next);
            ParseResult result = tryParse(std::string(start) + next + "\nprint(x)\n");
            REQUIRE_EQ(result.errors.size(), 1);
            CHECK_EQ(result.errors[0].getLocation().begin.line, 0);

            AstStatExpr* print = result.root->body.data[result.root->body.size - 1]->as<AstStatExpr>();
            REQUIRE(print);
            AstExprCall* call = print->expr->as<AstExprCall>();
            REQUIRE(call);
            CHECK(call->args.data[0]->is<AstExprLocal>());
        }
    }

    // nothing after the `=` yet
    for (const char* start : {"local a = try const x =\n", "try const x =\n", "try const x\n", "local a = try local x\n"})
    {
        CAPTURE(start);
        ParseResult result = tryParse(std::string(start) + "local y = 1\nprint(y)\n");
        CHECK_EQ(result.errors.size(), 1);
        CHECK_EQ(result.root->body.size, 3);
    }

    // `local function` can't be what a `try` binds
    ParseResult function = tryParse("local a = try\nlocal function f() end\n");
    CHECK(function.errors.empty());
    CHECK_EQ(function.root->body.size, 2);

    // on any line, a `then` makes it the binding
    CHECK(tryParse("local a = try\nconst x = f() then x catch err then 1\n").errors.empty());
}

// A statement after the arms can start with a variable whose name starts like `catch`
TEST_CASE_FIXTURE(TryFixture, "a_name_after_the_arms_starts_the_next_statement")
{
    for (const char* arms : {"try f() catch err then 0", "try const x = f() then x catch err then 0"})
    {
        for (const char* statement : {"c(x)", "c = 1", "ca.x = 1", "e:m()"})
        {
            CAPTURE(arms);
            CAPTURE(statement);
            ParseResult result = tryParse(std::string("local a = ") + arms + "\n" + statement);
            CHECK(result.errors.empty());
            CHECK_EQ(result.root->body.size, 2);
        }
        CHECK_EQ(tryParse(std::string("local a = ") + arms + "\nca\nlocal b = 1").errors.size(), 1);
    }
}

TEST_CASE_FIXTURE(TryFixture, "typing_catch_arms")
{
    checkTypewriting(*this, kRead, "local a = try read(\"\")\n    catch err is string then #err", kAfter, {"CatchNot"});
    checkTypewriting(*this, kRead, "local a = try read(\"\")\n    catch Error.NotFound(path) then path", kAfter);
    checkTypewriting(*this, kRead, "local a = try read(\"\")\n    when 2 > 1 then 1", kAfter);
    checkTypewriting(*this, kRead, "try read(\"\")\ncatch err is string then\n    print(err)\nend", kAfter);
    checkTypewriting(*this, kRead, "try read(\"\")\ncatch const err implements Error then\n    print(err)\ncatch err then\n    print(err)\nend", kAfter);
}

TEST_CASE_FIXTURE(TryFixture, "typing_try_const")
{
    checkTypewriting(*this, kRead, "try const n = read(\"\") then\n    print(n)\ncatch err is string then\n    print(err)\nend", kAfter);
    checkTypewriting(*this, kRead, "try const n = read(\"\")\ncatch err is string then\n    print(err)\nend", kAfter);
    checkTypewriting(
        *this, kRead, "try const n = read(\"\")\n    when n > 1\nthen\n    print(n)\nelse\n    print(0)\ncatch err is string then\n    print(err)\nend", kAfter
    );
    checkTypewriting(*this, kRead, "local a = try const n = read(\"\") then n catch err is string then #err", kAfter);
}

TEST_CASE_FIXTURE(TryFixture, "catch_arms_narrow_the_error")
{
    CheckResult result = check(std::string(kRead) + R"(
try const n = read("a") then
    local value: number = n
    print(value)
catch err is string then
    local text: string = err
    print(text)
catch err is Error.NotFound then
    print(err.subject)
end
local length = try read("a") catch err is string then #err
local either = try const n = read("a") then "n" catch err is string then nil
)");
    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("length")), "number");
    CHECK_EQ(toString(requireType("either")), "string?");
}

// `try` raises an error again when no arm matches it: a function whose arms all return needs no `return` after the `try`
TEST_CASE_FIXTURE(TryFixture, "try_and_missing_returns")
{
    CheckResult complete = check(std::string(kRead) + R"(
local function size(path: string): number
    try const n = read(path) then
        return n
    catch err is string then
        return #err
    end
end
print(size)
)");
    LUAU_REQUIRE_NO_ERRORS(complete);

    CheckResult missing = check(std::string(kRead) + R"(
local function size(path: string): number
    try read(path)
    catch err is string then
        return #err
    end
end
print(size)
)");
    REQUIRE(!missing.errors.empty());
    for (const TypeError& error : missing.errors)
        CHECK(get<FunctionExitsWithoutReturning>(error));
}

TEST_CASE_FIXTURE(TryFixture, "broad_catch")
{
    const std::string source = std::string(kRead) + "local a = try read(\"\")\n    catch err then print(err)\nreturn a\n";
    std::vector<LintWarning> found = warnings(source, LintWarning::Code_BroadCatch);
    REQUIRE_EQ(found.size(), 1);
    CHECK_EQ(found[0].location.begin, Position(8, 4));
    CHECK(found[0].text.find("Are you sure you want to catch all and only failures?") == 0);
    CHECK(found[0].text.find("https://luwu.org/guide/error-handling/failures-and-bugs.html#misuses-and-defects") != std::string::npos);

    auto withArm = [&](const std::string& arm)
    {
        return std::string(kRead) + "local a = try read(\"\")\n    " + arm + " then print(err)\nreturn a\n";
    };
    CHECK_EQ(applyFix(source, found[0], "Catch only 'string'"), withArm("catch err is string"));
    CHECK_EQ(applyFix(source, found[0], "Catch only 'Error.NotFound'"), withArm("catch err is Error.NotFound"));

    // the arm it adds raises until it's written, and the lint is quiet after it
    std::string both = applyFix(source, found[0], "Add 'catch err implements Error' above");
    CHECK(both.find("catch err implements Error then") < both.find("catch err then"));
    CHECK(tryParse(both).errors.empty());
    CHECK(warnings(both, LintWarning::Code_BroadCatch).empty());
    CHECK(warnings(both, LintWarning::Code_CatchNotExhaustive).empty());

    for (std::string quiet : {"catch err is string", "catch err when err ~= nil"})
    {
        CAPTURE(quiet);
        std::string arms = std::string(kRead) + "local a = try read(\"\")\n    " + quiet + " then 1\nreturn a\n";
        CHECK(warnings(arms, LintWarning::Code_BroadCatch).empty());
    }
}

TEST_CASE_FIXTURE(TryFixture, "catch_not_exhaustive")
{
    const std::string source =
        std::string(kRead) + "try read(\"\")\ncatch err implements Error then\n    print(err)\nend\nreturn 1\n";
    std::vector<LintWarning> found = warnings(source, LintWarning::Code_CatchNotExhaustive);
    REQUIRE_EQ(found.size(), 1);
    CHECK_EQ(found[0].location.begin, Position(8, 0));
    CHECK(found[0].text.find("Did you forget a 'catch err then' branch to handle non-Error raises?") == 0);

    std::string added = applyFix(source, found[0], "Add a 'catch err then' arm");
    CHECK(added.find("catch err implements Error then") < added.find("catch err then"));
    CHECK(tryParse(added).errors.empty());
    CHECK(warnings(added, LintWarning::Code_CatchNotExhaustive).empty());
    CHECK(warnings(added, LintWarning::Code_BroadCatch).empty());
}

TEST_CASE_FIXTURE(TryFixture, "catch_uncatchable")
{
    std::vector<LintWarning> found = warnings(R"(
class Corrupted(what: string) implements Error, Error.Uncatchable("Restart the server")
    function __tostring(self): string
        return self.what
    end
end
local function f(): number
    error(Corrupted("a"))
end
local a = try f()
    catch err is Corrupted then 1
    catch err is Error.Unreachable then 2
    catch err is Error.NotFound then 3
return a
)", LintWarning::Code_CatchUncatchable);
    REQUIRE_EQ(found.size(), 2);
    CHECK_EQ(found[0].location.begin.line, 10);
    CHECK(found[0].text.find("Corrupted") != std::string::npos);
    CHECK_EQ(found[1].location.begin.line, 11);
    CHECK(found[1].text.find("Unreachable") != std::string::npos);
}

TEST_CASE_FIXTURE(TryFixture, "catch_bug")
{
    std::vector<LintWarning> found = warnings(R"(
local function f(): number
    error(Error.NotFound("a"))
end
local a = try f()
    catch Error.NotIndexable then 1
    catch err is Error.NotFound | Error.ReadOnly then 2
    catch err is Error.AssertionFailed then 3
    catch err is Error.InvalidType then 4
    catch err is Error.Unreachable then 5
    catch err is not Error.NotCallable then 6
return a
)", LintWarning::Code_CatchBug);
    REQUIRE_EQ(found.size(), 3);
    CHECK_EQ(found[0].location.begin.line, 5);
    CHECK(found[0].text.find("NotIndexable") != std::string::npos);
    CHECK(found[0].text.find("https://luwu.org/guide/error-handling/failures-and-bugs.html#arms-that-never-run") != std::string::npos);
    CHECK_EQ(found[1].location.begin.line, 6);
    CHECK(found[1].text.find("ReadOnly") != std::string::npos);
    CHECK_EQ(found[2].location.begin.line, 7);

    // `match` takes any value, bugs included
    CHECK(warnings(R"(
local function f(err: unknown): number
    return match err
        case is Error.NotIndexable then 1
        else 2
end
return f
)", LintWarning::Code_CatchBug).empty());
}

TEST_CASE_FIXTURE(TryFixture, "a_when_that_tests_for_a_bug_is_reported_like_the_pattern")
{
    const std::string source = R"(
local function f(): number
    error(Error.NotFound("a"))
end
local ready = f() > 1
local a = try f()
    catch err when err is Error.NotIndexable then 1
    catch err when ready and (err is string | Error.ReadOnly) then 2
    catch err when ready when err is Error.NotCallable then 3
    catch err when err is Error.Unreachable then 4
    catch err when err is Error.NotFound then 5
    catch err when err is not Error.NotIndexable then 6
    catch err when ready or err is Error.NotIndexable then 7
return a
)";
    std::vector<LintWarning> bugs = warnings(source, LintWarning::Code_CatchBug);
    REQUIRE_EQ(bugs.size(), 3);
    CHECK_EQ(bugs[0].location, Location{{6, 26}, {6, 44}});
    CHECK(bugs[0].text.find("NotIndexable") != std::string::npos);
    CHECK_EQ(bugs[1].location.begin.line, 7);
    CHECK(bugs[1].text.find("ReadOnly") != std::string::npos);
    CHECK_EQ(bugs[2].location.begin.line, 8);

    std::vector<LintWarning> uncatchable = warnings(source, LintWarning::Code_CatchUncatchable);
    REQUIRE_EQ(uncatchable.size(), 1);
    CHECK_EQ(uncatchable[0].location.begin.line, 9);

    CHECK(warnings(source, LintWarning::Code_CatchInterrupt).empty());
}

TEST_CASE_FIXTURE(TryFixture, "a_when_cannot_test_for_an_interrupt")
{
    const std::string declarations = std::string(kRead) + "local ready = #tostring(read) > 1\n";
    auto withArm = [&](const std::string& arm)
    {
        return declarations + "local a = try read(\"\")\n    " + arm + " then 1\n    catch err then 2\nreturn a, ready\n";
    };

    struct Case
    {
        const char* arm;
        const char* fixed;
    };
    const Case movable[] = {
        {"catch err when err is Error.Interrupt", "catch err is Error.Interrupt"},
        {"catch err when (err is Error.Interrupt)", "catch err is Error.Interrupt"},
        {"catch err when err is Error.Interrupt and ready", "catch err is Error.Interrupt when ready"},
        {"catch err when ready and err is Error.Interrupt", "catch err is Error.Interrupt when ready"},
        {"catch err when err is Error.Interrupt when ready", "catch err is Error.Interrupt when ready"},
        {"catch err when ready when err is Error.Interrupt", "catch err is Error.Interrupt when ready"},
        {"catch err when err is string | Error.Interrupt", "catch err is string | Error.Interrupt"},
    };
    for (const Case& test : movable)
    {
        CAPTURE(test.arm);
        const std::string source = withArm(test.arm);
        std::vector<LintWarning> found = warnings(source, LintWarning::Code_CatchInterrupt);
        REQUIRE_EQ(found.size(), 1);
        CHECK_EQ(found[0].location.begin.column, 4 + std::string(test.arm).find("Error.Interrupt"));

        const std::string fixed = applyFix(source, found[0], "Move the test before 'when'");
        CHECK_EQ(fixed, withArm(test.fixed));
        CHECK(warnings(fixed, LintWarning::Code_CatchInterrupt).empty());
    }

    // the rewrite would change which errors the arm takes
    std::vector<LintWarning> mixed = warnings(withArm("catch err when err is Error.Unreachable | Error.Interrupt"), LintWarning::Code_CatchInterrupt);
    REQUIRE_EQ(mixed.size(), 1);
    CHECK(mixed[0].fixes.empty());

    for (const char* arm :
         {"catch err when err is Error.NotFound",
          "catch err when err is string",
          "catch err when err is 'closed'",
          "catch err when err is not Error.Interrupt",
          "catch err when ready or err is Error.Interrupt",
          "catch err is Error.Interrupt when err is Error.Interrupt",
          "catch err when (ready :: unknown) is Error.Interrupt"})
    {
        CAPTURE(arm);
        CHECK(warnings(withArm(arm), LintWarning::Code_CatchInterrupt).empty());
    }
}

// Whether an interrupt reaches the `when` depends on the class, not on its name
TEST_CASE_FIXTURE(TryFixture, "a_when_that_tests_for_a_class_with_the_blame_of_an_interrupt")
{
    ScopedFastFlag exportValues[2]{{FFlag::LuauExportValueSyntax, true}, {FFlag::LuauExportValueTypecheck, true}};

    fileResolver.source["game/stops"] = R"(
export class Stopped implements Error
    blame = Error.Blame.Interrupt()
    function __tostring(self): string
        return "stopped"
    end
end
export class Interrupt implements Error
    function __tostring(self): string
        return "a failure"
    end
end
)";
    fileResolver.source["game/main"] = R"(--!strict
local function read(path: string): number
    error(path)
end
local stops = require(game.stops)
local unknown: any = nil
trait Stops needs Error
    blame = Error.Blame.Interrupt()
end
class ByTrait implements Error, Stops
    function __tostring(self): string
        return "stopped"
    end
end
class Chosen(blame: Error.Blame = Error.Blame.Interrupt()) implements Error
    function __tostring(self): string
        return "it depends"
    end
end
class Fails implements Error, Stops
    blame = Error.Blame.Failure()
    function __tostring(self): string
        return "failed"
    end
end
local Alias = stops.Stopped
local a = try read("")
    catch err when err is stops.Stopped then 1
    catch err when err is ByTrait then 2
    catch err when err is Alias then 3
    catch err when err is Chosen then 4
    catch err when err is Fails then 5
    catch err when err is stops.Interrupt then 6
    catch err when err is unknown then 7
    catch is unknown then 8
do
    local Real = Error
    local Error = { Interrupt = stops.Interrupt, NotFound = Real.Interrupt }
    local b = try read("")
        catch err when err is Error.Interrupt then 1
        catch err when err is Error.NotFound then 2
        catch is unknown then 3
    print(b)
end
return a
)";
    std::string lines;
    for (const LintWarning& warning : lintModule("game/main").warnings)
    {
        if (warning.code == LintWarning::Code_CatchInterrupt)
            lines += std::to_string(warning.location.begin.line) + " ";
    }
    CHECK_EQ(lines, "27 28 29 40 ");
}

TEST_CASE_FIXTURE(TryFixture, "an_arm_that_names_an_interrupt_is_not_reported")
{
    const std::string source = std::string(kRead) + R"(
class Stopped(blame: Error.Blame = Error.Interrupt().blame) implements Error
    function __tostring(self): string
        return "stopped"
    end
end
local after_named = try read("")
    catch Error.Interrupt then 1
local after_broad = try read("")
    catch err is string then 1
    catch err is not string then 2
    catch Error.Interrupt(reason) then #(reason or "")
    catch err is Stopped then #tostring(err)
local in_case = try read("")
    case Ok(n) then n
    case Err(err) then 2
    case Err(is Error.Interrupt) then 1
return after_named, after_broad, in_case
)";
    CheckResult result = check(source);
    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("after_named")), "number");
    CHECK_EQ(toString(requireType("after_broad")), "number");

    for (LintWarning::Code code :
         {LintWarning::Code_CatchBug,
          LintWarning::Code_CatchUncatchable,
          LintWarning::Code_CatchInterrupt,
          LintWarning::Code_CatchNotExhaustive,
          LintWarning::Code_UnreachableArm})
    {
        for (const LintWarning& warning : warnings(source, code))
            FAIL_CHECK(warning.location.begin.line, ": ", warning.text);
    }

    // The lint about broad arms doesn't report an arm that names a class.
    CHECK(warnings(source, LintWarning::Code_BroadCatch).empty());
}

TEST_CASE_FIXTURE(TryFixture, "a_catch_arm_is_compared_with_the_patterns_of_earlier_ones")
{
    std::vector<LintWarning> found = warnings(std::string(kRead) + R"(
local a = try read("")
    catch err is string then 1
    catch err is Error.NotFound then 2
    catch err is string then 3
    catch Error.NotFound then 4
    catch err implements Error then 5
return a
)", LintWarning::Code_UnreachableArm);
    REQUIRE_EQ(found.size(), 2);
    CHECK_EQ(found[0].location.begin.line, 11);
    CHECK_EQ(found[1].location.begin.line, 12);
}

TEST_CASE_FIXTURE(TryFixture, "arms_lined_up_with_a_try_statement_are_not_reported")
{
    CHECK(warnings(std::string(kRead) + R"(
local function f()
    try read("")
    catch err is string then
        print(err)
    end
    local a = try read("")
    catch err is string when err ~= "" then 1
    catch is string then 2
    print(a)
    try const n = read("")
        when n > 1
    then
        print(n)
    else
        print(0)
    catch is string then
        print(1)
    end
end
return f
)", LintWarning::Code_MultiLineStatement).empty());
}

TEST_CASE("prettyPrint_try_arms")
{
    TryFlags flags;

    std::string code = R"(
        local a = try f() catch err then 1
        local b = try f()
            case Ok(n) then n
            catch Error.NotFound(path) then path
            catch const err is string when #err > 1 then err
        try f()
        catch err implements Error then
            print(err)
        end
        try const x = f() then
            print(x)
        catch err then
            print(err)
        end
        try local x = f() when x > 1 then
            print(x)
        else
            print(0)
        catch is string then
        end
        local c = try const x = f() when x then x else 1 catch err then 2
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(TryFixture, "debug_rescue_gives_a_result")
{
    CheckResult result = check(R"(
        local function read(path: string, size: number): (string, number)
            return path, size
        end
        local function stop() end

        local first = debug.rescue(read, "a", 1)
        local nothing = debug.rescue(stop)
        local inline = debug.rescue(function() return 1 end)
        local text = first:expect()
        local count = inline:expect()

        match debug.rescue(read, "a", 1)
        case is Ok(const value) then
            local matched: string = value
        case is Err(const err) then
            print(err)
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("first")), "Result<string, unknown>");
    CHECK_EQ(toString(requireType("nothing")), "Result<nil, unknown>");
    CHECK_EQ(toString(requireType("text")), "string");
    CHECK_EQ(toString(requireType("count")), "number");
}

TEST_CASE_FIXTURE(TryFixture, "debug_rescue_checks_the_arguments")
{
    CheckResult result = check(R"(
        local function read(path: string): string
            return path
        end
        local first = debug.rescue(read, 1)
    )");
    CHECK(!result.errors.empty());
}

TEST_CASE_FIXTURE(TryFixture, "try_arms_as_json")
{
    AstStatBlock* block = parse("local a = try const x = f() when x then x else 1 catch err then 2");
    std::string json = toJson(block);
    for (const char* kind : {"\"tryThen\"", "\"tryElse\"", "\"catch\""})
        CHECK_MESSAGE(json.find(kind) != std::string::npos, kind);
}

// A `try` with arms keeps the error in registers. Every arm asks whether it takes the error. One with a test uses a form that
// refuses an `Error.Uncatchable`, and one that names a class uses the form that takes an interrupt.
TEST_CASE("compiling_catch_arms")
{
    TryFlags flags;

    auto dump = [](const char* source)
    {
        BytecodeBuilder bcb;
        bcb.setDumpFlags(BytecodeBuilder::Dump_Code);
        CompileOptions options;
        options.optimizationLevel = 2;
        ParseOptions parseOptions;
        parseOptions.language = Language::Luwu;
        compileOrThrow(bcb, source, options, parseOptions);
        return bcb.dumpFunction(0);
    };

    std::string bare = dump("local x = f() return try g() catch err then err");
    CHECK_MESSAGE(bare.find("WRAPRESULT") != std::string::npos, bare);
    CHECK(bare.find("TAKEFAILURE") != std::string::npos);
    CHECK(bare.find("TAKETESTED") == std::string::npos);
    CHECK(bare.find("RERAISE") != std::string::npos);
    CHECK(bare.find("failures only") == std::string::npos);

    std::string tested = dump("return try g() catch err is string then err");
    CHECK_MESSAGE(tested.find("TAKETESTED") != std::string::npos, tested);
    CHECK(tested.find("TAKEFAILURE") == std::string::npos);
    CHECK(tested.find("RERAISE") != std::string::npos);

    std::string named = dump("return try g() catch Error.Interrupt then 1");
    CHECK_MESSAGE(named.find("TAKENAMED") != std::string::npos, named);
    CHECK(named.find("TAKETESTED") == std::string::npos);
}

TEST_SUITE_END();
