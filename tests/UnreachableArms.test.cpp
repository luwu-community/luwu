// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the UnreachableArm lint
#include "ClassesFixture.h"
#include "Fixture.h"
#include "ScopedFlags.h"
#include "Typewriter.h"

#include "doctest.h"

using namespace Luau;

LUAU_FASTFLAG(LuwuClasses)
LUAU_FASTFLAG(LuwuTraits)
LUAU_FASTFLAG(LuwuIfLocal)
LUAU_FASTFLAG(LuwuDoExpr)
LUAU_FASTFLAG(DebugLuwuMatchExpressions)

namespace
{

struct UnreachableArmFixture : ClassesFixture
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};
    ScopedFastFlag ifLocal{FFlag::LuwuIfLocal, true};
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};
    ScopedFastFlag match{FFlag::DebugLuwuMatchExpressions, true};

    // Checks `body` where `v` is unknown, `ready` is a function, and `Cat` and `Dog` are classes. Returns the lines of
    // `body`, counted from 1, whose arms never run. The errors are kept in `errors`.
    std::vector<unsigned> unreachableLines(const std::string& body)
    {
        INFO(body);
        const std::string before = R"(local _: unknown, ready: () -> boolean = ...
trait Animal
end
class Cat(public name: string) implements Animal
end
class Dog(public name: string)
end
return function(v: unknown, event: { kind: unknown })
)";
        const unsigned firstLine = 8;
        LintResult result = lint(before + body + "\nend, _, ready, Cat, Dog, Animal");

        errors = getFrontend().getCheckResult("MainModule", false)->errors;
        warnings.clear();
        std::vector<unsigned> lines;
        for (const LintWarning& warning : result.warnings)
        {
            if (warning.code != LintWarning::Code_UnreachableArm)
                continue;
            warnings.push_back(warning);
            lines.push_back(warning.location.begin.line - firstLine + 1);
        }
        return lines;
    }

    std::vector<TypeError> errors;
    std::vector<LintWarning> warnings;
};

using Lines = std::vector<unsigned>;

} // namespace

TEST_SUITE_BEGIN("UnreachableArms");

TEST_CASE_FIXTURE(UnreachableArmFixture, "a_repeated_pattern_is_reported_once")
{
    CHECK_EQ(unreachableLines("match v\ncase is Cat then\n    print(1)\ncase is Cat then\n    print(v.name)\nend"), Lines{4});
    // the lint replaces the type error "'v' can never be 'Cat'"
    LUAU_REQUIRE_NO_ERRORS(CheckResult{errors});
    CHECK(warnings[0].text.find("line 10") != std::string::npos);

    CHECK_EQ(unreachableLines("match v\ncase is \"a\" then\n    print(1)\ncase is \"a\" then\n    print(2)\nend"), Lines{4});
    LUAU_REQUIRE_NO_ERRORS(CheckResult{errors});

    CHECK_EQ(unreachableLines("match v\ncase implements Animal then\n    print(1)\ncase implements Animal then\n    print(2)\nend"), Lines{4});
    LUAU_REQUIRE_NO_ERRORS(CheckResult{errors});

    CHECK_EQ(unreachableLines("return match v\ncase is Cat then 1\ncase is Cat then v.name .. 1\nelse 2"), Lines{3});
    LUAU_REQUIRE_NO_ERRORS(CheckResult{errors});
}

TEST_CASE_FIXTURE(UnreachableArmFixture, "a_wider_pattern_takes_a_narrower_one")
{
    CHECK_EQ(unreachableLines("match v\ncase is string then\n    print(1)\ncase is \"a\" then\n    print(2)\nend"), Lines{4});
    CHECK_EQ(unreachableLines("match v\ncase is not nil then\n    print(1)\ncase is 5 then\n    print(2)\nend"), Lines{4});
    CHECK_EQ(unreachableLines("match v\ncase implements Animal then\n    print(1)\ncase is Cat then\n    print(2)\nend"), Lines{4});
    CHECK_EQ(unreachableLines("match v\ncase is string | number then\n    print(1)\ncase is number then\n    print(2)\nend"), Lines{4});

    // two arms together take both alternatives
    CHECK_EQ(
        unreachableLines("match v\ncase is string then\n    print(1)\ncase is number then\n    print(2)\ncase is \"a\" | 5 then\n    print(3)\nend"),
        Lines{6}
    );
    CHECK(warnings[0].text.find("lines 10 and 12") != std::string::npos);
}

TEST_CASE_FIXTURE(UnreachableArmFixture, "arms_that_can_run_are_not_reported")
{
    for (const char* body : {
             // the narrower arm comes first
             "match v\ncase is \"a\" then\n    print(1)\ncase is string then\n    print(2)\nend",
             "match v\ncase is Cat then\n    print(1)\ncase implements Animal then\n    print(2)\nend",
             "match v\ncase is Cat then\n    print(1)\ncase is Dog then\n    print(2)\nend",
             // one alternative is left
             "match v\ncase is Cat then\n    print(1)\ncase is number | Dog then\n    print(2)\nend",
             // a `when` turns values down
             "match v\ncase is string when ready() then\n    print(1)\ncase is string then\n    print(2)\nend",
             "match v\ncase is not nil then\n    print(1)\ncase is nil then\n    print(2)\nend",
             "match v\ncase is Cat then\n    print(1)\nelse\n    print(2)\nend",
             "if v is Cat and ready() then\n    print(1)\nelseif v is Cat then\n    print(2)\nend",
             "if v is Cat then\n    print(1)\nend\nif v is Cat then\n    print(2)\nend",
             // two values
             "if v is Cat then\n    print(1)\nelseif event.kind is Cat then\n    print(2)\nend",
             // a call can give another value each time
             "if ready() is true then\n    print(1)\nelseif ready() is true then\n    print(2)\nend",
         })
    {
        CHECK_EQ(unreachableLines(body), Lines{});
        LUAU_REQUIRE_NO_ERRORS(CheckResult{errors});
    }
}

TEST_CASE_FIXTURE(UnreachableArmFixture, "arms_after_a_catch_all")
{
    CHECK_EQ(
        unreachableLines("match v\ncase other then\n    print(other)\ncase is Cat then\n    print(1)\nelse\n    print(2)\nend"), (Lines{4, 6})
    );
    LUAU_REQUIRE_NO_ERRORS(CheckResult{errors});
    CHECK_EQ(unreachableLines("match v\ncase is Cat then\n    print(1)\ncase other then\n    print(other)\nend"), Lines{});
    CHECK_EQ(unreachableLines("match v\ncase other when ready() then\n    print(other)\ncase is Cat then\n    print(1)\nend"), Lines{});
}

TEST_CASE_FIXTURE(UnreachableArmFixture, "branches_of_an_if")
{
    CHECK_EQ(unreachableLines("if v is Cat then\n    print(1)\nelseif v is Cat then\n    print(v.name)\nend"), Lines{3});
    LUAU_REQUIRE_NO_ERRORS(CheckResult{errors});
    CHECK_EQ(unreachableLines("if v is Cat or v is Dog then\n    print(1)\nelseif v is Dog and ready() then\n    print(2)\nend"), Lines{3});
    CHECK_EQ(unreachableLines("if v is string then\n    print(1)\nelseif v is \"a\" when ready() then\n    print(2)\nend"), Lines{3});
    CHECK_EQ(unreachableLines("if event.kind is Cat then\n    print(1)\nelseif (event.kind) is Cat then\n    print(2)\nend"), Lines{3});
    LUAU_REQUIRE_NO_ERRORS(CheckResult{errors});
    CHECK_EQ(unreachableLines("return if v is Cat then 1 elseif v is Cat then 2 else 3"), Lines{1});
    LUAU_REQUIRE_NO_ERRORS(CheckResult{errors});
}

TEST_CASE_FIXTURE(UnreachableArmFixture, "a_misspelled_name_in_an_unreachable_arm_is_still_an_error")
{
    CHECK_EQ(unreachableLines("match v\ncase is Cat then\n    print(1)\ncase is Cat then\n    prnt(2)\nend"), Lines{4});
    LUAU_REQUIRE_ERROR_COUNT(1, CheckResult{errors});
    CHECK(get<UnknownSymbol>(errors[0]));
}

TEST_CASE_FIXTURE(UnreachableArmFixture, "typing_an_arm_reports_nothing_else")
{
    const std::string before = "class Cat(public name: string)\nend\nreturn function(v: unknown)\n    match v\n    case is Cat then\n        print(v.name)\n";
    checkTypewriting(*this, before, "    case is string then\n        print(#v)", "\n    else\n        print(2)\n    end\nend, Cat\n");
}

TEST_SUITE_END();
