// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "ClassesFixture.h"
#include "Fixture.h"
#include "Typewriter.h"

#include "Luau/AstQuery.h"

#include "doctest.h"

#include "ScopedFlags.h"

#if !defined(_WIN32)
#include <pthread.h>
#endif

LUAU_FASTFLAG(LuwuAttributesEverywhere)
LUAU_FASTFLAG(DebugLuwuMatchExpressions)
LUAU_FASTFLAG(LuwuIfLocal)
LUAU_FASTFLAG(LuwuDoExpr)
LUAU_FASTFLAG(LuwuClasses)
LUAU_FASTFLAG(LuwuGenericNominals)
LUAU_FASTFLAG(LuwuTraits)

using namespace Luau;

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md)
LUAU_FASTFLAG(LuauIndexingIntoErrorGivesError)
LUAU_FASTFLAG(LuauIntegerType2)
LUAU_FASTINT(LuauSolverConstraintLimit)

TEST_SUITE_BEGIN("TypeInferMatch");

// The arms after an `else` are checked too
TEST_CASE_FIXTURE(BuiltinsFixture, "arms_after_an_else_and_its_end_are_checked")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    CheckResult result = check(R"(
        local v = "a"
        match v
        case is "a" then
            print("a")
        else
            print("other")
        end
        case is "b" then
            local n: number = tostring(1)
        else
            print("again")
        end
    )");
    REQUIRE(!result.errors.empty());
    CHECK(get<SyntaxError>(result.errors[0]));
    CHECK_EQ(result.errors[0].location.begin, Position(8, 8));

    bool checkedLaterArm = false;
    for (const TypeError& error : result.errors)
        checkedLaterArm |= error.location.begin.line == 9;
    CHECK(checkedLaterArm);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "match_gives_the_union_of_its_arms")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    CheckResult result = check(R"(
        --!strict
        local function which(arg: string)
            return match const a = arg
                case is "p" | "patch" then "patch"
                case is "u" | "unpatch" then "unpatch"
                else error(`unexpected {a}`)
        end
        local w = which("p")
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "match_narrows_the_subject_in_each_arm")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    CheckResult result = check(R"(
        --!strict
        local function describe(value: string | number | boolean | nil): string
            return match const v = value
                case is nil then "nothing"
                case is string then v:upper()
                case is number when v > 0 then tostring(v + 1)
                case is boolean when const flipped = not v then tostring(flipped)
                else "other"
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(ClassesFixture, "is_and_implements_narrow_like_the_class_library")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    CheckResult result = check(R"(
        class Point(public x: number, public y: number)
        end

        local function f(p: Point | string): number
            if p is Point then
                return p.x
            end
            local s: string = p
            return #s
        end

        local function g(p: Point | string): number
            if p is not Point then
                local s: string = p
                return #s
            end
            return p.y
        end

        local function h(p: Point | string): number
            return match p
                case is Point then p.x + p.y
                else #p
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a name in a pattern that holds something other than a
// class narrows like `==`: to the name's type when it matches, and only for a single value when it doesn't
TEST_CASE_FIXTURE(ClassesFixture, "pattern_names_holding_values_narrow_like_equality")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
    };

    CheckResult result = check(R"(
        local KINDS = { streaminfo = 0, padding = 1 }
        local OK = "ok" :: "ok"

        local function matched(kind: number | string): number
            if kind is KINDS.streaminfo then
                return kind
            end
            return 0
        end

        local function unmatched(kind: number | string): number
            if kind is not KINDS.streaminfo | KINDS.padding then
                local still: string = kind
                return 0
            end
            return kind
        end

        local function single(status: "ok" | "failed"): "failed"
            if status is not OK then
                return status
            end
            return "failed"
        end
    )");

    // a number other than both kinds still reaches the first branch
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 13);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a pattern no value can match is reported once, at the
// test, and the code it guards adds nothing about the tested value being 'never'
TEST_CASE_FIXTURE(ClassesFixture, "a_pattern_that_never_matches_is_one_error")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    CheckResult result = check(R"(
        class Point(public const x: number, public const y: number)
        end
        local function name(): string
            return "x"
        end
        local s = name()
        if s is Point then
            print(s.x)
        end
        local n = match name()
            case is Point then 1
            else 2
        local maybe: string | Point = s
        if maybe is Point then
            print(maybe.x)
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    for (const TypeError& error : result.errors)
    {
        INFO(toString(error));
        const ImpossiblePattern* never = get<ImpossiblePattern>(error);
        REQUIRE(never);
        CHECK_EQ(never->className, "'Point'");
        CHECK_FALSE(never->missingTry);
    }
    CHECK_EQ(result.errors[0].location.begin.line, 7);
    CHECK_EQ(result.errors[1].location.begin.line, 11);
}

TEST_CASE_FIXTURE(Fixture, "match_mistakes_get_one_error")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    struct Case
    {
        const char* source;
        const char* message;
    };
    for (const Case& c : {
             Case{
                 "local x = 1\nlocal y = match x\n    case is 1 then 'one'\n",
                 "Not all cases evaluate to a value.\n\nHelp (unmatched cases):\n  • Add 'else' to handle every case no arm matches\n  • Or end with 'case other then' to also bind the unmatched value to 'other'",
             },
             Case{
                 "local x = 1\nlocal y = match x\n    case x[1] then 'small'\n    else 'other'\n",
                 "Write 'is' before a 'case' pattern: 'case is <pattern>'",
             },
             // a `match` statement ends with `end`
             Case{
                 "local x = 1\nmatch x\n    case is 1 then print('one')\n    case is 2 then print('two')\nprint(x)\n",
                 "Expected 'end' (to close 'then' at line 4), got <eof>",
             },
             Case{
                 "local x = 1\nlocal y = match x\n    c\nprint(y)\n",
                 "Expected a 'case' arm after the 'match' value",
             },
             // the right side of `is` is a pattern, never an expression
             Case{
                 "local x, y = 1, 2\nlocal z = x is not (y)\n",
                 "Expected this to be an 'is' pattern but got a complex expression. Use class.isinstance for a dynamic check",
             },
             Case{
                 "trait Named\nend\nlocal x = 1\nlocal z = x implements -Named\n",
                 "Expected this to be an 'implements' pattern but got a complex expression. Use class.implements for a dynamic check",
             },
             Case{
                 "local x = 1\nlocal z = x is not\n",
                 "Expected a type, class or literal after 'is', got <eof>",
             },
             // a name that binds has no alternatives
             Case{
                 "local x = 1\nmatch x\ncase other | nil then\n    print(x)\nend\n",
                 "Did you mean 'case is other | ...'? Without 'is', 'other' is a new variable that matches any value",
             },
             Case{
                 "local x = 1\nmatch x\ncase const n | other | nil then\n    print(n)\nend\n",
                 "'n' binds every value and can't have alternatives",
             },
             // types are erased at runtime, so a pattern has no generic arguments to test
             Case{
                 "class Box<T>(inner: T)\nend\nconst b = Box('hi')\nlocal ok = b is Box<string>\n",
                 "Patterns cannot have generic parameters (types are erased at runtime)",
             },
             Case{
                 "class Box<T>(inner: T)\nend\nconst b = Box('hi')\nlocal n = match b\n    case is Box<string> then 1\n    else 2\n",
                 "Patterns cannot have generic parameters (types are erased at runtime)",
             },
         })
    {
        INFO(c.source);
        ParseResult result = tryParse(c.source);
        REQUIRE_EQ(result.errors.size(), 1);
        CHECK_EQ(result.errors[0].getMessage(), c.message);
    }
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `is Box<string>` is one syntax error, and the test
// still checks for a `Box`
TEST_CASE_FIXTURE(ClassesFixture, "generic_arguments_in_a_pattern_are_one_error")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    CheckResult result = check(R"(
        class Box<T>(public inner: T)
        end
        const boxy = Box("hi")
        if boxy is Box<string> then
            print(boxy.inner)
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    const SyntaxError* syntax = get<SyntaxError>(result.errors[0]);
    REQUIRE(syntax);
    CHECK_EQ(result.errors[0].location.begin.line, 4);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `is trait` and `is class` test a value's type like the
// other primitive tags, and a local holding a trait works after `implements`
TEST_CASE_FIXTURE(ClassesFixture, "is_trait_narrows_for_implements")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    CheckResult result = check(R"(
        --!strict
        trait Named
            expect name: string
        end
        class Path(public name: string) implements Named
        end

        local function matches(value: Path, expected: class | trait): boolean
            if expected is trait and value implements expected then
                return true
            end
            if expected is class and value is expected then
                return true
            end
            return expected is not trait and expected is not class
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `implements A | B` passes when either trait is
// implemented, and narrows to the classes that implement one of them
TEST_CASE_FIXTURE(ClassesFixture, "implements_takes_alternatives")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    CheckResult result = check(R"(
        --!strict
        trait NotFlac
            expect name: string
        end
        trait Unreadable
            expect name: string
        end
        class Mp3(public name: string) implements NotFlac
        end
        class Broken(public name: string) implements Unreadable
        end
        class Flac(public bits: number)
        end

        local function problem(file: Mp3 | Broken | Flac): string
            if file implements NotFlac | Unreadable then
                return file.name
            end
            return "fine"
        end

        local function described(file: Mp3 | Broken | Flac): string
            return match file
                case implements NotFlac | Unreadable then file.name
                else "fine"
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(ClassesFixture, "implements_needs_a_trait_after_its_bar")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuTraits, true},
    };

    CheckResult result = check(R"(
        trait Named
        end
        local x = 1
        local y = x implements Named |
        local z = y
    )");

    REQUIRE(result.errors.size() >= 1);
    const SyntaxError* syntax = get<SyntaxError>(result.errors[0]);
    REQUIRE(syntax);
    CHECK_EQ(syntax->message, "Expected a trait after '|'");
    CHECK_EQ(result.errors[0].location.begin.line, 4);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the class after `is` is a name or a dotted path, and
// `is integer` tests for an integer
TEST_CASE_FIXTURE(ClassesFixture, "patterns_name_their_class_by_path")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    CheckResult result = check(R"(
        --!strict
        class Point(public x: number)
        end
        local geometry = { Point = Point }

        local function f(p: Point | string): number
            if p is geometry.Point then
                return 1
            end
            return 0
        end

        local function whole(n: unknown): boolean
            return n is integer
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

// An unnamed subject's hidden local is never reported unused, even before the first arm is written
TEST_CASE_FIXTURE(BuiltinsFixture, "an_unfinished_match_has_no_unused_subject")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    LintResult result = lint("local function f(): string? return nil end\nlocal x = match f() or 'a'\nprint(x)\n");
    for (const LintWarning& warning : result.warnings)
        CHECK_NE(warning.code, LintWarning::Code_LocalUnused);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `return match` whose arms all `return` their values gets a
// warning on each arm's `return`, which the one before `match` makes unnecessary
TEST_CASE_FIXTURE(BuiltinsFixture, "returns_in_arms_of_a_returned_match_are_unnecessary")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    LintResult result = lint(R"(
local function pick(n: number): string
    return match n
        case is 1 then
            return "one"
        case m when m < 10 then
            return "small"
        else
            return "big"
end
local function mixed(n: number): string
    return match n
        case is 1 then
            return "one"
        else "other"
end
print(pick(1), mixed(1))
)");

    std::vector<const LintWarning*> unnecessary;
    for (const LintWarning& warning : result.warnings)
    {
        if (warning.code == LintWarning::Code_UnreachableCode)
            unnecessary.push_back(&warning);
    }

    REQUIRE_EQ(unnecessary.size(), 3);
    const unsigned lines[] = {4, 6, 8};
    for (size_t i = 0; i < unnecessary.size(); ++i)
    {
        CHECK_EQ(unnecessary[i]->text, "These returns are unnecessary because of the 'return' on line 3");
        CHECK_EQ(unnecessary[i]->location.begin.line, lines[i]);
        CHECK_EQ(unnecessary[i]->location.end.column - unnecessary[i]->location.begin.column, 6);
    }
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a `match`'s `else` arm can leave like a `then` arm
TEST_CASE_FIXTURE(Fixture, "a_match_else_arm_can_leave")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    for (const char* source : {
             "local function f(n: number)\n    return match n\n        case is 1 then 'one'\n        else return 'other'\nend\n",
             "for i = 1, 3 do\n    local s = match i\n        case is 1 then 'one'\n        else continue\n    print(s)\nend\n",
             "for i = 1, 3 do\n    local s = match i\n        case is 1 then 'one'\n        else break\n    print(s)\nend\n",
             "local s = do\n    local t = match 1\n        case is 1 then 'one'\n        else give 'early'\n    give t\nprint(s)\n",
         })
    {
        INFO(source);
        ParseResult result = tryParse(source);
        CHECK_EQ(result.errors.size(), 0);
    }
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `when <condition> then <value>` is an arm without
// `case`, for a subject the header names
TEST_CASE_FIXTURE(ClassesFixture, "a_match_arm_can_start_with_when")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    CheckResult result = check(R"(
        --!strict
        class Box<T>(public inner: T)
        end

        local function random_box(roll: number): Box<string?>
            return match const n = roll
                when n < 50 then
                    Box(nil)
                when n < 100 when n ~= 75 then
                    Box("most")
                case is 75 then
                    Box("75")
                else
                    Box(tostring(n))
        end

        local function size(n: number): string
            return match n
                when n < 10 then "small"
                else "big"
        end

        print(random_box(3), size(1))
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

// Valid Luau that looks like the new syntax parses as before in a Luau file
TEST_CASE_FIXTURE(Fixture, "match_and_is_stay_names_in_luau_files")
{
    ScopedFastFlag matchExpressions{FFlag::DebugLuwuMatchExpressions, true};

    ParseOptions options;
    options.language = Language::Luau;
    ParseResult result = tryParse("local match, is, x, b = 1, 2, 3, 4\nlocal a = x is = 1\nlocal c = match b = 2\n", options);
    CHECK_EQ(result.errors.size(), 0);
}

// In a Luwu file too, `match` and `is` stay names wherever the code means something without them, whatever the line
// breaks: no `case` follows the `match`, and no name follows the `is`
TEST_CASE_FIXTURE(Fixture, "match_and_is_stay_names_in_valid_code")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuDoExpr, true},
    };

    for (const char* source : {
             "local match, f, t = 1, function() end, {}\nlocal which = match f(1) or error('x') or return;\n",
             "local match, f, t = 1, function() end, {}\nlocal which = match\nf(1) or error('x') or return;\n",
             "local match, f = 1, function() end\nlocal which = match f(1)\nlocal case = 2\n",
             "local match, f = 1, function() end\nlocal which = match f(1)\ncase = 2\n",
             "local match, x, is = 1, 2, function() end\nlocal a = x is(print)\n",
             "local match, x, is = 1, 2, {}\nlocal a = x\nis.y = 1\n",
         })
    {
        INFO(source);
        ParseResult result = tryParse(source);
        CHECK_EQ(result.errors.size(), 0);
    }
}

const char* const kTypewriterBefore = R"(local function maybe(): number?
    return nil
end
)";

const char* const kTypewriterAfter = R"(
local unrelated = 1
print(unrelated + 1)
)";

TEST_CASE_FIXTURE(BuiltinsFixture, "typing_chains_that_leave_members_out")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuAttributesEverywhere, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    const std::string kind = std::string(kTypewriterBefore) + "local kind: \"a\" | \"b\" | \"c\" = \"a\"\n";
    checkTypewriting(
        *this, kind, "@nonexhaustive\nmatch kind\ncase is \"a\" then\n    print(1)\ncase is \"b\" then\n    print(2)\nend", kTypewriterAfter
    );
    checkTypewriting(*this, kind, "if kind == \"a\" then\n    print(1)\nelseif kind == \"b\" then\n    print(2)\nend", kTypewriterAfter);
    checkTypewriting(*this, kind, "local label = @nonexhaustive match kind case is \"a\" then 1 case is \"b\" then 2 else 3", kTypewriterAfter);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "typing_match_expressions")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    checkTypewriting(
        *this,
        kTypewriterBefore,
        "local label = match const n = maybe()\n    case is nil then \"none\"\n    case is number when n > 0 then \"positive\"\n    else \"other\"",
        kTypewriterAfter
    );
    checkTypewriting(
        *this,
        kTypewriterBefore,
        "match const n = maybe()\n    case is nil then\n        print(\"none\")\n    when n > 0 then\n        print(n + 1)\n    else\n        print(n)\nend",
        kTypewriterAfter
    );
    checkTypewriting(*this, kTypewriterBefore, "local n = maybe()\nlocal ok = n is number", kTypewriterAfter);
    checkTypewriting(*this, kTypewriterBefore, "local n = maybe()\nlocal ok = n is 1 | 2 | nil", kTypewriterAfter);
    checkTypewriting(*this, kTypewriterBefore, "local LIMITS = { low = 1 }\nlocal n = maybe()\nlocal ok = n is not LIMITS.low | nil", kTypewriterAfter);
    // an `else` typed at the end of a one-line match's last arm
    checkTypewriting(*this, kTypewriterBefore, "local n = maybe()\nlocal label = match n case is nil then 1 else 2", kTypewriterAfter);
}

TEST_CASE_FIXTURE(ClassesFixture, "typing_implements_alternatives")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    const char* before = R"(trait Named
end
trait Titled
end
class Doc() implements Named
end
local function any(): Doc?
    return nil
end
)";
    checkTypewriting(*this, before, "local d = any()\nlocal ok = d implements Named | Titled", kTypewriterAfter);
    checkTypewriting(
        *this,
        before,
        "local d = any()\nlocal label = match d\n    case implements Named | Titled then \"named\"\n    else \"other\"",
        kTypewriterAfter
    );
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a `match` statement narrows the subject in each arm,
// and after it when the arms it skipped leave
TEST_CASE_FIXTURE(BuiltinsFixture, "match_statements_narrow_like_if_chains")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    CheckResult result = check(R"(
        --!strict
        local function f(v: number | string | nil): number
            match v
                case is nil then
                    return 0
                case is string then
                    local s: string = v
                    return #s
            end
            local n: number = v
            return n
        end

        local function g(v: number?): string
            match const n = v
                case is nil then
                    return "none"
                when n > 0 then
                    local positive: number = n
                    return tostring(positive)
                else
                    return "other"
            end
        end

        print(f(1), g(1))
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a function whose last statement is a `match` with no
// `else` doesn't return on every path
TEST_CASE_FIXTURE(BuiltinsFixture, "a_match_statement_without_else_can_fall_through")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    CheckResult result = check(R"(
        --!strict
        local function f(v: number): string
            match v
                case is 1 then
                    return "one"
                case is 2 then
                    return "two"
            end
        end

        local function g(v: number): string
            match v
                case is 1 then
                    return "one"
                else
                    return "other"
            end
        end

        print(f(1), g(1))
    )");

    // one on `f`'s `end`, and one on the `match` that lets a value through
    LUAU_REQUIRE_ERROR_COUNT(2, result);
    for (const TypeError& error : result.errors)
        CHECK(get<FunctionExitsWithoutReturning>(error));
    CHECK_EQ(result.errors[1].location.begin.line, 3);
    CHECK(toString(result.errors[1]).find("Not all cases return 'string'.") == 0);
    CHECK(toString(result.errors[1]).find("'case other then'") != std::string::npos);
}

// Arms indented under `match` can close with an `end` at their indent before the match's `end`. A single `end` there
// still closes only the match, and the next `end` to its left closes the function.
TEST_CASE_FIXTURE(BuiltinsFixture, "indented_match_arms_can_close_with_their_own_end")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    CheckResult result = check(R"(
        --!strict
        local function f(v: number): string
            match v
                case is 1 then
                    return "one"
                else
                    return "other"
                end
            end
        end

        local function g(v: number): string
            match v
                case is 1 then
                    return "one"
                else
                    return "other"
                end
        end

        print(f(1), g(1))
    )");

    LUAU_REQUIRE_NO_ERRORS(result);

    for (AstStat* stat : getMainSourceModule()->root->body)
    {
        if (AstStatLocalFunction* fn = stat->as<AstStatLocalFunction>(); fn && fn->name->name == "f")
        {
            AstStatMatch* match = fn->func->body->body.data[0]->as<AstStatMatch>();
            REQUIRE(match);
            REQUIRE(match->armsEndLocation);
            CHECK_EQ(match->armsEndLocation->begin, Position(8, 16));
        }
        if (AstStatLocalFunction* fn = stat->as<AstStatLocalFunction>(); fn && fn->name->name == "g")
        {
            AstStatMatch* match = fn->func->body->body.data[0]->as<AstStatMatch>();
            REQUIRE(match);
            CHECK(!match->armsEndLocation);
        }
    }
}

TEST_CASE_FIXTURE(BuiltinsFixture, "typing_indented_match_arms_with_their_own_end")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    checkTypewriting(
        *this,
        kTypewriterBefore,
        "match maybe()\n    case is nil then\n        print(\"none\")\n    else\n        print(\"some\")\n    end\nend",
        kTypewriterAfter
    );
}

// A guard statement can start with a pattern, and narrows after it like the written-out test
TEST_CASE_FIXTURE(BuiltinsFixture, "a_guard_can_start_with_a_pattern")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuDoExpr, true},
    };

    CheckResult result = check(R"(
        local function f(r: unknown): number
            r is string and return 1
            r is number or return 2
            return r
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "typing_a_guard_that_starts_with_a_pattern")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuDoExpr, true},
    };

    checkTypewriting(
        *this,
        kTypewriterBefore,
        "local function f(r: unknown): number?\n    r is string and return 1\n    r is number or return nil\n    return r\nend",
        kTypewriterAfter
    );
}

// `is` with alternatives narrows like the `or` of its tests, and `is not` like the `and` of their negations
TEST_CASE_FIXTURE(ClassesFixture, "is_with_alternatives_narrows_the_value")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    CheckResult result = check(R"(
        class Point(public x: number)
        end
        class Circle(public radius: number)
        end
        local function f(v: Point | Circle | string, kind: "join" | "leave" | "kick")
            if v is Point | Circle then
                local shape: Point | Circle = v
            end
            if v is not Point | Circle then
                local text: string = v
            end
            if kind is "join" | "leave" then
                local k: "join" | "leave" = kind
            end
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "a_leave_first_guard_condition_can_be_a_pattern")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuDoExpr, true},
    };

    CheckResult result = check(R"(
        local function f(r: unknown): number
            return 1 if r is string
            return 2 if r is not number
            return r
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "typing_a_leave_first_guard_whose_condition_is_a_pattern")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuDoExpr, true},
    };

    checkTypewriting(
        *this,
        kTypewriterBefore,
        "local function f(r: unknown): number?\n    return 1 if r is string\n    return nil if r is not number\n    return r\nend",
        kTypewriterAfter
    );
}

// A `case` name binds the subject's value narrowed by the arm's pattern, and a last `case name` is the `else`
TEST_CASE_FIXTURE(BuiltinsFixture, "case_bindings_narrow_and_a_last_catch_all_is_the_else")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuDoExpr, true},
    };

    CheckResult result = check(R"(
        --!strict
        local function describe(v: string | number | boolean): string
            return match v
                case s is string then s
                case n is number when n > 10 then tostring(n + 1)
                case other then tostring(other)
        end
        local function first(xs: { number }): number?
            for _, x in xs do
                const r: number = match x
                    case is 0 then continue
                    case n when n < 0 then return nil
                    case n then n
                return r
            end
            return nil
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

// The value of a `case name` binding reads the hidden subject at the name's location, so a lookup there has to find the
// binding (hover, go to definition)
TEST_CASE_FIXTURE(BuiltinsFixture, "a_case_binding_is_found_at_its_name")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuDoExpr, true},
    };

    check(R"(
        local function describe(v: string | number): string
            match v
            case is string then
                return "string"
            case reason then
                return tostring(reason)
            end
        end
    )");

    SourceModule* sourceModule = getMainSourceModule();
    REQUIRE(sourceModule);
    ExprOrLocal found = findExprOrLocalAtPosition(*sourceModule, Position{5, 18});
    REQUIRE(found.getLocal());
    CHECK_EQ(found.getLocal()->name, "reason");
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a pattern narrows the same way with or without `is`.
// `const` and `local` say that a name binds. A `local` one can be assigned.
TEST_CASE_FIXTURE(ClassesFixture, "patterns_without_is_and_bindings_with_a_keyword")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    CheckResult result = check(R"(
        --!strict
        class Point(public x: number)
        end
        const kinds = { point = Point }

        local function describe(v: string | number | boolean | Point | nil): string
            match v
            case "a" | "b" then
                return "letter"
            case is string then
                return v
            case kinds.point then
                return tostring(v.x)
            case const n is number then
                return tostring(n + 1)
            case nil then
                return "nothing"
            case local other then
                other = false
                return tostring(other)
            end
        end
    )");
    LUAU_REQUIRE_NO_ERRORS(result);

    ParseResult constant = tryParse("local v = 1\nmatch v\ncase const n is number then\n    n = 2\nend\n");
    CHECK_EQ(constant.errors.size(), 1);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a name a pattern would bind can't be one that's taken.
// `const` and `local` bind it on purpose.
TEST_CASE_FIXTURE(ClassesFixture, "a_case_name_that_is_taken_is_an_error")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    struct Case
    {
        const char* before;
        // the name and what follows it, up to `then`
        const char* name;
        const char* rest;
        const char* after;
        size_t fixes;
    };
    const Case cases[] = {
        {"const LIMIT = 2\n", "LIMIT", "", "", 2},
        {"local limit = 2\n", "limit", "", "", 2},
        {"local limit = 2\n", "limit", " when v", "", 2},
        {"class Cat\nend\n", "Cat", "", "", 2},
        {"class Cat\nend\n", "Cat", " | string", "", 2},
        {"trait Named\nend\n", "Named", "", "", 2},
        // a class can be declared after the arm that names it
        {"", "Cat", "", "class Cat\nend\n", 2},
        {"", "None", "", "", 2},
        {"", "Some", "", "", 2},
        // before `is`, the name can only be a binding
        {"local limit = 2\n", "limit", " is number", "", 1},
        {"", "string", " is number", "", 1},
        {"", "Cat", " is number", "class Cat\nend\n", 1},
    };
    for (const Case& c : cases)
    {
        auto source = [&](const char* keyword)
        {
            return std::string(c.before) + "local v: unknown = 1\nmatch v\ncase " + keyword + c.name + c.rest + " then\n    print(1)\nend\n" + c.after;
        };
        INFO(source(""));

        ParseResult result = tryParse(source(""));
        REQUIRE_EQ(result.errors.size(), 1);
        const ParseError& error = result.errors[0];
        CHECK_NE(error.getMessage().find(c.name), std::string::npos);
        CHECK_EQ(error.getLocation().begin.column, 5);
        REQUIRE_EQ(error.getFixes().size(), c.fixes);
        CHECK_EQ(error.getFixes().back().replacement, "const ");
        if (c.fixes == 2)
            CHECK_EQ(error.getFixes().front().replacement, std::string_view(c.name) == "Named" ? "implements " : "is ");

        if (std::string_view(c.rest).find('|') == std::string_view::npos)
        {
            CHECK_EQ(tryParse(source("const ")).errors.size(), 0);
            CHECK_EQ(tryParse(source("local ")).errors.size(), 0);
        }
    }

    // a local that has gone out of scope, and `_`
    CHECK_EQ(tryParse("do\n    local x = 1\nend\nmatch 1\ncase x then\n    print(x)\nend\n").errors.size(), 0);
    CHECK_EQ(tryParse("for _, v in {1} do\n    match v\n    case _ then\n        print(v)\n    end\nend\n").errors.size(), 0);

    // names an embedder reserves
    ParseOptions options;
    options.reservedPatternNames.push_back("Vector3");
    CHECK_EQ(tryParse("match 1\ncase Vector3 then\n    print(1)\nend\n", options).errors.size(), 1);
    CHECK_EQ(tryParse("match 1\ncase Vector3 then\n    print(1)\nend\n").errors.size(), 0);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a builtin type's name needs `is` in a pattern, or `const` to
// bind it. The arm is checked as if it had the `is`.
TEST_CASE_FIXTURE(BuiltinsFixture, "a_builtin_type_after_case_needs_is")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuauIntegerType2, true},
    };

    for (const char* name :
         {"string",
          "number",
          "integer",
          "boolean",
          "buffer",
          "vector",
          "table",
          "thread",
          "userdata",
          "object",
          "class",
          "trait",
          "none"})
    {
        auto source = [&](const std::string& pattern)
        {
            return "local v: unknown = 1\nmatch v\ncase " + pattern + " then\n    print(" + name + ")\nend\nprint(v)\n";
        };
        INFO(name);

        CheckResult result = check(source(name));
        LUAU_REQUIRE_ERROR_COUNT(1, result);
        CHECK(get<SyntaxError>(result.errors[0]));

        ParseResult parsed = tryParse(source(name));
        REQUIRE_EQ(parsed.errors.size(), 1);
        const ParseError& error = parsed.errors[0];
        CHECK_EQ(error.getLocation(), Location{{2, 5}, {2, 5 + unsigned(strlen(name))}});
        CHECK_NE(error.getMessage().find(std::string("'case is ") + name + "'"), std::string::npos);
        CHECK_NE(error.getMessage().find(std::string("'case const ") + name + "'"), std::string::npos);
        REQUIRE_EQ(error.getFixes().size(), 2);
        CHECK_EQ(error.getFixes()[0].replacement, "is ");
        CHECK_EQ(error.getFixes()[1].replacement, "const ");

        for (const char* keyword : {"is ", "const ", "local "})
            CHECK(tryParse(source(std::string(keyword) + name)).errors.empty());
    }

    // alternatives take one `is` before the first
    for (const char* pattern : {"nil | string", "string | nil", "string | number", "1 | 2 | none", "string | function"})
    {
        std::string source = std::string("local v: unknown = 1\nmatch v\ncase ") + pattern + " when v then\n    print(v)\nend\n";
        INFO(source);
        CheckResult result = check(source);
        LUAU_REQUIRE_ERROR_COUNT(1, result);

        ParseResult parsed = tryParse(source);
        REQUIRE_EQ(parsed.errors.size(), 1);
        REQUIRE_EQ(parsed.errors[0].getFixes().size(), 1);
        CHECK_EQ(parsed.errors[0].getFixes()[0].replacement, "is ");
        CHECK_EQ(parsed.errors[0].getFixes()[0].range, Location{{2, 5}, {2, 5}});
        CHECK(tryParse(std::string("match 1\ncase is ") + pattern + " then\nend\n").errors.empty());
    }

    // patterns that can't name a variable, and types that can
    for (const char* pattern : {"nil", "true | false", "-1", "'text'", "function", "function | nil", "any", "unknown"})
    {
        CAPTURE(pattern);
        CHECK(tryParse(std::string("match 1\ncase ") + pattern + " then\nend\n").errors.empty());
    }

    // the name was meant as a variable, as a library, or as a test that narrows
    for (const char* body : {"print(number + 1)", "print(string.rep('x', 2))", "print(#v)"})
    {
        std::string type = std::string(body).find("number") == std::string::npos ? "string" : "number";
        std::string source = "local v: unknown = 1\nlocal s = match v\n    case " + type + " then " + body + "\n    else nil\nprint(s)\n";
        INFO(source);
        LUAU_REQUIRE_ERROR_COUNT(1, check(source));
    }
}

TEST_CASE_FIXTURE(BuiltinsFixture, "typing_builtin_types_without_is")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuDoExpr, true},
    };

    checkTypewriting(
        *this, kTypewriterBefore, "match maybe()\ncase is nil | number then\n    print(1)\ncase const number then\n    print(number)\nend", kTypewriterAfter
    );

    // typing an arm with the mistake reports only the mistake
    for (bool autocompleteEnd : {true, false})
    {
        for (const char* text :
             {"match maybe()\ncase number then\n    print(number + 1)\ncase nil | string then\n    print(2)\nend",
              "local label = match maybe()\n    case number | nil then \"small\"\n    case none then none\n    else 2"})
            CHECK_EQ(typewrite(*this, kTypewriterBefore, text, kTypewriterAfter, autocompleteEnd, {"is a builtin"}), "");
    }
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `is` is optional after `case`, and a pattern written with
// it means the same
TEST_CASE_FIXTURE(ClassesFixture, "patterns_with_is_narrow_like_the_ones_without")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    for (const char* is : {"is ", ""})
    {
        std::string source = R"(
            --!strict
            trait Named
                label = "named"
            end
            class Point(public x: number)
            end
            class Cat implements Named
            end
            const kinds = { point = Point }

            local function describe(v: string | number | boolean | Point | Cat | nil): string
                match v
                case @"a" | "b" then
                    return "letter"
                case is string then
                    return v
                case @kinds.point then
                    return tostring(v.x)
                case n is number then
                    return tostring(n + 1)
                case implements Named then
                    return v.label
                case @nil then
                    return "nothing"
                case @true then
                    return "yes"
                else
                    return "no"
                end
            end

            local function first(v: string | Point): number
                if v is Point then
                    return v.x
                end
                return match v
                    case @"one" then 1
                    case is string when #v > 3 then 2
                    else 3
            end
        )";
        for (size_t at = source.find('@'); at != std::string::npos; at = source.find('@'))
            source.replace(at, 1, is);

        INFO(source);
        CheckResult result = check(source);
        LUAU_REQUIRE_NO_ERRORS(result);
    }
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `const` or `local` with no name after it is one error on
// the keyword. The rest of the arm and the arms after it are still checked.
TEST_CASE_FIXTURE(ClassesFixture, "a_case_keyword_without_its_name_is_one_error")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    for (const char* keyword : {"const", "local"})
    {
        for (const char* rest : {"", " is number", " is number | string", " when v", " | nil"})
        {
            std::string arm = std::string("case ") + keyword + rest + " then";
            for (const std::string& source :
                 {"local v: unknown = 1\nmatch v\n" + arm + "\n    print(v)\ncase is string then\n    print(v)\nend\nprint(v)\n",
                  "local v: unknown = 1\nlocal s = match v\n    " + arm + " 1\n    else 2\nprint(s)\n"})
            {
                INFO(source);
                CheckResult result = check(source);
                LUAU_REQUIRE_ERROR_COUNT(1, result);
                const SyntaxError* error = get<SyntaxError>(result.errors[0]);
                REQUIRE(error);
                CHECK_NE(error->message.find(std::string("'") + keyword + "'"), std::string::npos);
                CHECK_NE(error->message.find("forget"), std::string::npos);
                CHECK_EQ(result.errors[0].location.begin.line, 2);
                CHECK_EQ(result.errors[0].location.end.column - result.errors[0].location.begin.column, 5);
            }
        }
    }

    // `const` can still be a value's name
    CHECK_EQ(tryParse("local const = { field = 1 }\nmatch 1\ncase const.field then\n    print(1)\nend\n").errors.size(), 0);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `case Cat` is one error that asks for `case is Cat`. The
// arm's body and the code after the `match` add no more errors.
TEST_CASE_FIXTURE(ClassesFixture, "a_class_after_case_without_is_does_not_cascade")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    const std::string before = "class Cat\n    lives = 9\nend\nclass Dog end\nlocal animals: Cat | Dog | nil = Cat {}\n";
    struct Case
    {
        const char* source;
        size_t errors;
    };
    for (const Case& c : {
             Case{"match animals\ncase Cat then\nend\n", 1},
             Case{"match animals\ncase Cat then\n    print(animals)\nelse\n    print('other')\nend\nprint(animals)\n", 1},
             Case{"match animals\ncase Cat then\n    print('cat')\ncase is Dog then\n    print('dog')\nend\n", 1},
             Case{"match animals\ncase Cat when animals then\n    print('cat')\nend\n", 1},
             Case{"match animals\ncase Cat | Dog then\n    print('pet')\nend\n", 1},
             Case{"match animals\ncase Cat | Dog | nil then\n    print('pet')\ncase is string then\n    print('text')\nend\n", 1},
             Case{"local s = match animals\n    case Cat then 'cat'\n    else 'other'\nprint(s)\n", 1},
             // one for each arm with the mistake
             Case{"match animals\ncase Cat then\n    print('cat')\ncase Dog then\n    print('dog')\nend\n", 2},
         })
    {
        std::string source = before + c.source;
        INFO(source);
        CheckResult result = check(source);
        LUAU_REQUIRE_ERROR_COUNT(c.errors, result);
        for (const TypeError& reported : result.errors)
        {
            const SyntaxError* error = get<SyntaxError>(reported);
            REQUIRE(error);
            CHECK_NE(error->message.find("'case is "), std::string::npos);
        }

        ParseResult parsed = tryParse(source);
        REQUIRE_EQ(parsed.errors.size(), c.errors);
        REQUIRE(!parsed.errors[0].getFixes().empty());
        CHECK_EQ(parsed.errors[0].getFixes().front().replacement, "is ");

        for (size_t at = source.find("case Cat"); at != std::string::npos; at = source.find("case Cat"))
            source.replace(at, 8, "case is Cat");
        for (size_t at = source.find("case Dog"); at != std::string::npos; at = source.find("case Dog"))
            source.replace(at, 8, "case is Dog");
        CHECK_EQ(tryParse(source).errors.size(), 0);
    }
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a test or a name after `|` is one syntax error. The arm's
// body can still use the name without a type error.
TEST_CASE_FIXTURE(ClassesFixture, "a_test_after_a_pattern_s_pipe_does_not_cascade")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuTraits, true},
    };

    const std::string before = "trait Loud end\nclass Cat\n    lives = 9\nend\nclass Dog implements Loud end\n"
                               "local animals: Cat | Dog | nil = Cat {}\nlocal other: Cat | Dog = Cat {}\n";
    for (const char* source : {
             "match animals\ncase is Cat | is Dog then\n    print(animals)\nend\n",
             "match animals\ncase is Cat | is not Dog then\n    print(animals)\nend\n",
             "match animals\ncase is Cat | implements Loud then\n    print(animals)\nend\n",
             "match animals\ncase implements Loud | is Cat then\n    print(animals)\nend\n",
             "match animals\ncase pet is Cat | is Dog then\n    print(pet)\nend\n",
             "match animals\ncase is Cat | pet is Dog then\n    print(pet)\nend\n",
             "match animals\ncase is Cat | const pet is Dog then\n    print(pet.lives)\nend\n",
             "match animals\ncase pet is Cat | pet is Dog then\n    print(pet)\nend\n",
             "match animals\ncase Cat | is Dog then\n    print('pet')\nend\n",
             "match animals\ncase Cat | nil | pet is Dog then\n    print(pet)\nend\n",
             "if animals is Cat | is Dog then\n    print(animals)\nend\n",
             "if animals is Cat | is not Dog then\n    print(animals)\nend\n",
             "if animals is Cat | implements Loud then\n    print(animals)\nend\n",
             "if animals is Cat | other is Dog then\n    print(animals, other)\nend\n",
         })
    {
        INFO(source);
        CheckResult result = check(before + source + "print(animals)\n");
        LUAU_REQUIRE_ERROR_COUNT(1, result);
        CHECK(get<SyntaxError>(result.errors[0]));
    }
}

TEST_CASE_FIXTURE(BuiltinsFixture, "typing_patterns_without_is")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuDoExpr, true},
    };

    checkTypewriting(
        *this,
        kTypewriterBefore,
        "local label = match maybe()\n    case 1 | 2 then \"small\"\n    case is number then \"big\"\n    case const other then tostring(other)",
        kTypewriterAfter
    );
    checkTypewriting(
        *this,
        kTypewriterBefore,
        "match maybe()\ncase nil then\n    print(1)\ncase local n is number then\n    n += 1\n    print(n)\nend",
        kTypewriterAfter
    );
    checkTypewriting(
        *this,
        kTypewriterBefore,
        "match maybe()\ncase const n when n then\n    print(n)\ncase const other then\n    print(other)\nend",
        kTypewriterAfter
    );
}

TEST_CASE_FIXTURE(BuiltinsFixture, "typing_case_bindings")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuDoExpr, true},
    };

    checkTypewriting(
        *this,
        kTypewriterBefore,
        "local label = match maybe()\n    case n is number when n > 0 then \"positive\"\n    case other then tostring(other)",
        kTypewriterAfter
    );
}

// Luwu: a parse error's suggested edit reaches the module's SyntaxError, where luwu-lsp offers it as a quick fix
TEST_CASE_FIXTURE(BuiltinsFixture, "syntax_errors_carry_their_quick_fixes")
{
    ScopedFastFlag sff{FFlag::DebugLuwuMatchExpressions, true};

    CheckResult result = check("local expr = (is true)");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    const SyntaxError* error = get<SyntaxError>(result.errors[0]);
    REQUIRE(error);
    REQUIRE_EQ(error->fixes.size(), 1);
    CHECK_EQ(error->fixes[0].title, "Add a left operand");
    CHECK_EQ(error->fixes[0].replacement, "foo ");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "code_too_complex_to_solve_reports_that_once")
{
    ScopedFastFlag sff{FFlag::DebugLuauForceOldSolver, false};
    // With this flag off, the unsolved types of this source are never used as operands
    ScopedFastFlag indexingErrors{FFlag::LuauIndexingIntoErrorGivesError, true};
    ScopedFastInt constraintLimit{FInt::LuauSolverConstraintLimit, 100};

    std::string source = "local x: any = nil\n";
    for (int i = 0; i < 1500; ++i)
        source += "if not x.a" + std::to_string(i) + " then return end\n";

    CheckResult result = check(source);

    // The solver gives up, so the later uses of the types it left unsolved aren't reported
    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK(get<CodeTooComplex>(result.errors[0]));
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): every arm that tests a field of the subject adds a level to the
// subject's type in the arms after it
TEST_CASE_FIXTURE(ClassesFixture, "many_match_arms_that_test_a_field_of_the_subject")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuClasses, true},
    };

    constexpr int kArmCount = 600;

    std::string source = "class C(public x: any) end\nlocal function f(v: C)\n";

    source += "local label = match v\n";
    for (int i = 0; i < kArmCount; ++i)
        source += "    case is C when v.x == " + std::to_string(i) + " then v.x\n";
    source += "    else 0\n";

    source += "match v\n";
    for (int i = 0; i < kArmCount; ++i)
        source += "case is C when v.x == " + std::to_string(i) + " then print(v.x)\n";
    source += "else\n    local wrong: nil = v\nend\nend\n";

    CheckResult result = check(source);

    // The one error shows that `v` is still a `C` after every arm
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    const TypeMismatch* mismatch = get<TypeMismatch>(result.errors[0]);
    REQUIRE(mismatch);
    CHECK_EQ("C", toString(mismatch->givenType));
}

#if !defined(_WIN32)
// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a `match` can have more arms than the type checker could
// visit by recursing once per arm. The small stack makes a few thousand arms enough to show it.
TEST_CASE_FIXTURE(BuiltinsFixture, "many_match_arms_dont_overflow_the_stack")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
    };

    constexpr int kArmCount = 8000;
    constexpr size_t kStackSize = 512 * 1024;

    std::string source = "local function g() return false end\nlocal function f() return 1 end\n";

    source += "local label = match f()\n";
    for (int i = 0; i < kArmCount; ++i)
        source += "    when g() then 1\n";
    source += "    else 0\n";

    source += "match f()\n";
    for (int i = 0; i < kArmCount; ++i)
        source += "when g() then g()\n";
    source += "else g()\nend\n";

    // Built here so that the thread only checks
    getFrontend();

    struct Job
    {
        BuiltinsFixture* fixture;
        const std::string* source;
        CheckResult result;
    };
    Job job{this, &source, {}};

    pthread_attr_t attributes;
    REQUIRE_EQ(pthread_attr_init(&attributes), 0);
    REQUIRE_EQ(pthread_attr_setstacksize(&attributes, kStackSize), 0);

    auto run = [](void* data) -> void*
    {
        Job* job = static_cast<Job*>(data);
        job->result = job->fixture->check(*job->source);
        return nullptr;
    };

    pthread_t thread;
    REQUIRE_EQ(pthread_create(&thread, &attributes, run, &job), 0);
    REQUIRE_EQ(pthread_join(thread, nullptr), 0);
    pthread_attr_destroy(&attributes);

    LUAU_REQUIRE_NO_ERRORS(job.result);
}
#endif

TEST_SUITE_END();
