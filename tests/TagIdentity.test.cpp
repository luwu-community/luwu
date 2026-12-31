// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/TagIdentity.h"

#include "Fixture.h"
#include "ScopedFlags.h"

#include "doctest.h"

using namespace Luau;

LUAU_FASTFLAG(LuwuClasses)
LUAU_FASTFLAG(LuwuTraits)
LUAU_FASTFLAG(LuwuDefaultArguments)
LUAU_FASTFLAG(DebugLuwuTags)
LUAU_FASTFLAG(DebugLuwuMatchExpressions)
LUAU_FASTFLAG(LuwuDoExpr)
LUAU_FASTFLAG(LuwuIfLocal)
LUAU_FASTFLAG(DebugLuwuClassesInFunctions)

namespace
{

struct TagIdentityFixture : Fixture
{
    ScopedFastFlag flags[4]{
        {FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuTags, true}, {FFlag::LuwuDefaultArguments, true}
    };

    using Kind = TagIdentityProblem::Kind;

    std::vector<TagIdentityProblem> problemsIn(const std::string& source)
    {
        AstStatBlock* root = parse(source);
        REQUIRE(root);
        return findTagIdentityProblems(root);
    }

    void checkOne(const std::string& source, Kind kind, unsigned int line)
    {
        std::vector<TagIdentityProblem> problems = problemsIn(source);
        REQUIRE_MESSAGE(problems.size() == 1, source);
        CHECK_MESSAGE(problems[0].kind == kind, source);
        CHECK_MESSAGE(problems[0].location.begin.line == line, source);
    }
};

} // namespace

TEST_SUITE_BEGIN("TagIdentity");

TEST_CASE_FIXTURE(TagIdentityFixture, "comparing_with_another_calls_tag_is_certain")
{
    // the function calls itself
    checkOne("local function walk(n)\ntag Done\nif walk(n - 1) == Done then return end\nreturn Done\nend", Kind::ComparesAcrossCalls, 2);
    // as a loop's end condition
    checkOne("local function walk(n)\ntag Done\nlocal r\nrepeat\nr = walk(n - 1)\nuntil r == Done\nreturn Done\nend", Kind::ComparesAcrossCalls, 5);
    checkOne("local function walk(n)\ntag Done\nwhile walk(n) ~= Done do end\nreturn Done\nend", Kind::ComparesAcrossCalls, 2);
    // the caller's tag passed as an argument
    checkOne("local function walk(n, state)\ntag Done\nif state == Done then return end\nwalk(n - 1, Done)\nend", Kind::ComparesAcrossCalls, 2);
    // a function it returns calls it
    checkOne(
        "local function make(n)\ntag End\nreturn function()\nlocal following = make(n - 1)\nif following() == End then return end\nreturn End\nend\nend",
        Kind::ComparesAcrossCalls,
        4
    );
    // the function returns itself
    checkOne("local function f(x)\ntag End\nif f(x)(x) == End then return End end\nreturn f\nend", Kind::ComparesAcrossCalls, 2);
    // a tag that holds a value, returned through pcall
    checkOne(
        "local function walk(n)\ntag Found(v)\nlocal ok, r = pcall(walk, n)\nif class.isinstance(r, Found) then return end\nreturn Found(n)\nend",
        Kind::ComparesAcrossCalls,
        3
    );
    // globals, table functions, and methods
    checkOne("function walk(n)\ntag Done\nreturn walk(n) == Done\nend", Kind::ComparesAcrossCalls, 2);
    checkOne("local M = {}\nfunction M.walk(n)\ntag Done\nreturn M.walk(n) == Done\nend", Kind::ComparesAcrossCalls, 3);
    checkOne("class C\nfunction go(self)\ntag Done\nreturn self:go() == Done\nend\nend", Kind::ComparesAcrossCalls, 3);
}

/// The check also finds a comparison in a function above the tag's statement.
TEST_CASE_FIXTURE(TagIdentityFixture, "comparing_above_the_tags_statement")
{
    checkOne(
        "local function walk(n)\nlocal function done() return walk(n - 1) == Done end\ntag Done\nif done() then return end\nreturn Done\nend",
        Kind::ComparesAcrossCalls,
        1
    );
}

// Luwu Classes (rfcs/classes): a class in a block and one at the top level can share a name
TEST_CASE_FIXTURE(TagIdentityFixture, "same_named_classes_are_told_apart")
{
    ScopedFastFlag _{FFlag::DebugLuwuClassesInFunctions, true};

    const std::string outer = "class C\nstatic function walk(n) return n end\nend\n";
    const std::string walking = "class C\nstatic function walk(n)\ntag Done\nreturn C.walk(n - 1) == Done\nend\nend\n";
    checkOne(outer + "do\n" + walking + "end", Kind::ComparesAcrossCalls, 7);
    checkOne(walking + "do\n" + outer + "end", Kind::ComparesAcrossCalls, 3);
    CHECK(problemsIn(
        outer + "do\nclass D\nstatic function walk(n)\ntag Done\nreturn C.walk(n - 1) == Done\nend\nend\nend"
    ).empty());
}

TEST_CASE_FIXTURE(TagIdentityFixture, "recursion_through_another_function_names_it")
{
    std::vector<TagIdentityProblem> problems =
        problemsIn("local walk\nlocal function step(n) return walk(n) end\nfunction walk(n)\ntag Done\nif step(n) == Done then return end\nreturn Done\nend");
    REQUIRE_EQ(problems.size(), 1);
    CHECK_EQ(problems[0].tag, "Done");
    CHECK_EQ(problems[0].function, "walk");
    CHECK_EQ(problems[0].through, "step");
    CHECK_EQ(problems[0].declaration.begin.line, 3);
    CHECK_EQ(toString(problems[0]).find("Declare tag 'Done' outside 'walk'"), 0);
}

TEST_CASE_FIXTURE(TagIdentityFixture, "comparing_with_an_earlier_passs_tag_is_certain")
{
    checkOne("local state\nfor i = 1, 3 do\ntag Done\nif state == Done then break end\nstate = Done\nend", Kind::ComparesAcrossPasses, 3);
    checkOne("local state = nil\nwhile true do\ntag Got(v)\nif state == Got(1) then break end\nstate = Got(1)\nend", Kind::ComparesAcrossPasses, 3);

    // the value is this pass's tag by then
    CHECK(problemsIn("local last\nrepeat\ntag Hit\nlast = Hit\nuntil last == Hit").empty());
    CHECK(problemsIn("local last\nfor i = 1, 3 do\ntag Hit\nif i > 1 then last = Hit end\nprint(last == Hit)\nend").empty());
    // another value may hold it
    CHECK(problemsIn("local last\nfor i = 1, 3 do\ntag Hit\nlocal t = { Hit }\nif last == Hit then break end\nlast = t[1]\nlast = Hit\nend").empty());
}

// An error on any of these would refuse code that works
TEST_CASE_FIXTURE(TagIdentityFixture, "tags_that_stay_in_their_call_are_fine")
{
    for (const char* source : {
             // compared with a value of the same call
             "local function walk(n)\ntag Skip\nlocal got = if n > 2 then n else Skip\nif got == Skip then return 0 end\nreturn walk(n - 1)\nend",
             // the function inside is the recursive one
             "local function outer(n)\ntag Stop\nlocal function inner(k)\nif k == 0 then return Stop end\nreturn inner(k - 1)\nend\nreturn inner(n) == "
             "Stop\nend",
             // declared outside
             "tag Done\nlocal function walk(n)\nif walk(n - 1) == Done then return end\nreturn Done\nend",
             // no recursion
             "local function once(x)\ntag Done\nif x() == Done then return end\nreturn Done\nend",
             // a different function of the same name
             "local M, N = {}, {}\nfunction M.walk(n)\ntag Done\nreturn N.walk(n) == Done\nend\nfunction N.walk() end",
         })
        CHECK_MESSAGE(problemsIn(source).empty(), source);
}

// A callback given to the recursive call can return this call's tag from it
TEST_CASE_FIXTURE(TagIdentityFixture, "a_tag_a_callback_carries_isnt_an_error")
{
    for (const char* source : {
             "local function walk(n, get)\ntag Done\nif n == 0 then return get() end\nlocal r = walk(n - 1, function() return Done end)\nreturn r == "
             "Done\nend",
             "local function walk(n, get)\ntag Done\nlocal function mine() return Done end\nif n == 0 then return get() end\nreturn walk(n - 1, mine) "
             "== Done\nend",
             "local function walk(n, given)\ntag Done\nif n == 0 then return given end\nreturn walk(n - 1, Done) == Done\nend",
         })
    {
        for (const TagIdentityProblem& problem : problemsIn(source))
            CHECK_MESSAGE(!problem.isCertain(), source);
    }
}

TEST_CASE_FIXTURE(TagIdentityFixture, "a_tag_leaving_a_recursive_call_is_a_suspicion")
{
    checkOne("local function walk(n)\ntag Done\nif n == 0 then return Done end\nreturn walk(n - 1)\nend", Kind::LeavesRecursiveCall, 1);
    checkOne("local function walk(n)\ntag Failed(why)\nif n == 0 then error(Failed(1)) end\nwalk(n - 1)\nend", Kind::LeavesRecursiveCall, 1);
    checkOne("local seen = {}\nlocal function walk(n)\ntag Mark\nseen.last = Mark\nwalk(n - 1)\nend", Kind::LeavesRecursiveCall, 2);
}

TEST_CASE_FIXTURE(TagIdentityFixture, "long_call_chains_and_locals_assigned_from_each_other_finish")
{
    std::string chain = "local fns = {}\n";
    for (int i = 0; i < 20000; ++i)
        chain += "function f" + std::to_string(i) + "() return f" + std::to_string((i + 1) % 20000) + "() end\n";
    chain += "function start()\ntag Done\nreturn start() == Done\nend\n";
    CHECK_EQ(problemsIn(chain).size(), 1);

    std::string cycle = "local function walk()\ntag Done\nlocal a, b\n";
    for (int i = 0; i < 200; ++i)
        cycle += "a = b\nb = a\n";
    cycle += "if walk() == Done then return end\nreturn a == Done\nend\n";
    CHECK_EQ(problemsIn(cycle).size(), 1);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `value is Tag` compares as `class.isinstance` does
TEST_CASE_FIXTURE(TagIdentityFixture, "patterns_compare_tags")
{
    ScopedFastFlag patterns[] = {{FFlag::DebugLuwuMatchExpressions, true}, {FFlag::LuwuDoExpr, true}, {FFlag::LuwuIfLocal, true}};

    checkOne("local function walk(n)\ntag Done\nif walk(n - 1) is Done then return end\nreturn Done\nend", Kind::ComparesAcrossCalls, 2);
    checkOne(
        "local function walk(n)\ntag Found(v)\nlocal r = walk(n - 1)\nmatch r\ncase is Found then return\nend\nreturn Found(n)\nend",
        Kind::ComparesAcrossCalls,
        4
    );
    checkOne("local last\nfor i = 1, 3 do\ntag Step\nif last is Step then break end\nlast = Step\nend", Kind::ComparesAcrossPasses, 3);

    CHECK(problemsIn("local function f(n)\ntag Done\nlocal r = Done\nif r is Done then return n end\nreturn f\nend").empty());
    CHECK(problemsIn("tag Done\nlocal function walk(n)\nif walk(n - 1) is Done then return end\nreturn Done\nend").empty());
}

TEST_SUITE_END();
