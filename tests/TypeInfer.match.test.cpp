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
LUAU_FASTFLAG(LuwuDestructuring)
LUAU_FASTFLAG(DebugLuwuTryExpressions)
LUAU_FASTFLAG(LuwuDeclareStatements)
LUAU_FASTFLAG(LuwuNonePrimitive)
LUAU_FASTFLAG(DebugLuwuBuiltinClasses)
LUAU_FASTFLAG(DebugLuwuNestedDeclarations)
LUAU_FASTFLAG(DebugLuwuBundles)
LUAU_FASTFLAG(LuwuTableComprehensions)
LUAU_FASTFLAG(LuwuTraits)
LUAU_FASTFLAG(DebugLuwuTags)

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
                 "Patterns cannot have generic parameters (types are erased at runtime); try an 'is' test on a binding instead: "
                 "'b is Box(inner is string)'",
             },
             Case{
                 "class Box<T>(inner: T)\nend\nconst b = Box('hi')\nlocal n = match b\n    case is Box<string> then 1\n    else 2\n",
                 "Patterns cannot have generic parameters (types are erased at runtime); try an 'is' test on a binding instead: "
                 "'is Box(inner is string)'",
             },
             // a field the arguments don't type is skipped with `_`
             Case{
                 "class Pair<K, V>(label: string, key: K, value: V)\nend\nconst p = Pair('a', 1, 'b')\nlocal ok = p is Pair<number, string>\n",
                 "Patterns cannot have generic parameters (types are erased at runtime); try an 'is' test on a binding instead: "
                 "'p is Pair(_, key is number, value is string)'",
             },
             // a class without a primary constructor is tested by name
             Case{
                 "class Box<T>\n    inner: T\nend\nconst b = Box { inner = 1 }\nlocal ok = b is Box<number>\n",
                 "Patterns cannot have generic parameters (types are erased at runtime); try an 'is' test on a binding instead: "
                 "'b is Box {inner is number}'",
             },
             // `is` can't test a table type, and `is not` can't bind
             Case{
                 "class Box<T>(inner: T)\nend\nconst b = Box({})\nlocal ok = b is Box<{ number }>\n",
                 "Patterns cannot have generic parameters (types are erased at runtime); try an 'is' test on a binding instead",
             },
             Case{
                 "class Box<T>(inner: T)\nend\nconst b = Box('hi')\nlocal ok = b is not Box<string>\n",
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

TEST_CASE_FIXTURE(ClassesFixture, "type_tests_bind_fields_with_a_pattern")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuDestructuring, true},
    };

    CheckResult result = check(R"(
        class Point(public x: number, public y: number)
        end
        class Flag(public on: boolean)
        end

        local function f(p: Point | string): number
            if p is Point {x, y} then
                return x + y
            end
            return #p
        end

        local function g(v: Point | Flag): string
            return match v
                case is Point {x, y as py} when x > 0 then tostring(x + py)
                case is Flag {on} then tostring(on)
                else "other"
        end

        local function make(): Point | string
            return "s"
        end

        local function h(): number
            if make() is Point {x} then
                return x
            end
            return 0
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(Fixture, "a_pattern_binds_only_as_the_whole_condition")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDestructuring, true},
    };

    struct Case
    {
        const char* source;
        const char* message;
    };
    for (const Case& c : {
             Case{
                 "local ok, p, Point\nif ok and p is Point {x} then end\n",
                 "A '{...}' after an 'is' pattern binds names only when the pattern is the whole condition; join other conditions with 'when'",
             },
             Case{
                 "local p, Point\nlocal b = p is Point {x}\n",
                 "Can't bind names here: an 'is' pattern's '{...}' binds only as the condition of an 'if', 'while', 'when' or 'case'",
             },
             Case{
                 "local p, Point\nif p is not Point {x} then end\n",
                 "'is not' has no fields to bind; remove the '{...}'",
             },
         })
    {
        INFO(c.source);
        ParseResult result = tryParse(c.source);
        REQUIRE_EQ(result.errors.size(), 1);
        CHECK_EQ(result.errors[0].getMessage(), c.message);
    }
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

// Luwu exhaustive fallthrough: a `match` without an `else`, or an `if` chain of `is` patterns, whose arms cover every
// value of the subject's type doesn't fall through
TEST_CASE_FIXTURE(BuiltinsFixture, "an_exhaustive_match_or_is_chain_doesnt_fall_through")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    CheckResult result = check(R"(
        --!strict
        local function viaMatch(v: string | number): number
            match v
                case is string then
                    return 1
                case is number then
                    return 2
            end
        end

        local function viaNamedMatch(v: string | number): number
            match const w = v
                case is string then
                    return 1
                case is number then
                    return 2
            end
        end

        local function viaIs(v: string | number): number
            if v is string then
                return 1
            elseif v is number then
                return 2
            end
        end

        local function missed(v: string | number | boolean): number
            match v
                case is string then
                    return 1
                case is number then
                    return 2
            end
        end

        print(viaMatch, viaNamedMatch, viaIs, missed)
    )");

    // `missed` lets a boolean through: one error on its `end`, and one on the `match`
    LUAU_REQUIRE_ERROR_COUNT(2, result);
    for (const TypeError& error : result.errors)
        CHECK(get<FunctionExitsWithoutReturning>(error));
    CHECK_EQ(result.errors[0].location.begin.line, 35);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "an_exhaustive_match_typewriting")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    checkTypewriting(
        *this,
        "",
        "local function f(v: string | number): number\n"
        "match v\n"
        "case is string then\n"
        "return 1\n"
        "case is number then\n"
        "return 2\n"
        "end\n"
        "end\n"
        "print(f)",
        "\nlocal after = 2\nprint(after)\n"
    );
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

TEST_CASE_FIXTURE(ClassesFixture, "typing_nested_patterns_without_is")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDestructuring, true},
    };

    for (const char* line : {"if pair is Box(Box(const first)) then print(first) end", "if pair is Box {const value} then print(value) end"})
        checkTypewriting(*this, "class Box(public value: unknown) end\nlocal pair: unknown = ...\n", line, "\nreturn pair\n");

    // typing the mistake reports only the mistake
    for (bool autocompleteEnd : {true, false})
    {
        for (const char* line : {"if pair is Box(number) then print(number) end", "if pair is Box(Box(nil | string)) then print(string) end"})
        {
            const char* before = "class Box(public value: unknown) end\nlocal pair: unknown = ...\n";
            CHECK_EQ(typewrite(*this, before, line, "\nreturn pair\n", autocompleteEnd, {"is a builtin"}), "");
        }
    }
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `is` is optional inside a pattern, and a pattern written
// with it means the same
TEST_CASE_FIXTURE(ClassesFixture, "nested_patterns_with_is_narrow_like_the_ones_without")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDestructuring, true},
    };

    for (const char* is : {"is ", ""})
    {
        std::string source = R"(
            --!strict
            class Name(public first: string)
            end
            class Cat(public name: Name, public age: number?)
            end

            local function describe(v: Cat | Name | nil): string
                match v
                case @Cat(@Name(first), age is number) then
                    return first .. tostring(age + 1)
                case @Cat {name as @Name(const first), age as @nil} then
                    return first
                case is Name(local first) then
                    first = first .. "!"
                    return first
                else
                    return "none"
                end
            end

            local function first_name(v: Cat | Name): string
                if v is Name(first is string) then
                    return first
                elseif v is Cat(@Name(first)) then
                    return first
                end
                return ""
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
// the keyword, wherever a pattern can bind. So is a name with alternatives.
TEST_CASE_FIXTURE(ClassesFixture, "a_nested_keyword_without_its_name_is_one_error")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDestructuring, true},
    };

    const std::string classes = "class Name(public first: string)\nend\nclass Cat(public name: Name, public age: number)\nend\nlocal x: unknown = 1\n";
    for (const char* keyword : {"const", "local"})
    {
        for (const char* pattern :
             {"Name(@)",
              "Cat(@, const age)",
              "Cat(const name, @)",
              "Cat(Name(@), age)",
              "Name(@ is string)",
              "Name(@ | nil)",
              "Name(@ | is nil | Cat)",
              "Name(@ other | nil)",
              "Name {@}",
              "Cat {@, age}",
              "Name {first as @}",
              "Cat {name as @, age as const years}"})
        {
            std::string written = pattern;
            written.replace(written.find('@'), 1, keyword);
            for (const std::string& source :
                 {classes + "if x is " + written + " then\n    print('yes')\nend\nprint(x)\n",
                  classes + "match x\ncase " + written + " then\n    print('yes')\nelse\n    print('no')\nend\nprint(x)\n",
                  classes + "local ok = match x\n    case is " + written + " then 1\n    else 2\nprint(ok)\n"})
            {
                INFO(source);
                CheckResult result = check(source);
                LUAU_REQUIRE_ERROR_COUNT(1, result);
                const SyntaxError* error = get<SyntaxError>(result.errors[0]);
                REQUIRE(error);
                bool named = written.find("other") != std::string::npos;
                std::string expected = named ? "'other' binds every value" : std::string("name after '") + keyword + "'";
                CHECK_NE(error->message.find(expected), std::string::npos);
            }
        }
    }
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a test or a name after a nested pattern's `|` is one
// syntax error. The body can still use every name without a type error.
TEST_CASE_FIXTURE(ClassesFixture, "a_test_after_a_nested_pattern_s_pipe_does_not_cascade")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::LuwuTraits, true},
    };

    const char* remove = "Remove the 'is' after '|'";
    const char* bind = "'n' can't bind after '|'. Write the name before the first alternative";
    const char* separate = "test in a separate 'case' or condition";
    struct Case
    {
        const char* pattern;
        const char* message;
        // the local the body reads
        const char* used;
    };
    const std::string before = "--!strict\ntrait Loud end\nclass Cat\nend\nclass Dog implements Loud end\n"
                               "class Name(public first: unknown)\nend\nclass Pair(public first: unknown, public second: unknown)\nend\n"
                               "local x: unknown = 1\n";
    for (const Case& c : {
             Case{"Name(is Cat | is Dog)", remove, "x"},
             Case{"Name(n is Cat | is Dog)", remove, "n"},
             Case{"Name(const n is Cat | is nil)", remove, "n"},
             Case{"Name(nil | is Dog)", remove, "x"},
             Case{"Name {first as n is Cat | is Dog}", remove, "n"},
             Case{"Name(n) | is Pair(n, _)", remove, "n"},
             Case{"Name(is Cat | is not Dog)", separate, "x"},
             Case{"Name(is Cat | implements Loud)", separate, "x"},
             Case{"Name(is Cat | n is Dog)", bind, "n"},
             Case{"Name(is Cat | const n is Dog)", bind, "n"},
             Case{"Name(is Cat | local n)", bind, "n"},
             Case{"Name(n is Cat | n is Dog)", bind, "n"},
         })
    {
        for (std::string head : {"if x is ", "match x\ncase is ", "match x\ncase "})
        {
            std::string source = before + head + c.pattern + " then\n    print(" + c.used + ")\nend\nprint(x)\n";
            INFO(source);
            CheckResult result = check(source);
            LUAU_REQUIRE_ERROR_COUNT(1, result);
            const SyntaxError* error = get<SyntaxError>(result.errors[0]);
            REQUIRE(error);
            CHECK_NE(error->message.find(c.message), std::string::npos);
        }
    }
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a pattern can bind the names `typeof` gives the builtin
// classes' objects. A local, class, or tag with one of those names is still taken. So are the reserved names.
TEST_CASE_FIXTURE(ClassesFixture, "patterns_bind_the_names_of_builtin_class_tags")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuTags, true},
    };

    const std::string before = "--!strict\nlocal x: unknown = 1\n";
    for (std::string name : {"vec", "bundle", "vecdeque", "orderedmap", "text"})
    {
        const std::string holder = before + "class Holder(public " + name + ": unknown)\nend\n";
        const std::string body = " then\n    print(" + name + ")\nend\n";
        for (const std::string& arm : {
                 "match x\ncase " + name + body,
                 "match x\ncase Holder(" + name + ")" + body,
                 "match x\ncase Holder {" + name + "}" + body,
                 "if x is Holder(" + name + ")" + body,
             })
        {
            const std::string source = holder + arm;
            INFO(source);
            LUAU_REQUIRE_NO_ERRORS(check(source));
        }

        // still a test after `is`
        if (name != "text")
            LUAU_REQUIRE_NO_ERRORS(check(before + "print(x is " + name + ")\n"));

        const std::string arm = "match x\ncase " + name + " then\n    print(x)\nend\n";
        for (const std::string& declaration : {"local " + name + " = 1\n", "class " + name + "\nend\n", "tag " + name + "\n"})
        {
            INFO(declaration);
            CheckResult taken = check(before + declaration + arm);
            LUAU_REQUIRE_ERROR_COUNT(1, taken);
            const SyntaxError* error = get<SyntaxError>(taken.errors[0]);
            REQUIRE(error);
            CHECK_NE(error->message.find("Write 'case const " + name + "'"), std::string::npos);
        }
    }

    for (std::string name : {"Some", "None", "Ok", "Err"})
    {
        CheckResult reserved = check(before + "match x\ncase " + name + " then\n    print(x)\nend\n");
        LUAU_REQUIRE_ERROR_COUNT(1, reserved);
        CHECK(get<SyntaxError>(reserved.errors[0]));
    }
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): in `Name(limit is string)`, a `limit` that's already taken
// is one error. Uses of `limit` after it have the type the pattern tests.
TEST_CASE_FIXTURE(ClassesFixture, "a_taken_name_with_a_test_does_not_cascade")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDestructuring, true},
    };

    const std::string before = "--!strict\nclass Name(public first: unknown)\nend\nlocal limit = 5\nlocal x: unknown = 1\n";
    for (const char* source :
         {"if x is Name(limit is string) then\n    local text: string = limit\n    print(text)\nend\nprint(limit + 1)\n",
          "if x is Name {first as limit is string} then\n    local text: string = limit\n    print(text)\nend\nprint(limit + 1)\n",
          "match x\ncase Name(limit is string) then\n    local text: string = limit\n    print(text)\nend\nprint(limit + 1)\n",
          "match x\ncase limit is string then\n    local text: string = limit\n    print(text)\nend\nprint(limit + 1)\n",
          "local ok = x is Name(limit is string)\nprint(ok, limit + 1)\n"})
    {
        INFO(source);
        CheckResult result = check(before + source);
        LUAU_REQUIRE_ERROR_COUNT(1, result);
        const SyntaxError* error = get<SyntaxError>(result.errors[0]);
        REQUIRE(error);
        CHECK_NE(error->message.find("const limit"), std::string::npos);
    }
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): names bound by a pattern inside an `and` are one error, and
// reading them adds no type errors. A name that's also taken is a second mistake and gets a second error.
TEST_CASE_FIXTURE(ClassesFixture, "names_bound_inside_an_and_do_not_cascade")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDestructuring, true},
    };

    struct Case
    {
        const char* condition;
        size_t errors;
    };
    const std::string before = "--!strict\nclass Name(public first: unknown)\nend\nclass Box(public value: unknown)\nend\n"
                               "local function get(): unknown\n    return 1\nend\nlocal limit = 5\nlocal x: unknown = 1\n";
    for (const Case& c : {
             Case{"limit > 1 and x is Name(n)", 1},
             Case{"limit > 1 and x is Name(const n)", 1},
             Case{"limit > 1 and x is Name(n is string)", 1},
             Case{"limit > 1 and x is Name {first as n}", 1},
             Case{"limit > 1 and x is Box(Name(n))", 1},
             Case{"limit > 1 and get() is Name(n)", 1},
             Case{"limit > 1 and x is Name(limit is string)", 2},
         })
    {
        INFO(c.condition);
        std::string name = c.errors == 1 ? "n" : "limit";
        CheckResult result = check(before + "if " + c.condition + " then\n    print(" + name + ")\nend\n");
        REQUIRE_EQ(result.errors.size(), c.errors);
        for (const TypeError& error : result.errors)
            CHECK(get<SyntaxError>(error));
    }
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `Box(Cat)` is one error that asks for `is Cat`
TEST_CASE_FIXTURE(ClassesFixture, "a_nested_class_without_is_does_not_cascade")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDestructuring, true},
    };

    for (const char* pattern : {"Box(Cat)", "Box(Cat | Dog)", "Box(Cat, const other)", "Box {value as Cat}"})
    {
        std::string source = "class Cat end\nclass Dog end\nclass Box(public value: unknown, public other: unknown)\nend\nlocal x: unknown = 1\nmatch x\n";
        source += std::string("case ") + pattern + " then\n    print('yes')\ncase is Dog then\n    print('dog')\nend\nprint(x)\n";
        INFO(source);
        CheckResult result = check(source);
        LUAU_REQUIRE_ERROR_COUNT(1, result);
        const SyntaxError* error = get<SyntaxError>(result.errors[0]);
        REQUIRE(error);
        CHECK_NE(error->message.find("is Cat"), std::string::npos);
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
        {FFlag::LuwuDestructuring, true},
    };

    const std::string before = "trait Loud end\nclass Cat\n    lives = 9\nend\nclass Dog(public name: string) implements Loud end\n"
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
             "match animals\ncase Cat | Dog(name) then\n    print(name)\nend\n",
             "match animals\ncase pet | Dog(name) then\n    print(pet, name)\nend\n",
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

TEST_CASE_FIXTURE(ClassesFixture, "typing_nested_alternatives")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::LuwuClasses, true},
    };

    const std::string before = "class Box(public value: unknown)\nend\nlocal x: unknown = 1\n";
    checkTypewriting(*this, before, "local ok = x is Box(is 1 | nil | 2)", "\nreturn x\n");
    checkTypewriting(*this, before, "if x is Box(n is 1 | nil) then\n    print(n)\nend", "\nreturn x\n");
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

TEST_CASE_FIXTURE(ClassesFixture, "typing_type_test_patterns")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuDestructuring, true},
    };

    const char* before = R"(class Point(public x: number, public y: number)
end
local function get(): Point | string
    return "s"
end
)";

    checkTypewriting(*this, before, "local v = get()\nif v is Point {x, y as py} then\n    print(x + py)\nend", kTypewriterAfter);
    checkTypewriting(
        *this,
        before,
        "local v = get()\nlocal n = match v\n    case is Point {x} when x > 0 then x\n    else 0",
        kTypewriterAfter
    );
    checkTypewriting(*this, before, "local v = get()\nif v is Point(x, y) then\n    print(x + y)\nend", kTypewriterAfter);
    checkTypewriting(
        *this,
        before,
        "local v = get()\nlocal n = match v\n    case is Point(x) when x > 0 then x\n    else 0",
        kTypewriterAfter
    );
}

// Luwu Destructuring (rfcs/destructuring.md): `is Class(a, b)` binds a primary constructor's fields by position
TEST_CASE_FIXTURE(ClassesFixture, "type_tests_bind_by_position_with_a_pattern")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuDestructuring, true},
    };

    CheckResult result = check(R"(
        class Point(public x: number, public y: number)
        end
        class Named(public name: string)
        end

        local function f(p: Point | string): number
            if p is Point(x, y) then
                return x + y
            end
            return #p
        end

        local function g(v: Point | Named): string
            return match v
                case is Point(x, py) when x > 0 then tostring(x + py)
                case is Named(name) then name
                else "other"
        end

        local function make(): Point | Named
            return Named("n")
        end

        local function h(): string
            if make() is Named(n) then
                return n
            end
            return ""
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(Fixture, "positional_type_test_mistakes_get_one_error")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDestructuring, true},
    };

    struct Case
    {
        const char* source;
        const char* message;
    };
    for (const Case& c : {
             Case{
                 "local ok, p, Point\nif ok and p is Point(x) then end\n",
                 "A '(...)' after an 'is' pattern binds names only when the pattern is the whole condition; join other conditions with 'when'",
             },
             Case{
                 "local p, Point\nlocal ok = p is Point(x)\n",
                 "Can't bind names here: an 'is' pattern's '(...)' binds only as the condition of an 'if', 'while', 'when' or 'case'",
             },
             Case{
                 "local p, Point\nif p is not Point(x) then end\n",
                 "'is not' has no elements to bind; remove the '(...)'",
             },
             // destructuring's spelling still binds, so nothing below reports the names as unknown
             Case{
                 "local p, result\nif p is result.err.(e) then print(e) end\n",
                 "Remove the '.': a pattern after 'is' is written 'result.err(...)'",
             },
             Case{
                 "local p, Pod\nif p is Pod.{x} then print(x) end\n",
                 "Remove the '.': a pattern after 'is' is written 'Pod {...}'",
             },
             // an annotation in a pattern would only claim the type, so it asks for the test
             Case{
                 "local c, Cat\nif c is Cat(name: string) then print(name) end\n",
                 "Type annotations are not valid in this position, use 'name is string' here to perform a runtime check within this pattern",
             },
             Case{
                 "local p, Pod\nif p is Pod {x: number, y} then print(x, y) end\n",
                 "Type annotations are not valid in this position, use 'x is number' here to perform a runtime check within this pattern",
             },
             Case{
                 "local v\nif v is .(a, b: Point?) then print(a, b) end\n",
                 "Type annotations are not valid in this position, use 'b is Type' here to perform a runtime check within this pattern",
             },
         })
    {
        INFO(c.source);
        ParseResult result = tryParse(c.source);
        REQUIRE_EQ(result.errors.size(), 1);
        CHECK_EQ(result.errors[0].getMessage(), c.message);
    }

    // the class is a name or a dotted path, so the parentheses after it are always a pattern
    ParseResult pattern = tryParse("local p, result\nif p is result.err(e) then print(e) end\n");
    CHECK(pattern.errors.empty());
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a pattern that binds names is still only a condition
// inside a guard, a `give` or a call's argument
TEST_CASE_FIXTURE(Fixture, "patterns_bind_only_as_conditions_inside_guards_and_gives")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuTableComprehensions, true},
    };

    const std::string prelude = "class P(public a: number) end\nlocal x = P(1)\n";
    const char* message = "Can't bind names here: an 'is' pattern's '(...)' binds only as the condition of an 'if', 'while', 'when' or 'case'";

    for (const char* body : {
             "for i = 1, 2 do\n    continue if not (x is P(a))\nend\n",
             "for i = 1, 2 do\n    continue if x is P(a)\nend\n",
             "local y = do\n    give x is P(a)\n",
             "assert(x is P(a))\n",
             "print(x is P(a))\n",
         })
    {
        INFO(body);
        ParseResult result = tryParse(prelude + body);
        REQUIRE_EQ(result.errors.size(), 1);
        CHECK_EQ(result.errors[0].getMessage(), message);
    }

    // a comprehension's `when` is a condition, so the pattern binds there
    ParseResult comprehension = tryParse(prelude + "local t = { for i = 1, 2 when x is P(a) give a }\n");
    CHECK(comprehension.errors.empty());
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a binding in a pattern can be tested in turn, and the
// test narrows it
TEST_CASE_FIXTURE(ClassesFixture, "bindings_in_a_pattern_take_type_tests")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuDestructuring, true},
    };

    CheckResult result = check(R"(
        --!strict
        class Cat(public name: string, public age: number?)
        end
        class Box(public inner: unknown)
        end

        local function age_of(c: Cat): number
            if c is Cat(name, age is number) then
                return age
            end
            return 0
        end

        local function unbox(b: Box): string
            if b is Box { inner as _ is Box(inner is string) } then
                return inner
            end
            return ""
        end

        local function kind(c: Cat): string
            return match c
                case is Cat(name is "Taz" | "Nanuk") then name
                case is Cat(age is nil) then "ageless"
                else "cat"
        end

        local function whole(n: unknown): boolean
            return n is integer
        end

        local function sum(v: vector | string): number
            if v is vector { x, y, z } then
                return x + y + z
            end
            return 0
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `.(a, b)` after `is` tests for a bundle of exactly that
// many values and binds them by position; `..` allows more, and `.. as rest` binds them
TEST_CASE_FIXTURE(BuiltinsFixture, "bundle_patterns_bind_by_position")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    CheckResult result = check(R"(
        --!strict
        local function label(v: .(string, number) | string): string
            if v is .(name, count) then
                return name .. tostring(count)
            end
            return "none"
        end
        local function first(v: unknown)
            return match v
                case is .(a, b) when a is "a" | "b" then b
                case is .(a, .. as rest) then rest
                case other then other
        end
        local function rest(v: unknown): number
            if v is .(a, .. as others) then
                return #others
            end
            return 0
        end
        local l = label(.("x", 1))
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("l")), "string");
}

TEST_CASE_FIXTURE(Fixture, "bundle_pattern_mistakes_get_one_error")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuDestructuring, true},
    };

    for (const char* source : {
             "local v\nlocal c = v is not .(z)\n",
             "local v\nlocal d = v is .(w)\n",
             "local v\nif v is .(a, .., b) then end\n",
         })
    {
        INFO(source);
        ParseResult result = tryParse(source);
        CHECK_EQ(result.errors.size(), 1);
    }
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): alternatives may bind different names. A name gets the
// union of what the alternatives that bind it give, and is optional when one of them doesn't bind it.
TEST_CASE_FIXTURE(ClassesFixture, "alternatives_bind_names")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuDestructuring, true},
    };

    CheckResult result = check(R"(
        --!strict
        class Cat(public name: string, public lives: number)
        end
        class Dog(public name: string)
        end
        class Box(public inner: unknown)
        end

        local function countlives(v: Cat | Dog | string): number
            if v is Cat(name, lives) | Dog(name) then
                local n: string = name
                local l: number? = lives
                local wrong: number = lives
                return #n
            end
            return 0
        end

        local function unbox(b: Box): string
            if b is Box(inner is Cat(name, count) | Dog(name)) then
                local c: number? = count
                return name
            end
            return ""
        end
    )");

    // `lives` is `nil` when a `Dog` matched
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(get<TypeMismatch>(result.errors[0]));
    CHECK_EQ(result.errors[0].location.begin.line, 13);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a bundle pattern narrows the value to the bundles of
// its size, so alternatives of different sizes read each position only from the bundles that have it
TEST_CASE_FIXTURE(BuiltinsFixture, "bundle_alternatives_narrow_by_size")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    CheckResult result = check(R"(
        --!strict
        local function either(v: .(string, number) | .(string, number, boolean)): string
            if v is .(x, y) | .(x, y, z) then
                local s: string = x
                local n: number = y
                local b: boolean? = z
                return s
            end
            return ""
        end
        local function exact(v: .(string, number) | .(string, number, boolean)): number
            if v is .(a, b) then
                local pair: .(string, number) = v
                return b
            end
            return 0
        end
        local function anything(v: unknown): string
            if v is .(k is string, n) then
                return k
            end
            return ""
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a pattern whose fields bind nothing is a plain test, valid
// wherever a value goes. One that binds a name still binds only as a condition.
TEST_CASE_FIXTURE(Fixture, "patterns_that_bind_nothing_test_anywhere")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDestructuring, true},
    };

    for (const char* source : {
             "local p, Box\nlocal ok = p is Box(is string)\n",
             "local p, Box\nlocal ok = p is Box(_ is Box(is number), _)\n",
             "local p, Box\nprint(p is not Box(is string), p is Box(is nil) | Box(is .(is string, _)))\n",
             "local ok, p, Box\nif ok and p is Box(is string) then end\n",
             "local p, Box, Pod\nif p is Box(is string) and p is Pod { x as _ is number } then end\n",
         })
    {
        INFO(source);
        ParseResult result = tryParse(source);
        CHECK(result.errors.empty());
    }

    ParseResult binds = tryParse("local p, Box\nlocal ok = p is Box(is Box(inner))\n");
    REQUIRE_EQ(binds.errors.size(), 1);
    CHECK_EQ(
        binds.errors[0].getMessage(),
        "Can't bind names here: an 'is' pattern's '(...)' binds only as the condition of an 'if', 'while', 'when' or 'case'"
    );
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a pattern that binds nothing is a boolean, and narrows the
// value in a condition
TEST_CASE_FIXTURE(ClassesFixture, "patterns_that_bind_nothing_are_booleans")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuDestructuring, true},
    };

    CheckResult result = check(R"(
        --!strict
        class Box(public inner: unknown)
        end
        local function make(): Box | string
            return Box("s")
        end
        local x = make()
        const ok = x is Box(is string)
        const nested = make() is Box(is Box(is number))
        const not_text = x is not Box(is string)
        if x is Box(is string) then
            local b: Box = x
            print(b)
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("ok")), "boolean");
    CHECK_EQ(toString(requireType("nested")), "boolean");
    CHECK_EQ(toString(requireType("not_text")), "boolean");

    const char* before = R"(class Box(public inner: unknown)
end
local function make(): Box | string
    return Box("s")
end
local x = make()
)";
    checkTypewriting(*this, before, "const ok = x is Box(is string)\nprint(ok)", kTypewriterAfter);
    checkTypewriting(*this, before, "const ok = make() is Box(is Box(_ is number))\nprint(ok)", kTypewriterAfter);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `is <pattern>` in a position narrows the value there
// like `_ is <pattern>`, and the names inside it bind
TEST_CASE_FIXTURE(ClassesFixture, "is_patterns_in_positions_narrow_and_bind")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuDestructuring, true},
    };

    CheckResult result = check(R"(
        --!strict
        class NotFound(public path: string)
        end
        class Failed(public problem: unknown)
        end

        local function path_of(r: Failed): string
            if r is Failed(is NotFound(path)) then
                return path
            end
            return match r
                case is Failed(is string) then "message"
                case is Failed(_ is NotFound(missing)) then missing
                else ""
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);

    const char* before = R"(class NotFound(public path: string)
end
class Failed(public problem: unknown)
end
local function failure(): Failed
    return Failed(NotFound("x"))
end
)";
    checkTypewriting(*this, before, "local r = failure()\nif r is Failed(is NotFound(path)) then\n    print(path)\nend", kTypewriterAfter);
    checkTypewriting(
        *this,
        before,
        "local label = match failure()\n    case is Failed(is NotFound(path)) then path\n    else \"other\"",
        kTypewriterAfter
    );
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `_` in a pattern binds nothing, so the test that reads
// its value isn't a read of a placeholder
TEST_CASE_FIXTURE(Fixture, "a_placeholder_in_a_pattern_binds_nothing")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDestructuring, true},
    };

    LintResult result = lint(R"(
local Box, b = ...
if b is Box { inner as _ is Box(inner is string) } then
    print(inner)
end
if b is Box(_, count is number) then
    print(count)
end
)");

    for (const LintWarning& warning : result.warnings)
        CHECK_MESSAGE(warning.code != LintWarning::Code_PlaceholderRead, warning.text);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "typing_bundle_patterns")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    const char* before = "local function pair(): .(number, string) | string\n    return \"x\"\nend\n";
    checkTypewriting(
        *this,
        before,
        "local label = match pair()\n    case is .(n, s) then tostring(n) .. s\n    case other then other",
        kTypewriterAfter
    );
    checkTypewriting(*this, before, "local v = pair()\nif v is .(n, .. as rest) then\n    print(n, rest)\nend", kTypewriterAfter);
}

TEST_CASE_FIXTURE(ClassesFixture, "typing_tested_bindings")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuDestructuring, true},
    };

    const char* before = "class Cat(public name: string, public age: number?)\nend\nlocal function get(): Cat | string\n    return \"x\"\nend\n";
    checkTypewriting(*this, before, "local v = get()\nif v is Cat(name, age) | \"x\" then\n    print(name, age)\nend", kTypewriterAfter);
    checkTypewriting(*this, before, "local v = get()\nif v is Cat(name, age is number) then\n    print(name, age + 1)\nend", kTypewriterAfter);
    checkTypewriting(*this, before, "local v = get()\nif v is Cat { name is \"Taz\" | \"Nanuk\" } then\n    print(name)\nend", kTypewriterAfter);
}


// Luwu Tags (rfcs/tags.md): a pattern can test a tag's value without binding it. The position it reads isn't written in
// the source and isn't checked against `.0`.
TEST_CASE_FIXTURE(BuiltinsFixture, "patterns_test_the_value_of_a_tag")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true},
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuTags, true},
    };

    CheckResult result = check(R"(
        tag Top(v: number | string)
        tag Other
        local function text(value: Top | Other): boolean
            return value is Top(is "x")
        end
        local function kind(value: Top | Other): string
            return match value
                case is Top(is 5) then "five"
                case is Top(is string) then "string"
                else "other"
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

// Luwu Tags (rfcs/tags.md): `is` narrows to the tags a declaration makes. A failed one rules them out, unless the tag is
// declared in a function: the value can be another call's tag.
TEST_CASE_FIXTURE(BuiltinsFixture, "patterns_narrow_tags")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true},
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuTags, true},
    };

    CheckResult result = check(R"(
        tag Top(v: number)
        tag Other
        local function outside(value: Top | Other)
            if value is Top then
                local yes = value
            else
                local no = value
            end
            if value is Other then
                return
            end
            local rest = value
        end
        local function inside()
            tag In(v: number)
            tag Rest
            return function(value: In | Rest)
                if value is In then
                    local yes = value
                else
                    local no = value
                end
                if value is Rest then
                    return
                end
                local rest = value
            end
        end
        local five = Top(5)
        local function values(value: Top | Other, kind: tag)
            if value is five then
                local yes = value
            else
                local no = value
            end
            if value is not kind then
                local no = value
            end
            return match value
                case is Top(inner) then inner
                else "other"
        end
        local given = values(five, Top)
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("Top", toString(requireTypeAtPosition({5, 28})));
    CHECK_EQ("Other", toString(requireTypeAtPosition({7, 27})));
    CHECK_EQ("Top", toString(requireTypeAtPosition({12, 25})));
    CHECK_EQ("In", toString(requireTypeAtPosition({19, 32})));
    CHECK_EQ("In | Rest", toString(requireTypeAtPosition({21, 31})));
    CHECK_EQ("In | Rest", toString(requireTypeAtPosition({26, 29})));
    CHECK_EQ("Top", toString(requireTypeAtPosition({32, 28})));
    CHECK_EQ("Other | Top", toString(requireTypeAtPosition({34, 27})));
    CHECK_EQ("Other | Top", toString(requireTypeAtPosition({37, 27})));
    CHECK_EQ("number | string", toString(requireType("given")));
}


// Luwu try expressions: `try` takes the whole type test after it, so its pattern can't bind; the one error says to put
// the `try` in parentheses, and the names it would have bound report nothing more
TEST_CASE_FIXTURE(BuiltinsFixture, "try_around_a_type_test_asks_for_parentheses")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    CheckResult result = check(R"(
        local function read(path: string): string
            return path
        end
        local f = if try read("x") is Ok(content) then content else nil
        local s = "x"
        local g = if try s is .(whole, ..) then whole else nil
    )");

    // With the library default flags, BuiltinsFixture has no `class` global, which the test `Ok(...)` calls
    size_t syntaxErrors = 0;
    for (const TypeError& error : result.errors)
    {
        INFO(toString(error));
        if (get<SyntaxError>(error))
        {
            syntaxErrors++;
            CHECK(toString(error).find("(try ") != std::string::npos);
        }
        else
        {
            const UnknownSymbol* unknown = get<UnknownSymbol>(error);
            CHECK((unknown && unknown->name == "class"));
        }
    }
    CHECK_EQ(syntaxErrors, 2);
}

TEST_CASE("testing_a_result_without_try_suggests_it")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true},
    };

    BuiltinsFixture fixture;
    CheckResult result = fixture.check(R"(
        local function read(path: string): string
            return path
        end
        local content = read("x")
        print(content is Err)
    )");

    REQUIRE_EQ(result.errors.size(), 1);
    const ImpossiblePattern* never = get<ImpossiblePattern>(result.errors[0]);
    REQUIRE(never);
    CHECK_EQ(never->className, "'Err'");
    CHECK(never->missingTry);
}

// Luwu try expressions: `try e case ...` types like `match (try e) case ...`, its arms narrowing the result
TEST_CASE_FIXTURE(BuiltinsFixture, "try_with_case_arms_types_like_match")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    CheckResult result = check(R"(
        --!strict
        local function read(path: string): string
            return path
        end
        local function load(path: string)
            return try read(path)
                case is Ok(content) then content
                case other then nil
        end
        local loaded = load("x")
    )");

    // With the library default flags, BuiltinsFixture has no `class` global, which the test `Ok(...)` calls
    for (const TypeError& error : result.errors)
    {
        const UnknownSymbol* unknown = get<UnknownSymbol>(error);
        CHECK_MESSAGE((unknown && unknown->name == "class"), toString(error));
    }
    if (result.errors.empty())
        CHECK_EQ(toString(requireType("loaded")), "string?");
}

// Luwu try expressions: `is <pattern>` in a result's position tests the error's variant without binding the error
TEST_CASE_FIXTURE(BuiltinsFixture, "typing_is_patterns_in_result_positions")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    const char* before = R"(local function read(path: string): Result<string, Error.NotFound<string>>
    return Err(Error.NotFound(path))
end
)";
    checkTypewriting(*this, before, "local r = read(\"x\")\nif r is Err(is Error.NotFound(what)) then\n    print(what)\nend", kTypewriterAfter);
    checkTypewriting(
        *this,
        before,
        "local label = match read(\"x\")\n    case is Err(is Error.NotFound(what)) then what\n    else \"other\"",
        kTypewriterAfter
    );
}

// Luwu try expressions: options and results destructure by position, and the payload of `Some`, `Ok` and `Err` is a
// public const field
TEST_CASE_FIXTURE(BuiltinsFixture, "options_and_results_destructure_by_position")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    CheckResult result = check(R"(
        --!strict
        local function read(fail: boolean): Result<string, number>
            return if fail then Err(404) else Ok("text")
        end

        const .(inner) = Some(5)
        const .(payload) = read(false)
        local field = Some(true).value
        local failure = Err("e").error
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("inner")), "number");
    CHECK_EQ(toString(requireType("payload")), "number | string");
    CHECK_EQ(toString(requireType("field")), "boolean");
    CHECK_EQ(toString(requireType("failure")), "string");
}


TEST_SUITE_END();
