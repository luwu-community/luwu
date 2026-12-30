// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): table patterns, `x is { kind is "Join", player }`
#include "ClassesFixture.h"
#include "Fixture.h"
#include "ScopedFlags.h"
#include "Typewriter.h"

#include "Luau/PrettyPrinter.h"
#include "doctest.h"

using namespace Luau;

LUAU_FASTFLAG(LuwuClasses)
LUAU_FASTFLAG(LuwuIfLocal)
LUAU_FASTFLAG(LuwuDoExpr)
LUAU_FASTFLAG(LuwuDestructuring)
LUAU_FASTFLAG(DebugLuwuMatchExpressions)
LUAU_FASTFLAG(DebugLuwuBundles)

namespace
{

struct PatternFlags
{
    ScopedFastFlag classes{FFlag::LuwuClasses, true};
    ScopedFastFlag ifLocal{FFlag::LuwuIfLocal, true};
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};
    ScopedFastFlag destructuring{FFlag::LuwuDestructuring, true};
    ScopedFastFlag match{FFlag::DebugLuwuMatchExpressions, true};
    ScopedFastFlag bundles{FFlag::DebugLuwuBundles, true};
};

struct TablePatternFixture : PatternFlags, ClassesFixture
{
    std::vector<ParseError> errorsOf(const std::string& pattern)
    {
        INFO(pattern);
        return tryParse("local v = ...\nif v is " + pattern + " then end\nreturn v").errors;
    }

    // The type of `name` where `body` ends, for `v` of type `type`
    std::string typeOfName(const std::string& type, const std::string& pattern, const std::string& name)
    {
        CheckResult result = check(
            "--!strict\ntype Join = { kind: \"Join\", player: string }\ntype Leave = { kind: \"Leave\", reason: string? }\n"
            "local v: " +
            type + " = ... :: any\nlocal out\nif v is " + pattern + " then\n    out = " + name + "\nend\n"
        );
        LUAU_REQUIRE_NO_ERRORS(result);
        std::optional<TypeId> type_ = findTypeAtPosition(Position{6, 10});
        REQUIRE(type_);
        return toString(*type_);
    }
};

} // namespace

TEST_SUITE_BEGIN("TablePatterns");

TEST_CASE_FIXTURE(TablePatternFixture, "table_patterns_parse")
{
    for (const char* pattern : {
             "{ kind }",
             "{ kind, }",
             "{ kind is \"Join\", player is not nil }",
             "{ status is string | nil }",
             "{ pos.{ x, y } }",
             "{ pos as .{ x as px, y } }",
             "{ kind as _ is \"Join\" }",
             "{ player as who, [\"max hp\"] as hp is number, [1] as first }",
             "{ kind is \"Join\" } | { kind is \"Leave\" }",
             "{ inner is { deep is { x } } }",
             "{ local count is number }",
             "{ owner is Cat(name) }",
             "Cat { owner is { name } }",
             "Cat({ name })",
             ".({ x }, { y })",
             "not { kind as _ is \"Join\" }",
         })
    {
        CAPTURE(pattern);
        CHECK(errorsOf(pattern).empty());
    }
}

TEST_CASE_FIXTURE(TablePatternFixture, "a_table_pattern_holds_only_what_was_written")
{
    ParseResult result = tryParse("local v = ...\nif v is { kind is \"Join\", pos.{ x } } then end");
    REQUIRE(result.errors.empty());

    AstStatIf* statement = result.root->body.data[1]->as<AstStatIf>();
    REQUIRE(statement);
    AstExprMatchPattern* pattern = statement->condition->as<AstExprMatchPattern>();
    REQUIRE(pattern);
    REQUIRE_EQ(pattern->alternatives.size, 1);

    const AstPatternAlternative& alternative = pattern->alternatives.data[0];
    CHECK_EQ(alternative.kind, AstPatternAlternative::Table);
    CHECK_EQ(alternative.location, Location{{1, 8}, {1, 37}});
    REQUIRE(alternative.fields);
    REQUIRE_EQ(alternative.fields->fields.size, 2);

    const AstDestructurePattern& kind = alternative.fields->fields.data[0].target;
    REQUIRE(kind.test);
    CHECK_FALSE(kind.test->implicit);

    // `pos.{ x }` is a nested table pattern. Its bare key is tested against nil.
    const AstDestructurePattern& pos = alternative.fields->fields.data[1].target;
    REQUIRE(pos.test);
    REQUIRE_EQ(pos.test->alternatives.size, 1);
    const AstPatternAlternative& nested = pos.test->alternatives.data[0];
    CHECK_EQ(nested.kind, AstPatternAlternative::Table);
    CHECK(nested.dotted);
    REQUIRE(nested.fields);
    REQUIRE_EQ(nested.fields->fields.size, 1);
    REQUIRE(nested.fields->fields.data[0].target.test);
    CHECK(nested.fields->fields.data[0].target.test->implicit);
}

// Each mistake is one error, and a suggested spelling comes with its fix
TEST_CASE_FIXTURE(TablePatternFixture, "table_pattern_mistakes_get_one_error")
{
    struct Mistake
    {
        const char* pattern;
        const char* about;
        // The pattern with the error's first fix applied, or null when it has none
        const char* fixed = nullptr;
    };

    const Mistake mistakes[] = {
        {"{ \"a\", \"b\" }", "not array elements"},
        {"{ 5 }", "not array elements"},
        {"{ nil }", "not array elements"},
        {"{ kind = \"Join\" }", "kind is \"Join\"", "{ kind is \"Join\" }"},
        {"{ kind == \"Join\" }", "kind is \"Join\"", "{ kind is \"Join\" }"},
        {"{ kind = 5 + 1 }", "test a key with 'is'"},
        {"{ pos.{ kind = 1 } }", "kind is 1", "{ pos.{ kind is 1 } }"},
        {".{ kind }", "Remove the '.'", "{ kind }"},
        {"{}", "'table'", "table"},
        {"not { kind }", "'is not'"},
        {"{ * }", "Name the keys"},
        {"{ kind: string }", "kind is string"},
        {"{ pos.[a, b] }", "array patterns"},
        {"{ pos.{ x } is table }", "one pattern"},
        {"{ .{ x } }", "key"},
        {"{ [1] }", "'as'"},
        {"{ a b }", "','"},
        {"{ kind", "'}'"},
        {"{ kind,", "'}'"},
        {"{ pos.{ x }", "'}'"},
        {"{ pos.{ x", "'}'"},
        {"{", "'}'"},
        {"{ kind is", "'}'"},
        {"Cat { name", "'}'"},
        {"Cat(name", "')'"},
    };

    for (const Mistake& mistake : mistakes)
    {
        CAPTURE(mistake.pattern);
        std::vector<ParseError> errors = errorsOf(mistake.pattern);
        CHECK_EQ(errors.size(), 1);
        if (errors.empty())
            continue;

        CAPTURE(errors[0].getMessage());
        CHECK_NE(errors[0].getMessage().find(mistake.about), std::string::npos);
        CHECK_EQ(errors[0].getFixes().empty(), mistake.fixed == nullptr);
        if (errors[0].getFixes().empty() || !mistake.fixed)
            continue;

        const ParseError::Fix& fix = errors[0].getFixes()[0];
        const std::string prefix = "if v is ";
        std::string line = prefix + mistake.pattern;
        REQUIRE_EQ(fix.range.begin.line, 1);
        REQUIRE_EQ(fix.range.end.line, 1);
        line.replace(fix.range.begin.column, fix.range.end.column - fix.range.begin.column, fix.replacement);
        CHECK_EQ(line, prefix + mistake.fixed);
    }

    CHECK_EQ(tryParse("local v = ...\nmatch v\ncase .{ kind } then\n    print(kind)\nend").errors.size(), 1);
    CHECK_EQ(tryParse("local v = ...\nmatch v\ncase { kind\nend").errors.size(), 1);
}

TEST_CASE_FIXTURE(TablePatternFixture, "table_patterns_print_as_written")
{
    std::string code = R"(
local function f(v)
    if v is { kind is "Join", player as who, pos.{ x, y as py is 1 | nil }, ["max hp"] as hp } then
        print(who)
    end
    return match v
        case { pos as .{ x } } | { x is number } then x
        case Cat({ name is string }) then name
        else v is not { kind as _ is "Join" }
end
)";
    ParseResult result = tryParse(code);
    REQUIRE(result.errors.empty());
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(TablePatternFixture, "table_patterns_narrow_a_union")
{
    CHECK_EQ(typeOfName("Join | Leave", "{ kind is \"Join\" }", "v"), "Join");
    CHECK_EQ(typeOfName("Join | Leave", "{ kind is \"Join\", player }", "player"), "string");
    CHECK_EQ(typeOfName("Join | Leave", "{ kind is \"Leave\", reason is string | nil }", "reason"), "string?");
    CHECK_EQ(typeOfName("Join | Leave", "{ reason }", "reason"), "string");
}

TEST_CASE_FIXTURE(TablePatternFixture, "table_patterns_refine_unknown_to_read_properties")
{
    CHECK_EQ(typeOfName("unknown", "{ kind is \"Join\", player is string }", "v"), "{ read kind: \"Join\", read player: string }");
    CHECK_EQ(typeOfName("unknown", "{ pos.{ x is number } }", "x"), "number");
    CHECK_EQ(typeOfName("unknown", "{ size is number } | { size is string }", "size"), "number | string");
}

// An earlier `match` on the same value doesn't change what a key holds in a later one
TEST_CASE_FIXTURE(TablePatternFixture, "table_patterns_on_a_value_matched_before")
{
    CheckResult result = check(R"(
        --!strict
        local function f(v: unknown): unknown
            match v
            case { kind is "Join" } then
                print(1)
            case { kind is "Leave" } then
                print(2)
            end
            if v is { kind } then
                return kind
            end
            return nil
        end
        return f
    )");
    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("~nil", toString(requireTypeAtPosition({10, 24})));
}

// `{ kind is "Join" }` doesn't say which keys a table lacks. Asking an `unknown` for any key is fine.
TEST_CASE_FIXTURE(TablePatternFixture, "unknown_keys_are_reported_only_on_known_types")
{
    LUAU_REQUIRE_NO_ERRORS(check(R"(
        --!strict
        local function f(v: unknown): unknown
            if v is { kind is "Join" } then
                return v is { nmae as _, kind as _ is "Leave" }
            end
            return nil
        end
        return f
    )"));

    CheckResult result = check(R"(
        --!strict
        type Event = { kind: "Join", player: string } | { kind: "Leave" }
        local function f(v: Event): unknown
            if v is { knd as _ is "Join" } then
                return 1
            end
            if v is { kind as _ is "Join", player as _ } then
                return 2
            end
            return nil
        end
        return f
    )");
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location, Location{{4, 22}, {4, 25}});
    CHECK_NE(toString(result.errors[0]).find("'knd'"), std::string::npos);
}

TEST_CASE_FIXTURE(TablePatternFixture, "a_table_pattern_on_a_value_that_is_never_a_table_is_one_error")
{
    CheckResult result = check(R"(
        --!strict
        class Cat(public name: string)
        end
        local function f(cat: Cat, n: number): unknown
            if cat is { name } then
                return name
            end
            return n is { x as _ }
        end
        return f
    )");
    LUAU_REQUIRE_ERROR_COUNT(2, result);
    for (const TypeError& error : result.errors)
        CHECK(get<ImpossiblePattern>(error));
}

// A key of a value narrowed to `table` holds an unknown value
TEST_CASE_FIXTURE(TablePatternFixture, "reading_a_key_of_a_value_narrowed_to_table_gives_unknown")
{
    CheckResult result = check(R"(
        --!strict
        local function f(t: unknown): unknown
            match t
            case is table when const .{ name, player } = t then
                local copy: string = name
                return player
            end
            return nil
        end
        return f
    )");
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 5);
    CHECK(get<TypeMismatch>(result.errors[0]));
}

TEST_CASE_FIXTURE(TablePatternFixture, "a_never_subject_has_no_error_of_its_own")
{
    CheckResult result = check(R"(
        --!strict
        class Cat(public name: string)
        end
        local function f(cat: never): unknown
            if cat is Cat(name) then
                return name
            end
            local .(first) = cat
            return first
        end
        return f
    )");
    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(TablePatternFixture, "names_with_a_test_are_never_unused")
{
    LintResult result = lint(R"(
class Cat(public name: string, public owner: unknown)
end
local v: unknown = ...
if v is { kind is "Join" } then
    print(1)
end
if v is Cat { name is "Taz" } then
    print(2)
end
if v is Cat(name is "Taz", owner is { first is "a" }) then
    print(3)
end
if v is { a is 1 } | { a is 2 } then
    print(4)
end
)");
    CHECK(result.warnings.empty());

    // `player` has no test: reading it does nothing `_` wouldn't
    LintResult bare = lint("local v: unknown = ...\nif v is { player } then\n    print(1)\nend\n");
    REQUIRE_EQ(bare.warnings.size(), 1);
    CHECK_EQ(bare.warnings[0].code, LintWarning::Code_LocalUnused);
    CHECK_NE(bare.warnings[0].text.find("player as _"), std::string::npos);
}

TEST_CASE_FIXTURE(TablePatternFixture, "arms_that_never_run_after_a_table_pattern")
{
    const auto isUnreachable = [&](const std::string& first, const std::string& second)
    {
        INFO(first << ", then " << second);
        LintResult result = lint("local v: unknown = ...\nmatch v\ncase " + first + " then\n    print(1)\ncase " + second + " then\n    print(2)\nend\n");
        for (const LintWarning& warning : result.warnings)
        {
            if (warning.code == LintWarning::Code_UnreachableArm)
                return true;
        }
        return false;
    };

    CHECK(isUnreachable("{ kind is \"Join\" }", "{ kind is \"Join\" }"));
    CHECK(isUnreachable("{ kind is \"Join\" }", "{ kind is \"Join\", player is string }"));
    CHECK(isUnreachable("{ kind is string }", "{ kind is \"Join\" }"));
    CHECK(isUnreachable("{ player as _ }", "{ player is string }"));
    CHECK(isUnreachable("{ player as _ }", "{ player is false }"));
    CHECK(isUnreachable("table", "{ kind is \"Join\" }"));
    CHECK(isUnreachable("{ pos.{ x is number } }", "{ pos.{ x is 5 } }"));
    CHECK(isUnreachable("{ [\"max hp\"] as _ is number }", "{ [\"max hp\"] as _ is 5 }"));
    CHECK(isUnreachable("{ kind is \"Join\" } | { kind is \"Leave\" }", "{ kind is \"Leave\" }"));

    CHECK_FALSE(isUnreachable("{ kind is \"Join\" }", "{ kind is \"Leave\" }"));
    CHECK_FALSE(isUnreachable("{ kind is \"Join\", player is string }", "{ kind is \"Join\" }"));
    CHECK_FALSE(isUnreachable("{ kind is \"Join\" }", "table"));
    CHECK_FALSE(isUnreachable("{ kind is \"Join\" }", "{ player is string }"));
    CHECK_FALSE(isUnreachable("{ player as _ }", "{ player is nil }"));
    CHECK_FALSE(isUnreachable("{ player as _ }", "{ player is string | nil }"));
    CHECK_FALSE(isUnreachable("{ [1] as _ is number }", "{ [2] as _ is number }"));
}

// Each name's value is read where the test of its alternative holds and the tests before it failed. A name that an
// alternative doesn't bind can be `nil`.
TEST_CASE_FIXTURE(TablePatternFixture, "names_bound_by_table_alternatives_get_the_types_of_the_alternatives")
{
    const std::string join = "{ kind is \"Join\", player } | { kind is \"Leave\", reason, player }";
    CHECK_EQ(typeOfName("Join | { kind: \"Leave\", reason: string?, player: number }", join, "player"), "number | string");
    CHECK_EQ(typeOfName("Join | { kind: \"Leave\", reason: string?, player: number }", join, "reason"), "string?");

    const std::string nested = "{ kind is \"Join\", player } | { inner is { a is string, b } | { b, c }, player }";
    const std::string type = "Join | { kind: \"Other\", player: boolean, inner: { a: string, b: number } | { b: boolean, c: string } }";
    CHECK_EQ(typeOfName(type, nested, "player"), "boolean | string");
    CHECK_EQ(typeOfName(type, nested, "c"), "string?");

    CheckResult result = check(R"(
        --!strict
        class Box(public inner: { a: string, b: number } | { b: boolean, c: string }) end
        local function open(v: Box | { b: nil, other: boolean })
            if v is Box(inner is { a is string, b } | { b, c }) | { other } then
                local wrongB: nil = b
                local wrongC: nil = c
                local wrongOther: nil = other
            end
        end
    )");
    LUAU_REQUIRE_ERROR_COUNT(3, result);
    const char* expected[] = {"(boolean | number)?", "string?", "boolean?"};
    for (size_t i = 0; i < 3; ++i)
    {
        const TypeMismatch* mismatch = get<TypeMismatch>(result.errors[i]);
        REQUIRE(mismatch);
        CHECK_EQ(toString(mismatch->givenType), expected[i]);
    }
}

namespace
{

struct NodeCounter : AstVisitor
{
    size_t nodes = 0;

    bool visit(AstNode*) override
    {
        nodes++;
        return true;
    }

    bool visitsPatternClauses() const override
    {
        return true;
    }
};

// `{ k is 1, n1, n2 } | { k is 2, n1, n2 }` for two names
std::string alternativesWithNames(int count)
{
    std::string names;
    for (int i = 1; i <= count; ++i)
        names += ", n" + std::to_string(i);
    return "{ k is 1" + names + " } | { k is 2" + names + " }";
}

} // namespace

// The names share one copy of each alternative's tests. A copy per name grows the tree with the square of the number of
// names, and the type checker runs out of memory at 30 names.
TEST_CASE_FIXTURE(TablePatternFixture, "names_bound_by_alternatives_share_the_tests")
{
    auto countNodes = [&](const std::string& pattern)
    {
        ParseResult result = tryParse("local v = ...\nif v is " + pattern + " then end\nreturn v");
        REQUIRE(result.errors.empty());
        NodeCounter counter;
        result.root->visit(&counter);
        return counter.nodes;
    };

    CHECK_LT(countNodes(alternativesWithNames(80)), countNodes(alternativesWithNames(40)) * 5 / 2);
    CHECK_LT(
        countNodes("{ inner is " + alternativesWithNames(80) + " } | { other }"),
        countNodes("{ inner is " + alternativesWithNames(40) + " } | { other }") * 5 / 2
    );

    CHECK_LT(
        countNodes("K(inner is " + alternativesWithNames(80) + ") | { other }"),
        countNodes("K(inner is " + alternativesWithNames(40) + ") | { other }") * 5 / 2
    );

    LUAU_REQUIRE_NO_ERRORS(check("local v: unknown = ...\nif v is " + alternativesWithNames(30) + " then\n    print(n1, n30)\nend"));
}

TEST_CASE_FIXTURE(TablePatternFixture, "table_patterns_typewriting")
{
    const std::string before = "local event: unknown = ...\n";
    const std::string after = "\nreturn event\n";
    for (const char* text : {
             "if event is { kind is \"Join\", player } then\n    print(player)\nend",
             "if event is { pos.{ x, y is number } } then\n    print(x)\nend",
             "if event is { [\"max hp\"] as hp } then\n    print(hp)\nend",
             "match event\ncase { kind is \"Join\" } then\n    print(1)\nend",
         })
    {
        CAPTURE(text);
        checkTypewriting(*this, before, text, after);
    }
}

TEST_SUITE_END();
