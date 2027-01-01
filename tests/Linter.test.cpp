// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/Linter.h"
#include "Luau/BuiltinDefinitions.h"
#include "Luau/LuwuOnlyApi.h"

#include "ClassesFixture.h"
#include "Fixture.h"
#include "ParseFix.h"
#include "Typewriter.h"
#include "ScopedFlags.h"

#include "doctest.h"

LUAU_FASTFLAG(DebugLuwuFinalBindings)
LUAU_FASTFLAG(DebugLuwuTryExpressions)
LUAU_FASTFLAG(DebugLuwuOkOperators)
LUAU_FASTFLAG(DebugLuwuNestedDeclarations)
LUAU_FASTFLAG(DebugLuwuTags)
LUAU_FASTFLAG(DebugLuwuClassesInFunctions)
LUAU_FASTFLAG(LuauIntegerType2)
LUAU_FASTFLAG(DebugLuwuIntegers)
LUAU_FASTFLAG(DebugLuwuSerialization)
LUAU_FASTFLAG(LuwuGenericNominals)
LUAU_FASTFLAG(DebugLuwuBuiltinClasses)
#include <algorithm>

LUAU_FASTFLAG(DebugLuauForceOldSolver)
LUAU_FASTFLAG(DebugLuwuCompilerTrustsTypeAnnotations)
LUAU_FASTFLAG(LuwuAttributesEverywhere)
LUAU_FASTFLAG(LuwuNoinlineAttribute)
LUAU_FASTFLAG(DebugLuwuEncourageInline)
LUAU_FASTFLAG(DebugLuwuBufferBatched)
LUAU_FASTFLAG(LuauCstAttr)
LUAU_FASTFLAG(LuauExportValueSyntax)
LUAU_FASTFLAG(LuauExportValueTypecheck)
LUAU_FASTFLAG(LuwuClasses)
LUAU_FASTFLAG(LuwuTraits)
LUAU_FASTFLAG(LuwuDestructuring)
LUAU_FASTFLAG(LuwuIfLocal)
LUAU_FASTFLAG(LuwuDoExpr)
LUAU_FASTFLAG(DebugLuwuTryExpressions)
LUAU_FASTFLAG(DebugLuwuBufferComparison)
LUAU_FASTFLAG(LuwuMathExtensions)
LUAU_FASTFLAG(LuwuTableComprehensions)
LUAU_FASTFLAG(LuwuDeclareStatements)
LUAU_FASTFLAG(LuauSolverV2)
LUAU_FASTFLAG(LuwuDefaultArguments)
LUAU_FASTFLAG(LuwuOctalLiterals)
LUAU_FASTFLAG(LuwuNonePrimitive)
LUAU_FASTFLAG(LuauFunctionUnusedRecursiveLinting)
LUAU_FASTFLAG(LuwuTableRemoveFootgunLint)
LUAU_FASTFLAG(LuwuTableDiscard)
LUAU_FASTFLAG(LuwuStringExtensions)
LUAU_FASTFLAG(LuauExportValueSyntax)
LUAU_FASTFLAG(LuauExportValueTypecheck)
LUAU_FASTFLAG(DebugLuwuMatchExpressions)
LUAU_FASTFLAG(LuwuVisitPatternClauses)
LUAU_FASTFLAG(DebugLuwuUnicodeText)

using namespace Luau;

static std::vector<LintWarning> warningsWithCode(const LintResult& result, LintWarning::Code code)
{
    std::vector<LintWarning> found;
    for (const LintWarning& warning : result.warnings)
    {
        if (warning.code == code)
            found.push_back(warning);
    }
    return found;
}

static std::vector<LintWarning> withoutCode(const LintResult& result, LintWarning::Code code)
{
    std::vector<LintWarning> kept;
    for (const LintWarning& warning : result.warnings)
    {
        if (warning.code != code)
            kept.push_back(warning);
    }
    return kept;
}

TEST_SUITE_BEGIN("Linter");

TEST_CASE_FIXTURE(Fixture, "CleanCode")
{
    // Luwu: LuaAndOr reports every `a and b or c`, which this otherwise clean code uses
    LintResult result = lint(R"(--!nolint LuaAndOr
--!nolint FinalFunction
function _fib(n)
    return n < 2 and 1 or _fib(n-1) + _fib(n-2)
end

)");

    REQUIRE(0 == result.warnings.size());
}

TEST_CASE_FIXTURE(Fixture, "type_function_fully_reduces")
{
    LintResult result = lint(R"(--!nolint FinalFunction
function _fib(n)
    return n < 2 or  _fib(n-2)
end

)");

    REQUIRE(0 == result.warnings.size());
}

TEST_CASE_FIXTURE(Fixture, "UnknownGlobal")
{
    LintResult result = lint("--!nocheck\nreturn foo");

    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Unknown variable 'foo', define it with 'local foo = value'");
}

// Luwu: the lint explains an unknown name the way the type checkers do
TEST_CASE_FIXTURE(Fixture, "UnknownGlobalTypo")
{
    LintResult result = lint("--!nocheck\nlocal othername = 1\nreturn othername, othrname");

    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Did you mean 'othername' instead of 'othrname'?");
}

TEST_CASE_FIXTURE(Fixture, "DeprecatedGlobal")
{
    // Normally this would be defined externally, so hack it in for testing
    addGlobalBinding(getFrontend().globals, "Wait", Binding{getBuiltins()->anyType, {}, true, "wait", "@test/global/Wait"});

    LintResult result = lint("Wait(5)");

    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Global 'Wait' is deprecated, use 'wait' instead");
}

TEST_CASE_FIXTURE(Fixture, "DeprecatedGlobalNoReplacement")
{
    // Normally this would be defined externally, so hack it in for testing
    const char* deprecationReplacementString = "";
    addGlobalBinding(getFrontend().globals, "Version", Binding{getBuiltins()->anyType, {}, true, deprecationReplacementString});

    LintResult result = lint("Version()");

    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Global 'Version' is deprecated");
}

TEST_CASE_FIXTURE(Fixture, "PlaceholderRead")
{
    LintResult result = lint(R"(
local _ = 5
return _
)");

    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Placeholder value '_' is read here; consider using a named variable");
}

TEST_CASE_FIXTURE(Fixture, "PlaceholderReadGlobal")
{
    LintResult result = lint(R"(
_ = 5
print(_)
)");

    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Placeholder value '_' is read here; consider using a named variable");
}

// Luwu Destructuring (rfcs/destructuring.md): `_.{x, y}` names the destructured value `_` for readers who'd rather not
// write a bare `.{x, y}`; reading its fields is the pattern's job, not a read of the placeholder
TEST_CASE_FIXTURE(Fixture, "PlaceholderNamedPattern")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    LintResult result = lint(R"(
local points = { { x = 1, y = 2 } }
for _, _.{x, y} in points do
    print(x + y)
end
const _.{x} = points[1]
print(x)
local _ = 5
return _
)");

    REQUIRE_EQ(result.warnings.size(), 1);
    CHECK_EQ(result.warnings[0].text, "Placeholder value '_' is read here; consider using a named variable");
    CHECK_EQ(result.warnings[0].location.begin.line, 8);
}

TEST_CASE_FIXTURE(Fixture, "PlaceholderWrite")
{
    LintResult result = lint(R"(
local _ = 5
_ = 6
)");

    REQUIRE(0 == result.warnings.size());
}

TEST_CASE_FIXTURE(BuiltinsFixture, "BuiltinGlobalWrite")
{
    LintResult result = lint(R"(
math = {}

function assert(x)
end

assert(5)
)");

    REQUIRE(2 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Built-in global 'math' is overwritten here; consider using a local or changing the name");
    CHECK_EQ(result.warnings[1].text, "Built-in global 'assert' is overwritten here; consider using a local or changing the name");
}

TEST_CASE_FIXTURE(Fixture, "MultilineBlock")
{
    LintResult result = lint(R"(
if true then print(1) print(2) print(3) end
)");

    // Luwu: OneLineStatement also reports the one-line `if`
    result.warnings = warningsWithCode(result, LintWarning::Code_SameLineStatement);

    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "A new statement is on the same line; add semi-colon on previous statement to silence");
}

// Luwu: a half-typed statement doesn't make the untouched line after it lint. Found by the typewriter tests.
TEST_CASE_FIXTURE(Fixture, "HalfTypedStatementsDontLintTheNextLine")
{
    // the parser's placeholder for the missing name isn't a variable
    LintResult missingName = lint(R"(
local
local unrelated = 1
print(unrelated)
)");
    CHECK_EQ(0, missingName.warnings.size());

    // the missing value's error expression sits on the next line, where the parser gave up
    LintResult missingValue = lint(R"(
local t =
local unrelated = 1
print(t, unrelated)
)");
    CHECK_EQ(0, missingValue.warnings.size());
}

TEST_CASE_FIXTURE(Fixture, "MultilineBlockSemicolonsWhitelisted")
{
    LintResult result = lint(R"(
print(1); print(2); print(3)
)");

    REQUIRE(0 == result.warnings.size());
}

TEST_CASE_FIXTURE(Fixture, "MultilineBlockMissedSemicolon")
{
    LintResult result = lint(R"(
print(1); print(2) print(3)
)");

    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "A new statement is on the same line; add semi-colon on previous statement to silence");
}

TEST_CASE_FIXTURE(Fixture, "MultilineBlockLocalDo")
{
    LintResult result = lint(R"(
local _x do
    _x = 5
end
)");

    REQUIRE(0 == result.warnings.size());
}

TEST_CASE_FIXTURE(Fixture, "ConfusingIndentation")
{
    LintResult result = lint(R"(
print(math.max(1,
2))
)");

    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Statement spans multiple lines; use indentation to silence");
}

TEST_CASE_FIXTURE(Fixture, "GlobalAsLocal")
{
    LintResult result = lint(R"(--!nolint FinalFunction
function bar()
    foo = 6
    return foo
end

return bar()
)");

    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Global 'foo' is only used in the enclosing function 'bar'; consider changing it to local");
}

TEST_CASE_FIXTURE(Fixture, "GlobalAsLocalMultiFx")
{
    LintResult result = lint(R"(--!nolint FinalFunction
function bar()
    foo = 6
    return foo
end

function baz()
    foo = 6
    return foo
end

return bar() + baz()
)");

    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Global 'foo' is never read before being written. Consider changing it to local");
}

TEST_CASE_FIXTURE(Fixture, "GlobalAsLocalMultiFxWithRead")
{
    LintResult result = lint(R"(--!nolint FinalFunction
function bar()
    foo = 6
    return foo
end

function baz()
    foo = 6
    return foo
end

function read()
    print(foo)
end

return bar() + baz() + read()
)");

    REQUIRE(0 == result.warnings.size());
}

TEST_CASE_FIXTURE(Fixture, "GlobalAsLocalWithConditional")
{
    LintResult result = lint(R"(--!nolint FinalFunction
function bar()
    if true then foo = 6 end
    return foo
end

function baz()
    foo = 6
    return foo
end

return bar() + baz()
)");

    // Luwu: OneLineStatement also reports the one-line `if`
    result.warnings = warningsWithCode(result, LintWarning::Code_GlobalUsedAsLocal);

    REQUIRE(0 == result.warnings.size());
}

TEST_CASE_FIXTURE(Fixture, "GlobalAsLocal3WithConditionalRead")
{
    LintResult result = lint(R"(--!nolint FinalFunction
function bar()
    foo = 6
    return foo
end

function baz()
    foo = 6
    return foo
end

function read()
    if false then print(foo) end
end

return bar() + baz() + read()
)");

    // Luwu: OneLineStatement also reports the one-line `if`
    result.warnings = warningsWithCode(result, LintWarning::Code_GlobalUsedAsLocal);

    REQUIRE(0 == result.warnings.size());
}

TEST_CASE_FIXTURE(Fixture, "GlobalAsLocalInnerRead")
{
    LintResult result = lint(R"(--!nolint FinalFunction
function foo()
   local f = function() return bar end
   f()
   bar = 42
end

function baz() bar = 0 end

return foo() + baz()
)");

    // Luwu: OneLineStatement also reports the one-line function
    result.warnings = warningsWithCode(result, LintWarning::Code_GlobalUsedAsLocal);

    REQUIRE(0 == result.warnings.size());
}

TEST_CASE_FIXTURE(Fixture, "GlobalAsLocalMulti")
{
    LintResult result = lint(R"(
local createFunction = function(configValue)
    -- Create an internal convenience function
    local function internalLogic()
        print(configValue) -- prints passed-in value
    end
    -- Here, we thought we were creating another internal convenience function
    -- that closed over the passed-in configValue, but this is actually being
    -- declared at module scope!
    function moreInternalLogic()
        print(configValue) -- nil!!!
    end
    return function()
        internalLogic()
        moreInternalLogic()
        return nil
    end
end
fnA = createFunction(true)
fnB = createFunction(false)
fnA() -- prints "true", "nil"
fnB() -- prints "false", "nil"
)");

    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(
        result.warnings[0].text, "Global 'moreInternalLogic' is only used in the enclosing function defined at line 2; consider changing it to local"
    );
}

TEST_CASE_FIXTURE(Fixture, "LocalShadowLocal")
{
    LintResult result = lint(R"(
local arg = 6
print(arg)

local arg = 5
print(arg)
)");

    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Variable 'arg' shadows previous declaration at line 2");
}

// Luwu: a global that is only read is an unknown global, already a type error, so a local with its name isn't reported
TEST_CASE_FIXTURE(BuiltinsFixture, "LocalShadowUnknownGlobal")
{
    LintResult result = lint(R"(
local function parts(s)
    print(prefix)
end

local function other()
    local prefix = 1
    return prefix
end

function defined() end

local function third()
    local defined = 2
    return defined
end

return parts, other, third
)");

    std::vector<std::string> shadows;
    for (const LintWarning& w : result.warnings)
    {
        if (w.code == LintWarning::Code_LocalShadow)
            shadows.push_back(w.text);
    }

    REQUIRE_EQ(shadows.size(), 1);
    CHECK_EQ(shadows[0], "Variable 'defined' shadows a global variable used at line 11");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "LocalShadowGlobal")
{
    LintResult result = lint(R"(--!nolint FinalFunction
local math = math
global = math

function bar()
    local global = math.max(5, 1)
    return global
end

return bar()
)");

    // Luwu: plus BuiltinShadow for `local math = math`
    REQUIRE(2 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "'math' hides the builtin 'math' here");
    CHECK_EQ(result.warnings[1].text, "Variable 'global' shadows a global variable used at line 3");
}

TEST_CASE_FIXTURE(Fixture, "LocalShadowArgument")
{
    LintResult result = lint(R"(--!nolint FinalFunction
function bar(a, b)
    local a = b + 1
    return a
end

return bar()
)");

    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Variable 'a' shadows previous declaration at line 2");
}

// Luwu: the LocalShadow warnings `result` holds, ordered by line
static std::vector<LintWarning> localShadows(const LintResult& result)
{
    std::vector<LintWarning> shadows;
    for (const LintWarning& w : result.warnings)
    {
        if (w.code == LintWarning::Code_LocalShadow)
            shadows.push_back(w);
    }

    std::sort(
        shadows.begin(),
        shadows.end(),
        [](const LintWarning& a, const LintWarning& b)
        {
            return a.location.begin < b.location.begin;
        }
    );
    return shadows;
}

// Luwu: a parameter is reported when it shadows a local of an enclosing function, whether the body reads it or not.
// Upstream doesn't report shadowing across functions.
TEST_CASE_FIXTURE(Fixture, "LocalShadowParameterAcrossFunctions")
{
    LintResult result = lint(R"(
local shapes = 1
local function make(shapes)
    return shapes
end
local function ignore(shapes) end
return make(shapes), ignore
)");

    std::vector<LintWarning> shadows = localShadows(result);
    REQUIRE_EQ(shadows.size(), 2);
    CHECK_EQ(shadows[0].location.begin.line, 2);
    CHECK_EQ(shadows[0].text, "Parameter 'shapes' shadows previous declaration at line 2");
    CHECK_EQ(shadows[1].location.begin.line, 5);
}

// Luwu: `self`, explicit or implicit, and parameters starting with `_` aren't reported
TEST_CASE_FIXTURE(Fixture, "LocalShadowParameterSelfAndUnderscore")
{
    LintResult result = lint(R"(
local self = {}
local _unused = 1
local obj = {}
function obj:method(_unused)
    local function inner(self)
        return self
    end
    return inner(self)
end
return obj, self, _unused
)");

    CHECK(localShadows(result).empty());
}

// Luwu Classes (rfcs/classes): a primary constructor parameter named after a local is reported, read or not
TEST_CASE_FIXTURE(Fixture, "LocalShadowPrimaryConstructorParameter")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    LintResult result = lint(R"(
local count = 1
local label = "a"
class Counter(count: number, label: string)
    text: string = label
end
return Counter, count, label
)");

    std::vector<LintWarning> shadows = localShadows(result);
    REQUIRE_EQ(shadows.size(), 2);
    CHECK_EQ(shadows[0].location.begin.line, 3);
    CHECK_EQ(shadows[1].location.begin.line, 3);
}

TEST_CASE_FIXTURE(Fixture, "LocalShadowClass")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // Two locals shadow the class and are reported. The one before the class hides it from the rest of
    // the module, and the one in a function hides it from the rest of that function. Neither `local cat`
    // (a different name) nor the unrelated class `Dog` is reported.
    LintResult result = lint(R"(
local Cat = 1
local before = Cat
class Cat
    public x: number = 2
end
local function f()
    local function Cat()
        return 3
    end
    return Cat()
end
class Dog
    public y: number = 1
end
local cat = Dog()
return before, f, cat
)");

    REQUIRE(2 == result.warnings.size());
    CHECK_EQ(result.warnings[0].code, LintWarning::Code_LocalShadow);
    CHECK_EQ(result.warnings[0].location.begin.line, 1);
    CHECK_EQ(result.warnings[0].text, "Variable 'Cat' shadows class 'Cat' declared at line 4");
    CHECK_EQ(result.warnings[1].code, LintWarning::Code_LocalShadow);
    CHECK_EQ(result.warnings[1].location.begin.line, 7);
    CHECK_EQ(result.warnings[1].text, "Variable 'Cat' shadows class 'Cat' declared at line 4");
}

// Luwu Classes (rfcs/classes): a class in a block is only in scope there
TEST_CASE_FIXTURE(Fixture, "LocalShadowClassInABlock")
{
    ScopedFastFlag flags[] = {{FFlag::LuwuClasses, true}, {FFlag::DebugLuwuClassesInFunctions, true}};

    LintResult result = lint(R"(
do
    class Cat
    end
    print(Cat())
    do
        local Cat = 1
        print(Cat)
    end
end
do
    local Cat = 2
    print(Cat)
end
)");

    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(result.warnings[0].code, LintWarning::Code_LocalShadow);
    CHECK_EQ(result.warnings[0].location.begin.line, 6);
}

TEST_CASE_FIXTURE(Fixture, "LocalShadowClassAfterTheClass")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    LintResult result = lint(R"(
class Cat
    public x: number = 2
end
local Cat = 1
return Cat
)");

    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Variable 'Cat' shadows class 'Cat' declared at line 2");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "LocalShadowLuwuBuiltinClasses")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    const char* source = R"(
local Some = 1
local Ok = 2
local Err = 3
local Error = 4
local function None() end
return Some, Ok, Err, Error, None
)";

    fileResolver.source["game/a"] = source;
    std::vector<LintWarning> found = warningsWithCode(lintModule("game/a"), LintWarning::Code_LocalShadow);
    REQUIRE(5 == found.size());
    CHECK_EQ(found[0].text, "Variable 'Some' shadows the builtin 'Some'");

    fileResolver.source["game/b"] = source;
    configResolver.configFiles["game/b"].language = Language::Luau;
    CHECK(warningsWithCode(lintModule("game/b"), LintWarning::Code_LocalShadow).empty());
}

TEST_CASE_FIXTURE(Fixture, "LocalUnused")
{
    LintResult result = lint(R"(
local arg = 6

local function bar()
    local arg = 5
    local blarg = 6
    if arg then
        blarg = 42
    end
end

return bar()
)");

    REQUIRE(2 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Variable 'arg' is never used; prefix with '_' to silence");
    CHECK_EQ(result.warnings[1].text, "Variable 'blarg' is never used; prefix with '_' to silence");
}

TEST_CASE_FIXTURE(Fixture, "ImportUnused")
{
    // Normally this would be defined externally, so hack it in for testing
    addGlobalBinding(getFrontend().globals, "game", getBuiltins()->anyType, "@test");

    LintResult result = lint(R"(
local Roact = require(game.Packages.Roact)
local _Roact = require(game.Packages.Roact)
)");

    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Import 'Roact' is never used; prefix with '_' to silence");
}

// Luwu: modules that require this one use what it exports. Upstream reports them as unused.
TEST_CASE_FIXTURE(Fixture, "exported_locals_are_never_unused")
{
    ScopedFastFlag sffs[] = {{FFlag::LuauExportValueSyntax, true}, {FFlag::LuauExportValueTypecheck, true}};

    LintResult result = lint(R"(
export version = "1.0"
export TAU = math.pi * 2
export answer = 42
export function greet()
end
export function farewell()
end
local unused = 1
)");

    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Variable 'unused' is never used; prefix with '_' to silence");
}

// Luwu Export Values (rfcs/export-values.md): `export local` is a parse error that still declares a const, so ConstLocal
// doesn't ask for `const` too
TEST_CASE_FIXTURE(Fixture, "export_local_is_const_to_lints")
{
    ScopedFastFlag sffs[] = {{FFlag::LuauExportValueSyntax, true}, {FFlag::LuauExportValueTypecheck, true}};

    LintResult result = lint(R"(--!lint ConstLocal
export local version = "1.0"
)");

    CHECK(warningsWithCode(result, LintWarning::Code_ConstLocal).empty());
}

TEST_CASE_FIXTURE(Fixture, "FunctionUnused")
{
    ScopedFastFlag sff{FFlag::LuauFunctionUnusedRecursiveLinting, true};

    LintResult result = lint(R"(--!nolint FinalFunction
function bar()
end

local function qux()
end

function foo()
end

local function _unusedl()
end

function _unusedg()
end

function meow()
    meow()
end

local function nyanya()
    nyanya()
end

function kya()
    kya()
end

kya()

return foo()
)");

    REQUIRE(4 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Function 'bar' is never used; prefix with '_' to silence");
    CHECK_EQ(result.warnings[1].text, "Function 'qux' is never used; prefix with '_' to silence");
    CHECK_EQ(result.warnings[2].text, "Function 'meow' is never used outside its own body; prefix with '_' to silence");
    CHECK_EQ(result.warnings[3].text, "Function 'nyanya' is never used outside its own body; prefix with '_' to silence");
}

TEST_CASE_FIXTURE(Fixture, "FunctionUnusedFutureImprovement")
{
    ScopedFastFlag sff{FFlag::LuauFunctionUnusedRecursiveLinting, true};

    LintResult result = lint(R"(--!nolint FinalFunction
-- note: ideally, these would both give warnings, but currently neither of them do (https://github.com/luau-lang/luau/pull/2553/changes#r3738290571)

purr = function(n)
    return if n < 0 then 1 else n * purr(n - 1)
end

local hiss
hiss = function(n)
    return if n < 0 then 1 else n * hiss(n - 1)
end
)");

    REQUIRE(0 == result.warnings.size());
}

TEST_CASE_FIXTURE(Fixture, "FunctionUnusedRuntimeChange")
{
    ScopedFastFlag sff{FFlag::LuauFunctionUnusedRecursiveLinting, true};

    LintResult result = lint(R"(--!nolint FinalFunction
-- note: ideally, these would both give warnings, but currently neither of them do (https://github.com/luau-lang/luau/pull/2553/changes#r3738290571)

purr = function(n)
    return if n < 0 then 1 else n * purr(n - 1)
end

local hiss
hiss = function(n)
    return if n < 0 then 1 else n * hiss(n - 1)
end
)");

    REQUIRE(0 == result.warnings.size());
}

TEST_CASE_FIXTURE(Fixture, "UnreachableCodeBasic")
{
    LintResult result = lint(R"(
do
return 'ok'
end

print("hi!")
)");

    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(result.warnings[0].location.begin.line, 5);
    CHECK_EQ(result.warnings[0].text, "Unreachable code (previous statement always returns)");
}

TEST_CASE_FIXTURE(Fixture, "UnreachableCodeLoopBreak")
{
    LintResult result = lint(R"(
while true do
    do break end
    print("nope")
end

print("hi!")
)");

    // Luwu: the loop also runs at most once, which UselessLoop reports
    result.warnings = warningsWithCode(result, LintWarning::Code_UnreachableCode);

    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(result.warnings[0].location.begin.line, 3);
    CHECK_EQ(result.warnings[0].text, "Unreachable code (previous statement always breaks)");
}

TEST_CASE_FIXTURE(Fixture, "UnreachableCodeLoopContinue")
{
    LintResult result = lint(R"(
while true do
    do continue end
    print("nope")
end

print("hi!")
)");

    // Luwu: OneLineStatement also reports the one-line `do` block
    result.warnings = warningsWithCode(result, LintWarning::Code_UnreachableCode);

    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(result.warnings[0].location.begin.line, 3);
    CHECK_EQ(result.warnings[0].text, "Unreachable code (previous statement always continues)");
}

TEST_CASE_FIXTURE(Fixture, "UnreachableCodeIfMerge")
{
    LintResult result = lint(R"(--!nolint FinalFunction
function foo1(a)
    if a then
        return 'x'
    else
        return 'y'
    end
    return 'z'
end

function foo2(a)
    if a then
        return 'x'
    end
    return 'z'
end

function foo3(a)
    if a then
        return 'x'
    else
        print('y')
    end
    return 'z'
end

return { foo1, foo2, foo3 }
)");

    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(result.warnings[0].location.begin.line, 7);
    CHECK_EQ(result.warnings[0].text, "Unreachable code (previous statement always returns)");
}

TEST_CASE_FIXTURE(Fixture, "UnreachableCodeErrorReturnSilent")
{
    LintResult result = lint(R"(--!nolint FinalFunction
function foo1(a)
    if a then
        error('x')
        return 'z'
    else
        error('y')
    end
end

return foo1
)");

    REQUIRE(0 == result.warnings.size());
}

TEST_CASE_FIXTURE(Fixture, "UnreachableCodeAssertFalseReturnSilent")
{
    LintResult result = lint(R"(--!nolint FinalFunction
function foo1(a)
    if a then
        return 'z'
    end

    assert(false)
end

return foo1
)");

    REQUIRE(0 == result.warnings.size());
}

TEST_CASE_FIXTURE(Fixture, "UnreachableCodeErrorReturnNonSilentBranchy")
{
    LintResult result = lint(R"(--!nolint FinalFunction
function foo1(a)
    if a then
        error('x')
    else
        error('y')
    end
    return 'z'
end

return foo1
)");

    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(result.warnings[0].location.begin.line, 7);
    CHECK_EQ(result.warnings[0].text, "Unreachable code (previous statement always errors)");
}

TEST_CASE_FIXTURE(Fixture, "UnreachableCodeErrorReturnPropagate")
{
    LintResult result = lint(R"(--!nolint FinalFunction
function foo1(a)
    if a then
        error('x')
        return 'z'
    else
        error('y')
    end
    return 'x'
end

return foo1
)");

    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(result.warnings[0].location.begin.line, 8);
    CHECK_EQ(result.warnings[0].text, "Unreachable code (previous statement always errors)");
}

TEST_CASE_FIXTURE(Fixture, "UnreachableCodeLoopWhile")
{
    LintResult result = lint(R"(--!nolint FinalFunction
function foo1(a)
    while a do
        return 'z'
    end
    return 'x'
end

return foo1
)");

    // Luwu: the loop also runs at most once, which UselessLoop reports
    result.warnings = warningsWithCode(result, LintWarning::Code_UnreachableCode);

    REQUIRE(0 == result.warnings.size());
}

TEST_CASE_FIXTURE(Fixture, "UnreachableCodeLoopRepeat")
{
    LintResult result = lint(R"(--!nolint FinalFunction
function foo1(a)
    repeat
        return 'z'
    until a
    return 'x'
end

return foo1
)");

    // this is technically a bug, since the repeat body always returns; fixing this bug is a bit more involved than I'd like
    REQUIRE(0 == result.warnings.size());
}

TEST_CASE_FIXTURE(Fixture, "UnknownType")
{
    unfreeze(getFrontend().globals.globalTypes);
    TableType::Props instanceProps{
        {"ClassName", {getBuiltins()->anyType}},
    };

    TableType instanceTable{instanceProps, std::nullopt, getFrontend().globals.globalScope->level, Luau::TableState::Sealed};
    TypeId instanceType = getFrontend().globals.globalTypes.addType(instanceTable);
    TypeFun instanceTypeFun{{}, instanceType};

    getFrontend().globals.globalScope->exportedTypeBindings["Part"] = instanceTypeFun;

    LintResult result = lint(R"(
local game = ...
local _e01 = type(game) == "Part"
local _e02 = typeof(game) == "Bar"
local _ok = typeof(game) == "vector"

local _o01 = type(game) == "number"
local _o02 = type(game) == "vector"
local _o03 = typeof(game) == "Part"
)");

    REQUIRE(2 == result.warnings.size());
    CHECK_EQ(result.warnings[0].location.begin.line, 2);
    CHECK_EQ(result.warnings[0].text, "Unknown type 'Part' (expected primitive type)");
    CHECK_EQ(result.warnings[1].location.begin.line, 3);
    CHECK_EQ(result.warnings[1].text, "Unknown type 'Bar'");
}

TEST_CASE_FIXTURE(Fixture, "UnknownTypeKnowsClassesAndTraits")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    LintResult result = lint(R"(
local x = ...
local _a = type(x) == "class"
local _b = type(x) == "object"
local _c = type(x) == "trait"
local _d = typeof(x) == "trait"
)");

    REQUIRE(0 == result.warnings.size());
}

TEST_CASE_FIXTURE(Fixture, "UnknownTypeKnowsIntegers")
{
    LintResult result = lint(R"(
local x = ...
local _a = type(x) == "integer"
)");

    REQUIRE(0 == result.warnings.size());
}

TEST_CASE_FIXTURE(Fixture, "ForRangeTable")
{
    LintResult result = lint(R"(
local t = {}

for i=#t,1 do
end

for i=#t,1,-1 do
end
)");

    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(result.warnings[0].location.begin.line, 3);
    CHECK_EQ(result.warnings[0].text, "For loop should iterate backwards; did you forget to specify -1 as step?");
}

TEST_CASE_FIXTURE(Fixture, "ForRangeBackwards")
{
    LintResult result = lint(R"(
for i=8,1 do
end

for i=8,1,-1 do
end
)");

    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(result.warnings[0].location.begin.line, 1);
    CHECK_EQ(result.warnings[0].text, "For loop should iterate backwards; did you forget to specify -1 as step?");
}

TEST_CASE_FIXTURE(Fixture, "ForRangeImprecise")
{
    LintResult result = lint(R"(
for i=1.3,7.5 do
end

for i=1.3,7.5,1 do
end
)");

    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(result.warnings[0].location.begin.line, 1);
    CHECK_EQ(result.warnings[0].text, "For loop ends at 7.3 instead of 7.5; did you forget to specify step?");
}

TEST_CASE_FIXTURE(Fixture, "ForRangeZero")
{
    LintResult result = lint(R"(
for i=0,#t do
end

for i=(0),#t do -- to silence
end

for i=#t,0 do
end
)");

    REQUIRE(2 == result.warnings.size());
    CHECK_EQ(result.warnings[0].location.begin.line, 1);
    CHECK_EQ(result.warnings[0].text, "For loop starts at 0, but arrays start at 1");
    CHECK_EQ(result.warnings[1].location.begin.line, 7);
    CHECK_EQ(
        result.warnings[1].text,
        "For loop should iterate backwards; did you forget to specify -1 as step? Also consider changing 0 to 1 since arrays start at 1"
    );
}

TEST_CASE_FIXTURE(Fixture, "UnbalancedAssignment")
{
    LintResult result = lint(R"(
do
local _a,_b,_c = pcall()
end
do
local _a,_b,_c = pcall(), 5
end
do
local _a,_b,_c = pcall(), 5, 6
end
do
local _a,_b,_c = pcall(), 5, 6, 7
end
do
local _a,_b,_c = pcall(), nil
end
)");

    REQUIRE(2 == result.warnings.size());
    CHECK_EQ(result.warnings[0].location.begin.line, 5);
    CHECK_EQ(result.warnings[0].text, "Assigning 2 values to 3 variables initializes extra variables with nil; add 'nil' to value list to silence");
    CHECK_EQ(result.warnings[1].location.begin.line, 11);
    CHECK_EQ(result.warnings[1].text, "Assigning 4 values to 3 variables leaves some values unused");
}

TEST_CASE_FIXTURE(Fixture, "ImplicitReturn")
{
    // Luwu: LuaIterators reports the `pairs` calls, which aren't what this tests
    LintResult result = lint(R"(--!nolint LuaIterators
--!nolint FinalFunction
--!nonstrict
function f1(a)
    if not a then
        return 5
    end
end

function f2(a)
    if not a then
        return
    end
end

function f3(a)
    if not a then
        return 5
    else
        return
    end
end

function f4(a)
    for i in pairs(a) do
        if i > 5 then
            return i
        end
    end

    print("element not found")
end

function f5(a)
    for i in pairs(a) do
        if i > 5 then
            return i
        end
    end

    error("element not found")
end

f6 = function(a)
    if a == 0 then
        return 42
    end
end

function f7(a)
    repeat
        return 10
    until a ~= nil
end

return f1,f2,f3,f4,f5,f6,f7
)");

    REQUIRE(3 == result.warnings.size());
    CHECK_EQ(result.warnings[0].location.begin.line, 6);
    CHECK_EQ(
        result.warnings[0].text,
        "Function 'f1' can implicitly return no values even though there's an explicit return at line 6; add explicit return to silence"
    );
    CHECK_EQ(result.warnings[1].location.begin.line, 30);
    CHECK_EQ(
        result.warnings[1].text,
        "Function 'f4' can implicitly return no values even though there's an explicit return at line 27; add explicit return to silence"
    );
    CHECK_EQ(result.warnings[2].location.begin.line, 46);
    CHECK_EQ(
        result.warnings[2].text,
        "Function can implicitly return no values even though there's an explicit return at line 46; add explicit return to silence"
    );
}

TEST_CASE_FIXTURE(Fixture, "ImplicitReturnInfiniteLoop")
{
    LintResult result = lint(R"(--!nolint FinalFunction
--!nonstrict
function f1(a)
    while true do
        if math.random() > 0.5 then
            return 5
        end
    end
end

function f2(a)
    repeat
        if math.random() > 0.5 then
            return 5
        end
    until false
end

function f3(a)
    while true do
        if math.random() > 0.5 then
            return 5
        end
        if math.random() < 0.1 then
            break
        end
    end
end

function f4(a)
    repeat
        if math.random() > 0.5 then
            return 5
        end
        if math.random() < 0.1 then
            break
        end
    until false
end

return f1,f2,f3,f4
)");

    REQUIRE(2 == result.warnings.size());
    CHECK_EQ(result.warnings[0].location.begin.line, 26);
    CHECK_EQ(
        result.warnings[0].text,
        "Function 'f3' can implicitly return no values even though there's an explicit return at line 22; add explicit return to silence"
    );
    CHECK_EQ(result.warnings[1].location.begin.line, 37);
    CHECK_EQ(
        result.warnings[1].text,
        "Function 'f4' can implicitly return no values even though there's an explicit return at line 33; add explicit return to silence"
    );
}

TEST_CASE_FIXTURE(Fixture, "TypeAnnotationsShouldNotProduceWarnings")
{
    LintResult result = lint(R"(--!strict
type InputData = {
    id: number,
    inputType: EnumItem,
    inputState: EnumItem,
    updated: number,
    position: Vector3,
    keyCode: EnumItem,
    name: string
}
)");

    REQUIRE(0 == result.warnings.size());
}

TEST_CASE_FIXTURE(Fixture, "BreakFromInfiniteLoopMakesStatementReachable")
{
    LintResult result = lint(R"(
local bar = ...

repeat
    if bar then
        break
    end

    return 2
until true

return 1
)");

    REQUIRE(0 == result.warnings.size());
}

TEST_CASE_FIXTURE(Fixture, "IgnoreLintAll")
{
    LintResult result = lint(R"(
--!nolint
return foo
)");

    // Luwu: a bare `--!nolint` leaves BareNolint on, which asks whether it was meant (see BareNolintAsksForLintNames)
    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(result.warnings[0].code, LintWarning::Code_BareNolint);
}

TEST_CASE_FIXTURE(Fixture, "IgnoreLintSpecific")
{
    LintResult result = lint(R"(
--!nolint UnknownGlobal
local x = 1
return foo
)");

    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Variable 'x' is never used; prefix with '_' to silence");
}

TEST_CASE_FIXTURE(Fixture, "FormatStringFormat")
{
    LintResult result = lint(R"(
-- incorrect format strings
string.format("%")
string.format("%??d")
string.format("%Y")

-- incorrect format strings, self call
local _ = ("%"):format()

-- correct format strings, just to uh make sure
string.format("hello %+10d %.02f %%", 4, 5)
)");

    // Luwu: these calls are made for their warnings, so their discarded results don't matter here
    result.warnings = withoutCode(result, LintWarning::Code_DiscardedResult);

    REQUIRE(4 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Invalid format string: unfinished format specifier");
    CHECK_EQ(result.warnings[1].text, "Invalid format string: invalid format specifier: must be a string format specifier or %");
    CHECK_EQ(result.warnings[2].text, "Invalid format string: invalid format specifier: must be a string format specifier or %");
    CHECK_EQ(result.warnings[3].text, "Invalid format string: unfinished format specifier");
}

TEST_CASE_FIXTURE(Fixture, "FormatStringPack")
{
    LintResult result = lint(R"(
-- incorrect pack specifiers
string.pack("?")
string.packsize("?")
string.unpack("?")

-- missing size
string.packsize("bc")

-- incorrect X alignment
string.packsize("X")
string.packsize("X i")

-- correct X alignment
string.packsize("Xi")

-- packsize can't be used with variable sized formats
string.packsize("s")

-- out of range size specifiers
string.packsize("i0")
string.packsize("i17")

-- a very very very out of range size specifier
string.packsize("i99999999999999999999")
string.packsize("c99999999999999999999")

-- correct format specifiers
string.packsize("=!1bbbI3c42")
)");

    // Luwu: these calls are made for their warnings, so their discarded results don't matter here
    result.warnings = withoutCode(result, LintWarning::Code_DiscardedResult);

    REQUIRE(11 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Invalid pack format: unexpected character; must be a pack specifier or space");
    CHECK_EQ(result.warnings[1].text, "Invalid pack format: unexpected character; must be a pack specifier or space");
    CHECK_EQ(result.warnings[2].text, "Invalid pack format: unexpected character; must be a pack specifier or space");
    CHECK_EQ(result.warnings[3].text, "Invalid pack format: fixed-sized string format must specify the size");
    CHECK_EQ(result.warnings[4].text, "Invalid pack format: X must be followed by a size specifier");
    CHECK_EQ(result.warnings[5].text, "Invalid pack format: X must be followed by a size specifier");
    CHECK_EQ(result.warnings[6].text, "Invalid pack format: pack specifier must be fixed-size");
    CHECK_EQ(result.warnings[7].text, "Invalid pack format: integer size must be in range [1,16]");
    CHECK_EQ(result.warnings[8].text, "Invalid pack format: integer size must be in range [1,16]");
    CHECK_EQ(result.warnings[9].text, "Invalid pack format: size specifier is too large");
    CHECK_EQ(result.warnings[10].text, "Invalid pack format: size specifier is too large");
}

TEST_CASE_FIXTURE(Fixture, "FormatStringMatch")
{
    LintResult result = lint(R"(
local s = ...

-- incorrect character class specifiers
string.match(s, "%q")
string.gmatch(s, "%q")
string.find(s, "%q")
string.gsub(s, "%q", "")

-- various errors
string.match(s, "%")
string.match(s, "[%1]")
string.match(s, "%0")
string.match(s, "(%d)%2")
string.match(s, "%bx")
string.match(s, "%foo")
string.match(s, '(%d))')
string.match(s, '(%d')
string.match(s, '[%d')
string.match(s, '%,')

-- self call - not detected because we don't know the type!
local _ = s:match("%q")

-- correct patterns
string.match(s, "[A-Z]+(%d)%1")
)");

    // Luwu: these calls are made for their warnings, so their discarded results don't matter here
    result.warnings = withoutCode(result, LintWarning::Code_DiscardedResult);

    REQUIRE(14 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Invalid match pattern: invalid character class, must refer to a defined class or its inverse");
    CHECK_EQ(result.warnings[1].text, "Invalid match pattern: invalid character class, must refer to a defined class or its inverse");
    CHECK_EQ(result.warnings[2].text, "Invalid match pattern: invalid character class, must refer to a defined class or its inverse");
    CHECK_EQ(result.warnings[3].text, "Invalid match pattern: invalid character class, must refer to a defined class or its inverse");
    CHECK_EQ(result.warnings[4].text, "Invalid match pattern: unfinished character class");
    CHECK_EQ(result.warnings[5].text, "Invalid match pattern: sets can not contain capture references");
    CHECK_EQ(result.warnings[6].text, "Invalid match pattern: invalid capture reference, must be 1-9");
    CHECK_EQ(result.warnings[7].text, "Invalid match pattern: invalid capture reference, must refer to a valid capture");
    CHECK_EQ(result.warnings[8].text, "Invalid match pattern: missing brace characters for balanced match");
    CHECK_EQ(result.warnings[9].text, "Invalid match pattern: missing set after a frontier pattern");
    CHECK_EQ(result.warnings[10].text, "Invalid match pattern: unexpected ) without a matching (");
    CHECK_EQ(result.warnings[11].text, "Invalid match pattern: expected ) at the end of the string to close a capture");
    CHECK_EQ(result.warnings[12].text, "Invalid match pattern: expected ] at the end of the string to close a set");
    CHECK_EQ(result.warnings[13].text, "Invalid match pattern: expected a magic character after %");
}

TEST_CASE_FIXTURE(Fixture, "FormatStringMatchNested")
{
    LintResult result = lint(R"~(
local s = ...

-- correct reference to nested pattern
string.match(s, "((a)%2)")

-- incorrect reference to nested pattern (not closed yet)
string.match(s, "((a)%1)")

-- incorrect reference to nested pattern (index out of range)
string.match(s, "((a)%3)")
)~");

    // Luwu: these calls are made for their warnings, so their discarded results don't matter here
    result.warnings = withoutCode(result, LintWarning::Code_DiscardedResult);

    REQUIRE(2 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Invalid match pattern: invalid capture reference, must refer to a closed capture");
    CHECK_EQ(result.warnings[0].location.begin.line, 7);
    CHECK_EQ(result.warnings[1].text, "Invalid match pattern: invalid capture reference, must refer to a valid capture");
    CHECK_EQ(result.warnings[1].location.begin.line, 10);
}

TEST_CASE_FIXTURE(Fixture, "FormatStringMatchSets")
{
    LintResult result = lint(R"~(
local s = ...

-- fake empty sets (but actually sets that aren't closed)
string.match(s, "[]")
string.match(s, "[^]")

-- character ranges in sets
string.match(s, "[%a-b]")
string.match(s, "[a-%b]")

-- invalid escapes
string.match(s, "[%q]")
string.match(s, "[%;]")

-- capture refs in sets
string.match(s, "[%1]")

-- valid escapes and - at the end
string.match(s, "[%]x-]")

-- % escapes itself
string.match(s, "[%%]")

-- this abomination is a valid pattern due to rules wrt handling empty sets
string.match(s, "[]|'[]")
string.match(s, "[^]|'[]")
)~");

    // Luwu: these calls are made for their warnings, so their discarded results don't matter here
    result.warnings = withoutCode(result, LintWarning::Code_DiscardedResult);

    REQUIRE(7 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Invalid match pattern: expected ] at the end of the string to close a set");
    CHECK_EQ(result.warnings[1].text, "Invalid match pattern: expected ] at the end of the string to close a set");
    CHECK_EQ(result.warnings[2].text, "Invalid match pattern: character range can't include character sets");
    CHECK_EQ(result.warnings[3].text, "Invalid match pattern: character range can't include character sets");
    CHECK_EQ(result.warnings[4].text, "Invalid match pattern: invalid character class, must refer to a defined class or its inverse");
    CHECK_EQ(result.warnings[5].text, "Invalid match pattern: expected a magic character after %");
    CHECK_EQ(result.warnings[6].text, "Invalid match pattern: sets can not contain capture references");
}

TEST_CASE_FIXTURE(Fixture, "FormatStringFindArgs")
{
    LintResult result = lint(R"(
local s = ...

-- incorrect character class specifier
string.find(s, "%q")

-- raw string find
string.find(s, "%q", 1, true)
string.find(s, "%q", 1, math.random() < 0.5)

-- incorrect character class specifier
string.find(s, "%q", 1, false)

-- missing arguments
string.find()
string.find("foo");
("foo"):find()
)");

    // Luwu: these calls are made for their warnings, so their discarded results don't matter here
    result.warnings = withoutCode(result, LintWarning::Code_DiscardedResult);

    REQUIRE(2 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Invalid match pattern: invalid character class, must refer to a defined class or its inverse");
    CHECK_EQ(result.warnings[0].location.begin.line, 4);
    CHECK_EQ(result.warnings[1].text, "Invalid match pattern: invalid character class, must refer to a defined class or its inverse");
    CHECK_EQ(result.warnings[1].location.begin.line, 11);
}

TEST_CASE_FIXTURE(Fixture, "FormatStringReplace")
{
    LintResult result = lint(R"(
local s = ...

-- incorrect replacements
string.gsub(s, '(%d+)', "%")
string.gsub(s, '(%d+)', "%x")
string.gsub(s, '(%d+)', "%2")
string.gsub(s, '', "%1")

-- correct replacements
string.gsub(s, '[A-Z]+(%d)', "%0%1")
string.gsub(s, 'foo', "%0")
)");

    // Luwu: these calls are made for their warnings, so their discarded results don't matter here, and neither does
    // StringOperations reporting the empty pattern
    result.warnings = withoutCode(result, LintWarning::Code_DiscardedResult);
    result.warnings = withoutCode(result, LintWarning::Code_StringOperations);

    REQUIRE(4 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Invalid match replacement: unfinished replacement");
    CHECK_EQ(result.warnings[1].text, "Invalid match replacement: unexpected replacement character; must be a digit or %");
    CHECK_EQ(result.warnings[2].text, "Invalid match replacement: invalid capture index, must refer to pattern capture");
    CHECK_EQ(result.warnings[3].text, "Invalid match replacement: invalid capture index, must refer to pattern capture");
}

TEST_CASE_FIXTURE(Fixture, "FormatStringDate")
{
    LintResult result = lint(R"(
-- incorrect formats
os.date("%")
os.date("%L")
os.date("%?")
os.date("\0")

-- correct formats
os.date("it's %c now")
os.date("!*t")
)");

    // Luwu: these calls are made for their warnings, so their discarded results don't matter here
    result.warnings = withoutCode(result, LintWarning::Code_DiscardedResult);

    REQUIRE(4 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Invalid date format: unfinished replacement");
    CHECK_EQ(result.warnings[1].text, "Invalid date format: unexpected replacement character; must be a date format specifier or %");
    CHECK_EQ(result.warnings[2].text, "Invalid date format: unexpected replacement character; must be a date format specifier or %");
    CHECK_EQ(result.warnings[3].text, "Invalid date format: date format can not contain null characters");
}

TEST_CASE_FIXTURE(Fixture, "FormatStringTyped")
{
    LintResult result = lint(R"~(
local s: string, nons = ...

string.match(s, "[]")
s:match("[]")

-- no warning here since we don't know that it's a string
nons:match("[]")
)~");

    // Luwu: these calls are made for their warnings, so their discarded results don't matter here
    result.warnings = withoutCode(result, LintWarning::Code_DiscardedResult);

    REQUIRE(2 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Invalid match pattern: expected ] at the end of the string to close a set");
    CHECK_EQ(result.warnings[0].location.begin.line, 3);
    CHECK_EQ(result.warnings[1].text, "Invalid match pattern: expected ] at the end of the string to close a set");
    CHECK_EQ(result.warnings[1].location.begin.line, 4);
}

TEST_CASE_FIXTURE(Fixture, "TableLiteral")
{
    LintResult result = lint(R"(--!nolint FinalFunction
_ = {
    first = 1,
    second = 2,
    first = 3,
}

_ = {
    first = 1,
    ["first"] = 2,
}

_ = {
    1, 2, 3,
    [1] = 42
}

_ = {
    [3] = 42,
    1, 2, 3,
}

local _: {
    first: number,
    second: string,
    first: boolean
}

_ = {
    1, 2, 3,
    [0] = 42,
    [4] = 42,
}

_ = {
    [1] = 1,
    [2] = 2,
    [1] = 3,
}

function _foo(): { first: number, second: string, first: boolean }
end
)");

    REQUIRE(7 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Table property 'first' is a duplicate; previously defined at line 3");
    CHECK_EQ(result.warnings[1].text, "Table property 'first' is a duplicate; previously defined at line 9");
    CHECK_EQ(result.warnings[2].text, "Table index 1 is a duplicate; previously defined as a list entry");
    CHECK_EQ(result.warnings[3].text, "Table index 3 is a duplicate; previously defined as a list entry");
    CHECK_EQ(result.warnings[4].text, "Table type property 'first' is a duplicate; previously defined at line 24");
    CHECK_EQ(result.warnings[5].text, "Table index 1 is a duplicate; previously defined at line 36");
    CHECK_EQ(result.warnings[6].text, "Table type property 'first' is a duplicate; previously defined at line 41");

    // Luwu: each mistake is its own lint, all parts of the TableLiteral group
    for (size_t i : {0, 1, 2, 3, 5})
        CHECK_EQ(result.warnings[i].code, LintWarning::Code_DuplicateKey);
    for (size_t i : {4, 6})
        CHECK_EQ(result.warnings[i].code, LintWarning::Code_DuplicateProperty);
}

// Luwu: TableLiteral is a group, so naming it turns its parts off, and each part can be turned off alone
TEST_CASE_FIXTURE(Fixture, "table_literal_lints_are_parts_of_the_TableLiteral_group")
{
    const std::string source = R"(
        local t = { a = 1, a = 2 }
        type T = { b: number, b: string }
        return t
    )";

    CHECK(lint("--!nolint TableLiteral" + source).warnings.empty());

    LintResult result = lint("--!nolint DuplicateKey" + source);
    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(result.warnings[0].code, LintWarning::Code_DuplicateProperty);
}

TEST_CASE_FIXTURE(Fixture, "read_write_table_props")
{
    DOES_NOT_PASS_OLD_SOLVER_GUARD();

    LintResult result = lint(R"(-- line 1
        type A = {x: number}
        type B = {read x: number, write x: number}
        type C = {x: number, read x: number} -- line 4
        type D = {x: number, write x: number}
        type E = {read x: number, x: boolean}
        type F = {read x: number, read x: number}
        type G = {write x: number, x: boolean}
        type H = {write x: number, write x: boolean}
    )");

    REQUIRE(6 == result.warnings.size());
    CHECK(result.warnings[0].text == "Table type property 'x' is already read-write; previously defined at line 4");
    CHECK(result.warnings[1].text == "Table type property 'x' is already read-write; previously defined at line 5");
    CHECK(result.warnings[2].text == "Table type property 'x' already has a read type defined at line 6");
    CHECK(result.warnings[3].text == "Table type property 'x' is a duplicate; previously defined at line 7");
    CHECK(result.warnings[4].text == "Table type property 'x' already has a write type defined at line 8");
    CHECK(result.warnings[5].text == "Table type property 'x' is a duplicate; previously defined at line 9");

    for (size_t i : {0, 1, 2, 4})
        CHECK_EQ(result.warnings[i].code, LintWarning::Code_DuplicateReadWrite);
    for (size_t i : {3, 5})
        CHECK_EQ(result.warnings[i].code, LintWarning::Code_DuplicateProperty);
}

TEST_CASE_FIXTURE(Fixture, "ImportOnlyUsedInTypeAnnotation")
{
    LintResult result = lint(R"(
        local Foo = require(script.Parent.Foo)

        local x: Foo.Y = 1
    )");

    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Variable 'x' is never used; prefix with '_' to silence");
}

TEST_CASE_FIXTURE(Fixture, "ImportOnlyUsedInReturnType")
{
    LintResult result = lint(R"(--!nolint FinalFunction
        local Foo = require(script.Parent.Foo)

        function foo(): Foo.Y
        end
    )");

    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Function 'foo' is never used; prefix with '_' to silence");
}

TEST_CASE_FIXTURE(Fixture, "DisableUnknownGlobalWithTypeChecking")
{
    LintResult result = lint(R"(
        --!strict
        unknownGlobal()
    )");

    REQUIRE(0 == result.warnings.size());
}

TEST_CASE_FIXTURE(Fixture, "no_spurious_warning_after_a_function_type_alias")
{
    LintResult result = lint(R"(
        local exports = {}
        export type PathFunction<P> = (P?) -> string
        exports.tokensToFunction = function() end
        return exports
    )");

    REQUIRE(0 == result.warnings.size());
}

TEST_CASE_FIXTURE(Fixture, "use_all_parent_scopes_for_globals")
{
    ScopePtr testScope = getFrontend().addEnvironment("Test");
    unfreeze(getFrontend().globals.globalTypes);
    getFrontend().loadDefinitionFile(
        getFrontend().globals,
        testScope,
        R"(
        declare Foo: number
    )",
        "@test",
        /* captureComments */ false
    );
    freeze(getFrontend().globals.globalTypes);

    fileResolver.environments["A"] = "Test";

    fileResolver.source["A"] = R"(
        local _foo: Foo = 123
        -- os.clock comes from the global scope, the parent of this module's environment
        local _bar: typeof(os.clock) = os.clock
    )";

    LintResult result = lintModule("A");

    REQUIRE(0 == result.warnings.size());
}

TEST_CASE_FIXTURE(Fixture, "DeadLocalsUsed")
{
    // Luwu: LuaIterators reports the `pairs` call, which isn't what this tests
    LintResult result = lint(R"(--!nolint LuaIterators
--!nolint LocalShadow
do
    local x
    for x in pairs({}) do
        print(x)
    end
    print(x) -- x is not initialized
end

do
    local a, b, c = 1, 2
    print(a, b, c) -- c is not initialized
end

do
    local a, b, c = table.unpack({})
    print(a, b, c) -- no warning as we don't know anything about c
end
    )");

    REQUIRE(3 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Variable 'x' defined at line 4 is never initialized or assigned; initialize with 'nil' to silence");
    CHECK_EQ(result.warnings[1].text, "Assigning 2 values to 3 variables initializes extra variables with nil; add 'nil' to value list to silence");
    CHECK_EQ(result.warnings[2].text, "Variable 'c' defined at line 12 is never initialized or assigned; initialize with 'nil' to silence");
}

TEST_CASE_FIXTURE(Fixture, "LocalFunctionNotDead")
{
    LintResult result = lint(R"(--!nolint FinalFunction
local foo
function foo() end
    )");

    REQUIRE(0 == result.warnings.size());
}

TEST_CASE_FIXTURE(Fixture, "DuplicateGlobalFunction")
{
    LintResult result = lint(R"(
        function x() end

        function x() end

        return x
    )");

    REQUIRE_EQ(1, result.warnings.size());

    const auto& w = result.warnings[0];

    CHECK_EQ(LintWarning::Code_DuplicateFunction, w.code);
    CHECK_EQ("Duplicate function definition: 'x' also defined on line 2", w.text);
}

TEST_CASE_FIXTURE(Fixture, "DuplicateLocalFunction")
{
    LintOptions options;
    options.setDefaults();
    options.enableWarning(LintWarning::Code_DuplicateFunction);
    options.enableWarning(LintWarning::Code_LocalShadow);

    LintResult result = lint(
        R"(
        local function x() end

        print(x)

        local function x() end

        return x
    )",
        options
    );

    REQUIRE_EQ(1, result.warnings.size());

    CHECK_EQ(LintWarning::Code_DuplicateFunction, result.warnings[0].code);
}

TEST_CASE_FIXTURE(Fixture, "DuplicateMethod")
{
    LintResult result = lint(R"(
        local T = {}
        function T:x() end

        function T:x() end

        return x
    )");

    REQUIRE_EQ(1, result.warnings.size());

    const auto& w = result.warnings[0];

    CHECK_EQ(LintWarning::Code_DuplicateFunction, w.code);
    CHECK_EQ("Duplicate function definition: 'T.x' also defined on line 3", w.text);
}

TEST_CASE_FIXTURE(Fixture, "DontTriggerTheWarningIfTheFunctionsAreInDifferentScopes")
{
    LintResult result = lint(R"(
        if true then
            function c() end
        else
            function c() end
        end

        return c
    )");

    REQUIRE(0 == result.warnings.size());
}

TEST_CASE_FIXTURE(Fixture, "LintHygieneUAF")
{
    LintResult result = lint(R"(
        local Hooty = require(workspace.A)

        local  HoHooty = require(workspace.A)

        local h: Hooty.Pointy = ruire(workspace.A)

        local h: H
        local h: Hooty.Pointy = ruire(workspace.A)

        local hh: Hooty.Pointy = ruire(workspace.A)

        local h: Hooty.Pointy = ruire(workspace.A)

        linooty.Pointy = ruire(workspace.A)

        local hh: Hooty.Pointy = ruire(workspace.A)

        local h: Hooty.Pointy = ruire(workspace.A)

        linty = ruire(workspace.A)

        local h: Hooty.Pointy = ruire(workspace.A)

        local hh: Hooty.Pointy = ruire(workspace.A)

        local h: Hooty.Pointy = ruire(workspace.A)

        local h: Hooty.Pt
    )");

    REQUIRE(12 == result.warnings.size());
}

TEST_CASE_FIXTURE(BuiltinsFixture, "DeprecatedApiTyped")
{
    unfreeze(getFrontend().globals.globalTypes);
    TypeId instanceType = getFrontend().globals.globalTypes.addType(ExternType{"Instance", {}, std::nullopt, std::nullopt, {}, {}, "Test", {}});
    persist(instanceType);
    getFrontend().globals.globalScope->exportedTypeBindings["Instance"] = TypeFun{{}, instanceType};

    getMutable<ExternType>(instanceType)->props() = {
        {"Name", {getBuiltins()->stringType}},
        {"DataCost", {getBuiltins()->numberType, /* deprecated= */ true}},
        {"Wait", {getBuiltins()->anyType, /* deprecated= */ true}},
    };

    TypeId colorType =
        getFrontend().globals.globalTypes.addType(TableType{{}, std::nullopt, getFrontend().globals.globalScope->level, Luau::TableState::Sealed});

    getMutable<TableType>(colorType)->props = {{"toHSV", {getBuiltins()->anyType, /* deprecated= */ true, "Color3:ToHSV"}}};

    addGlobalBinding(getFrontend().globals, "Color3", Binding{colorType, {}});

    if (TableType* ttv = getMutable<TableType>(getGlobalBinding(getFrontend().globals, "table")))
    {
        ttv->props["foreach"].deprecated = true;
        ttv->props["getn"].deprecated = true;
        ttv->props["getn"].deprecatedSuggestion = "#";
    }

    freeze(getFrontend().globals.globalTypes);

    LintResult result = lint(R"(
return function (i: Instance)
    i:Wait(1.0)
    print(i.Name)
    print(Color3.toHSV())
    print(Color3.doesntexist, i.doesntexist) -- type error, but this verifies we correctly handle non-existent members
    print(table.getn({}))
    table.foreach({}, function() end)
    print(table.nogetn()) -- verify that we correctly handle non-existent members
    return i.DataCost
end
)");

    REQUIRE(5 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Member 'Instance.Wait' is deprecated");
    CHECK_EQ(result.warnings[1].text, "Member 'toHSV' is deprecated, use 'Color3:ToHSV' instead");
    CHECK_EQ(result.warnings[2].text, "Member 'table.getn' is deprecated, use '#' instead");
    CHECK_EQ(result.warnings[3].text, "Member 'table.foreach' is deprecated");
    CHECK_EQ(result.warnings[4].text, "Member 'Instance.DataCost' is deprecated");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "DeprecatedApiUntyped")
{
    if (TableType* ttv = getMutable<TableType>(getGlobalBinding(getFrontend().globals, "table")))
    {
        ttv->props["foreach"].deprecated = true;
        ttv->props["getn"].deprecated = true;
        ttv->props["getn"].deprecatedSuggestion = "#";
    }

    LintResult result = lint(R"(
-- TODO
return function ()
    print(table.getn({}))
    table.foreach({}, function() end)
    print(table.nogetn()) -- verify that we correctly handle non-existent members
end
)");

    REQUIRE(2 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Member 'table.getn' is deprecated, use '#' instead");
    CHECK_EQ(result.warnings[1].text, "Member 'table.foreach' is deprecated");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "DeprecatedApiFenv")
{
    LintResult result = lint(R"(
local f, g, h = ...

getfenv(1)
getfenv(f :: () -> ())
getfenv(g :: number)
getfenv(h :: any)

setfenv(1, {})
setfenv(f :: () -> (), {})
setfenv(g :: number, {})
setfenv(h :: any, {})
)");

    // Luwu: every call also gets an OptimizationHint (see OptimizationHintFenvDeoptimizesTheModule)
    std::vector<LintWarning> deprecations;
    for (const LintWarning& warning : result.warnings)
    {
        if (warning.code == LintWarning::Code_DeprecatedApi)
            deprecations.push_back(warning);
    }
    result.warnings = std::move(deprecations);

    REQUIRE(4 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Function 'getfenv' is deprecated; consider using 'debug.info' instead");
    CHECK_EQ(result.warnings[0].location.begin.line + 1, 4);
    CHECK_EQ(result.warnings[1].text, "Function 'getfenv' is deprecated; consider using 'debug.info' instead");
    CHECK_EQ(result.warnings[1].location.begin.line + 1, 6);
    CHECK_EQ(result.warnings[2].text, "Function 'setfenv' is deprecated");
    CHECK_EQ(result.warnings[2].location.begin.line + 1, 9);
    CHECK_EQ(result.warnings[3].text, "Function 'setfenv' is deprecated");
    CHECK_EQ(result.warnings[3].location.begin.line + 1, 11);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "DeprecatedApiLuwuStringFunctions")
{
    ScopedFastFlag unicodeText{FFlag::DebugLuwuUnicodeText, true};

    LintResult result = lint(R"(
local s = "ÉCOLE"
print(s:lower(), string.upper(s), s:reverse())
print(s:lowercase(), s:len())
)");

    REQUIRE(3 == result.warnings.size());
    CHECK_EQ(result.warnings[0].code, LintWarning::Code_DeprecatedApi);
    CHECK(result.warnings[0].text.find("'lowercase'") != std::string::npos);
    CHECK_EQ(result.warnings[0].location, Location({2, 8}, {2, 13}));
    CHECK(result.warnings[1].text.find("'uppercase'") != std::string::npos);
    CHECK(result.warnings[2].text.find("'utf8.reverse'") != std::string::npos);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "DeprecatedApiLuwuStringFunctionsNotInLuau")
{
    ScopedFastFlag unicodeText{FFlag::DebugLuwuUnicodeText, true};

    fileResolver.source["game/a"] = R"(
local s = "ÉCOLE"
print(s:lower(), string.upper(s), s:reverse(), s:lower() == s:upper())
)";
    configResolver.configFiles["game/a"].language = Language::Luau;

    LintResult result = lintModule("game/a");
    CHECK(result.warnings.empty());
}

TEST_CASE_FIXTURE(BuiltinsFixture, "DeprecatedApiLuwuCaseComparison")
{
    ScopedFastFlag unicodeText{FFlag::DebugLuwuUnicodeText, true};

    LintResult result = lint(R"(
local a, b = "José", "JOSÉ"
print(a:lower() == b:lower())
print(string.upper(a) ~= string.upper(b))
print(a:lower() == b)
)");

    // the two comparisons get the casefold suggestion; the last line only the deprecation
    REQUIRE(3 == result.warnings.size());
    CHECK(result.warnings[0].text.find("'casefold'") != std::string::npos);
    CHECK_EQ(result.warnings[0].location, Location({2, 6}, {2, 28}));
    CHECK(result.warnings[1].text.find("'casefold'") != std::string::npos);
    CHECK(result.warnings[2].text.find("'lowercase'") != std::string::npos);
    CHECK_EQ(result.warnings[2].location.begin.line, 4);
}

static void checkDeprecatedWarning(const Luau::LintWarning& warning, const Luau::Position& begin, const Luau::Position& end, const char* msg)
{
    CHECK_EQ(warning.code, LintWarning::Code_DeprecatedApi);
    CHECK_EQ(warning.location, Location(begin, end));
    CHECK_EQ(warning.text, msg);
}

TEST_CASE_FIXTURE(Fixture, "DeprecatedAttributeBeyondFunctions")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuauForceOldSolver, false},
        {FFlag::LuwuAttributesEverywhere, true},
    };

    // A deprecated local reports at each use, not at its declaration.
    {
        LintResult result = lint(R"(
@[deprecated { use = "dog" }]
local puppy = "whimper"

print(puppy)
)");

        REQUIRE_EQ(1, result.warnings.size());
        checkDeprecatedWarning(result.warnings[0], Position(4, 6), Position(4, 11), "Variable 'puppy' is deprecated, use 'dog' instead");
    }

    // A deprecated type alias reports where the type is referenced.
    {
        LintResult result = lint(R"(
@deprecated
type Puppy = string

local x: Puppy = "whimper"
print(x)
)");

        REQUIRE_EQ(1, result.warnings.size());
        checkDeprecatedWarning(result.warnings[0], Position(4, 9), Position(4, 14), "Type 'Puppy' is deprecated");
    }

    // Both halves of the attribute's payload are reported.
    {
        LintResult result = lint(R"(
@[deprecated { use = "dog", reason = "puppies grow up" }]
local puppy = "whimper"

print(puppy)
)");

        REQUIRE_EQ(1, result.warnings.size());
        checkDeprecatedWarning(
            result.warnings[0],
            Position(4, 6),
            Position(4, 11),
            "Variable 'puppy' is deprecated, use 'dog' instead. puppies grow up"
        );
    }

    // A deprecated field of a table type reports where it is read through a value of that type.
    {
        LintResult result = lint(R"(
type PetSounds = {
    @[deprecated { use = "dog" }] puppy: string,
    dog: string,
}

local function f(sounds: PetSounds)
    return sounds.puppy
end
return f
)");

        REQUIRE_EQ(1, result.warnings.size());
        checkDeprecatedWarning(
            result.warnings[0], Position(7, 11), Position(7, 23), "Member 'PetSounds.puppy' is deprecated, use 'dog' instead"
        );
    }

    // The reason is reported for a property of a table type and of a table literal.
    {
        LintResult result = lint(R"(
type PetSounds = { @[deprecated { use = "dog", reason = "puppies grow up" }] puppy: string, dog: string }

local function f(sounds: PetSounds)
    return sounds.puppy
end

local cats = { @[deprecated { reason = "kittens grow up" }] kitten = "mew" }
return f, cats.kitten
)");

        REQUIRE_EQ(2, result.warnings.size());
        CHECK_EQ(result.warnings[0].text, "Member 'PetSounds.puppy' is deprecated, use 'dog' instead. puppies grow up");
        CHECK_EQ(result.warnings[1].text, "Member 'kitten' is deprecated. kittens grow up");
    }

    // A field with no attribute is untouched.
    {
        LintResult result = lint(R"(
type PetSounds = {
    @deprecated puppy: string,
    dog: string,
}

local function f(sounds: PetSounds)
    return sounds.dog
end
return f
)");

        CHECK_EQ(0, result.warnings.size());
    }
}

TEST_CASE_FIXTURE(Fixture, "DeprecatedAttributeFieldOverridesValue")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuauForceOldSolver, false},
        {FFlag::LuwuAttributesEverywhere, true},
    };

    // The RFC's "Table Fields" example: an attribute on the entry takes priority over one on the
    // value bound to it, both where the value is bound and where the member is later read.
    LintResult result = lint(R"(
@[deprecated { reason = "cat is a more modern API" }]
local function get_cat_sound()
    return "meow"
end

local bad_module = {
    get_cat_sound = get_cat_sound,
}
print(bad_module.get_cat_sound())

local module = {
    @[deprecated { use = "cat" }] get_cat_sound = get_cat_sound,
    cat = "meow",
}
print(module.get_cat_sound())
)");

    REQUIRE_EQ(3, result.warnings.size());

    // Bound into a plain field: the value's own deprecation is what is reported.
    checkDeprecatedWarning(
        result.warnings[0], Position(7, 20), Position(7, 33), "Function 'get_cat_sound' is deprecated. cat is a more modern API"
    );
    checkDeprecatedWarning(
        result.warnings[1], Position(9, 6), Position(9, 30), "Member 'get_cat_sound' is deprecated. cat is a more modern API"
    );

    // Bound into an attributed field: nothing is reported at the binding, because the field's
    // attribute replaced the value's -- and the read reports the field's message, not the value's.
    checkDeprecatedWarning(
        result.warnings[2], Position(15, 6), Position(15, 26), "Member 'get_cat_sound' is deprecated, use 'cat' instead"
    );
}

// Luwu Classes (rfcs/classes): only the declaration with the attribute is deprecated, not another one with its name
TEST_CASE_FIXTURE(Fixture, "DeprecatedAttributeOnSameNamedClasses")
{
    ScopedFastFlag flags[] = {
        {FFlag::DebugLuauForceOldSolver, false},
        {FFlag::LuwuAttributesEverywhere, true},
        {FFlag::LuwuClasses, true},
        {FFlag::DebugLuwuClassesInFunctions, true},
    };

    LintResult result = lint(R"(
class Puppy
end
do
    @deprecated
    class Puppy
    end
    print(Puppy)
end
do
    class Puppy
    end
    print(Puppy)
end
print(Puppy)
)");

    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(result.warnings[0].code, LintWarning::Code_DeprecatedApi);
    CHECK_EQ(result.warnings[0].location.begin.line, 7);
}

TEST_CASE_FIXTURE(Fixture, "DeprecatedAttributeOnClasses")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuauForceOldSolver, false},
        {FFlag::LuwuAttributesEverywhere, true},
        {FFlag::LuwuClasses, true},
    };

    // The class reports where it is used, and a deprecated field where it is read -- but a class
    // referring to itself inside its own body is not what the warning is for.
    LintResult result = lint(R"(
@[deprecated { use = "Dog" }]
class Puppy
    @[deprecated { use = "bark" }]
    public sound: string

    public function speak(self): string
        return self.sound
    end
end

local p = Puppy { sound = "whimper" }
print(p.sound)
)");

    REQUIRE_EQ(2, result.warnings.size());
    checkDeprecatedWarning(result.warnings[0], Position(11, 10), Position(11, 15), "Class 'Puppy' is deprecated, use 'Dog' instead");
    checkDeprecatedWarning(result.warnings[1], Position(12, 6), Position(12, 13), "Member 'Puppy.sound' is deprecated, use 'bark' instead");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "DeprecatedAttributeOnExportsReachesOtherModules")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuauForceOldSolver, false},
        {FFlag::LuwuAttributesEverywhere, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuauExportValueSyntax, true},
        {FFlag::LuauExportValueTypecheck, true},
    };

    fileResolver.source["game/pets"] = R"(
@[deprecated { use = "Dog" }]
export type Puppy = string
export type Dog = string

@[deprecated { reason = "Kittens grow up" }]
export type Box<T> = { value: T }

@[deprecated { use = "Missing" }]
export class Kitten end

export type Cat = Kitten
)";
    fileResolver.source["game/uses"] = R"(
const pets = require(game.pets)
local a: pets.Puppy = "whimper"
local b: { pets.Box<number> } = {}
local c: pets.Kitten? = nil
local d: pets.Dog = "woof"
print(pets.Kitten, a, b, c, d)
)";

    LintResult result = lintModule("game/uses");

    REQUIRE_EQ(result.warnings.size(), 4);
    CHECK_EQ(result.warnings[0].text, "Type 'Puppy' is deprecated, use 'Dog' instead");
    CHECK_EQ(result.warnings[0].location, Location(Position(2, 14), Position(2, 19)));
    CHECK_EQ(result.warnings[0].fixes.size(), 1);
    CHECK_EQ(result.warnings[1].text, "Type 'Box' is deprecated. Kittens grow up");
    CHECK_EQ(result.warnings[2].text, "Class 'Kitten' is deprecated, use 'Missing' instead");
    // the module exports no 'Missing' to replace it with
    CHECK(result.warnings[2].fixes.empty());
    CHECK_EQ(result.warnings[3].text, "Member 'Kitten' is deprecated, use 'Missing' instead");
    CHECK_EQ(result.warnings[3].location.begin, Position(6, 6));

    // the module that declares them can use them without a warning
    CHECK(lintModule("game/pets").warnings.empty());
}

TEST_CASE_FIXTURE(BuiltinsFixture, "DeprecatedExportedFunctionWarnsWhereItIsImported")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuauForceOldSolver, false},
        {FFlag::LuwuAttributesEverywhere, true},
        {FFlag::LuauExportValueSyntax, true},
        {FFlag::LuauExportValueTypecheck, true},
    };

    fileResolver.source["game/sounds"] = R"(
@[deprecated { use = "bark", reason = "Puppies grow up" }]
export function yip() end
export function bark()
    yip()
end

@deprecated
local function growl() end
growl()
bark()
)";
    fileResolver.source["game/uses"] = R"(
local sounds = require(game.sounds)
sounds.yip()
sounds.yip()

local yip = sounds.yip
yip()
local again = yip
again()
)";
    // a function returned in a table isn't an export: every use warns
    fileResolver.source["game/returned"] = R"(
@deprecated
local function yip() end
return { yip = yip }
)";
    fileResolver.source["game/usesReturned"] = R"(
local yip = require(game.returned).yip
yip()
)";

    LintResult result = lintModule("game/uses");
    REQUIRE_EQ(result.warnings.size(), 3);
    CHECK_EQ(result.warnings[0].text, "Member 'yip' is deprecated, use 'bark' instead. Puppies grow up");
    CHECK_EQ(result.warnings[0].location.begin.line, 2);
    CHECK_EQ(result.warnings[1].location.begin.line, 3);
    CHECK_EQ(result.warnings[2].location.begin, Position(5, 12));

    // only the function that isn't exported warns where it's declared
    LintResult declaring = lintModule("game/sounds");
    REQUIRE_EQ(declaring.warnings.size(), 1);
    CHECK_EQ(declaring.warnings[0].location.begin.line, 9);

    CHECK_EQ(lintModule("game/usesReturned").warnings.size(), 2);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "DeprecatedAttributeOnExportedValuesReachesOtherModules")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuauForceOldSolver, false},
        {FFlag::LuwuAttributesEverywhere, true},
        {FFlag::LuauExportValueSyntax, true},
        {FFlag::LuauExportValueTypecheck, true},
    };

    fileResolver.source["game/sounds"] = R"(
@[deprecated { use = "dog_sound" }]
export puppy_sound = "whimper"
export dog_sound = "woof"

--@[deprecated]
export volume: number = 1

@deprecated
export function play() end

local stop
const function stop_all()
    stop()
end
stop_all()
@deprecated
export function stop() end
)";
    fileResolver.source["game/uses"] = R"(
const sounds = require(game.sounds)
print(sounds.puppy_sound, sounds.dog_sound)
print(sounds.volume)
sounds.play()

const stop = sounds.stop
stop()
)";

    LintResult result = lintModule("game/uses");
    REQUIRE_EQ(result.warnings.size(), 4);
    CHECK_EQ(result.warnings[3].location.begin, Position(6, 13));
    CHECK(lintModule("game/sounds").warnings.empty());
    CHECK_EQ(result.warnings[0].text, "Member 'puppy_sound' is deprecated, use 'dog_sound' instead");
    CHECK_EQ(result.warnings[0].fixes.size(), 1);
    CHECK_EQ(result.warnings[1].location.begin, Position(3, 6));
    CHECK_EQ(result.warnings[2].location.begin.line, 4);

    // the module that declares a deprecated variable only gets warnings for one it doesn't export
    result = lint(R"(
@deprecated
export puppy_sound = "whimper"
@deprecated
const kitten_sound = "mew"

print(puppy_sound, kitten_sound)
)");
    REQUIRE_EQ(result.warnings.size(), 1);
    CHECK_EQ(result.warnings[0].location.begin, Position(6, 19));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "DeprecatedAttributeOnAssignments")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuauForceOldSolver, false},
        {FFlag::LuwuAttributesEverywhere, true},
    };

    fileResolver.source["game/sounds"] = R"(
local module = {}
module.cat = "meow"
print(module.cat)

@[deprecated { use = "bark", reason = "Puppies grow up" }]
module.dog = "woof"
module.bark = "bark"
print(module.dog)

module.dog = "ruff"
print(module.dog)

@deprecated
module.cat = "purr"
print(module.cat)

local function play()
    @deprecated
    module.volume, module.pitch = 1, 2
    return module.volume
end
play()
return module
)";
    fileResolver.source["game/uses"] = R"(
local sounds = require(game.sounds)
print(sounds.dog, sounds.bark, sounds.pitch)
)";
    // assigning to a property of one value doesn't deprecate the property for other values of the same declared type
    fileResolver.source["game/declared"] = R"(
type Sounds = { dog: string }
local first: Sounds = { dog = "woof" }
local second: Sounds = { dog = "woof" }
@deprecated
first.dog = "bark"
print(second.dog)
)";

    LintResult result = lintModule("game/sounds");
    REQUIRE_EQ(result.warnings.size(), 5);
    checkDeprecatedWarning(
        result.warnings[0], Position(8, 6), Position(8, 16), "Member 'dog' is deprecated, use 'bark' instead. Puppies grow up"
    );
    CHECK_EQ(result.warnings[1].location.begin, Position(10, 0));
    CHECK_EQ(result.warnings[2].location.begin, Position(11, 6));
    CHECK_EQ(result.warnings[3].location.begin, Position(15, 6));
    CHECK_EQ(result.warnings[4].location.begin, Position(20, 11));

    LintResult uses = lintModule("game/uses");
    REQUIRE_EQ(uses.warnings.size(), 2);
    CHECK_EQ(uses.warnings[0].location.begin, Position(2, 6));
    CHECK_EQ(uses.warnings[1].location.begin, Position(2, 31));

    CHECK(lintModule("game/declared").warnings.empty());
}

TEST_CASE_FIXTURE(BuiltinsFixture, "DeprecatedAttributeOnParameters")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuauForceOldSolver, false},
        {FFlag::LuwuAttributesEverywhere, true},
        {FFlag::LuwuClasses, true},
    };

    fileResolver.source["game/sounds"] = R"(
local module = {}
function module.speak(@[deprecated { use = "sound" }] noise: string?, sound: string?)
    return noise or sound
end
function module:play(@deprecated volume: number?, pitch: number?)
    return self, volume, pitch
end
module.speak("woof")
module.speak(nil, "woof")
module.speak()
return module
)";
    fileResolver.source["game/uses"] = R"(
local sounds = require(game.sounds)
sounds.speak("woof", "woof")
sounds:play(1, 2)
sounds:play(nil, 2)
)";
    fileResolver.source["game/constructor"] = R"(
class Puppy(name: string, @deprecated age: number?) end
class Kitten(public name: string, public @deprecated size: number?) end
print(Puppy("Rex", 1).age, Kitten("Tom", 1).size)
)";

    LintResult result = lintModule("game/sounds");
    REQUIRE_EQ(result.warnings.size(), 1);
    checkDeprecatedWarning(result.warnings[0], Position(8, 13), Position(8, 19), "Parameter 'noise' is deprecated, use 'sound' instead");

    LintResult uses = lintModule("game/uses");
    REQUIRE_EQ(uses.warnings.size(), 2);
    CHECK_EQ(uses.warnings[0].location.begin, Position(2, 13));
    CHECK_EQ(uses.warnings[1].location.begin, Position(3, 12));

    // `public` makes the attribute the field's
    LintResult constructor = lintModule("game/constructor");
    REQUIRE_EQ(constructor.warnings.size(), 2);
    checkDeprecatedWarning(constructor.warnings[0], Position(3, 19), Position(3, 20), "Parameter 'age' is deprecated");
    checkDeprecatedWarning(constructor.warnings[1], Position(3, 27), Position(3, 48), "Member 'Kitten.size' is deprecated");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "DeprecatedAttributeOnFunctionTypeParameters")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuauForceOldSolver, false},
        {FFlag::LuwuAttributesEverywhere, true},
    };

    LintResult result = lint(R"(
type Speak = (@[deprecated { use = "sound" }] noise: string?, sound: string?) -> ()
local function run(speak: Speak, dog: { speak: Speak })
    speak("woof")
    dog.speak("woof", "woof")
    speak(nil, "woof")
end
run(print, { speak = print })
)");

    REQUIRE_EQ(result.warnings.size(), 2);
    checkDeprecatedWarning(result.warnings[0], Position(3, 10), Position(3, 16), "Parameter 'noise' is deprecated, use 'sound' instead");
    CHECK_EQ(result.warnings[1].location.begin, Position(4, 14));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "DeprecatedAttributeOnTypeFunctions")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuauExportValueSyntax, true},
        {FFlag::DebugLuauForceOldSolver, false},
        {FFlag::LuwuAttributesEverywhere, true},
    };

    LintResult result = lint(R"(
@[deprecated { use = "keep" }]
type function same(t) return t end
type function keep(t) return t end
local a: same<number> = 1
local b: keep<number> = 2
print(a, b)
)");
    REQUIRE_EQ(result.warnings.size(), 1);
    checkDeprecatedWarning(result.warnings[0], Position(4, 9), Position(4, 21), "Type function 'same' is deprecated, use 'keep' instead");

    fileResolver.source["game/types"] = R"(
@deprecated
export type function same(t) return t end
export type Number = same<number>
return {}
)";
    fileResolver.source["game/uses"] = R"(
local types = require(game.types)
local a: types.same<number> = 1
print(a)
)";
    CHECK_EQ(lintModule("game/types").warnings.size(), 0);
    LintResult uses = lintModule("game/uses");
    REQUIRE_EQ(uses.warnings.size(), 1);
    CHECK_EQ(uses.warnings[0].location.begin.line, 2);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "DeprecatedAttributeOnDeclaredParameters")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuauForceOldSolver, false},
        {FFlag::LuwuAttributesEverywhere, true},
    };

    loadDefinition(R"(
declare function speak(@deprecated noise: string?, sound: string?): ()
declare extern type Dog with
    function bark(self, @deprecated volume: number?): ()
end
declare dog: Dog
)");

    LintResult result = lint("speak('woof')\ndog:bark(1)\n");
    REQUIRE_EQ(result.warnings.size(), 2);
    CHECK_EQ(result.warnings[0].location.begin, Position(0, 6));
    CHECK_EQ(result.warnings[1].location.begin, Position(1, 9));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "DeprecatedAttributeOnIndexers")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuauForceOldSolver, false},
        {FFlag::LuwuAttributesEverywhere, true},
    };

    LintResult result = lint(R"(
type Registry = { size: number, @[deprecated { reason = "Call find" }] [string]: number }
type Scores = { @deprecated number }
local function run(registry: Registry, scores: Scores, name: string)
    registry[name] = 1
    print(registry.puppy, registry["kitten"])
    scores[1] = 2
    print(registry.size, registry["size"], #scores)
end
run({ size = 1 }, {}, "puppy")
)");

    REQUIRE_EQ(result.warnings.size(), 4);
    checkDeprecatedWarning(result.warnings[0], Position(4, 4), Position(4, 18), "Indexer '[string]' is deprecated. Call find");
    CHECK_EQ(result.warnings[1].location.begin, Position(5, 10));
    CHECK_EQ(result.warnings[2].location.begin, Position(5, 26));
    checkDeprecatedWarning(result.warnings[3], Position(6, 4), Position(6, 13), "Indexer '[number]' is deprecated");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "DeprecatedAttributeOnForwardedTypes")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuauForceOldSolver, false},
        {FFlag::LuwuAttributesEverywhere, true},
        {FFlag::LuauExportValueSyntax, true},
    };
    configResolver.defaultConfig.language = Language::Luau;

    fileResolver.source["game/pets"] = R"(
--@[deprecated]
export type Puppy = string
return {}
)";
    fileResolver.source["game/forwards"] = "return require(game.pets)";
    fileResolver.source["game/uses"] = R"(
local pets = require(game.forwards)
local a: pets.Puppy = "whimper"
print(a)
)";

    LintResult result = lintModule("game/uses");
    REQUIRE_EQ(result.warnings.size(), 1);
    CHECK_EQ(result.warnings[0].location.begin, Position(2, 14));
}

TEST_CASE_FIXTURE(Fixture, "DeprecatedAttributeInsideTypeDefinitions")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuauForceOldSolver, false},
        {FFlag::LuwuAttributesEverywhere, true},
    };

    // A deprecated type is reported wherever its name is written, inside other types included --
    // except as the type of a field that is itself deprecated, and inside its own definition.
    LintResult result = lint(R"(
@deprecated
type Puppy = "whimper"

type CanineSounds = {
    puppy: Puppy,
    dog: "woof",
}

type PetSounds = {
    @[deprecated { use = "dog" }] puppy: Puppy,
    dog: "bark",
}

local litter: { Puppy } = {}

@deprecated
type Node = { next: Node? }

return litter
)");

    REQUIRE_EQ(2, result.warnings.size());
    checkDeprecatedWarning(result.warnings[0], Position(5, 11), Position(5, 16), "Type 'Puppy' is deprecated");
    checkDeprecatedWarning(result.warnings[1], Position(14, 16), Position(14, 21), "Type 'Puppy' is deprecated");
}

TEST_CASE_FIXTURE(Fixture, "DeprecatedAttributeOnALibraryTypeField")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuauForceOldSolver, false},
        {FFlag::LuwuAttributesEverywhere, true},
    };

    // How a library's type marks one function deprecated: the field reports where it is used through
    // a value, never at the definition.
    LintResult result = lint(R"(
type FsLib = {
    @[deprecated { use = "readfile" }] read: (path: string) -> string,
    readfile: (path: string) -> string,
}

local fs = {} :: FsLib
fs.read("config.toml")
fs.readfile("config.toml")
return fs
)");

    REQUIRE_EQ(1, result.warnings.size());
    checkDeprecatedWarning(result.warnings[0], Position(7, 0), Position(7, 7), "Member 'FsLib.read' is deprecated, use 'readfile' instead");
}

TEST_CASE_FIXTURE(Fixture, "DeprecatedTypeAliasIsScoped")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuauForceOldSolver, false},
        {FFlag::LuwuAttributesEverywhere, true},
    };

    // A deprecated alias only reaches the block it is declared in, and a nearer alias or a generic
    // parameter with the same name shadows it.
    LintResult result = lint(R"(
local function a()
    local x: Foo = 1
    @deprecated
    type Foo = number
    return x
end

local function b()
    type Foo = string
    local y: Foo = "y"
    return y
end

local function c<Foo>(z: Foo): Foo
    return z
end

@deprecated
type Bar = number
type Box<Bar> = { value: Bar }

local function d()
    local w: Bar = 1
    return w
end

return a, b, c, d
)");

    REQUIRE_EQ(2, result.warnings.size());
    // Aliases are visible throughout their block, above the declaration included.
    checkDeprecatedWarning(result.warnings[0], Position(2, 13), Position(2, 16), "Type 'Foo' is deprecated");
    checkDeprecatedWarning(result.warnings[1], Position(23, 13), Position(23, 16), "Type 'Bar' is deprecated");
}

TEST_CASE_FIXTURE(Fixture, "DeprecatedAttributeInPrimaryConstructorParameters")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuauForceOldSolver, false},
        {FFlag::LuwuAttributesEverywhere, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    LintResult result = lint(R"(
@deprecated
type Puppy = string

@deprecated
local whimper = "whimper"

class Dog(public sound: Puppy = whimper, @deprecated public old: Puppy)
end

return Dog
)");

    // The deprecated `old` parameter declares a deprecated field, so its own type is not reported.
    REQUIRE_EQ(2, result.warnings.size());
    checkDeprecatedWarning(result.warnings[0], Position(7, 24), Position(7, 29), "Type 'Puppy' is deprecated");
    checkDeprecatedWarning(result.warnings[1], Position(7, 32), Position(7, 39), "Variable 'whimper' is deprecated");
}

TEST_CASE_FIXTURE(Fixture, "DeprecatedAttribute")
{
    ScopedFastFlag _{FFlag::DebugLuauForceOldSolver, false};

    // @deprecated works on local functions
    {
        LintResult result = lint(R"(
@deprecated
local function testfun(x)
    return x + 1
end

testfun(1)
)");

        REQUIRE(1 == result.warnings.size());
        checkDeprecatedWarning(result.warnings[0], Position(6, 0), Position(6, 7), "Function 'testfun' is deprecated");
    }

    // @deprecated works on globals functions
    {
        LintResult result = lint(R"(--!nolint FinalFunction
@deprecated
function testfun(x)
    return x + 1
end

testfun(1)
)");

        REQUIRE(1 == result.warnings.size());
        checkDeprecatedWarning(result.warnings[0], Position(6, 0), Position(6, 7), "Function 'testfun' is deprecated");
    }

    // @deprecated works on fully typed functions
    {
        LintResult result = lint(R"(
@deprecated
local function testfun(x:number):number
    return x + 1
end

if math.random(2) == 2 then
    testfun(1)
end
)");

        REQUIRE(1 == result.warnings.size());
        checkDeprecatedWarning(result.warnings[0], Position(7, 4), Position(7, 11), "Function 'testfun' is deprecated");
    }

    // @deprecated works on functions without an explicit return type
    {
        LintResult result = lint(R"(
@deprecated
local function testfun(x:number)
    return x + 1
end

g(testfun)
)");

        REQUIRE(1 == result.warnings.size());
        checkDeprecatedWarning(result.warnings[0], Position(6, 2), Position(6, 9), "Function 'testfun' is deprecated");
    }

    // @deprecated works on functions without an explicit argument type
    {
        LintResult result = lint(R"(
@deprecated
local function testfun(x):number
    if x == 1 then
        return x
    else
        return 1 + testfun(x - 1)
    end
end

testfun(1)
)");

        REQUIRE(1 == result.warnings.size());
        checkDeprecatedWarning(result.warnings[0], Position(10, 0), Position(10, 7), "Function 'testfun' is deprecated");
    }

    // @deprecated works on inner functions
    {
        LintResult result = lint(R"(--!nolint FinalFunction
function flipFlop()
    local state = false

    @deprecated
    local function invert()
        state = !state
        return state
    end

    return invert
end

f = flipFlop()
assert(f() == true)
)");

        REQUIRE(2 == result.warnings.size());
        checkDeprecatedWarning(result.warnings[0], Position(10, 11), Position(10, 17), "Function 'invert' is deprecated");
        checkDeprecatedWarning(result.warnings[1], Position(14, 7), Position(14, 8), "Function 'f' is deprecated");
    }

    // @deprecated does not automatically apply to inner functions
    {
        LintResult result = lint(R"(--!nolint FinalFunction
@deprecated
function flipFlop()
    local state = false

    local function invert()
        state = !state
        return state
    end

    return invert
end

f = flipFlop()
assert(f() == true)
)");

        REQUIRE(1 == result.warnings.size());
        checkDeprecatedWarning(result.warnings[0], Position(13, 4), Position(13, 12), "Function 'flipFlop' is deprecated");
    }

    // @deprecated works correctly if deprecated function is shadowed
    {
        LintResult result = lint(R"(
@deprecated
local function doTheThing()
    print("doing")
end

doTheThing()

local function shadow()
    local function doTheThing()
        print("doing!")
    end

    doTheThing()
end

shadow()
)");

        REQUIRE(1 == result.warnings.size());
        checkDeprecatedWarning(result.warnings[0], Position(6, 0), Position(6, 10), "Function 'doTheThing' is deprecated");
    }

    // @deprecated does not issue warnings if a deprecated function uses itself
    {
        LintResult result = lint(R"(--!nolint FinalFunction
@deprecated
function fibonacci(n)
    if n == 0 then
        return 0
    elseif n == 1 then
        return 1
    else
        return fibonacci(n - 1) + fibonacci(n - 2)
    end
end

fibonacci(5)
)");

        REQUIRE(1 == result.warnings.size());
        checkDeprecatedWarning(result.warnings[0], Position(12, 0), Position(12, 9), "Function 'fibonacci' is deprecated");
    }

    // @deprecated works for mutually recursive functions
    {
        LintResult result = lint(R"(--!nolint FinalFunction
@deprecated
function odd(x)
    if x == 0 then
        return false
    else
        return even(x - 1)
    end
end

@deprecated
function even(x)
    if x == 0 then
        return true
    else
        return odd(x - 1)
    end
end

assert(odd(1) == true)
assert(even(0) == true)
)");

        REQUIRE(4 == result.warnings.size());
        checkDeprecatedWarning(result.warnings[0], Position(6, 15), Position(6, 19), "Function 'even' is deprecated");
        checkDeprecatedWarning(result.warnings[1], Position(15, 15), Position(15, 18), "Function 'odd' is deprecated");
        checkDeprecatedWarning(result.warnings[2], Position(19, 7), Position(19, 10), "Function 'odd' is deprecated");
        checkDeprecatedWarning(result.warnings[3], Position(20, 7), Position(20, 11), "Function 'even' is deprecated");
    }

    // @deprecated works for methods with a literal class name
    {
        LintResult result = lint(R"(
Account = { balance=0 }

@deprecated
function Account:deposit(v)
    self.balance = self.balance + v
end

Account:deposit(200.00)
)");

        REQUIRE(1 == result.warnings.size());
        checkDeprecatedWarning(result.warnings[0], Position(8, 0), Position(8, 15), "Member 'Account.deposit' is deprecated");
    }

    // @deprecated works for methods with a compound expression class name
    {
        LintResult result = lint(R"(--!nolint FinalFunction
Account = { balance=0 }

function getAccount()
    return Account
end

@deprecated
function Account:deposit (v)
    self.balance = self.balance + v
end

(getAccount()):deposit(200.00)
)");

        REQUIRE(1 == result.warnings.size());
        checkDeprecatedWarning(result.warnings[0], Position(12, 0), Position(12, 22), "Member 'deposit' is deprecated");
    }

    // @deprecated works on anonymous functions assigned to locals
    {
        LintResult result = lint(R"(
local foo = @deprecated function()
end

foo()
)");

        REQUIRE(1 == result.warnings.size());
        checkDeprecatedWarning(result.warnings[0], Position(4, 0), Position(4, 3), "Function 'foo' is deprecated");
    }
}

TEST_CASE_FIXTURE(Fixture, "DeprecatedAttributeWithParams")
{
    // @deprecated works on local functions
    {
        LintResult result = lint(R"(
@[deprecated{ use = "prodfun", reason = "Too old." }]
local function testfun(x)
    return x + 1
end

testfun(1)
)");

        REQUIRE(1 == result.warnings.size());
        checkDeprecatedWarning(
            result.warnings[0], Position(6, 0), Position(6, 7), "Function 'testfun' is deprecated, use 'prodfun' instead. Too old."
        );
    }

    // @deprecated works on globals functions
    {
        LintResult result = lint(R"(--!nolint FinalFunction
@[deprecated{ use = "prodfun", reason = "Too old." }]
function testfun(x)
    return x + 1
end

testfun(1)
)");

        REQUIRE(1 == result.warnings.size());
        checkDeprecatedWarning(
            result.warnings[0], Position(6, 0), Position(6, 7), "Function 'testfun' is deprecated, use 'prodfun' instead. Too old."
        );
    }

    // @deprecated with only 'use' works on local functions
    {
        LintResult result = lint(R"(
@[deprecated{ use = "prodfun" }]
local function testfun(x)
    return x + 1
end

testfun(1)
)");

        REQUIRE(1 == result.warnings.size());
        checkDeprecatedWarning(result.warnings[0], Position(6, 0), Position(6, 7), "Function 'testfun' is deprecated, use 'prodfun' instead");
    }

    // @deprecated with only 'use' works on globals functions
    {
        LintResult result = lint(R"(--!nolint FinalFunction
@[deprecated{ use = "prodfun" }]
function testfun(x)
    return x + 1
end

testfun(1)
)");
        REQUIRE(1 == result.warnings.size());
        checkDeprecatedWarning(result.warnings[0], Position(6, 0), Position(6, 7), "Function 'testfun' is deprecated, use 'prodfun' instead");
    }


    // @deprecated with only 'reason' works on local functions
    {
        LintResult result = lint(R"(
@[deprecated{ reason = "Too old." }]
local function testfun(x)
    return x + 1
end

testfun(1)
)");

        REQUIRE(1 == result.warnings.size());
        checkDeprecatedWarning(result.warnings[0], Position(6, 0), Position(6, 7), "Function 'testfun' is deprecated. Too old.");
    }

    // @deprecated with only 'reason' works on globals functions
    {
        LintResult result = lint(R"(--!nolint FinalFunction
@[deprecated{ reason = "Too old." }]
function testfun(x)
    return x + 1
end

testfun(1)
)");

        REQUIRE(1 == result.warnings.size());
        checkDeprecatedWarning(result.warnings[0], Position(6, 0), Position(6, 7), "Function 'testfun' is deprecated. Too old.");
    }

    // @deprecated works for methods with a literal class name
    {
        LintResult result = lint(R"(
Account = { balance=0 }

@[deprecated{use = 'credit', reason = 'It sounds cool'}]
function Account:deposit(v)
    self.balance = self.balance + v
end

Account:deposit(200.00)
)");

        REQUIRE(1 == result.warnings.size());
        checkDeprecatedWarning(
            result.warnings[0], Position(8, 0), Position(8, 15), "Member 'Account.deposit' is deprecated, use 'credit' instead. It sounds cool"
        );
    }

    // @deprecated works for methods with a compound expression class name
    {
        LintResult result = lint(R"(--!nolint FinalFunction
Account = { balance=0 }

function getAccount()
    return Account
end

@[deprecated{use = 'credit', reason = 'It sounds cool'}]
function Account:deposit (v)
    self.balance = self.balance + v
end

(getAccount()):deposit(200.00)
)");

        REQUIRE(1 == result.warnings.size());
        checkDeprecatedWarning(
            result.warnings[0], Position(12, 0), Position(12, 22), "Member 'deposit' is deprecated, use 'credit' instead. It sounds cool"
        );
    }

    {
        loadDefinition(R"(
@[deprecated{use = 'foo', reason = 'Do better.'}] declare function bar(x: number): string
)");

        LintResult result = lint(R"(
bar(2)
)");

        REQUIRE(1 == result.warnings.size());
        checkDeprecatedWarning(result.warnings[0], Position(1, 0), Position(1, 3), "Function 'bar' is deprecated, use 'foo' instead. Do better.");
    }

    {
        loadDefinition(R"(
declare Hooty : {
    tooty : @[deprecated{use = 'foo', reason = 'bar'}] @checked (number) -> number
}
)");
        LintResult result = lint(R"(
print(Hooty:tooty(2.0))
)");

        REQUIRE(1 == result.warnings.size());
        checkDeprecatedWarning(result.warnings[0], Position(1, 6), Position(1, 17), "Member 'Hooty.tooty' is deprecated, use 'foo' instead. bar");
    }

    {
        loadDefinition(R"(
declare extern type Foo with
   @[deprecated{use = 'foo', reason = 'baz'}]
   function bar(self, value: number) : number
end

declare Foo: {
   new: () -> Foo
}
)");

        LintResult result = lint(R"(
local foo = Foo.new()
print(foo:bar(2.0))
)");

        REQUIRE(1 == result.warnings.size());
        checkDeprecatedWarning(result.warnings[0], Position(2, 6), Position(2, 13), "Member 'bar' is deprecated, use 'foo' instead. baz");
    }
}

TEST_CASE_FIXTURE(Fixture, "DeprecatedAttributeFunctionDeclaration")
{
    ScopedFastFlag _{FFlag::DebugLuauForceOldSolver, false};

    // @deprecated works on function type declarations

    loadDefinition(R"(
@deprecated declare function bar(x: number): string
)");

    LintResult result = lint(R"(
bar(2)
)");

    REQUIRE(1 == result.warnings.size());
    checkDeprecatedWarning(result.warnings[0], Position(1, 0), Position(1, 3), "Function 'bar' is deprecated");
}

TEST_CASE_FIXTURE(Fixture, "DeprecatedAttributeTableDeclaration")
{
    ScopedFastFlag _{FFlag::DebugLuauForceOldSolver, false};

    // @deprecated works on table type declarations

    loadDefinition(R"(
declare Hooty : {
    tooty : @deprecated @checked (number) -> number
}
)");

    LintResult result = lint(R"(
print(Hooty:tooty(2.0))
)");

    REQUIRE(1 == result.warnings.size());
    checkDeprecatedWarning(result.warnings[0], Position(1, 6), Position(1, 17), "Member 'Hooty.tooty' is deprecated");
}

TEST_CASE_FIXTURE(Fixture, "DeprecatedAttributeMethodDeclaration")
{
    ScopedFastFlag _{FFlag::DebugLuauForceOldSolver, false};

    // @deprecated works on table type declarations

    loadDefinition(R"(
declare extern type Foo with
   @deprecated
   function bar(self, value: number) : number
end

declare Foo: {
   new: () -> Foo
}
)");

    LintResult result = lint(R"(
local foo = Foo.new()
print(foo:bar(2.0))
)");

    REQUIRE(1 == result.warnings.size());
    checkDeprecatedWarning(result.warnings[0], Position(2, 6), Position(2, 13), "Member 'bar' is deprecated");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "TableOperations")
{
    LintResult result = lint(R"(
local t = {}
local tt = {}

table.insert(t, #t, 42)
table.insert(t, (#t), 42) -- silenced

table.insert(t, #t + 1, 42)
table.insert(t, #tt + 1, 42) -- different table, ok

table.insert(t, 0, 42)

table.remove(t, 0)

table.remove(t, #t-1)

table.insert(t, string.find("hello", "h"))

table.move(t, 0, #t, 1, tt)
table.move(t, 1, #t, 0, tt)

table.create(42, {})
table.create(42, {} :: {})
)");

    // Luwu: these calls are made for their warnings, so their discarded results don't matter here
    result.warnings = withoutCode(result, LintWarning::Code_DiscardedResult);

    REQUIRE(10 == result.warnings.size());
    CHECK_EQ(
        result.warnings[0].text,
        "table.insert will insert the value before the last element, which is likely a bug; consider removing the "
        "second argument or wrap it in parentheses to silence"
    );
    CHECK_EQ(result.warnings[1].text, "table.insert will append the value to the table; consider removing the second argument for efficiency");
    CHECK_EQ(result.warnings[2].text, "table.insert uses index 0 but arrays are 1-based; did you mean 1 instead?");
    CHECK_EQ(result.warnings[3].text, "table.remove uses index 0 but arrays are 1-based; did you mean 1 instead?");
    CHECK_EQ(
        result.warnings[4].text,
        "table.remove will remove the value before the last element, which is likely a bug; consider removing the "
        "second argument or wrap it in parentheses to silence"
    );
    CHECK_EQ(
        result.warnings[5].text,
        "table.insert may change behavior if the call returns more than one result; consider adding parentheses around second argument"
    );
    CHECK_EQ(result.warnings[6].text, "table.move uses index 0 but arrays are 1-based; did you mean 1 instead?");
    CHECK_EQ(result.warnings[7].text, "table.move uses index 0 but arrays are 1-based; did you mean 1 instead?");
    CHECK_EQ(
        result.warnings[8].text, "table.create with a table literal will reuse the same object for all elements; consider using a for loop instead"
    );
    CHECK_EQ(
        result.warnings[9].text, "table.create with a table literal will reuse the same object for all elements; consider using a for loop instead"
    );
}

TEST_CASE_FIXTURE(BuiltinsFixture, "TableOperationsIndexer")
{
    // CLI-116824 Linter incorrectly issues false positive when taking the length of a unannotated string function argument
    if (!FFlag::DebugLuauForceOldSolver)
        return;

    LintResult result = lint(R"(
local t1 = {} -- ok: empty
local t2 = {1, 2} -- ok: array
local t3 = { a = 1, b = 2 } -- not ok: dictionary
local t4: {[number]: number} = {} -- ok: array
local t5: {[string]: number} = {} -- not ok: dictionary
local t6: typeof(setmetatable({1, 2}, {})) = {} -- ok: table with metatable
local t7: string = "hello" -- ok: string
local t8: {number} | {n: number} = {} -- ok: union

-- not ok
print(#t3)
print(#t5)
ipairs(t5)

-- disabled
-- ipairs(t3) adds indexer to t3, silencing error on #t3

-- ok
print(#t1)
print(#t2)
print(#t4)
print(#t6)
print(#t7)
print(#t8)

ipairs(t1)
ipairs(t2)
ipairs(t4)
ipairs(t6)
ipairs(t7)
ipairs(t8)

-- ok, subtle: text is a string here implicitly, but the type annotation isn't available
-- type checker assigns a type of generic table with the 'sub' member; we don't emit warnings on generic tables
-- to avoid generating a false positive here
function _impliedstring(element, text)
        for i = 1, #text do
                element:sendText(text:sub(i, i))
        end
end
)");

    REQUIRE(3 == result.warnings.size());
    CHECK_EQ(result.warnings[0].location.begin.line + 1, 12);
    CHECK_EQ(result.warnings[0].text, "Using '#' on a table without an array part is likely a bug");
    CHECK_EQ(result.warnings[1].location.begin.line + 1, 13);
    CHECK_EQ(result.warnings[1].text, "Using '#' on a table with string keys is likely a bug");
    CHECK_EQ(result.warnings[2].location.begin.line + 1, 14);
    CHECK_EQ(result.warnings[2].text, "Using 'ipairs' on a table with string keys is likely a bug");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "TableRemoveFootgunLint")
{
    ScopedFastFlag featureFlag{FFlag::LuwuTableRemoveFootgunLint, true};

    LintResult result = lint(R"(
        local t = {"apple", "banana"}

        table.remove(t, table.find(t, "banana"))
        table.remove(t, nil)

        local i: number? = table.find(t, "apple")
        table.remove(t, i)

        local j: number = 1
        table.remove(t, j)

        local k = table.find(t, "pear")
        table.remove(t, k)
    )");

    REQUIRE(3 == result.warnings.size());
    CHECK_EQ(
        result.warnings[0].text,
        "If this is `nil`, `table.remove` will remove the last element of the array.\nConsider using `table.discard` instead. If order is not important, use a key/value table for better performance."
    );
    CHECK_EQ(
        result.warnings[1].text,
        "If this is `nil`, `table.remove` will remove the last element of the array.\nConsider using `table.discard` instead. If order is not important, use a key/value table for better performance."
    );
    CHECK_EQ(
        result.warnings[2].text,
        "If this is `nil`, `table.remove` will remove the last element of the array.\nConsider using `table.discard` instead. If order is not important, use a key/value table for better performance."
    );
}

TEST_CASE_FIXTURE(BuiltinsFixture, "TableRemoveFootgunLintFlagDisabled")
{
    ScopedFastFlag featureFlag{FFlag::LuwuTableRemoveFootgunLint, false};

    LintResult result = lint(R"(
local t = {"apple", "banana"}

local i: number? = table.find(t, "apple")
table.remove(t, i)
)");

    REQUIRE(0 == result.warnings.size());
}

TEST_CASE_FIXTURE(Fixture, "DuplicateConditions")
{
    // Luwu: LuaAndOr reports the and-or ternary below, which DuplicateConditions leaves alone on purpose
    LintResult result = lint(R"(--!nolint LuaAndOr
if true then
elseif false then
elseif true then -- duplicate
end

if true then
elseif false then
else
    if true then -- duplicate
    end
end

_ = true and true
_ = true or true
_ = (true and false) and true
_ = (true and true) and true
_ = (true and true) or true
_ = (true and false) and (42 and false)

_ = true and true or false -- no warning since this is is a common pattern used as a ternary replacement

_ = if true then 1 elseif true then 2 else 3
)");

    REQUIRE(8 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Condition has already been checked on line 2");
    CHECK_EQ(result.warnings[0].location.begin.line + 1, 4);
    CHECK_EQ(result.warnings[1].text, "Condition has already been checked on column 5");
    CHECK_EQ(result.warnings[2].text, "Condition has already been checked on column 5");
    CHECK_EQ(result.warnings[3].text, "Condition has already been checked on column 6");
    CHECK_EQ(result.warnings[4].text, "Condition has already been checked on column 6");
    CHECK_EQ(result.warnings[5].text, "Condition has already been checked on column 6");
    CHECK_EQ(result.warnings[6].text, "Condition has already been checked on column 15");
    CHECK_EQ(result.warnings[6].location.begin.line + 1, 19);
    CHECK_EQ(result.warnings[7].text, "Condition has already been checked on column 8");
}

// Luwu If Local (rfcs/control-flow/if-local.md): a `when` chain binds new locals, so the same value in two chains isn't a
// repeated check
TEST_CASE_FIXTURE(Fixture, "DuplicateConditionsSkipIfLocalChains")
{
    ScopedFastFlag luwuIfLocal{FFlag::LuwuIfLocal, true};

    LintResult result = lint(R"(
local function f() return nil end

if local a = f() then
    print(a)
elseif local b = f() then
    print(b)
end

_ = if local a = f() then a elseif local b = f() then b else nil

if f() when local a = f() then
    print(a)
elseif f() then -- not a duplicate: the first branch also needed 'a'
end
)");

    CHECK(warningsWithCode(result, LintWarning::Code_DuplicateCondition).empty());
}

// Luwu If Local (rfcs/control-flow/if-local.md): the local lints see a `when` chain's bindings, with their usual messages
TEST_CASE_FIXTURE(Fixture, "LocalLintsSeeIfLocalBindings")
{
    ScopedFastFlag luwuIfLocal{FFlag::LuwuIfLocal, true};

    LintResult result = lint(R"(
local function f() return 1 end
local a = 1

if local unused = f() then
end

if local a = f() then
    print(a)
end
print(a)
)");

    std::vector<LintWarning> unused = warningsWithCode(result, LintWarning::Code_LocalUnused);
    REQUIRE_EQ(unused.size(), 1);
    CHECK_EQ(unused[0].text, "Variable 'unused' is never used; prefix with '_' to silence");

    std::vector<LintWarning> shadow = warningsWithCode(result, LintWarning::Code_LocalShadow);
    REQUIRE_EQ(shadow.size(), 1);
    CHECK_EQ(shadow[0].text, "Variable 'a' shadows previous declaration at line 3");
}

TEST_CASE_FIXTURE(Fixture, "LintsSeeLoopWhenChainsAndDestructuredLoopBindings")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDestructuring, true},
    };

    LintResult result = lint(R"(
local function f(): number? return 1 end
local people = {}

for _, .{name, unused} in people when name do print(name) end
while local x = f() do print(x) end
while local y = f() do end
for i = 1, 3 when i > 1 do print(i) end
)");

    // the fields and the `when` chain are written in the loop's header, not as statements of its body
    CHECK(warningsWithCode(result, LintWarning::Code_SameLineStatement).empty());

    std::vector<LintWarning> unused = warningsWithCode(result, LintWarning::Code_LocalUnused);
    REQUIRE_EQ(unused.size(), 2);
    CHECK_EQ(unused[0].text, "Variable 'unused' is never used; prefix with '_' to silence");
    CHECK_EQ(unused[1].text, "Variable 'y' is never used; prefix with '_' to silence");

    // a `while local` loop ends when its binding is falsy
    CHECK(warningsWithCode(result, LintWarning::Code_ForeverLoop).empty());
}

TEST_CASE_FIXTURE(Fixture, "OneLineStatement")
{
    LintResult result = lint(R"(
local t = {}
local function f() return 1 end
if t.a then print(1) end
while t.b do t.b = nil end
for i = 1, 3 do print(i) end
repeat t.c = nil until true
do local z = 1 print(z) end
if t.a then
    print(1)
end
-- not reported: empty bodies, callbacks, an `if` broken over lines
while t.d do end
local function noop() end
table.sort(t, function(a, b) return a < b end)
return f, noop
)");

    std::vector<LintWarning> warnings = warningsWithCode(result, LintWarning::Code_OneLineStatement);
    REQUIRE_EQ(warnings.size(), 6);
    CHECK_EQ(warnings[0].text, "Split this function over several lines, with its body and 'end' on their own lines");
    CHECK_EQ(warnings[1].location.begin.line, 3);
    CHECK_EQ(warnings[2].location.begin.line, 4);
    CHECK_EQ(warnings[3].location.begin.line, 5);
    CHECK_EQ(warnings[4].location.begin.line, 6);
    CHECK_EQ(warnings[5].text, "Split this 'do' block over several lines, with its body and 'end' on their own lines");
}

TEST_CASE_FIXTURE(Fixture, "LuaGuard")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    LintResult result = lint(R"(
local function f(x, y, t)
    if not x then return end
    if x == y then return 1 end
    if x > 1 then return end
    if x == 2 then return x, y end
    for _, v in t do
        if not v.ok then continue end
        print(v)
    end
    if x + y then return end
    if not (x or y) then return end
    if -x > 1 then return end
    -- not reported: on several lines, or already a guard
    if not y then
        return
    end
    return if not y
    return x
end
return f
)");

    // a guard gets its own lint, not OneLineStatement, and in a Luwu file only LuaGuard
    CHECK(warningsWithCode(result, LintWarning::Code_OneLineStatement).empty());
    CHECK(warningsWithCode(result, LintWarning::Code_OneLineGuard).empty());

    std::vector<LintWarning> warnings = warningsWithCode(result, LintWarning::Code_LuaGuard);
    REQUIRE_EQ(warnings.size(), 8);
    CHECK_EQ(warnings[0].text, "Replace this with 'return if not x'");
    CHECK_EQ(warnings[1].text, "Replace this with 'return 1 if x == y'");
    CHECK_EQ(warnings[2].text, "Replace this with 'return if x > 1'");
    // `return x, y if x == 2` could read as `return x, (if x == 2 then y else nil)`
    CHECK(warnings[3].text.find("Write this as an 'if' statement with the 'return' on the next line") == 0);
    CHECK_EQ(warnings[4].text, "Replace this with 'continue if not v.ok'");
    CHECK_EQ(warnings[5].text, "Replace this with 'return if x + y'");
    CHECK_EQ(warnings[6].text, "Replace this with 'return if not (x or y)'");
    // the guard starts with its leave, so a `-` can't continue the line above
    CHECK_EQ(warnings[7].text, "Replace this with 'return if -x > 1'");
    // the warning covers the whole statement it replaces
    CHECK_EQ(warnings[0].location, Location(Position(2, 4), Position(2, 28)));
}

// A guard keeps the `if`'s condition whole, however many parts it has
TEST_CASE_FIXTURE(Fixture, "LuaGuardKeepsConditionsWhole")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    LintResult result = lint(R"(
local function f(r, t)
    if not r.ok or r.out == "" then return nil end
    for _, v in t do
        if v.skip or not v.ready or #v.items > 3 then continue end
        print(v)
    end
    if r.a and r.b or r.c then return end
    if r.e == if r.f then 1 else 2 then return end
    return r.out
end
return f
)");

    std::vector<LintWarning> warnings = warningsWithCode(result, LintWarning::Code_LuaGuard);
    REQUIRE_EQ(warnings.size(), 4);
    CHECK_EQ(warnings[0].text, "Replace this with 'return nil if not r.ok or r.out == '''");
    CHECK_EQ(warnings[1].text, "Replace this with 'continue if v.skip or not v.ready or #v.items > 3'");
    CHECK_EQ(warnings[2].text, "Replace this with 'return if r.a and r.b or r.c'");
    CHECK_EQ(warnings[3].text, "Replace this with 'return if r.e == if r.f then 1 else 2'");
}

// Luwu Guards (rfcs/control-flow/guards.md)
TEST_CASE_FIXTURE(Fixture, "ConfusingGuard")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    LintResult result = lint(R"(
local function f(x, y, t, types)
    for _, v in t do
        v.done and break
        v.a or v.b and continue
        v.ok and continue or break
        print(v)
    end
    x == 2 and return 1
    not y or (return 1, 2)
    t.value or return types.error("a message long enough to push this guard well past eighty columns")
    return 3, 4 if x
    -- not reported: a short `or` guard, a leave-first guard and an `if`
    x or return 5
    return 6 if y
    if not t then
        return 7, 8
    end
    return 0
end
return f
)");

    std::vector<LintWarning> warnings = warningsWithCode(result, LintWarning::Code_ConfusingGuard);
    REQUIRE_EQ(warnings.size(), 7);
    CHECK_EQ(warnings[0].text, "Write this guard leave-first: 'break if v.done'");
    CHECK_EQ(warnings[0].location, Location(Position(3, 8), Position(3, 24)));
    CHECK_EQ(warnings[1].text, "Write this as an 'if' statement; it's hard to tell when it leaves");
    CHECK_EQ(warnings[2].text, "Write this as an 'if' statement; it's hard to tell when it leaves");
    CHECK_EQ(warnings[3].text, "Write this guard leave-first: 'return 1 if x == 2'");
    // several values, in either form, always get the `if` statement
    CHECK(warnings[4].text.find("Write this as an 'if' statement with the 'return' on the next line") == 0);
    CHECK_EQ(warnings[5].text, "Write this guard as an 'if not <condition> then' statement with the 'return' on the next line");
    CHECK(warnings[6].text.find("Write this as an 'if' statement with the 'return' on the next line") == 0);
}

TEST_CASE_FIXTURE(Fixture, "AmbiguousContinuation")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    LintResult result = lint(R"(
local function f(xs, y, n)
    for _, x in xs do
        local a = y
        -x < 0 or break
        not n or return n
        "a" == y or continue
        print(a)
    end
    -- not reported: indented past the statement, or ended with ';'
    local total = y
        - n
    local b = y;
    -n < 0 or return
    return total, b
end
return f
)");

    std::vector<LintWarning> warnings = warningsWithCode(result, LintWarning::Code_AmbiguousContinuation);
    REQUIRE_EQ(warnings.size(), 2);
    CHECK_EQ(warnings[0].text, "This line continues the expression above it as 'y - x'; to start a new statement here, end line 4 with ';'");
    CHECK_EQ(warnings[0].location, Location(Position(4, 9), Position(4, 10)));
    CHECK_EQ(warnings[1].text, "This line continues the expression above it as a call to 'n'; to start a new statement here, end line 6 with ';'");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "AmbiguousContinuationWaitsForTheOperand")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    // `local b = a -` has no right operand while it's typed, and the next line's `local` isn't one
    checkTypewriting(*this, "local a = 1\n", "local b = a - a", "\nlocal after = 2\nprint(after)\n");
}

// Luwu try expressions: `try` at the end of a line takes the expression on the next one, so a `;` starts a statement
TEST_CASE_FIXTURE(Fixture, "AmbiguousContinuationAfterTry")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuDoExpr, true},
        {FFlag::DebugLuwuTryExpressions, true},
    };

    LintResult result = lint(R"(
local function f(g)
    local a = try
    g()
    -- not reported: indented past the statement
    local b = try
        g()
    return a, b
end
return f
)");

    std::vector<LintWarning> warnings = warningsWithCode(result, LintWarning::Code_AmbiguousContinuation);
    REQUIRE_EQ(warnings.size(), 1);
    CHECK_EQ(
        warnings[0].text,
        "This line continues the expression above it as a 'try' expression; to start a new statement here, end line 3 with ';'"
    );
    CHECK_EQ(warnings[0].location.begin, Position(3, 4));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "AmbiguousContinuationIsOnlyForLuwuFiles")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    // a Luau statement can't start with `-`, so an outdented continuation is only odd layout there
    configResolver.defaultConfig.language = Language::Luau;
    LintResult result = lint("local y, n = 1, 2\nlocal a = y\n- n\nprint(a)\n");
    CHECK(warningsWithCode(result, LintWarning::Code_AmbiguousContinuation).empty());
}

TEST_CASE_FIXTURE(Fixture, "UnflippedGuard")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    LintResult result = lint(R"(
local function f(xs, name, n)
    for _, x in xs do
        name == "" or continue
        print(name, x)
    end
    not n or return 1
    n ~= nil and return 2
    print(n)
    return n
end
local function g(name, n, cached)
    -- not reported: flipped the right way, the local isn't used after, it's reassigned first, or returned on purpose
    for _ = 1, 2 do
        name ~= "" or continue
        print(name)
    end
    n == nil or return 1
    n = 5
    not cached or return cached
    print(name, n, cached)
    return 0
end
return f, g
)");

    std::vector<LintWarning> warnings = warningsWithCode(result, LintWarning::Code_UnflippedGuard);
    REQUIRE_EQ(warnings.size(), 3);
    CHECK_EQ(
        warnings[0].text,
        "Did you mean 'name ~= \"\" or continue'? 'name' is always \"\" after this guard, but the code below uses it"
    );
    CHECK_EQ(warnings[0].location, Location(Position(3, 8), Position(3, 18)));
    CHECK_EQ(
        warnings[1].text,
        "Did you mean 'n or return 1'? 'n' is always nil or false after this guard, but the code below uses it"
    );
    // an `and` guard flips to `or`
    CHECK_EQ(
        warnings[2].text,
        "Did you mean 'n ~= nil or return 2'? 'n' is always nil after this guard, but the code below uses it"
    );
}

TEST_CASE_FIXTURE(Fixture, "UnflippedLeaveFirstGuard")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    LintResult result = lint(R"(
local function f(xs, name, n)
    for _, x in xs do
        continue if name ~= ""
        print(name, x)
    end
    return 1 if n
    return 2 if n ~= nil
    print(n)
    return n
end
local function g(name, n, cached)
    -- not reported: flipped the right way, the local isn't used after, it's reassigned first, or returned on purpose
    for _ = 1, 2 do
        continue if name == ""
        print(name)
    end
    return 1 if n ~= nil
    n = 5
    return cached if cached
    print(name, n, cached)
    return 0
end
return f, g
)");

    std::vector<LintWarning> warnings = warningsWithCode(result, LintWarning::Code_UnflippedGuard);
    REQUIRE_EQ(warnings.size(), 3);
    CHECK_EQ(
        warnings[0].text,
        "Did you mean 'continue if name == \"\"'? 'name' is always \"\" after this guard, but the code below uses it"
    );
    CHECK_EQ(warnings[0].location, Location(Position(3, 20), Position(3, 30)));
    CHECK_EQ(
        warnings[1].text,
        "Did you mean 'return 1 if not n'? 'n' is always nil or false after this guard, but the code below uses it"
    );
    CHECK_EQ(
        warnings[2].text,
        "Did you mean 'return 2 if n == nil'? 'n' is always nil after this guard, but the code below uses it"
    );
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a `case` name over a global was meant as a test.
// LocalShadow reports one the module assigns and BuiltinShadow a builtin, each instead of the usual message. With
// `const`, the name shadows on purpose and gets the usual message.
// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a builtin type's name without `is` is a parse error, which
// the lints about the name don't repeat
TEST_CASE_FIXTURE(BuiltinsFixture, "CaseBuiltinTypeWithoutIs")
{
    ScopedFastFlag matchExpressions{FFlag::DebugLuwuMatchExpressions, true};

    for (const char* pattern : {"string", "number", "none", "nil | boolean"})
    {
        CAPTURE(pattern);
        LintResult result = lint(std::string("local function f(v)\n    return match v\n        case ") + pattern + " then 1\n        else 2\nend\nreturn f\n");
        for (const LintWarning& warning : result.warnings)
            CHECK_EQ(warning.text, "");
        CHECK(result.errors.empty());
    }
}

TEST_CASE_FIXTURE(BuiltinsFixture, "CaseBindingShadows")
{
    ScopedFastFlag matchExpressions{FFlag::DebugLuwuMatchExpressions, true};

    LintResult result = lint(R"(
limit = 5
local function f(v)
    return match v
        case limit then 1
        case print then 2
        case fresh then fresh
end
return f, limit
)");

    std::vector<LintWarning> local = warningsWithCode(result, LintWarning::Code_LocalShadow);
    REQUIRE_EQ(local.size(), 1);
    CHECK_EQ(local[0].text, "Did you mean 'case is limit'? A name after 'case' binds the value, and 'limit' is already a global");

    std::vector<LintWarning> builtin = warningsWithCode(result, LintWarning::Code_BuiltinShadow);
    REQUIRE_EQ(builtin.size(), 1);
    CHECK_EQ(builtin[0].text, "Did you mean 'case is print'? A name after 'case' binds the value, and 'print' is a builtin");

    // the names meant as tests aren't also reported unused
    CHECK(warningsWithCode(result, LintWarning::Code_LocalUnused).empty());

    result = lint(R"(
local function f(v)
    local limit = 5
    print(limit)
    return match v
        case const limit then limit
end
return f
)");
    local = warningsWithCode(result, LintWarning::Code_LocalShadow);
    REQUIRE_EQ(local.size(), 1);
    CHECK_EQ(local[0].text.find("Did you mean"), std::string::npos);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): DuplicateCondition compares every condition of an `if`
// chain, `is` patterns and `match` expressions included
TEST_CASE_FIXTURE(BuiltinsFixture, "DuplicateConditionComparesPatternsAndMatch")
{
    ScopedFastFlag matchExpressions{FFlag::DebugLuwuMatchExpressions, true};

    LintResult result = lint(R"(
local function f(v: number | string)
    if v is number then
        return 1
    elseif v is string then
        return 2
    elseif match v case is "x" then true else false then
        return 3
    end
    return 0
end
return f
)");

    CHECK(warningsWithCode(result, LintWarning::Code_DuplicateCondition).empty());
}

TEST_CASE_FIXTURE(BuiltinsFixture, "NonePatternIgnoresLocals")
{
    ScopedFastFlag matchExpressions{FFlag::DebugLuwuMatchExpressions, true};

    LintResult result = lint(R"(
local none = "walrus"
local function f(v)
    return v is none, v is not none | nil
end
return f, none
)");

    std::vector<LintWarning> warnings = warningsWithCode(result, LintWarning::Code_LocalShadow);
    REQUIRE_EQ(warnings.size(), 2);
    CHECK_EQ(warnings[0].text, "'none' in a pattern always checks against the 'none' primitive, not the local declared at line 2");
    CHECK_EQ(warnings[0].location, Location(Position(3, 16), Position(3, 20)));
}

// The message of each NonExhaustive warning in `source`, checked with every flag the lint's syntax needs
static std::vector<LintWarning> nonExhaustiveWarnings(Fixture& fixture, const std::string& source)
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuauForceOldSolver, false},
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuAttributesEverywhere, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };
    return warningsWithCode(fixture.lint(source), LintWarning::Code_NonExhaustive);
}

static bool mentions(const LintWarning& warning, const std::string& text)
{
    return warning.text.find(text) != std::string::npos;
}

TEST_CASE_FIXTURE(BuiltinsFixture, "NonExhaustiveIfChains")
{
    std::vector<LintWarning> warnings = nonExhaustiveWarnings(*this, R"(
type Kind = "Join" | "Leave" | "Kick" | "Ban"
type Event = { kind: Kind, ready: boolean }
local function f(event: Event)
    if event.kind == "Join" then
        print(1)
    elseif "Leave" == event.kind or event.kind == "Kick" then
        print(2)
    end
    local label = if event.kind == "Join" and event.ready then 1 elseif event.kind == "Leave" then 2 elseif event.kind == "Ban" then 3 else 4
    if event.kind == "Join" then
        print(1)
    elseif event.kind == "Leave" then
        print(2)
    elseif event.kind == "Kick" then
        print(3)
    elseif event.kind == "Ban" then
        print(4)
    end
    return label
end
return f
)");

    REQUIRE_EQ(warnings.size(), 2);
    CHECK(mentions(warnings[0], "\"Ban\""));
    CHECK(mentions(warnings[0], "'event.kind'"));
    CHECK(!mentions(warnings[0], "\"Join\""));
    CHECK_EQ(warnings[0].location, Location(Position(4, 4), Position(4, 17)));
    // an arm with a second condition still names a member
    CHECK(mentions(warnings[1], "\"Kick\""));
    CHECK(!mentions(warnings[1], "\"Join\""));
    CHECK_EQ(warnings[1].location.begin, Position(9, 18));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "NonExhaustiveMatch")
{
    std::vector<LintWarning> warnings = nonExhaustiveWarnings(*this, R"(
class Cat(public name: string)
end
class Dog(public name: string)
end
class Fish(public name: string)
end
local function f(pet: Cat | Dog | Fish | nil, mode: "a" | "b" | "c", busy: boolean)
    match pet
    case is Cat then
        print(1)
    case is Dog when busy then
        print(2)
    end
    match pet
    case is nil then
        print(0)
    case is Cat | Dog then
        print(1)
    case is Fish then
        print(2)
    end
    return match mode
        case is "a" then 1
        when mode == "b" then 2
        else 3
end
return f
)");

    REQUIRE_EQ(warnings.size(), 2);
    CHECK(mentions(warnings[0], "'Fish'"));
    CHECK(!mentions(warnings[0], "Dog"));
    CHECK(!mentions(warnings[0], "nil"));
    CHECK_EQ(warnings[0].location, Location(Position(8, 4), Position(8, 13)));
    CHECK(mentions(warnings[1], "\"c\""));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "NonExhaustiveNamesOnlyTheFirstMissing")
{
    std::string type = "type Letter = \"z0\"";
    std::string chain = "    if letter == \"z0\" then\n        print(0)\n";
    for (int i = 1; i < 32; ++i)
    {
        std::string name = "\"z" + std::to_string(i) + "\"";
        type += " | " + name;
        if (i < 24)
            chain += "    elseif letter == " + name + " then\n        print(1)\n";
    }

    std::vector<LintWarning> warnings =
        nonExhaustiveWarnings(*this, type + "\nlocal function f(letter: Letter)\n" + chain + "    end\nend\nreturn f\n");
    REQUIRE_EQ(warnings.size(), 1);
    CHECK(mentions(warnings[0], "3 more"));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "NonExhaustiveSilent")
{
    std::vector<LintWarning> warnings = nonExhaustiveWarnings(*this, R"(
trait Named
    name: string
end
class Cat(public name: string) implements Named
end
class Dog(public name: string) implements Named
end
class Fish(public length: number)
end
class Rock(public weight: number)
end
type Kind = "a" | "b" | "c" | "d" | "e"
local function f(kind: Kind, other: Kind, pet: Cat | Dog | Fish | Rock, loose: string, ready: boolean, maybe: "a" | "b" | nil)
    -- different values
    if kind == "a" then
        print(1)
    elseif other == "b" then
        print(2)
    elseif kind == "c" then
        print(3)
    elseif kind == "d" then
        print(4)
    end
    -- an arm about something else
    if kind == "a" or kind == "b" then
        print(1)
    elseif ready then
        print(2)
    elseif kind == "c" or kind == "d" then
        print(3)
    end
    -- most members left out
    if kind == "a" then
        print(1)
    elseif kind == "b" then
        print(2)
    end
    -- a trait several members implement
    match pet
    case implements Named then
        print(1)
    case is Fish then
        print(2)
    end
    -- an arm for all but one member
    if kind ~= "a" then
        print(1)
    elseif kind == "b" then
        print(2)
    end
    -- any string
    if loose == "a" then
        print(1)
    elseif loose == "b" then
        print(2)
    end
    -- only nil is left out
    if maybe == "a" then
        print(1)
    elseif maybe == "b" then
        print(2)
    end
    -- one arm
    if kind == "a" or kind == "b" or kind == "c" or kind == "d" then
        print(1)
    end
end
return f
)");
    CHECK_EQ(warnings.size(), 0);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "NonExhaustiveOpenStringUnion")
{
    std::vector<LintWarning> warnings = nonExhaustiveWarnings(*this, R"(
return function(os: "Linux" | "Windows" | "Mac" | string, short: "Linux" | "Windows" | string)
    if short == "Linux" then
        print(1)
    elseif short == "Windows" then
        print(2)
    end
    if os == "Linux" then
        print(1)
    elseif os == "Windows" then
        print(2)
    end
end
)");
    REQUIRE_EQ(1, warnings.size());
    CHECK(mentions(warnings[0], "\"Mac\""));
    CHECK(!mentions(warnings[0], "string"));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "NonExhaustiveAttribute")
{
    std::vector<LintWarning> warnings = nonExhaustiveWarnings(*this, R"(
type Kind = "a" | "b" | "c"
local function f(kind: Kind)
    @nonexhaustive
    if kind == "a" then
        print(1)
    elseif kind == "b" then
        print(2)
    end
    @nonexhaustive
    match kind
    case is "a" then
        print(1)
    case is "b" then
        print(2)
    end
    @nonexhaustive
    local first = (if kind == "a" then 1 elseif kind == "b" then 2 else 3) :: number
    @nonexhaustive
    first = if kind == "a" then 1 elseif kind == "b" then 2 else 3
    print(@nonexhaustive if kind == "a" then 1 elseif kind == "b" then 2 else 3)
    print({
        @nonexhaustive
        label = if kind == "a" then 1 elseif kind == "b" then 2 else 3,
    })
    @nonexhaustive
    return match kind case is "a" then first case is "b" then 2 else 3
end
return f
)");
    CHECK_EQ(warnings.size(), 0);
}

// The source with the first fix of its one NonExhaustive warning applied
static std::string fixNonExhaustive(Fixture& fixture, const std::string& source)
{
    std::vector<LintWarning> warnings = nonExhaustiveWarnings(fixture, source);
    REQUIRE_EQ(warnings.size(), 1);
    REQUIRE_EQ(warnings[0].fixes.size(), 1);
    REQUIRE_EQ(warnings[0].fixes[0].edits.size(), 1);

    const auto& edit = warnings[0].fixes[0].edits[0];
    size_t offset = 0;
    for (unsigned line = 0; line < edit.range.begin.line; ++line)
        offset = source.find('\n', offset) + 1;
    offset += edit.range.begin.column;

    std::string result = source;
    result.insert(offset, edit.replacement);
    // What the fix adds covers every member
    CHECK_EQ(nonExhaustiveWarnings(fixture, result).size(), 0);
    return result;
}

TEST_CASE_FIXTURE(BuiltinsFixture, "NonExhaustiveFix")
{
    const std::string kind = "type Kind = \"a\" | \"b\" | \"c\"\n";

    CHECK_EQ(
        fixNonExhaustive(*this, kind + R"(local function f(kind: Kind)
    if kind == "a" then
        print(1)
    elseif kind == "b" then
        print(2)
    end
end
return f
)"),
        kind + R"(local function f(kind: Kind)
    if kind == "a" then
        print(1)
    elseif kind == "b" then
        print(2)
    elseif kind == "c" then
        error("TODO")
    end
end
return f
)"
    );

    CHECK_EQ(
        fixNonExhaustive(*this, kind + "local function f(kind: Kind)\n\treturn if kind == \"a\" then 1 elseif kind == \"b\" then 2 else 3\nend\nreturn f\n"),
        kind + "local function f(kind: Kind)\n\treturn if kind == \"a\" then 1 elseif kind == \"b\" then 2 elseif kind == \"c\" then error(\"TODO\") else 3\nend\n"
               "return f\n"
    );

    CHECK_EQ(
        fixNonExhaustive(*this, kind + "local function f(kind: Kind)\n\tif kind == \"a\" then\n\t\tprint(1)\n\telseif kind == \"b\" then\n\t\tprint(2)\n\telse\n"
                                       "\t\tprint(3)\n\tend\nend\nreturn f\n"),
        kind + "local function f(kind: Kind)\n\tif kind == \"a\" then\n\t\tprint(1)\n\telseif kind == \"b\" then\n\t\tprint(2)\n\telseif kind == \"c\" then\n"
               "\t\terror(\"TODO\")\n\telse\n\t\tprint(3)\n\tend\nend\nreturn f\n"
    );

    const std::string classes = "class Cat(public name: string)\nend\nclass Dog(public name: string)\nend\nclass Fish(public name: string)\nend\n";
    CHECK_EQ(
        fixNonExhaustive(*this, classes + R"(local function f(pet: Cat | Dog | Fish)
    return match pet
        case is Cat then 1
        case is Dog then 2
        else 3
end
return f
)"),
        classes + R"(local function f(pet: Cat | Dog | Fish)
    return match pet
        case is Cat then 1
        case is Dog then 2
        case is Fish then error("TODO")
        else 3
end
return f
)"
    );

    // new arms call `todo` where the code can name it
    const std::string todo = "local function todo(): never\n    error(1)\nend\n";
    CHECK_EQ(
        fixNonExhaustive(*this, kind + todo + "return function(kind: Kind)\n    return if kind == \"a\" then 1 elseif kind == \"b\" then 2 else 3\nend\n"),
        kind + todo + "return function(kind: Kind)\n    return if kind == \"a\" then 1 elseif kind == \"b\" then 2 elseif kind == \"c\" then todo() else 3\nend\n"
    );
}

// Luwu Enums (rfcs/nested-declarations.md): the members of an enum are its variants
TEST_CASE_FIXTURE(BuiltinsFixture, "NonExhaustiveEnums")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    const std::string shapes = R"(
enum Shape
    class Circle(radius: number) end
    class Square(side: number) end
    variant enum Polygon
        class Triangle end
        class Hexagon end
    end
end
class Dog(name: string) end
)";

    const std::string source = shapes + R"(local function f(shape: Shape, pet: Shape | Dog | string): number
    match shape
    case is Shape.Circle then
        return 1
    case is Shape.Square then
        return 2
    case is Shape.Polygon.Triangle then
        return 3
    end
    match shape
    case is Shape.Circle then
        return 1
    case is Shape.Square then
        return 2
    case implements Shape.Polygon then
        return 3
    end
    return match pet
        case implements Shape then 1
        case is Dog then 2
        else 3
end
return f
)";
    std::vector<LintWarning> warnings = nonExhaustiveWarnings(*this, source);
    REQUIRE_EQ(2, warnings.size());
    CHECK(mentions(warnings[0], "'Shape.Polygon.Hexagon'"));
    CHECK(!mentions(warnings[0], "Triangle"));
    CHECK(mentions(warnings[1], "'string'"));
    REQUIRE_EQ(1, warnings[0].fixes.size());
    REQUIRE_EQ(1, warnings[0].fixes[0].edits.size());
    CHECK(warnings[0].fixes[0].edits[0].replacement.find("case is Shape.Polygon.Hexagon then") != std::string::npos);

    warnings = nonExhaustiveWarnings(*this, R"(
enum Result<T>
    class Done(value: T) end
    class Waiting(on: string) end
    class Failed(why: string) end
end
return function(result: Result<number>)
    if result is Result.Done then
        print(1)
    elseif result is Result.Waiting then
        print(2)
    end
end
)");
    REQUIRE_EQ(1, warnings.size());
    CHECK(mentions(warnings[0], "'Result.Failed'"));
    CHECK(!mentions(warnings[0], "Done"));
}

// Luwu Tags (rfcs/tags.md)
TEST_CASE_FIXTURE(BuiltinsFixture, "NonExhaustiveTags")
{
    ScopedFastFlag tags{FFlag::DebugLuwuTags, true};

    std::vector<LintWarning> warnings = nonExhaustiveWarnings(*this, R"(
tag Wins(count: number)
tag Continue
tag Stop
return function(step: Wins | Continue | Stop)
    match step
    case is Wins then
        print(1)
    case is Continue then
        print(2)
    end
    if step == Continue then
        print(1)
    elseif step == Stop then
        print(2)
    end
end
)");
    REQUIRE_EQ(2, warnings.size());
    CHECK(mentions(warnings[0], "'Stop'"));
    CHECK(mentions(warnings[1], "'Wins'"));
    REQUIRE_EQ(1, warnings[0].fixes.size());
    REQUIRE_EQ(1, warnings[0].fixes[0].edits.size());
    CHECK(warnings[0].fixes[0].edits[0].replacement.find("case is Stop then") != std::string::npos);
}

// Luwu ok operators: `value ? case ...` gives back every ok member without an arm
TEST_CASE_FIXTURE(BuiltinsFixture, "NonExhaustiveSkipsOkMatches")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuOkOperators, true},
    };

    const std::string arms = R"( case is Missing then 1
        case is Denied then 2
        else 3
end
)";
    const std::string start = R"(
class Missing(name: string)
    private const __ok = false
end
class Denied(name: string)
    private const __ok = false
end
return function(value: number | Missing | Denied)
    return )";

    CHECK_EQ(1, nonExhaustiveWarnings(*this, start + "match value" + arms).size());
    CHECK_EQ(0, nonExhaustiveWarnings(*this, start + "value ?" + arms).size());
}

TEST_CASE_FIXTURE(BuiltinsFixture, "NonExhaustiveNoFixWithoutAName")
{
    // no code here can name `Fish`: it is out of scope
    std::vector<LintWarning> warnings = nonExhaustiveWarnings(*this, R"(
class Cat(public name: string)
end
class Dog(public name: string)
end
local function catch()
    class Fish(public name: string)
    end
    return Fish("a")
end
local function f(pet: Cat | Dog | typeof(catch()))
    match pet
    case is Cat then
        print(1)
    case is Dog then
        print(2)
    end
end
return f
)");
    REQUIRE_EQ(warnings.size(), 1);
    CHECK_EQ(warnings[0].fixes.size(), 0);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "IsComparison")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuClasses, true},
    };

    LintResult result = lint(R"(
class Point(public x: number)
end
local LIMIT = 10
local function f(x: unknown, path: string, expected_path: string, other_path: string)
    print(x is not "meow")
    print(path is expected_path)
    print(x is LIMIT)
    -- not reported: unions, nil, classes, types and case arms
    print(x is not "Meow" | "meow")
    print(path is expected_path | other_path)
    print(x is nil, x is Point, x is string)
    return match x
        case is "meow" then 1
        else 2
end
return f
)");

    std::vector<LintWarning> warnings = warningsWithCode(result, LintWarning::Code_IsComparison);
    REQUIRE_EQ(warnings.size(), 3);
    CHECK_EQ(warnings[0].text, "Did you mean 'x ~= \"meow\"'?");
    CHECK_EQ(warnings[0].location, Location(Position(5, 10), Position(5, 25)));
    CHECK_EQ(warnings[1].text, "Did you mean 'path == expected_path'?");
    CHECK_EQ(warnings[2].text, "Did you mean 'x == LIMIT'?");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "UnneededPlaceholder")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuClasses, true},
    };

    LintResult result = lint(R"(
class Cat(public name: string)
end
local function f(x: unknown)
    return match x
        case _ is Cat then 1
        case _ is string | number when x ~= 0 then 2
        -- not reported: a placeholder with no pattern after it, and a name that binds
        case _ when x == 3 then 3
        case n is boolean then n
        case _ then 4
end
local function g(x: unknown)
    match x
        case _ is nil then
            print("nothing")
    end
end
return f, g
)");

    std::vector<LintWarning> warnings = warningsWithCode(result, LintWarning::Code_UnneededPlaceholder);
    REQUIRE_EQ(warnings.size(), 3);
    CHECK_EQ(warnings[0].text, "This placeholder isn't needed here; you can write 'case is Cat'");
    CHECK_EQ(warnings[0].location, Location(Position(5, 13), Position(5, 14)));
    CHECK_EQ(warnings[1].text, "This placeholder isn't needed here; you can write 'case is string | number'");
    CHECK_EQ(warnings[2].text, "This placeholder isn't needed here; you can write 'case is nil'");
    CHECK_EQ(warnings[2].location, Location(Position(14, 13), Position(14, 14)));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "UnneededPlaceholderInPositions")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDestructuring, true},
    };

    LintResult result = lint(R"(
class Foo(public value: unknown, public other: unknown)
end
local function f(x: unknown)
    if x is Foo(_ is string, other) then
        print(other)
    end
    -- not reported: a field's `as _`, and placeholders with no test after them
    if x is Foo { value as _ is Foo(inner) } then
        print(inner)
    end
    if x is Foo(_, count is number) then
        print(count)
    end
    return match x
        case _ is Foo(_ is string) then 1
        else 2
end
local function g(x: unknown)
    return x is Foo(_ is number)
end
return f, g
)");

    std::vector<LintWarning> warnings = warningsWithCode(result, LintWarning::Code_UnneededPlaceholder);
    REQUIRE_EQ(warnings.size(), 4);
    CHECK_EQ(warnings[3].text, "This placeholder isn't needed here; you can write 'x is Foo(is number)'");
    CHECK_EQ(warnings[0].text, "This placeholder isn't needed here; you can write 'x is Foo(is string, other)'");
    CHECK_EQ(warnings[0].location, Location(Position(4, 16), Position(4, 17)));
    CHECK_EQ(warnings[1].text, "This placeholder isn't needed here; you can write 'case is Foo(is string)'");
    CHECK_EQ(warnings[1].location, Location(Position(15, 13), Position(15, 14)));
    CHECK_EQ(warnings[2].text, "This placeholder isn't needed here; you can write 'case is Foo(is string)'");
    CHECK_EQ(warnings[2].location, Location(Position(15, 22), Position(15, 23)));
}

TEST_CASE_FIXTURE(ClassesFixture, "ArmPositionRead")
{
    // the names of a class's positions come from its type
    ScopedFastFlag sffs[] = {
        {FFlag::LuauSolverV2, true},
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDestructuring, true},
    };

    LintResult result = lint(R"(
class Cat(public name: string, public age: number)
end
local function f(x: unknown)
    return match x
        case c is Cat then c.1
        else nil
end
local function g(x: unknown)
    match x
        case c is Cat when c.2 > 1 then
            print(c, c.1)
    end
end
local function h(x: unknown, name: string)
    -- not reported: no position read, positions bound in the pattern already, and a name the pattern would hide
    return match x
        case c is Cat when c.name ~= "" then c.age
        case c is Cat(n) then c.2
        case c is Cat then c.1 .. name
        else nil
end
return f, g, h
)");

    std::vector<LintWarning> warnings = warningsWithCode(result, LintWarning::Code_ArmPositionRead);
    REQUIRE_EQ(warnings.size(), 3);
    CHECK(warnings[0].hint);
    CHECK_EQ(warnings[0].text, "Bind this position in the pattern as 'name': 'case is Cat(name)'");
    CHECK_EQ(warnings[0].location, Location(Position(5, 27), Position(5, 30)));
    CHECK_EQ(warnings[1].text, "Bind this position in the pattern as 'age': 'case c is Cat(name, age)'");
    CHECK_EQ(warnings[2].text, "Bind this position in the pattern as 'name': 'case c is Cat(name, age)'");
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a name bound over another with `const` keeps the ordinary
// shadow warning for names from the same function
TEST_CASE_FIXTURE(Fixture, "PatternBindingsThatReuseANameShadowNormally")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuMatchExpressions, true},
    };

    LintResult result = lint(R"(
class Box(public value: unknown) end
const value = 5
const _value = 6
local function f(v: unknown)
    if v is Box {value} then
        print(value)
    end
    if v is Box(const _value) then
        print(v)
    end
    if v is Box(inner) then
        const function again(w: unknown)
            if w is Box(const inner) then
                print(inner)
            end
        end
        print(inner, again)
    end
    const count = 1
    if v is Box {value as const count} then
        print(count)
    end
    return count
end
return f, value, _value
)");

    std::vector<LintWarning> shadows = localShadows(result);
    REQUIRE_EQ(shadows.size(), 1);
    CHECK_EQ(shadows[0].location.begin.line, 20);
    CHECK_EQ(shadows[0].text.find("Did you mean"), std::string::npos);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a name an `is` pattern binds twice shadows its first
// binding
TEST_CASE_FIXTURE(Fixture, "a_name_bound_twice_in_an_is_pattern_shadows")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuMatchExpressions, true},
    };

    LintResult result = lint(R"(
class P(public a: number, public b: number) end
local function f(x: P)
    if x is P(a, a) then
        print(a)
    end
    if x is P {a, b as a} then
        print(a)
    end
    return match x
        case is P(c, c) then c
        else 0
end
return f
)");

    std::vector<LintWarning> shadows = warningsWithCode(result, LintWarning::Code_LocalShadow);
    REQUIRE_EQ(shadows.size(), 3);
    CHECK_EQ(shadows[0].text, "Variable 'a' shadows previous declaration at line 4");
    CHECK_EQ(shadows[1].text, "Variable 'a' shadows previous declaration at line 7");
    CHECK_EQ(shadows[2].text, "Variable 'c' shadows previous declaration at line 11");
}

// Luwu Traits (rfcs/classes/traits.md): a pattern a keyword spells reads better as the keyword, and the default as nothing
TEST_CASE_FIXTURE(Fixture, "PlacementKeyword")
{
    ScopedFastFlag sff[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    LintResult result = lint(R"(
trait Counter
    inherit(own & classes) count = 0
    inherit(own) hooks = 1
    inherit(objects) total = 0
    inherit(classes) made = 0
    inherit(own & classes & objects) function describe(self) end
end
class Cat
    inherit(classes & objects) kind = "cat"
end
return Counter, Cat
)");

    std::vector<LintWarning> warnings = warningsWithCode(result, LintWarning::Code_PlacementKeyword);
    REQUIRE_EQ(warnings.size(), 5);
    CHECK_EQ(warnings[0].text, "Write 'static' here: 'inherit(own & classes)' is the same placement");
    CHECK_EQ(warnings[0].location, Location(Position(2, 4), Position(2, 26)));
    CHECK_EQ(warnings[1].text, "Write 'own' here: 'inherit(own)' is the same placement");
    CHECK_EQ(warnings[2].text, "Remove 'inherit(objects)': a field has this placement without it");
    // `inherit(classes)` in a trait has no keyword
    CHECK_EQ(warnings[3].text, "Remove 'inherit(own & classes & objects)': a method has this placement without it");
    // in a class, `classes` is the class value
    CHECK_EQ(warnings[4].text, "Write 'shared' here: 'inherit(classes & objects)' is the same placement");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "TryTakesTheArmsOfTheMatchAroundIt")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    LintResult result = lint(R"(
local function f(): number
    return 1
end
local function g(mode: string)
    local a = match mode
        case is "one line" then try f()
        case is "taken" then 2
        else 3
    local b = match mode
        case is "own arms" then try f()
            case is Ok(n) then n
        case is "taken" then 2
        else 3
    match mode
    case is "statement" then
        a = try f()
    case is "taken" then
        a = 2
    end
    local c = try f()
        case is Ok(n) then try f()
        case is Err(_) then 2
        else 3
    return a, b, c
end
return g
)");

    std::vector<LintWarning> warnings = warningsWithCode(result, LintWarning::Code_MisleadingIndentation);
    REQUIRE_EQ(warnings.size(), 4);
    CHECK_EQ(warnings[0].location, Location(Position(7, 8), Position(7, 12)));
    CHECK(warnings[0].text.find("parentheses around the 'try' on line 7:") != std::string::npos);
    CHECK(warnings[0].text.find("the 'match' on line 6") != std::string::npos);
    // the parentheses go around the arms written for the `try` too
    CHECK_EQ(warnings[1].location, Location(Position(12, 8), Position(12, 12)));
    CHECK(warnings[1].text.find("'try' on line 11 and its own arms") != std::string::npos);
    CHECK_EQ(warnings[2].location, Location(Position(17, 4), Position(17, 8)));
    CHECK(warnings[2].text.find("the 'match' on line 15") != std::string::npos);
    CHECK_EQ(warnings[3].location, Location(Position(22, 8), Position(22, 12)));
    CHECK(warnings[3].text.find("the 'try' on line 21") != std::string::npos);
}

// A `when` lined up with the match's arms goes to the `try` before it, as a `case` does
TEST_CASE_FIXTURE(BuiltinsFixture, "TryTakesAWhenArmOfTheMatchAroundIt")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    LintResult result = lint(R"(
local function f(): number
    return 1
end
local function g(mode: string, ready: boolean)
    local a = match mode
        case is "taken" then try f()
        when ready then 2
        else 3
    local b = match mode
        case is "parentheses" then (try f())
        when ready then 2
        else 3
    local c = match mode
        case is "own arm" then try f()
            when ready then 2
        else 3
    return a, b, c
end
return g
)");

    std::vector<LintWarning> warnings = warningsWithCode(result, LintWarning::Code_MisleadingIndentation);
    REQUIRE_EQ(warnings.size(), 1);
    CHECK_EQ(warnings[0].location, Location(Position(7, 8), Position(7, 12)));
    CHECK(warnings[0].text.find("parentheses around the 'try' on line 7:") != std::string::npos);
    CHECK(warnings[0].text.find("the 'match' on line 6") != std::string::npos);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "TryWithItsOwnArmsInAMatchArm")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    std::string source = R"(
local function f(): number
    return 1
end
local function g(mode: string)
    local a = match mode
        case is "parentheses" then (try f())
        case is "both" then (try f()
            case is Ok(n) then n
            catch err then 0)
        case is "a call" then tostring(try f()
        case is Ok(n) then n
        catch err then 0)
        case is "the last arm" then
            try f()
            case is Ok(n) then n
            catch err then 0
        else 3
    match mode
    case is "statement" then
        a = (try f()
            case is Ok(n) then n
            catch err then 0)
    case is "own lines" then
        a = try f()
        case is Ok(n) then n
        catch err then 0
    end
    local b = match mode case is "a" then try f() case is Ok(n) then n catch err then 0 else 1
    return a, b
end
return g
)";
    // throws on a syntax error
    parse(source);
    LintResult result = lint(source);

    CHECK(warningsWithCode(result, LintWarning::Code_MisleadingIndentation).empty());
}

TEST_CASE_FIXTURE(BuiltinsFixture, "MatchTryField")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    LintResult result = lint(R"(
local function f(): number
    return 1
end
-- not reported: the whole result
local a = match (try f())
    case other then 1
local b = match (try f()).value
    case other then other
match (try f()).error
    case other then
        print(other)
end
return a, b
)");

    std::vector<LintWarning> fields = warningsWithCode(result, LintWarning::Code_MatchTryField);
    REQUIRE_EQ(fields.size(), 2);
    CHECK_EQ(fields[0].text, "Pattern match on this 'try' directly instead of accessing its value");
    CHECK_EQ(fields[0].location, Location(Position(7, 16), Position(7, 31)));
    CHECK_EQ(fields[1].text, "Pattern match on this 'try' directly instead of accessing its error");
}

// Luwu try expressions: an error variant's positions have the names its class gives them
TEST_CASE_FIXTURE(BuiltinsFixture, "ArmPositionReadOfAnErrorVariant")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuauSolverV2, true},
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

    LintResult result = lint(R"(
local function describe(problem: unknown)
    return match problem
        case err is Error.PermissionDenied then err.1
        else nil
end
return describe
)");

    std::vector<LintWarning> warnings = warningsWithCode(result, LintWarning::Code_ArmPositionRead);
    REQUIRE_EQ(warnings.size(), 1);
    CHECK_EQ(warnings[0].text, "Bind this position in the pattern as 'subject': 'case is Error.PermissionDenied(subject)'");
}

TEST_CASE_FIXTURE(Fixture, "UnflippedGuardInAnIf")
{
    LintResult result = lint(R"(
local function f(xs, name, n)
    for _, x in xs do
        if name ~= "" then
            continue
        end
        print(name, x)
    end
    if n then return 1 end
    print(n)
    return 0
end
local function g(xs, name, n)
    -- not reported: flipped the right way, or with more than a leave in the body
    for _ = 1, 2 do
        if name == "" then
            continue
        end
        print(name)
    end
    if not n then return 1 end
    if n ~= nil then
        print("set")
        return 2
    end
    print(xs, n)
    return 0
end
return f, g
)");

    std::vector<LintWarning> warnings = warningsWithCode(result, LintWarning::Code_UnflippedGuard);
    REQUIRE_EQ(warnings.size(), 2);
    // the fix flips the `if`'s condition
    CHECK_EQ(
        warnings[0].text,
        "Did you mean 'if name == \"\" then'? 'name' is always \"\" after this guard, but the code below uses it"
    );
    CHECK_EQ(warnings[0].location, Location(Position(3, 11), Position(3, 21)));
    CHECK_EQ(
        warnings[1].text,
        "Did you mean 'if not n then'? 'n' is always nil or false after this guard, but the code below uses it"
    );
}

TEST_CASE_FIXTURE(BuiltinsFixture, "OneLineGuardInALuauFileOnlySuggestsThreeLines")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    fileResolver.source["game/a"] = "--!lint OneLineGuard\nlocal function f(x)\n    if not x then return end\n    return x\nend\nreturn f\n";
    configResolver.configFiles["game/a"].language = Language::Luau;

    std::vector<LintWarning> warnings;
    for (const LintWarning& warning : lintModule("game/a").warnings)
        if (warning.code == LintWarning::Code_OneLineGuard)
            warnings.push_back(warning);

    REQUIRE_EQ(warnings.size(), 1);
    CHECK_EQ(
        warnings[0].text,
        "Move this 'return' to a separate line: at the end of this one it's easy to miss"
    );
}

// OneLineGuard is off until a module or config asks for it, and with it off nothing else reports a one-line guard
TEST_CASE_FIXTURE(BuiltinsFixture, "OneLineGuardIsOffUntilAskedFor")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    const std::string source = "local function f(t)\n    for _, v in t do\n        if not v then continue end\n        if v.done then "
                               "break end\n    end\n    if not t then return end\n    return t\nend\nreturn f\n";
    fileResolver.source["game/off"] = source;
    configResolver.configFiles["game/off"].language = Language::Luau;
    fileResolver.source["game/on"] = "--!lint OneLineGuard\n" + source;
    configResolver.configFiles["game/on"].language = Language::Luau;

    LintResult off = lintModule("game/off");
    CHECK(warningsWithCode(off, LintWarning::Code_OneLineGuard).empty());
    CHECK(warningsWithCode(off, LintWarning::Code_OneLineStatement).empty());
    CHECK_EQ(warningsWithCode(lintModule("game/on"), LintWarning::Code_OneLineGuard).size(), 3);
}

TEST_CASE_FIXTURE(Fixture, "InlineOrLeave")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    LintResult result = lint(R"(
local function f(x, path)
    local a = 1
    local b = 2
    local found = locate_the_thing_we_are_looking_for(path, x, "with a long argument") or return nil
    local c = 3
    local d = 4
    local short = x or return nil
    local e = 5
    local broken = locate_the_thing_we_are_looking_for(path, x, "with a long argument")
        or return nil
    local f = 6
    -- a long line whose exit starts early: what follows the exit is the long part
    path == "patch" or path == "unpatch" or return error(`arg should be patch or unpatch, got {path}`)
    local g = 7
    return a, b, c, d, e, f, g, found, short, broken
end
return f
)");

    std::vector<LintWarning> warnings = warningsWithCode(result, LintWarning::Code_InlineOrLeave);
    REQUIRE_EQ(warnings.size(), 1);
    CHECK_EQ(warnings[0].location.begin.line, 4);
    CHECK_EQ(
        warnings[0].text,
        "Move 'or return' to the next line, indented: it's easy to miss at the end of a line this long"
    );
}

TEST_CASE_FIXTURE(Fixture, "StyleGroupTurnsOffItsParts")
{
    // With do expressions on, a Luwu file's one-line guard is a LuaGuard instead
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, false};

    LintResult result = lint(R"(--!nolint Style
local t = {}
if t.a then print(1) end
local function f(x)
    if not x then return end
    return x
end
print(1) print(2)
return f
)");

    for (LintWarning::Code code : {LintWarning::Code_OneLineStatement, LintWarning::Code_OneLineGuard, LintWarning::Code_SameLineStatement})
        CHECK(warningsWithCode(result, code).empty());

    // and a part can be turned off alone
    LintResult part = lint(R"(--!nolint OneLineStatement
--!lint OneLineGuard
local t = {}
if t.a then print(1) end
local function f(x)
    if not x then return end
    return x
end
return f
)");

    CHECK(warningsWithCode(part, LintWarning::Code_OneLineStatement).empty());
    CHECK_EQ(warningsWithCode(part, LintWarning::Code_OneLineGuard).size(), 1);
}

// Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): reading a comprehension's `it` that hides a binding
// named `it` around it, and nothing for an `it` that isn't read or a loop variable that hides the comprehension's
TEST_CASE_FIXTURE(Fixture, "LocalShadowComprehensionTable")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuTableComprehensions, true},
        {FFlag::LuwuDoExpr, true},
    };

    LintResult result = lint(R"(
local it = { 1, 2 }
local copy = { for _, v in it give v }
local lengths = { for i = 1, 3 give #it + i }
local names = { for _, it in copy give it }
return copy, lengths, names
)");

    std::vector<LintWarning> warnings = warningsWithCode(result, LintWarning::Code_LocalShadow);
    REQUIRE_EQ(warnings.size(), 2);
    CHECK_EQ(warnings[0].text, "This table comprehension implicitly defines a const 'it' binding that shadows local 'it' on line 2");
    CHECK_EQ(warnings[0].location, Location{{3, 37}, {3, 39}});
    REQUIRE(warnings[0].noteLocation);
    CHECK_EQ(*warnings[0].noteLocation, Location{{3, 18}, {3, 21}});
    CHECK_EQ(warnings[1].text, "Variable 'it' shadows previous declaration at line 2");
    CHECK_EQ(warnings[1].location.begin.line, 4);
}

TEST_CASE_FIXTURE(Fixture, "MultiLineStatementSeesWhenChains")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuTableComprehensions, true},
    };

    // each `when`, binding keyword or loop guard below starts a line no further right than its statement
    LintResult result = lint(R"(
local function f(): number? return 1 end
local t = {}
if
const a = f()
then
end
if local b = f()
when b > 1 then
end
while local c = f()
when c > 1 do
    break
end
for _, v in t
when v do
end
local xs = { for _, v in t
when v give v }
if
    const d = f()
    when d > 1
then
end
return xs
)");

    std::vector<LintWarning> warnings = warningsWithCode(result, LintWarning::Code_MultiLineStatement);
    REQUIRE_EQ(warnings.size(), 5);
    CHECK_EQ(warnings[0].location.begin.line, 4);
    CHECK_EQ(warnings[1].location.begin.line, 8);
    CHECK_EQ(warnings[2].location.begin.line, 11);
    CHECK_EQ(warnings[3].location.begin.line, 15);
    CHECK_EQ(warnings[4].location.begin.line, 18);
}

TEST_CASE_FIXTURE(Fixture, "OrReturnComma")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    LintResult result = lint(R"(
local function f(x, a, b)
    local q, r = x or return a, b
    print(x or return a, b)
    local v, w = if a then b else return a, x
    local m, n = x or a and return b, x
    -- not reported: parenthesized either way, or the last value
    local s, t = (x or return a), b
    local u = x or (return a, b)
    local y = b, x or return a
    local o, p = x or (a and return b), x
    return q, r, s, t, u, v, w, y, m, n, o, p
end
return f
)");

    std::vector<LintWarning> warnings = warningsWithCode(result, LintWarning::Code_OrReturnComma);
    REQUIRE_EQ(warnings.size(), 4);
    CHECK_EQ(warnings[0].location, Location(Position(2, 32), Position(2, 33)));
    CHECK_EQ(warnings[0].text, "'b' is assigned to 'r', not part of 'or return'; to return both, write 'or (return a, b)'");
    CHECK_EQ(warnings[1].text, "'b' is the next argument, not part of 'or return'; to return both, write 'or (return a, b)'");
    CHECK_EQ(warnings[2].text, "'x' is assigned to 'w', not part of 'else return'; to return both, write 'else (return a, x)'");
    // the bare `return` belongs to the `and`
    CHECK_EQ(warnings[3].text, "'x' is assigned to 'n', not part of 'and return'; to return both, write 'and (return b, x)'");
}

TEST_CASE_FIXTURE(Fixture, "BindingSwallowsCondition")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDestructuring, true},
    };

    LintResult result = lint(R"(
local Admin = 1
local function perms(id) return 1 end
local function find(id) return { name = "a" } end
local t = {}

if
    const name = find(1)
    when const perms = perms(1)
    and perms == Admin
then
    print(name, perms)
end

if local x = find(1) and x.name then print(x) end
while local n = t.count and n > 0 do print(n) end
local v = if local ok = find(1) and not t.closed then ok else nil

-- not flagged: the `and` is the value, as in Lua's `a and a.b`
if local user = find(1) and find(2) then print(user) end
if local field = t.inner and t.inner.field then print(field) end
if local fallback = t.value or 0 then print(fallback) end
if local grouped = (find(1) and t.flag == 1) then print(grouped) end
if local .{name} = find(1) then print(name) end
)");

    std::vector<LintWarning> warnings = warningsWithCode(result, LintWarning::Code_BindingSwallowsCondition);
    REQUIRE_EQ(warnings.size(), 4);

    CHECK_EQ(warnings[0].location.begin.line, 9);
    CHECK_EQ(
        warnings[0].text,
        "Use 'when' instead of 'and' to test 'perms': this 'and' is part of the value, so it reads the outer 'perms'"
    );
    CHECK_EQ(warnings[1].location.begin.line, 14);
    CHECK_EQ(warnings[2].location.begin.line, 15);
    CHECK_EQ(
        warnings[3].text,
        "This 'and' makes 'ok' a boolean that is always true in the branch; use 'when' to add a condition"
    );
}

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md)
// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): an unfinished `do` typed above code that ends in `return` takes that code
// as its block; the first line indented like the code after the `do` is pointed out, with the `do` and the `return`
TEST_CASE_FIXTURE(Fixture, "MisleadingIndentation")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    LintResult result = lint(R"(
local function f(s: string)
    const prefix = do

    const splits = string.split(s, "/")
    print(splits)
    return {
        prefix = 1,
    }
end
local function g(s: string)
    const a = do
        print(s)
    give 1
    return a
end
return f, g
)");

    std::vector<LintWarning> found = warningsWithCode(result, LintWarning::Code_MisleadingIndentation);
    REQUIRE_EQ(found.size(), 3);
    CHECK_EQ(found[0].text, "The 'return' on line 7 ends the 'do' expression on line 3");
    CHECK_EQ(found[0].location, Location(Position(2, 19), Position(2, 21)));
    CHECK_EQ(found[1].text, "This line is in the 'do' expression on line 3, but is indented like the code after it");
    CHECK_EQ(found[1].location, Location(Position(4, 4), Position(4, 39)));
    CHECK_EQ(found[2].text, found[0].text);
    CHECK_EQ(found[2].location, Location(Position(6, 4), Position(6, 10)));
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a `do` in a match expression's `else do` is indented
// against the `else`, so its block one level in isn't outdented
TEST_CASE_FIXTURE(Fixture, "MisleadingIndentationOfADoInAMatchArm")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::DebugLuwuMatchExpressions, true},
    };

    LintResult result = lint(R"(
local function f(bytes: number)
    const formatted = match bytes
        when bytes < 1024 then
            `{bytes} bytes`
        else do
            const kibis = bytes / 1024
            give string.format("%.2f KiB", kibis)
    const outdented = match bytes
        when bytes < 1024 then
            `{bytes} bytes`
        else do
        const kibis = bytes / 1024
            give string.format("%.2f KiB", kibis)
    return formatted, outdented
end
return f
)");

    std::vector<LintWarning> found = warningsWithCode(result, LintWarning::Code_MisleadingIndentation);
    // only the second `do`, whose first line is at the `else`'s indent
    REQUIRE_EQ(found.size(), 3);
    for (const LintWarning& warning : found)
        CHECK(warning.location.begin.line >= 11);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a match statement's arms line up at or past the
// `match`, each block is indented past its arm, and its `end`s line up with what they close. Indented arms close with an
// `end` at their indent and another at the `match`'s; arms at the `match`'s column need only the one.
TEST_CASE_FIXTURE(Fixture, "MisleadingIndentationInMatchStatements")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::DebugLuwuMatchExpressions, true},
    };

    LintResult result = lint(R"(
local function f(v: number)
    match v
        case is 1 then
            print("one")
    end
    match v
        case is 1 then
            print("one")
        end
    match v
        case is 1 then
            print("one")
        end
    end
    match v
    case is 1 then
        print("one")
    end
        match v
    case is 1 then
        print("one")
    else
        print("other")
        end
    match v
    case is 1 then
    print("one")
      case is 2 then
        print("two")
    end
    match v
    case is 1 then
        print("one")
      end
end
return f
)");

    std::vector<LintWarning> found = warningsWithCode(result, LintWarning::Code_MisleadingIndentation);
    std::map<std::pair<unsigned int, unsigned int>, std::string> byStart;
    for (const LintWarning& warning : found)
        byStart[{warning.location.begin.line, warning.location.begin.column}] = warning.text;

    // the two layouts that balance (lines 11-15 and 16-19) have no warnings
    REQUIRE_EQ(found.size(), 7);
    CHECK(byStart[{4, 8}].find("Consider putting an extra 'end' under here") != std::string::npos);
    CHECK(byStart[{9, 8}].find("closes the 'match' on line 7; add another 'end'") != std::string::npos);
    CHECK(byStart[{20, 4}].find("This 'case' is left of the 'match' on line 20") != std::string::npos);
    CHECK(byStart[{22, 4}].find("This 'else' is left of the 'match' on line 20") != std::string::npos);
    CHECK(byStart[{27, 4}].find("This line is in the 'case' on line 27") != std::string::npos);
    CHECK(byStart[{28, 6}].find("isn't lined up with the first arm") != std::string::npos);
    CHECK(byStart[{34, 6}].find("line it up with the 'match'") != std::string::npos);
}

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): a `do` body is indented one level past the line the `do` is on. A table
// comprehension's `when` clauses, at the `for`'s indent or one level in, don't change that for `give do`.
// Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): a comprehension's clauses are parts of the statement around it, so
// a nested `for` and its `when` aligned with the first `for` aren't a statement spanning lines; a clause at the statement's own indent is
TEST_CASE_FIXTURE(Fixture, "MultiLineStatementComprehensionClauses")
{
    ScopedFastFlag comprehensions{FFlag::LuwuTableComprehensions, true};

    LintResult result = lint(R"(
local grid = { { 1, 0 }, { 0, 3 } }
local filled = {
    for _, row in grid
    for _, cell in row
    when cell ~= 0
    give cell
}
local nested = {
    for _, row in grid
        for _, cell in row
            when cell ~= 0
    give cell
}
local bad = {
for _, row in grid
    give row
}
return filled, nested, bad
)");

    std::vector<LintWarning> found = warningsWithCode(result, LintWarning::Code_MultiLineStatement);
    REQUIRE_EQ(found.size(), 1);
    CHECK_EQ(found[0].location.begin, Position(15, 0));
}

TEST_CASE_FIXTURE(Fixture, "MisleadingIndentationGiveDoInComprehensions")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};
    ScopedFastFlag comprehensions{FFlag::LuwuTableComprehensions, true};

    LintResult result = lint(R"(
local lines = { "a", "", "b" }
local nested = {
    for _, line in lines
        when line ~= ""
    give do
        local key = string.upper(line)
        give key
}
local flat = {
    for _, line in lines
    when line ~= ""
    give do
        local key = string.upper(line)
        give key
}
local outdented = {
    for _, line in lines
    give do
    local key = string.upper(line)
        give key
}
local short = {
    for _, line in lines do
        local key = string.upper(line)
        give key
}
local shortOutdented = {
    for _, line in lines do
    local key = string.upper(line)
        give key
}
return nested, flat, outdented, short, shortOutdented
)");

    // `for ... do` is short for `give do`, so its block is indented against the `for` line: `short` is fine
    std::vector<LintWarning> found = warningsWithCode(result, LintWarning::Code_MisleadingIndentation);
    REQUIRE_EQ(found.size(), 6);
    CHECK_EQ(found[4].text, "This line is in the 'do' expression on line 29, but is indented like the code after it");
    CHECK_EQ(found[4].location.begin, Position(29, 4));
    CHECK_EQ(found[1].text, "This line is in the 'do' expression on line 19, but is indented like the code after it");
    CHECK_EQ(found[1].location.begin, Position(19, 4));
}

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): a statement that always runs a returning `do` ends the code path, and a
// condition that can only be true after one returns guards a branch that never runs
TEST_CASE_FIXTURE(Fixture, "UnreachableCodeAfterReturningDoExpressions")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    LintResult result = lint(R"(
local function f(s: string)
    if s == "a" and (do return "a") then
        print("never")
    end
    print(do return "b")
    print("never either")
end
local function g(s: string)
    if s == "a" or (do return "a") then
        print("runs when s is 'a'")
    end
    print(s and do return "b")
    print("runs when s is falsy")
end
return f, g
)");

    std::vector<LintWarning> found = warningsWithCode(result, LintWarning::Code_UnreachableCode);
    REQUIRE_EQ(found.size(), 2);
    CHECK_EQ(found[0].text, "Unreachable code (the 'do' in this condition always returns)");
    CHECK_EQ(found[0].location.begin.line, 3);
    CHECK_EQ(found[1].text, "Unreachable code (previous statement always returns)");
    CHECK_EQ(found[1].location.begin.line, 6);
}

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): `x and continue or break` leaves through one side or the other, and
// the reason merges them like an `if`'s branches
TEST_CASE_FIXTURE(Fixture, "UnreachableCodeAfterAndLeaveOrLeave")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    LintResult result = lint(R"(
local function f(t: { boolean })
    for _, ok in t do
        ok and continue or break
        print("never")
    end
    for _, ok in t do
        ok and break or break
        print("never either")
    end
    for _, ok in t do
        ok and continue
        print("runs when ok is falsy")
    end
end
return f
)");

    std::vector<LintWarning> found = warningsWithCode(result, LintWarning::Code_UnreachableCode);
    REQUIRE_EQ(found.size(), 2);
    CHECK_EQ(found[0].text, "Unreachable code (previous statement always continues)");
    CHECK_EQ(found[0].location.begin.line, 4);
    CHECK_EQ(found[1].text, "Unreachable code (previous statement always breaks)");
    CHECK_EQ(found[1].location.begin.line, 8);
}

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): a one-line `do` expression holds several statements on its line by
// design; a later line of a longer one is checked as usual
TEST_CASE_FIXTURE(Fixture, "SameLineStatementInDoExpressions")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    LintResult result = lint(R"(
local function f(s: any)
    local ok = if typeof(s) ~= "string" then (do s = tostring(s) give true) else true
    local v = do
        print(s) print(ok)
        give 1
    return v
end
return f
)");

    std::vector<LintWarning> found = warningsWithCode(result, LintWarning::Code_SameLineStatement);
    REQUIRE_EQ(found.size(), 1);
    CHECK_EQ(found[0].location.begin.line, 4);
}

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): `x = x or return nil` assigns `x` to itself; the guard alone does the
// same narrowing
TEST_CASE_FIXTURE(Fixture, "SelfAssignmentOfAGuard")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    LintResult result = lint(R"(
local function f(comments: string?, t: { x: number? })
    comments = comments or return nil
    for _ = 1, 2 do
        comments = comments or continue
    end
    local other = comments or return nil
    comments = other or return nil
    t.x = t.x or return nil
    return comments, other
end
return f
)");

    std::vector<LintWarning> found = warningsWithCode(result, LintWarning::Code_SelfAssignment);
    // the field too: the fixture is strict, where SelfAssignment reports fields
    REQUIRE_EQ(found.size(), 3);
    CHECK_EQ(found[0].text, "Replace this with 'comments or return nil'");
    CHECK_EQ(found[0].location, Location(Position(2, 4), Position(2, 37)));
    CHECK_EQ(found[1].text, "Replace this with 'comments or continue'");
    CHECK_EQ(found[2].text, "Replace this with 't.x or return nil'");
}

// Luwu If Local (rfcs/control-flow/if-local.md): a condition binding a name to itself tests nothing a plain condition doesn't
TEST_CASE_FIXTURE(Fixture, "SelfAssignmentInConditionBindings")
{
    ScopedFastFlag ifLocal{FFlag::LuwuIfLocal, true};

    LintResult result = lint(R"(
local function f(s: string?, n: number?)
    if const s = s then
        print(s)
    end
    if n when local n = n then
        print(n)
    end
    while local s = s do
        print(s)
        break
    end
    if local s: string = s then
        print(s)
    end
    local v = if const n = n then n else 0
    return v
end
return f
)");

    std::vector<LintWarning> found = warningsWithCode(result, LintWarning::Code_SelfAssignment);
    REQUIRE_EQ(found.size(), 4);
    CHECK_EQ(found[0].text, "Binding 's' to itself does nothing; test it directly with 'if s'");
    CHECK_EQ(found[0].location, Location(Position(2, 13), Position(2, 18)));
    CHECK_EQ(found[1].text, "Binding 'n' to itself does nothing; test it directly with 'when n'");
    CHECK_EQ(found[2].text, "Binding 's' to itself does nothing; test it directly with 'while s'");
    CHECK_EQ(found[3].text, "Binding 'n' to itself does nothing; test it directly with 'if n'");
}

TEST_CASE_FIXTURE(Fixture, "ReturnOnNextLine")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    LintResult result = lint(R"(
local function maybe() return nil end
local function f()
    local a = maybe() or do return
        maybe()
    local b = maybe() or return
        maybe()
    local c = maybe() or return (
        maybe()
    )
    local d = maybe() or do return maybe()
    return
        maybe()
end
return f
)");

    std::vector<LintWarning> found = warningsWithCode(result, LintWarning::Code_ReturnOnNextLine);
    REQUIRE_EQ(found.size(), 2);
    CHECK_EQ(found[0].location.begin.line, 4);
    CHECK_EQ(
        found[0].text,
        "This is the value 'return' returns, since it starts on the line after it; if 'return' should have no value, write '(do return)'"
    );
    CHECK_EQ(found[1].location.begin.line, 6);
    CHECK_EQ(
        found[1].text,
        "This is the value 'return' returns, since it starts on the line after it; if 'return' should have no value, write '(return)'"
    );

    // a statement that starts mid-line in a do expression is measured against the statement around it
    CHECK(warningsWithCode(result, LintWarning::Code_MultiLineStatement).empty());
}

// Luwu: bindings named after contextual keywords or standard globals
TEST_CASE_FIXTURE(BuiltinsFixture, "KeywordShadowAndBuiltinShadow")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDestructuring, true},
    };

    LintResult result = lint(R"(
local continue = 1
local function class() end
function implements() end
declare = 5
for _, type in {} do end
local function f(typeof, ok) return typeof, ok end
local print = print
if local table = {} then end
local .{string} = { string = "s" }
local export = 1
local function g(const) return const end

-- not bindings: fields, keys, members, type names
local t = { continue = 1, type = 2 }
t.class = 3
local p = 1
type declare_ = number
return t, f, print, p, export, g
)");

    std::vector<LintWarning> keyword = warningsWithCode(result, LintWarning::Code_KeywordShadow);
    REQUIRE_EQ(keyword.size(), 6);
    CHECK_EQ(
        keyword[0].text,
        "'continue' is a keyword used for skipping an iteration of a loop and should not be used as an identifier; naming bindings 'continue' will "
        "become a hard error in the future"
    );
    CHECK_EQ(
        keyword[1].text,
        "'class' is a keyword used for declaring classes and should not be used as an identifier; naming bindings 'class' will become a hard "
        "error in the future"
    );
    CHECK_EQ(keyword[1].location.begin.line, 2);
    CHECK_EQ(keyword[2].location.begin.line, 3);
    CHECK_EQ(keyword[3].location.begin.line, 4);
    CHECK_EQ(
        keyword[4].text,
        "'export' is a keyword used for exporting values and types from a module and should not be used as an identifier; naming bindings "
        "'export' will become a hard error in the future"
    );
    CHECK_EQ(
        keyword[5].text,
        "'const' is a keyword used for declaring bindings that can't be reassigned and should not be used as an identifier; naming bindings "
        "'const' will become a hard error in the future"
    );

    std::vector<LintWarning> builtin = warningsWithCode(result, LintWarning::Code_BuiltinShadow);
    REQUIRE_EQ(builtin.size(), 5);
    CHECK_EQ(builtin[0].text, "'type' hides the builtin 'type' here");
    CHECK_EQ(builtin[1].text, "'typeof' hides the builtin 'typeof' here");
    CHECK_EQ(builtin[2].text, "'print' hides the builtin 'print' here");
    CHECK_EQ(builtin[3].text, "'table' hides the builtin 'table' here");
    CHECK_EQ(builtin[4].text, "'string' hides the builtin 'string' here");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "BuiltinShadowByADeclaration")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    LintResult result = lint(R"(
class math
end
trait string
end
return math
)");

    std::vector<LintWarning> found = warningsWithCode(result, LintWarning::Code_BuiltinShadow);
    REQUIRE(2 == found.size());
    CHECK_EQ(found[0].text, "'math' hides the builtin 'math' here");
    CHECK_EQ(found[1].location.begin.line, 3);
}

// `collectgarbage` is the command line tool's global and not the language's
TEST_CASE_FIXTURE(BuiltinsFixture, "BuiltinShadowLeavesOutEmbedderGlobals")
{
    LintResult result = lint("local collectgarbage = 1\nlocal gcinfo = 2\nreturn collectgarbage + gcinfo\n");
    std::vector<LintWarning> found = warningsWithCode(result, LintWarning::Code_BuiltinShadow);
    REQUIRE_EQ(found.size(), 1);
    CHECK_EQ(found[0].text, "'gcinfo' hides the builtin 'gcinfo' here");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "BuiltinShadowOfNoneIsOnlyForLuwuFiles")
{
    const char* source = "local none = 1\nreturn none\n";
    CHECK_EQ(warningsWithCode(lint(source), LintWarning::Code_BuiltinShadow).size(), 1);

    configResolver.defaultConfig.language = Language::Luau;
    CHECK(warningsWithCode(lint(source), LintWarning::Code_BuiltinShadow).empty());
}

TEST_CASE_FIXTURE(Fixture, "OrContinue")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    // A module that never uses `continue` as a name gets the shorthand, so there is nothing to warn about
    LintResult shorthand = lint(R"(
local function maybe() return nil end
for i = 1, 3 do
    local x = maybe() or continue
    print(x)
end
)");
    CHECK(warningsWithCode(shorthand, LintWarning::Code_OrContinue).empty());

    // This one reads `continue` elsewhere, so `x or continue` keeps reading the variable: in a loop, that is probably a
    // mistake, and outside one `or do continue` isn't a fix
    LintResult result = lint(R"(
local function maybe() return nil end
print(continue)
for i = 1, 3 do
    local x = maybe() or continue
    print(x)
end
local y = maybe() or continue
)");

    std::vector<LintWarning> found = warningsWithCode(result, LintWarning::Code_OrContinue);
    REQUIRE_EQ(found.size(), 1);
    CHECK_EQ(found[0].location.begin.line, 4);
    CHECK_EQ(
        found[0].text,
        "'continue' here reads a global variable named 'continue', since this module uses that name; to continue the loop, write 'or do continue'"
    );
}

TEST_CASE_FIXTURE(Fixture, "UnreachableCodeAfterGive")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    LintResult result = lint(R"(
local function maybe() return nil end
local v = do
    if maybe() then give 1 else give 2 end
    give 3
local w = do
    error("nope")
    give 1
print(v, w)
)");

    // `w`'s `do` always raises, so the `print` after it never runs
    std::vector<LintWarning> found = warningsWithCode(result, LintWarning::Code_UnreachableCode);
    REQUIRE_EQ(found.size(), 2);
    CHECK_EQ(found[0].location.begin.line, 4);
    CHECK(found[0].text.find("Move the 'else' branch's statements") != std::string::npos);
    CHECK_EQ(found[1].location.begin.line, 8);
    CHECK_EQ(found[1].text, "Unreachable code (previous statement always errors)");
}

// A statement written only to end a `do` expression's block, after one that always leaves, gets the rewrite that drops it
TEST_CASE_FIXTURE(Fixture, "UnreachableCodeEndingADoExpressionSaysHowToDropIt")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    LintResult result = lint(R"(
local function maybe() return nil end
local a = do
    if maybe() then
        give 1
    elseif maybe() then
        give 2
    else
        give 3
    end
    give 4
local b = do
    do
        give 1
    end
    give 2
local c = do
    if maybe() then
        give 1
    else
        give 2
    end
    print("dead")
    give 3
print(a, b, c)
)");

    std::vector<LintWarning> found = warningsWithCode(result, LintWarning::Code_UnreachableCode);
    REQUIRE_EQ(found.size(), 3);
    CHECK_EQ(found[0].location.begin.line, 10);
    CHECK(found[0].text.find("Move the 'else' branch's statements after its 'end'") != std::string::npos);
    CHECK_EQ(found[1].location.begin.line, 15);
    CHECK(found[1].text.find("Remove the 'do' and 'end'") != std::string::npos);
    // not the block's last statement, so no rewrite
    CHECK_EQ(found[2].location.begin.line, 22);
    CHECK_EQ(found[2].text, "Unreachable code (previous statement always gives)");
}

TEST_CASE_FIXTURE(Fixture, "DuplicateConditionsExpr")
{
    LintResult result = lint(R"(
local correct, opaque = ...

if correct({a = 1, b = 2 * (-2), c = opaque.path['with']("calls", `string {opaque}`)}) then
elseif correct({a = 1, b = 2 * (-2), c = opaque.path['with']("calls", `string {opaque}`)}) then
elseif correct({a = 1, b = 2 * (-2), c = opaque.path['with']("calls", false)}) then
end
)");

    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Condition has already been checked on line 4");
    CHECK_EQ(result.warnings[0].location.begin.line + 1, 5);
}

TEST_CASE_FIXTURE(Fixture, "DuplicateLocal")
{
    LintResult result = lint(R"(--!nolint FinalFunction
function foo(a1, a2, a3, a1)
end

local _, _, _ = ... -- ok!
local a1, a2, a1 = ... -- not ok

local moo = {}
function moo:bar(self)
end

return foo, moo, a1, a2
)");

    REQUIRE(4 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Function parameter 'a1' already defined on column 14");
    CHECK_EQ(result.warnings[1].text, "Variable 'a1' is never used; prefix with '_' to silence");
    CHECK_EQ(result.warnings[2].text, "Variable 'a1' already defined on column 7");
    CHECK_EQ(result.warnings[3].text, "Function parameter 'self' already defined implicitly");
}

TEST_CASE_FIXTURE(Fixture, "MisleadingAndOr")
{
    // Luwu: LuaAndOr reports every line here too; LuaAndOrReportsEveryAndOr covers it
    LintResult result = lint(R"(--!nolint LuaAndOr
_ = math.random() < 0.5 and true or 42
_ = math.random() < 0.5 and false or 42 -- misleading
_ = math.random() < 0.5 and nil or 42 -- misleading
_ = math.random() < 0.5 and 0 or 42
_ = (math.random() < 0.5 and false) or 42 -- currently ignored
)");

    REQUIRE(2 == result.warnings.size());
    // Luwu: shorter messages
    CHECK_EQ(result.warnings[0].text, "this 'a and b or c' always evaluates to 'c' because 'b' is false, use 'if a then b else c' instead");
    CHECK_EQ(result.warnings[1].text, "this 'a and b or c' always evaluates to 'c' because 'b' is nil, use 'if a then b else c' instead");
}

TEST_CASE_FIXTURE(Fixture, "WrongComment")
{
    ScopedFastFlag allowTrust{FFlag::DebugLuwuCompilerTrustsTypeAnnotations, true};

    LintResult result = lint(R"(
--!strict
--!struct
--!nolintGlobal
--!nolint Global
--!nolint KnownGlobal
--!nolint UnknownGlobal
--! no more lint
--!strict here
--!native on
--!trust
--!trust me
do end
--!nolint
)");

    REQUIRE(8 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Unknown comment directive 'struct'; did you mean 'strict'?");
    CHECK_EQ(result.warnings[1].text, "Unknown comment directive 'nolintGlobal'");
    CHECK_EQ(result.warnings[2].text, "nolint directive refers to unknown lint rule 'Global'");
    CHECK_EQ(result.warnings[3].text, "nolint directive refers to unknown lint rule 'KnownGlobal'; did you mean 'UnknownGlobal'?");
    CHECK_EQ(result.warnings[4].text, "Comment directive with the type checking mode has extra symbols at the end of the line");
    CHECK_EQ(result.warnings[5].text, "native directive has extra symbols at the end of the line");
    // `--!trust` on its own is a known directive and warns about nothing
    CHECK_EQ(result.warnings[6].text, "trust directive has extra symbols at the end of the line");
    CHECK_EQ(result.warnings[7].text, "Comment directive is ignored because it is placed after the first non-comment token");
}

// Luwu: `source` after the first fix of its warning number `index`, or nullopt when that warning has no fix
static std::optional<std::string> applyLintFix(const std::string& source, const LintResult& result, size_t index = 0)
{
    REQUIRE(index < result.warnings.size());
    const LintWarning& warning = result.warnings[index];
    if (warning.fixes.empty())
        return std::nullopt;

    // the edits are in source order, so the last one goes first and the others keep their place
    std::string fixed = source;
    const std::vector<LintWarning::Edit>& edits = warning.fixes[0].edits;
    for (auto edit = edits.rbegin(); edit != edits.rend(); ++edit)
    {
        const size_t begin = offsetInSource(source, edit->range.begin);
        const size_t end = offsetInSource(source, edit->range.end);
        fixed.replace(begin, end - begin, edit->replacement);
    }
    return fixed;
}

TEST_CASE_FIXTURE(Fixture, "placement_keyword_fixes")
{
    ScopedFastFlag sff[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    auto fixed = [&](const std::string& source)
    {
        return applyLintFix(source, lint(source));
    };
    CHECK_EQ(fixed("trait Counter\n    inherit(objects) total = 0\nend\nreturn Counter\n"), "trait Counter\n    total = 0\nend\nreturn Counter\n");
    CHECK_EQ(fixed("trait Counter\n    inherit(own) hooks = 1\nend\nreturn Counter\n"), "trait Counter\n    own hooks = 1\nend\nreturn Counter\n");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "lint_fixes_write_the_suggested_name")
{
    auto fixed = [this](const std::string& source)
    {
        return applyLintFix(source, lint(source));
    };

    CHECK(fixed("--!strcit\n") == "--!strict\n");
    CHECK(fixed("--!nolint KnownGlobal\n") == "--!nolint UnknownGlobal\n");
    CHECK(fixed("@[deprecated {use = 'new'}]\nlocal function old() end\nold()") == "@[deprecated {use = 'new'}]\nlocal function old() end\nnew()");

    addGlobalBinding(getFrontend().globals, "Wait", Binding{getBuiltins()->anyType, {}, true, "task.wait", "@test/global/Wait"});
    CHECK(fixed("Wait(5)") == "task.wait(5)");

    TableType* ttv = getMutable<TableType>(getGlobalBinding(getFrontend().globals, "table"));
    REQUIRE(ttv);
    ttv->props["getn"].deprecated = true;
    ttv->props["getn"].deprecatedSuggestion = "#";
    ttv->props["foreach"].deprecated = true;
    ttv->props["foreach"].deprecatedSuggestion = "find";
    CHECK(fixed("table.foreach({}, print)") == "table.find({}, print)");

    // '#' is an operator and not a name, so it can't stand in for the call's name
    CHECK(fixed("print(table.getn({}))") == std::nullopt);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "luwu_string_function_fixes_call_the_unicode_function")
{
    ScopedFastFlag unicodeText{FFlag::DebugLuwuUnicodeText, true};

    auto checkFix = [this](const std::string& call, const std::string& expected)
    {
        const std::string before = "local s, t = 'a', 'b'\nprint(t, ";
        const std::string source = before + call + ")";
        LintResult result = lint(source);
        REQUIRE_EQ(result.warnings.size(), 1);

        const std::string fixed = before + expected + ")";
        CHECK_EQ(applyLintFix(source, result).value_or("no fix"), fixed);
        CHECK(lint(fixed).warnings.empty());
    };

    checkFix("s:lower()", "s:lowercase()");
    checkFix("string.upper(s)", "string.uppercase(s)");
    checkFix("s:lower() == t:lower()", "s:casefold() == t:casefold()");
    checkFix("string.reverse(s)", "utf8.reverse(s)");
    checkFix("s:reverse()", "utf8.reverse(s)");
}

TEST_CASE_FIXTURE(Fixture, "TrustDirectiveWithoutTheFlag")
{
    // The flag only permits `--!trust`, so without it the directive does nothing, and says so.
    ScopedFastFlag disallowTrust{FFlag::DebugLuwuCompilerTrustsTypeAnnotations, false};

    LintResult result = lint(R"(
--!trust
do end
)");

    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "trust directive has no effect because DebugLuwuCompilerTrustsTypeAnnotations is disabled");
}

TEST_CASE_FIXTURE(Fixture, "WrongCommentMuteSelf")
{
    LintResult result = lint(R"(
--!nolint
--!nolint All
--!struct
)");

    // Luwu: `--!nolint All` too, since a bare `--!nolint` leaves BareNolint on
    REQUIRE(0 == result.warnings.size()); // --!nolint disables WrongComment lint :)
}

TEST_CASE_FIXTURE(Fixture, "DuplicateConditionsIfStatAndExpr")
{
    LintResult result = lint(R"(
if if 1 then 2 else 3 then
elseif if 1 then 2 else 3 then
elseif if 0 then 5 else 4 then
end
)");

    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Condition has already been checked on line 2");
}

TEST_CASE_FIXTURE(Fixture, "WrongCommentOptimize")
{
    LintResult result = lint(R"(
--!optimize
--!optimize me
--!optimize 100500
--!optimize 2
)");

    REQUIRE(3 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "optimize directive requires an optimization level");
    CHECK_EQ(result.warnings[1].text, "optimize directive uses unknown optimization level 'me', 0..2 expected");
    CHECK_EQ(result.warnings[2].text, "optimize directive uses unknown optimization level '100500', 0..2 expected");

    result = lint("--!optimize   ");
    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "optimize directive requires an optimization level");
}

TEST_CASE_FIXTURE(Fixture, "TestStringInterpolation")
{
    LintResult result = lint(R"(
        --!nocheck
        local _ = `unknown {foo}`
    )");

    REQUIRE(1 == result.warnings.size());
}

TEST_CASE_FIXTURE(Fixture, "IntegerParsing")
{
    LintResult result = lint(R"(
local _ = 0b10000000000000000000000000000000000000000000000000000000000000000
local _ = 0x10000000000000000
)");

    REQUIRE(2 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Binary number literal exceeded available precision and was truncated to 2^64");
    CHECK_EQ(result.warnings[1].text, "Hexadecimal number literal exceeded available precision and was truncated to 2^64");
}

// Luwu Octal Literals (rfcs/octal-literals.md)
TEST_CASE_FIXTURE(Fixture, "IntegerParsingOctal")
{
    ScopedFastFlag sff{FFlag::LuwuOctalLiterals, true};

    LintResult result = lint(R"(
local _ = 0o2000000000000000000000
local _ = 0o400000000000000001
)");

    REQUIRE(2 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Octal number literal exceeded available precision and was truncated to 2^64");
    CHECK_EQ(result.warnings[0].location.begin.line, 1);
    CHECK_EQ(result.warnings[1].text, "Number literal exceeded available precision and was truncated to closest representable number");
    CHECK_EQ(result.warnings[1].location.begin.line, 2);
}

TEST_CASE_FIXTURE(Fixture, "IntegerParsingDecimalImprecise")
{
    LintResult result = lint(R"(
local _ = 10000000000000000000000000000000000000000000000000000000000000000
local _ = 10000000000000001
local _ = -10000000000000001

-- 10^16 = 2^16 * 5^16, 5^16 only requires 38 bits
local _ = 10000000000000000
local _ = -10000000000000000

-- smallest possible number that is parsed imprecisely
local _ = 9007199254740993
local _ = -9007199254740993

-- note that numbers before and after parse precisely (number after is even => 1 more mantissa bit)
local _ = 9007199254740992
local _ = 9007199254740994

-- large powers of two should work as well (this is 2^63)
local _ = -9223372036854775808
)");

    REQUIRE(5 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Number literal exceeded available precision and was truncated to closest representable number");
    CHECK_EQ(result.warnings[0].location.begin.line, 1);
    CHECK_EQ(result.warnings[1].text, "Number literal exceeded available precision and was truncated to closest representable number");
    CHECK_EQ(result.warnings[1].location.begin.line, 2);
    CHECK_EQ(result.warnings[2].text, "Number literal exceeded available precision and was truncated to closest representable number");
    CHECK_EQ(result.warnings[2].location.begin.line, 3);
    CHECK_EQ(result.warnings[3].text, "Number literal exceeded available precision and was truncated to closest representable number");
    CHECK_EQ(result.warnings[3].location.begin.line, 10);
    CHECK_EQ(result.warnings[4].text, "Number literal exceeded available precision and was truncated to closest representable number");
    CHECK_EQ(result.warnings[4].location.begin.line, 11);
}

TEST_CASE_FIXTURE(Fixture, "IntegerParsingHexImprecise")
{
    LintResult result = lint(R"(
local _ = 0x1234567812345678

-- smallest possible number that is parsed imprecisely
local _ = 0x20000000000001

-- note that numbers before and after parse precisely (number after is even => 1 more mantissa bit)
local _ = 0x20000000000000
local _ = 0x20000000000002

-- large powers of two should work as well (this is 2^63)
local _ = 0x80000000000000
)");

    REQUIRE(2 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "Number literal exceeded available precision and was truncated to closest representable number");
    CHECK_EQ(result.warnings[0].location.begin.line, 1);
    CHECK_EQ(result.warnings[1].text, "Number literal exceeded available precision and was truncated to closest representable number");
    CHECK_EQ(result.warnings[1].location.begin.line, 4);
}

LUAU_FASTFLAG(LuwuComparisonChaining)

TEST_CASE_FIXTURE(Fixture, "ComparisonPrecedence")
{
    // `a <= b <= 0` is a comparison chain with LuwuComparisonChaining; see ComparisonPrecedenceChains
    ScopedFastFlag sff{FFlag::LuwuComparisonChaining, false};

    LintResult result = lint(R"(
local a, b = ...

local _ = not a == b
local _ = not a ~= b
local _ = not a <= b
local _ = a <= b == 0
local _ = a <= b <= 0

local _ = not a == not b -- weird but ok

-- silence tests for all of the above
local _ = not (a == b)
local _ = (not a) == b
local _ = not (a ~= b)
local _ = (not a) ~= b
local _ = not (a <= b)
local _ = (not a) <= b
local _ = (a <= b) == 0
local _ = a <= (b == 0)
)");

    REQUIRE(5 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "not X == Y is equivalent to (not X) == Y; consider using X ~= Y, or add parentheses to silence");
    CHECK_EQ(result.warnings[1].text, "not X ~= Y is equivalent to (not X) ~= Y; consider using X == Y, or add parentheses to silence");
    CHECK_EQ(result.warnings[2].text, "not X <= Y is equivalent to (not X) <= Y; add parentheses to silence");
    CHECK_EQ(result.warnings[3].text, "X <= Y == Z is equivalent to (X <= Y) == Z; add parentheses to silence");
    CHECK_EQ(result.warnings[4].text, "X <= Y <= Z is equivalent to (X <= Y) <= Z; did you mean X <= Y and Y <= Z?");
}

TEST_CASE_FIXTURE(Fixture, "ComparisonPrecedenceChains")
{
    ScopedFastFlag sff{FFlag::LuwuComparisonChaining, true};

    LintResult result = lint(R"(
local a, b = ...

local _ = a <= b <= 0 -- a chain, so it means what it says
local _ = not a < b < 0

-- silence tests for all of the above
local _ = (not a) < b < 0
local _ = not (a < b < 0)
local _ = not a < not b < 0
)");

    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "not X < Y is equivalent to (not X) < Y; add parentheses to silence");
    CHECK_EQ(result.warnings[0].location, Location{{4, 10}, {4, 19}});
}

TEST_CASE_FIXTURE(Fixture, "RedundantNativeAttribute")
{
    LintResult result = lint(R"(
--!native

@native
local function f(a)
    @native
    local function g(b)
        return (a + b)
    end
    return g
end

f(3)(4)
)");

    REQUIRE(2 == result.warnings.size());

    CHECK_EQ(result.warnings[0].text, "native attribute on a function is redundant in a native module; consider removing it");
    CHECK_EQ(result.warnings[0].location, Location(Position(3, 0), Position(3, 7)));

    CHECK_EQ(result.warnings[1].text, "native attribute on a function is redundant in a native module; consider removing it");
    CHECK_EQ(result.warnings[1].location, Location(Position(5, 4), Position(5, 11)));
}

TEST_CASE_FIXTURE(Fixture, "type_instantiation_lints")
{
    LintResult result = lint(R"(
local function a<b>(cool: b)
    print(cool)
end

a<<"hi">>("hi")
)");

    REQUIRE(0 == result.warnings.size());
}

TEST_CASE_FIXTURE(Fixture, "destructured_loop_bindings_lint_like_the_names_they_bind")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    // The fields are written in the loop's header, not as statements of its body, so only the unused one warns
    LintResult result = lint(R"(
local people = {}
for _, .{name, unused} in people do
    print(name)
end
)");

    REQUIRE_EQ(result.warnings.size(), 1);
    CHECK_EQ(result.warnings[0].code, LintWarning::Code_LocalUnused);
    CHECK_EQ(result.warnings[0].text, "Variable 'unused' is never used; prefix with '_' to silence");
}

TEST_CASE_FIXTURE(Fixture, "destructuring_lints_like_the_names_it_binds")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    // The declaration desugars to several statements on one line, and each unnamed pattern has a hidden local
    // of the same name; neither is visible in the source, so neither warns. An unused destructured name does.
    LintResult result = lint(R"(
local function f(t)
    local .{a, unused} = t
    local .{b} = t; print(a, b)
end
f({})
)");

    REQUIRE_EQ(result.warnings.size(), 1);
    CHECK_EQ(result.warnings[0].code, LintWarning::Code_LocalUnused);
    CHECK_EQ(result.warnings[0].text, "Variable 'unused' is never used; prefix with '_' to silence");
}

TEST_CASE_FIXTURE(Fixture, "glob_destructuring_has_no_unused_local")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    LintResult result = lint(R"(
local function f(t)
    local .{ * } = t
    for _, .{ inner as .{ * } } in t do
    end
end
f({})
)");

    CHECK_EQ(result.warnings.size(), 0);
}

// Luwu Destructuring (rfcs/destructuring.md): a name a pattern binds twice shadows its first binding
TEST_CASE_FIXTURE(Fixture, "a_name_bound_twice_in_a_pattern_shadows")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    LintResult result = lint(R"(
local function f(t, list)
    local .{a, a} = t
    local .(b, b) = t
    for _, .{c, c} in list do
        print(c)
    end
    return a, b
end
f({}, {})
)");

    std::vector<LintWarning> shadows;
    for (const LintWarning& warning : result.warnings)
    {
        if (warning.code == LintWarning::Code_LocalShadow)
            shadows.push_back(warning);
    }

    REQUIRE_EQ(shadows.size(), 3);
    CHECK_EQ(shadows[0].text, "Variable 'a' shadows previous declaration at line 3");
    CHECK_EQ(shadows[1].text, "Variable 'b' shadows previous declaration at line 4");
    CHECK_EQ(shadows[2].text, "Variable 'c' shadows previous declaration at line 5");
}

// A local holding a class read from a module also binds the class's type, so a type naming it uses it
TEST_CASE_FIXTURE(Fixture, "locals_read_from_a_field_are_used_by_types_naming_them")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    LintResult result = lint(R"(
local animals = { Cat = 1, Dog = 2 }
local Cat = animals.Cat
local .{Dog, unused} = animals
local function f(c: Cat, d: Dog)
    return c, d
end
return f
)");

    REQUIRE_EQ(result.warnings.size(), 1);
    CHECK_EQ(result.warnings[0].text, "Variable 'unused' is never used; prefix with '_' to silence");
}

// `m.Age` uses a `const m = hub.t`, and `type .{X} = other.t` uses `other`
TEST_CASE_FIXTURE(Fixture, "module_locals_are_used_by_types_reading_them")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    LintResult result = lint(R"(
local hub = require("./hub")
local other = require("./other")
local m = hub.t
type .{X} = other.t
local function f(a: m.Age, x: X)
    return a, x
end
return f
)");

    CHECK_EQ(result.warnings.size(), 0);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "NilNoneComparison")
{
    ScopedFastFlag nonePrimitive{FFlag::LuwuNonePrimitive, true};

    LintResult result = lint(R"(
local function getNumber(x: string | number): number | none
    if type(x) == "number" then
        return x
    end
    return none
end

local function find(t: { string }, s: string): number?
    return table.find(t, s)
end

local x = getNumber("4")
if x ~= nil then end
if nil == x then end
if x ~= none then end -- ok
if x then end -- ok

local i = find({}, "a")
while i ~= none do end

local t = { value = getNumber(1) }
local _hasValue = t.value ~= nil

local flag: boolean | none = none
if flag ~= nil then end

local both: number | nil | none = nil
if both ~= nil then end -- ok: can be either
if both ~= none then end -- ok

local neither = 5
if neither ~= nil then end -- ok: a different mistake, not this one

local function _untyped(u) -- ok: unknown
    return u ~= nil
end
local a = nil :: any -- an untyped value
if a ~= none then end -- ok
)");

    REQUIRE_EQ(5, result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "'x' can be 'None' but never 'nil', so this is always true; did you mean 'x ~= None' or 'if x then'?");
    CHECK_EQ(result.warnings[0].location, Location(Position(13, 3), Position(13, 11)));
    CHECK_EQ(result.warnings[1].text, "'x' can be 'None' but never 'nil', so this is always false; did you mean 'x == None' or 'if not x then'?");
    CHECK_EQ(result.warnings[2].text, "'i' can be 'nil' but never 'None', so this is always true; did you mean 'i ~= nil' or 'while i do'?");
    // Not a condition: `t.value` on its own isn't a boolean.
    CHECK_EQ(result.warnings[3].text, "'t.value' can be 'None' but never 'nil', so this is always true; did you mean 't.value ~= None'?");
    // `if flag then` would also skip `false`.
    CHECK_EQ(result.warnings[4].text, "'flag' can be 'None' but never 'nil', so this is always true; did you mean 'flag ~= None'?");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "NilNoneComparisonNeedsTheNonePrimitive")
{
    ScopedFastFlag nonePrimitive{FFlag::LuwuNonePrimitive, false};

    // Without the `none` runtime there is nothing to mix up with `nil`, so the lint doesn't run.
    LintResult result = lint(R"(
local x: number | none = none
if x ~= nil then end
)");

    for (const LintWarning& w : result.warnings)
        CHECK(w.code != LintWarning::Code_NilNoneComparison);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "VarargCastIgnoresCallsThatReturnOneValue")
{
    // A cast on a call only truncates when the call can return more than one value; these are
    // ordinary idioms that lose nothing.
    LintResult result = lint(R"(
local function one(): number return 1 end
local function pair(): (number, number) return 1, 2 end
local function many(...: number): ...number return ... end

local function ok(x: any)
    print(tostring(x) :: string)
    local t = { tostring(x) :: string, one() :: any }
    print(t)
    return require(x) :: any
end

local function bad()
    print(pair() :: number)
    print(many(1, 2) :: number)
end

return ok, bad
)");

    std::vector<LintWarning> warnings;
    for (const LintWarning& w : result.warnings)
    {
        if (w.code == LintWarning::Code_VarargCast)
            warnings.push_back(w);
    }

    REQUIRE_EQ(2, warnings.size());
    CHECK(warnings[0].text.find("'pair()'") != std::string::npos);
    CHECK_EQ(warnings[0].location.begin.line, 13);
    CHECK(warnings[1].text.find("'many()'") != std::string::npos);
    CHECK_EQ(warnings[1].location.begin.line, 14);
}

TEST_CASE_FIXTURE(Fixture, "VarargCast")
{
    LintResult result = lint(R"(
local function count(...: number) return select("#", ...) end
local function pair(): (number, number) return 1, 2 end
local lib = { pair = pair }

local function f(...: string | number)
    count(... :: number)
    count(1, pair() :: number)
    local t = { ... :: number }
    local a, b = lib.pair() :: number
    count(... :: any :: number)
    return ... :: number
end

local function ok(...: string | number)
    count((... :: number)) -- ok: parenthesized
    count(... :: number, 1) -- ok: not last, one value either way
    local x = ... :: number -- ok: one name
    local t = { (... :: number), n = ... :: number } -- ok
    count(((...)) :: number) -- ok: the parentheses truncated it already
    return count(...)
end

return f, ok
)");

    // `local a, b = ...` also reports UnbalancedAssignment; only VarargCast is under test here.
    std::vector<LintWarning> warnings;
    for (const LintWarning& w : result.warnings)
    {
        if (w.code == LintWarning::Code_VarargCast)
            warnings.push_back(w);
    }

    REQUIRE_EQ(6, warnings.size());
    CHECK_EQ(
        warnings[0].text,
        "This type cast silently truncates '...' to its first value at runtime; use a helper function to convert these values to '...number', "
        "or wrap this in parentheses to silence"
    );
    CHECK_EQ(warnings[0].location, Location(Position(6, 10), Position(6, 23)));
    CHECK_EQ(
        warnings[1].text,
        "This type cast silently truncates 'pair()' to its first result at runtime; use a helper function to convert these results to "
        "'...number', or wrap this in parentheses to silence"
    );
    CHECK_EQ(warnings[2].location.begin.line, 8);
    CHECK(warnings[3].text.find("'lib.pair()'") != std::string::npos);
    CHECK(warnings[4].text.find("'...'") != std::string::npos);
    CHECK_EQ(warnings[5].location.begin.line, 11);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "declared_globals_are_known")
{
    ScopedFastFlag sffs[] = {{FFlag::LuauSolverV2, true}, {FFlag::LuwuDeclareStatements, true}};

    // UnknownGlobal only runs in nocheck files
    LintResult result = lint(R"(
--!nocheck
print(early)
local function f()
    print(counter)
end
f()
declare early: number
declare counter: number
)");

    REQUIRE(0 == result.warnings.size());
}

// A declared global the file writes is checked like an undeclared one. A global the file only reads comes from the
// environment, even when one function is all that reads it.
TEST_CASE_FIXTURE(BuiltinsFixture, "declared_globals_written_in_one_function_can_be_locals")
{
    // Final bindings make some of these lines errors
    ScopedFastFlag noFinalBindings{FFlag::DebugLuwuFinalBindings, false};
    ScopedFastFlag sffs[] = {{FFlag::LuauSolverV2, true}, {FFlag::LuwuDeclareStatements, true}};

    LintResult result = lint(R"(
declare counter: number
declare total: number
declare version: string

function bump()
    counter = 1
    return counter
end

local function reset()
    total = 0
end

local function show()
    print(version)
end

return bump, reset, show
)");

    REQUIRE_EQ(result.warnings.size(), 2);
    CHECK_EQ(result.warnings[0].code, LintWarning::Code_GlobalUsedAsLocal);
    CHECK_EQ(result.warnings[1].code, LintWarning::Code_GlobalUsedAsLocal);
    std::vector<std::string> texts = {result.warnings[0].text, result.warnings[1].text};
    std::sort(texts.begin(), texts.end());
    CHECK_EQ(
        texts[0],
        "Global 'counter' is only used in the enclosing function 'bump'; consider changing it to local and removing its 'declare'"
    );
    CHECK_EQ(
        texts[1],
        "Global 'total' is only used in the enclosing function 'reset'; consider changing it to local and removing its 'declare'"
    );
}

TEST_CASE_FIXTURE(Fixture, "DeclareMismatch")
{
    ScopedFastFlag sffs[] = {{FFlag::LuauSolverV2, true}, {FFlag::LuwuDeclareStatements, true}};

    loadDefinition(R"(
        export type Path = { path: string }
        declare script: Path
        declare version: string
        declare function exit(code: number): never
    )");

    // The same declaration as the loaded definitions, spelled with or without the alias, is silent
    LintResult same = lint(R"(
declare script: Path
declare version: string
declare function exit(code: number): never
)");
    CHECK(0 == same.warnings.size());

    LintResult different = lint(R"(
declare version: number
declare function exit(code: string): never
declare unrelated: number
)");
    REQUIRE(2 == different.warnings.size());
    CHECK_EQ(different.warnings[0].code, LintWarning::Code_DeclareMismatch);
    CHECK_EQ(
        different.warnings[0].text,
        "'version' is declared here as 'number', but the loaded definitions declare it as 'string'; add '--!nolint "
        "DeclareMismatch' if this is intended"
    );
    CHECK_EQ(different.warnings[0].location.begin.line, 1);
    CHECK_EQ(different.warnings[1].code, LintWarning::Code_DeclareMismatch);
    CHECK_EQ(different.warnings[1].location.begin.line, 2);

    LintResult silenced = lint(R"(
--!nolint DeclareMismatch
declare version: number
)");
    CHECK(0 == silenced.warnings.size());
}

TEST_CASE_FIXTURE(Fixture, "DeclareMismatchOnTypes")
{
    ScopedFastFlag sffs[] = {{FFlag::LuauSolverV2, true}, {FFlag::LuwuDeclareStatements, true}};

    loadDefinition(R"(
        declare extern type Path with
            raw: string
            function join(self, other: string): Path
        end
    )");

    // The same declaration, with or without `with`, is silent
    LintResult same = lint(R"(
export declare extern type Path
    raw: string
    function join(self, other: string): Path
end
)");
    CHECK(0 == same.warnings.size());

    LintResult different = lint(R"(
declare extern type Path
    raw: number
    function join(self, other: string): Path
end
)");
    REQUIRE(1 == different.warnings.size());
    CHECK_EQ(different.warnings[0].code, LintWarning::Code_DeclareMismatch);
    CHECK_EQ(
        different.warnings[0].text,
        "Type 'Path' is declared here differently from the loaded definitions; add '--!nolint DeclareMismatch' if this is intended"
    );
}

TEST_CASE_FIXTURE(Fixture, "DeclareMismatchIgnoresUntypedDeclarations")
{
    ScopedFastFlag sffs[] = {{FFlag::LuauSolverV2, true}, {FFlag::LuwuDeclareStatements, true}};

    loadDefinition(R"(
        declare version: string
    )");

    // `declare version` takes the environment's type, so there is nothing to disagree about
    LintResult result = lint(R"(
declare version
return version
)");
    CHECK(0 == result.warnings.size());
}

static std::vector<LintWarning> optimizationHints(const LintResult& result)
{
    std::vector<LintWarning> hints;
    for (const LintWarning& warning : result.warnings)
    {
        // Luwu: the hints OptimizationHint's own pass reports, each under its own part
        bool ownHint = warning.code == LintWarning::Code_MethodsNotInlined || warning.code == LintWarning::Code_FloorDivision ||
                       warning.code == LintWarning::Code_FenvDeoptimization || warning.code == LintWarning::Code_OptimizationHint;
        if (ownHint)
            hints.push_back(warning);
    }
    return hints;
}

TEST_CASE_FIXTURE(Fixture, "OptimizationHintSuggestsIsinstanceForNilCheckedClassObjects")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    LintResult result = lint(R"(
class Cat(name: string)
    function meow(self): string
        return self.name
    end
end

local function a(cat: Cat?, other: Cat | none)
    if cat then
        print(cat:meow())
    elseif other ~= none then
        print(other.name)
    end
end

-- already proven, no use in the body, only a closure uses it, a non-optional annotation, not a class
local function quiet(cat: Cat?, plain: Cat, s: string?)
    if class.isinstance(cat, Cat) then print(cat:meow()) end
    if cat then print("has a cat") end
    if cat then print(function() return cat:meow() end) end
    if plain then print(plain:meow()) end
    if s then print(s:upper()) end
end

return a, quiet
)");

    std::vector<LintWarning> hints = optimizationHints(result);
    REQUIRE(2 == hints.size());
    CHECK_EQ(hints[0].code, LintWarning::Code_MethodsNotInlined);
    CHECK_EQ(8, hints[0].location.begin.line);
    CHECK_EQ(
        hints[0].text,
        "Checking 'cat' for nil doesn't prove to the compiler that it's a 'Cat', since type annotations are only trusted under '--!trust'; use "
        "'if class.isinstance(cat, Cat) then' so 'Cat' methods can be inlined here"
    );
    CHECK_EQ(10, hints[1].location.begin.line);
}

TEST_CASE_FIXTURE(Fixture, "OptimizationHintIsSilentInTrustedFiles")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    const char* source = R"(--!trust
class Cat(name: string) end

local function a(cat: Cat?)
    if cat then
        print(cat.name)
    end
end

return a
)";

    {
        // the directive does nothing while the embedder doesn't allow it, so the hint still applies
        ScopedFastFlag disallowTrust{FFlag::DebugLuwuCompilerTrustsTypeAnnotations, false};
        CHECK(1 == optimizationHints(lint(source)).size());
    }

    ScopedFastFlag allowTrust{FFlag::DebugLuwuCompilerTrustsTypeAnnotations, true};
    CHECK(optimizationHints(lint(source)).empty());
}

TEST_CASE_FIXTURE(Fixture, "OptimizationHintAssertAndFieldMethodCalls")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    LintResult result = lint(R"(
class Vec2(x: number, y: number)
    function add(self, o: Vec2): Vec2
        return Vec2(self.x + o.x, self.y + o.y)
    end
end

class Body(pos: Vec2, vel: Vec2)
    function sum(self): Vec2
        local moved = self.pos:add(self.vel)
        return moved:add(self.pos:add(moved))
    end

    function step(self)
        self.pos = self.pos:add(self.vel)
        self.pos = self.pos:add(self.vel)
    end
end

local function guard(v: Vec2?)
    assert(v)
    return v:add(v)
end

local function quietGuard(v: Vec2?)
    assert(v)
    return "no use after it"
end

return guard, quietGuard
)");

    // `step` assigns `self.pos` between its calls, so binding it to a local once would change what it does
    std::vector<LintWarning> hints = optimizationHints(result);
    REQUIRE(2 == hints.size());
    CHECK_EQ(9, hints[0].location.begin.line);
    CHECK_EQ(
        hints[0].text,
        "'self.pos' has 2 method calls here, but a field can't be proven to be a 'Vec2' in place, so none of them can be inlined; check it "
        "once in a local: 'local pos = self.pos' and 'assert(class.isinstance(pos, Vec2))'"
    );
    CHECK_EQ(20, hints[1].location.begin.line);
    CHECK_EQ(
        hints[1].text,
        "Asserting 'v' isn't nil doesn't prove to the compiler that it's a 'Vec2', since type annotations are only trusted under '--!trust'; "
        "use 'assert(class.isinstance(v, Vec2))' so 'Vec2' methods can be inlined after it"
    );
}

TEST_CASE_FIXTURE(BuiltinsFixture, "OptimizationHintParenthesizesACallTheCompilerCantKeepToOneValue")
{
    ScopedFastFlag classes{FFlag::LuwuClasses, true};

    const std::string source = R"(
local helpers = { half = function(n: number): number return n / 2 end }

-- the compiler can't resolve `helpers.half`, so it can't tell `half` gives one value
local function half(n: number): number
    return helpers.half(n)
end

local function double(n: number): number
    return n * 2
end

local function pair(n: number): (number, number)
    return n, n
end

class Size
    function of(n: number): number
        return half(n)
    end

    function grow(self, n: number): number
        return Size.of(n)
    end

    function twice(self, n: number): number
        return self:grow(n)
    end
end

local function f(n: number)
    print(half(n))
    local t = { half(n) }
    if n > 1 then
        return double(n), (half(n)), tostring(n)
    end
    if n > 2 then
        return pair(n)
    end
    return half(n)
end

return f
)";

    std::vector<LintWarning> hints = optimizationHints(lint("--!optimize 2\n" + source));
    // `half`, and everything that returns its value, can't be kept to one value by the compiler. `double`, `pair` and
    // `tostring` get no hint.
    REQUIRE(6 == hints.size());
    // they're hints about calls that don't inline, which MethodsNotInlined turns off on its own
    for (const LintWarning& hint : hints)
        CHECK_EQ(hint.code, LintWarning::Code_MethodsNotInlined);
    CHECK_EQ(hints[0].location.begin.line, 19);
    CHECK_EQ(hints[1].location.begin.line, 23);
    CHECK(hints[1].text.find("'return (Size.of(...))'") != std::string::npos);
    CHECK_EQ(hints[2].location.begin.line, 27);
    CHECK(hints[2].text.find("'return (self:grow(...))'") != std::string::npos);
    CHECK_EQ(hints[3].location.begin.line, 32);
    CHECK(hints[3].text.find("Wrap this argument in parentheses") != std::string::npos);
    CHECK(hints[3].text.find("Help (argument not inlined):") != std::string::npos);
    CHECK_EQ(hints[4].location.begin.line, 33);
    CHECK(hints[4].text.find("'(half(...))'") != std::string::npos);
    CHECK_EQ(hints[5].location.begin.line, 40);

    // without `--!optimize 2` or `--!native` nothing is inlined, so there's nothing to hint
    CHECK(optimizationHints(lint(source)).empty());
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a `match` whose arms all return leaves the function the
// way an `if` with an `else` does. One whose last arm calls `error` runs off its end as far as the compiler can tell.
TEST_CASE_FIXTURE(BuiltinsFixture, "OptimizationHintFollowsMatchArmsThatLeave")
{
    ScopedFastFlag matchExpressions{FFlag::DebugLuwuMatchExpressions, true};

    const std::string source = R"(
local function sign(n: number): number
    match n
        case is 0 then
            return 0
        else
            return 1
    end
end

local function checked(n: number): number
    match n
        case is 0 then
            return 0
        case other then
            error("bad")
    end
end

local function f(n: number)
    if n > 1 then
        return sign(n)
    end
    return checked(n)
end

return f
)";

    std::vector<LintWarning> hints = optimizationHints(lint("--!optimize 2\n" + source));
    REQUIRE(1 == hints.size());
    CHECK(hints[0].text.find("checked") != std::string::npos);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "OptimizationHintOnlyWhereParenthesesLetTheCallInline")
{
    const std::string source = R"(
-- runs off its end after `error`, so the compiler can't tell it returns one value
local function checked(n: number): number
    if n >= 0 then
        return n
    end
    error("negative")
end

local function count_down(n: number): number
    if n <= 0 then
        return 0
    end
    return count_down(n - 1)
end

local function big(n: number): number
    local total = 0
    total += n * 1
    total += n * 2
    total += n * 3
    total += n * 4
    total += n * 5
    total += n * 6
    total += n * 7
    total += n * 8
    total += n * 9
    total += n * 10
    total += n * 11
    total += n * 12
    total += n * 13
    total += n * 14
    total += n * 15
    total += n * 16
    total += n * 17
    total += n * 18
    total += n * 19
    total += n * 20
    total += n * 21
    total += n * 22
    total += n * 23
    total += n * 24
    total += n * 25
    total += n * 26
    total += n * 27
    total += n * 28
    total += n * 29
    total += n * 30
    return total
end

local function f(n: number)
    if n > 1 then
        return big(n)
    end
    return checked(n)
end

return f
)";

    // `count_down` calls itself and `big` is too big to inline, so parentheses help neither
    std::vector<LintWarning> hints = optimizationHints(lint("--!optimize 2\n" + source));
    REQUIRE(1 == hints.size());
    CHECK(hints[0].text.find("checked") != std::string::npos);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "OptimizationHintFenvAndFloorDivision")
{
    const std::string source = R"(
local function f(a: number, b: number, v: vector)
    local env = getfenv(1)
    setfenv(2, env)
    return math.floor(a / b), math.floor(a), math.floor(v / v)
end

return f
)";

    std::vector<LintWarning> hints = optimizationHints(lint(source));
    REQUIRE(3 == hints.size());
    CHECK_EQ(hints[0].code, LintWarning::Code_FenvDeoptimization);
    CHECK_EQ(hints[0].text, "Using 'getfenv' deoptimizes this entire module and makes your code run slower");
    CHECK_EQ(hints[1].code, LintWarning::Code_FenvDeoptimization);
    CHECK_EQ(hints[1].text, "Using 'setfenv' deoptimizes this entire module and makes your code run slower");
    CHECK_EQ(hints[2].code, LintWarning::Code_FloorDivision);
    CHECK_EQ(hints[2].text, "'math.floor(a / b)' divides and then calls a function; 'a // b' gives the same result in one instruction");

    // each part can be turned off alone, and turning off OptimizationHint turns them all off
    std::vector<LintWarning> noFenv = optimizationHints(lint("--!nolint FenvDeoptimization" + source));
    REQUIRE(1 == noFenv.size());
    CHECK_EQ(noFenv[0].code, LintWarning::Code_FloorDivision);

    CHECK(optimizationHints(lint("--!nolint OptimizationHint" + source)).empty());
}

static size_t countWarnings(const LintResult& result, LintWarning::Code code)
{
    size_t count = 0;
    for (const LintWarning& warning : result.warnings)
    {
        if (warning.code == code)
            ++count;
    }
    return count;
}

TEST_CASE_FIXTURE(BuiltinsFixture, "OptimizationHintLoopParts")
{
    const std::string source = R"(
local function f(names: { string }, queue: { number })
    local s = ""
    for _, name in names do
        s ..= name
        s = s .. ","
        local line = ""
        line ..= name
    end
    while #queue > 0 do
        local first = table.remove(queue, 1)
        table.insert(queue, 1, first :: number)
        table.remove(queue)
        local inner = {}
        table.insert(inner, 1, 0)
    end
    local function later() s ..= "!" end
    return s, later
end

return f
)";

    LintResult all = lint(source);
    CHECK_EQ(2, countWarnings(all, LintWarning::Code_LoopConcat));
    CHECK_EQ(1, countWarnings(all, LintWarning::Code_InefficientTableInsert));
    CHECK_EQ(1, countWarnings(all, LintWarning::Code_InefficientTableRemove));

    // each part can be turned off alone, and turning off OptimizationHint turns them all off
    LintResult noConcat = lint("--!nolint LoopConcat\n" + source);
    CHECK_EQ(0, countWarnings(noConcat, LintWarning::Code_LoopConcat));
    CHECK_EQ(1, countWarnings(noConcat, LintWarning::Code_InefficientTableRemove));

    LintResult noHints = lint("--!nolint OptimizationHint\n" + source);
    CHECK_EQ(0, countWarnings(noHints, LintWarning::Code_LoopConcat));
    CHECK_EQ(0, countWarnings(noHints, LintWarning::Code_InefficientTableInsert));
    CHECK_EQ(0, countWarnings(noHints, LintWarning::Code_InefficientTableRemove));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "InefficientTableInsertSuggestsVecDequeWhenCollectionsHasIt")
{
    const std::string source = R"(
local function f(queue: { number })
    for i = 1, 10 do
        table.insert(queue, 1, i)
        table.remove(queue, 1)
    end
end

return f
)";

    auto vecDequeHelps = [&]
    {
        int count = 0;
        for (const LintWarning& warning : lint(source).warnings)
        {
            if (warning.text.find("Use a `collections.VecDeque` instead") != std::string::npos)
                ++count;
        }
        return count;
    };

    CHECK_EQ(vecDequeHelps(), 0);

    loadDefinition(R"(
declare collections: { VecDeque: any }
)");

    // the insert's help says `pushfront` and the remove's `popfront`
    CHECK_EQ(vecDequeHelps(), 2);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "LoopConcatSkipsConcatMetamethods")
{
    // `..` on an object or a table calls its `__concat`, which can append without copying
    loadDefinition(R"(
declare extern type Text with
    function __concat(self, other: string): Text
end
)");

    LintResult result = lint(R"(
type Builder = typeof(setmetatable({}, {} :: { __concat: (any, string) -> any }))

local function f(names: { string }, builder: Builder, text: Text, maybe: string | Text)
    for _, name in names do
        builder ..= name
        text ..= name
        text = text .. name
        maybe ..= name
    end
    return builder, text, maybe
end

return f
)");

    CHECK_EQ(1, countWarnings(result, LintWarning::Code_LoopConcat));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "FloatIndexReportsDivisionInIndexArithmetic")
{
    LintResult result = lint(R"(
local xs = { 1, 2, 3 }
local a = xs[#xs / 2]
local b = xs[#xs / 2 + 1]
local c = xs[#xs // 2]
local d = xs[math.floor(#xs / 2)]
xs[-(#xs / 2)] = 0
return a, b, c, d
)");

    std::vector<LintWarning> found;
    for (const LintWarning& warning : result.warnings)
        if (warning.code == LintWarning::Code_FloatIndex)
            found.push_back(warning);

    // `//` and a call around the division are fine
    REQUIRE_EQ(found.size(), 3);
    CHECK_EQ(
        found[0].text,
        "'/' always gives a float, so this index reads nil whenever the result isn't whole; use '//' to divide to an integer"
    );
    // the warning points at the division, not the whole index
    CHECK_EQ(found[1].location, Location({3, 13}, {3, 20}));
    CHECK_EQ(found[2].location.begin.line, 6);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "DiscardedValuesReportsIfElseBranchesGivingMoreThanOneValue")
{
    LintResult result = lint(R"(
local function f(a: number, b: number): number
    return a + b
end
local function three(): (number, string, boolean)
    return 1, "a", true
end
local function one(): number
    return 1
end
local function rest(): (number, string, ...string)
    return 1, "a"
end
local smth = math.random() > 0.5
local succ, result = if smth then pcall(f, 1, 2) else nil, nil
local x = if smth then one() elseif succ then three() else (three())
local y = if smth then rest() else nil
local z = if smth then string.gsub("a", "a", "b") elseif succ then ("a"):gsub("a", "b") else utf8.len("a")
return succ, result, x, y, z
)");

    std::vector<LintWarning> found;
    for (const LintWarning& warning : result.warnings)
        if (warning.code == LintWarning::Code_DiscardedValues)
            found.push_back(warning);

    // `one()` gives one value, the parentheses around the last `three()` silence it, and `gsub` and `utf8.len` are called
    // for their first values
    REQUIRE_EQ(found.size(), 3);
    CHECK_EQ(
        found[0].text,
        "An if-else expression truncates this call to its first return, discarding 1 value. Wrap in parentheses to silence"
    );
    // the warning points at the call, not the whole if-else expression
    CHECK_EQ(found[0].location, Location({14, 34}, {14, 48}));
    CHECK_EQ(found[1].location.begin.line, 15);
    CHECK(found[1].text.find("discarding 2 values") != std::string::npos);
    CHECK(found[2].text.find("discarding 1 or more values") != std::string::npos);
}

// Luwu: only the last call in an argument list, a table constructor or a list of values keeps all its values
TEST_CASE_FIXTURE(BuiltinsFixture, "DiscardedValuesReportsCallsBeforeTheLastValue")
{
    LintResult result = lint(R"(
local function two(): (number, string)
    return 1, "a"
end
local function one(): number
    return 1
end
local function use(...: any) end
use(two(), 1)
use((two()), 1)
use(1, two())
use(one(), 1)
local t = { two(), 1 }
local u = { 1, two() }
local v = { two(), x = 1 }
local a, b = two(), 1
local c = two(), 1
a, b = two(), 1
use(string.gsub(string.gsub("a b", " ", ""), "-", ""), ("a"):gsub("a", "b"), utf8.len("a"), 1)
return two(), t, u, v, a, b, c
)");

    std::vector<LintWarning> found;
    for (const LintWarning& warning : result.warnings)
        if (warning.code == LintWarning::Code_DiscardedValues)
            found.push_back(warning);

    // parentheses, the last value, a call giving one value, `local c = two(), 1` (whose `c` takes only one), and `gsub`
    // and `utf8.len`, whose second values are seldom used, aren't reported
    REQUIRE_EQ(found.size(), 6);
    CHECK_EQ(
        found[0].text,
        "This call is truncated to its first value at runtime because expression '1' is used directly after it in a list of "
        "values. If this is intentional, wrap 'two()' in parentheses to silence"
    );
    CHECK_EQ(found[0].location, Location({8, 4}, {8, 9}));
    CHECK_EQ(found[1].location.begin.line, 12);
    CHECK_EQ(found[2].location.begin.line, 14);
    CHECK_EQ(found[3].location.begin.line, 15);
    CHECK_EQ(found[4].location.begin.line, 17);
    CHECK_EQ(found[5].location.begin.line, 19);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "DiscardedValuesSkipsAssertWithMessage")
{
    // `assert(two(), message)` checks the call's first value. A message may be a string, an optional one or untyped.
    LintResult result = lint(R"(
local function two(): (number?, string)
    return 1, "a"
end
local function check(s: string, message: string, maybe: string?, anything: unknown, code: number)
    assert(two(), "no value")
    assert(two(), `no value in {s}`)
    assert(two(), message)
    assert(two(), maybe)
    assert(two(), anything)
    assert(two(), code)
end
return check
)");

    std::vector<LintWarning> found;
    for (const LintWarning& warning : result.warnings)
        if (warning.code == LintWarning::Code_DiscardedValues)
            found.push_back(warning);

    // only the assert whose second argument is known not to be a message
    REQUIRE_EQ(found.size(), 1);
    CHECK_EQ(found[0].location.begin.line, 10);
}

// `string.find` is called for where a match starts, or whether there is one, so dropping its other values isn't reported
TEST_CASE_FIXTURE(BuiltinsFixture, "DiscardedValuesSkipsStringFind")
{
    LintResult result = lint(R"(
local function check(s: string, code: number)
    assert(string.find(s, ","), code)
    assert(s:find(","), "no comma")
    local start = if #s > 0 then string.find(s, ",") else nil
    local t = { s:find(","), 1 }
    return start, t
end
return check
)");

    for (const LintWarning& warning : result.warnings)
        CHECK_NE(warning.code, LintWarning::Code_DiscardedValues);
}

// Luwu: `and` and `or` give one value, so a call on the right of one keeps only its first where the last value of a list would
// keep them all
TEST_CASE_FIXTURE(BuiltinsFixture, "DiscardedValuesReportsCallsOnTheRightOfAndOr")
{
    LintResult result = lint(R"(
local function two(): (number, string)
    return 1, "a"
end
local function use(...: any) end
local cached: number? = nil
use(cached or two())
use(cached and two())
use(cached or (two()))
use(two() or 1)
use(cached or two(), 1)
local a = cached or two()
local b, c = cached or two()
local t = { cached or two() }
local u = { cached or two(), 1 }
local i = string.find("a,b", ",") or 4
return cached or two(), a, b, c, t, u, i
)");

    std::vector<LintWarning> found;
    for (const LintWarning& warning : result.warnings)
        if (warning.code == LintWarning::Code_DiscardedValues)
            found.push_back(warning);

    // parentheses, a call on the left, a value with a name for only one value, and a binary expression before another value
    // (which keeps one value anyway) aren't reported
    REQUIRE_EQ(found.size(), 4);
    CHECK_EQ(
        found[0].text,
        "This call is truncated to its first value at runtime because 'or' gives one value. If this is intentional, wrap 'two()' in "
        "parentheses to silence"
    );
    CHECK_EQ(found[0].location, Location({6, 14}, {6, 19}));
    CHECK(found[1].text.find("because 'and' gives one value") != std::string::npos);
    CHECK_EQ(found[2].location.begin.line, 12);
    CHECK_EQ(found[3].location.begin.line, 13);
}

// The warnings of `code` in `result`, in order
static std::vector<LintWarning> warningsOf(const LintResult& result, LintWarning::Code code)
{
    std::vector<LintWarning> found;
    for (const LintWarning& warning : result.warnings)
    {
        if (warning.code == code)
            found.push_back(warning);
    }
    return found;
}

TEST_CASE_FIXTURE(BuiltinsFixture, "AnyCastNeedsACommentSayingWhy")
{
    LintResult result = lint(R"(
--!strict
local function stub(): number
    return nil :: any
end
local t = {}
local a = t :: any
local b = t :: any -- the solver can't see through t's metatable
-- legacy table from before the types existed
local c = t :: any
local d = t.value :: any
return stub, a, b, c, d
)");

    // `stub` is a stub, `b` has a comment on its line and `c` one above it
    std::vector<LintWarning> casts = warningsOf(result, LintWarning::Code_AnyCast);
    REQUIRE_EQ(casts.size(), 2);
    CHECK_EQ(casts[0].location.begin.line, 6);
    CHECK_EQ(casts[0].text, "'t :: any' bypasses type checking; add a comment explaining why, or cast to 'unknown'");
    CHECK_EQ(casts[1].location.begin.line, 10);
    CHECK_NE(casts[1].text.find("'t.value :: any'"), std::string::npos);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "AnyAnnotationSuggestsUnknown")
{
    LintResult result = lint(R"(
--!strict
local function f(self: any, x: any, y: number)
    local z: any = x
    return z, y
end
type T = { this: any, value: any, list: { any } }
return f
)");

    // `self` and `this` are exempt, and `{ any }` is the Any group's, which is off
    std::vector<LintWarning> annotations = warningsOf(result, LintWarning::Code_AnyAnnotation);
    REQUIRE_EQ(annotations.size(), 3);
    CHECK_EQ(annotations[0].text, "'any' turns off type checking for 'x'; annotate it with 'unknown' instead");
    CHECK_EQ(annotations[1].location.begin.line, 3);
    CHECK_EQ(annotations[2].location.begin.line, 6);
    CHECK(warningsOf(result, LintWarning::Code_Any).empty());
}

TEST_CASE_FIXTURE(BuiltinsFixture, "AnyGroupReportsWhatItsPartsDont")
{
    LintResult result = lint(R"(
--!strict
--!lint Any
--!nolint AnyCast
local function f(x: number): { any }
    return { x :: any }
end
return f
)");

    // AnyCast is off, so the group reports the cast as well as the return type
    std::vector<LintWarning> any = warningsOf(result, LintWarning::Code_Any);
    REQUIRE_EQ(any.size(), 2);
    CHECK_EQ(any[0].text, "'any' turns off type checking here; use 'unknown' or the type this should be");
    CHECK_EQ(any[0].location.begin.line, 4);
    CHECK_EQ(any[1].location.begin.line, 5);
    CHECK(warningsOf(result, LintWarning::Code_AnyCast).empty());
}

// AnyCast and AnyAnnotation are on by default only in Luwu modules
TEST_CASE_FIXTURE(BuiltinsFixture, "AnyLintsAreOptInForLuauModules")
{
    const char* source = "--!strict\nlocal t = {}\nlocal a = t :: any\nreturn a\n";
    configResolver.defaultConfig.language = Language::Luau;
    CHECK(warningsOf(lint(source), LintWarning::Code_AnyCast).empty());
    CHECK_EQ(warningsOf(lint(std::string("--!lint AnyCast\n") + source), LintWarning::Code_AnyCast).size(), 1);

    LintResult scoped = lint(R"(
--!strict
local t = {}
@[lint(AnyCast)]
local function f()
    return t :: any
end
local b = t :: any
return f, b
)");
    // only the cast inside `f`
    std::vector<LintWarning> casts = warningsOf(scoped, LintWarning::Code_AnyCast);
    REQUIRE_EQ(casts.size(), 1);
    CHECK_EQ(casts[0].location.begin.line, 5);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "AnyLintsAreOffInNonstrictAndWithTheGroupOff")
{
    const char* cast = "local t = {}\nlocal a = t :: any\nlocal function f(x: any) return x end\nreturn a, f\n";

    CHECK(warningsOf(lint(std::string("--!nonstrict\n") + cast), LintWarning::Code_AnyCast).empty());
    CHECK(warningsOf(lint(std::string("--!strict\n--!nolint Any\n") + cast), LintWarning::Code_AnyAnnotation).empty());

    LintResult scoped = lint(R"(
--!strict
local t = {}
@[nolint(Any)]
local function f(x: any)
    return x, t :: any
end
return f
)");
    CHECK(warningsOf(scoped, LintWarning::Code_AnyCast).empty());
    CHECK(warningsOf(scoped, LintWarning::Code_AnyAnnotation).empty());
}

// A Luau file can't write `@[nolint]`, so the help offers the comment form, and following it silences the warning
TEST_CASE_FIXTURE(BuiltinsFixture, "SilenceHintInLuauFilesIsTheCommentForm")
{
    auto loopConcats = [&](const ModuleName& name, const std::string& source)
    {
        fileResolver.source[name] = source;
        configResolver.configFiles[name].language = Language::Luau;
        std::vector<LintWarning> found;
        for (const LintWarning& warning : lintModule(name).warnings)
        {
            if (warning.code == LintWarning::Code_LoopConcat)
                found.push_back(warning);
        }
        return found;
    };

    std::vector<LintWarning> reported = loopConcats("game/a", R"(
local function f(n: number)
    local s = ""
    for i = 1, n do
        s ..= tostring(i)
    end
    return s
end
return f
)");
    REQUIRE_EQ(reported.size(), 1);
    CHECK(reported[0].text.find("  - Add '--@[nolint(LoopConcat)]' over 's' to silence") != std::string::npos);

    CHECK(loopConcats("game/b", R"(
local function f(n: number)
    --@[nolint(LoopConcat)]
    local s = ""
    for i = 1, n do
        s ..= tostring(i)
    end
    return s
end
return f
)").empty());
}

TEST_CASE_FIXTURE(BuiltinsFixture, "LuwuOnlyApiReportsLuwuGlobalsInLuauFiles")
{
    // A local named `collections` is the module's own
    fileResolver.source["game/a"] = R"(
local map = collections.OrderedMap()
local function shadowed(collections: { Pair: () -> () })
    collections.Pair()
end
local function count(list: collections.Vec<number>): number return #list end
local point = bundle.pack(1, 2)
return map, shadowed, count, point
)";
    configResolver.configFiles["game/a"].language = Language::Luau;

    std::vector<LintWarning> found;
    for (const LintWarning& warning : lintModule("game/a").warnings)
        if (warning.code == LintWarning::Code_LuwuOnlyApi)
            found.push_back(warning);

    REQUIRE_EQ(found.size(), 3);
    CHECK_EQ(found[0].text, "'collections' only exists in Luwu, but this is a Luau file; rename it to '.luwu' if it's Luwu code");
    CHECK_EQ(found[0].location, Location({1, 12}, {1, 23}));
    CHECK_EQ(found[1].text, "'collections.Vec' only exists in Luwu, but this is a Luau file; rename it to '.luwu' if it's Luwu code");
    // `bundle` is a Luwu library too
    CHECK_EQ(found[2].location, Location({6, 14}, {6, 20}));
}

// Luwu runtime types library: `types.analyze`, `debug.fflags` and the rest are Luwu-only in a Luau file
TEST_CASE_FIXTURE(BuiltinsFixture, "LuwuOnlyApiReportsRuntimeTypesInLuauFiles")
{
    fileResolver.source["game/a"] = R"(
local flags = debug.fflags()
local ok = types.analyze("src/main")
local result = debug.rescue(print)
return flags, ok, result
)";
    configResolver.configFiles["game/a"].language = Language::Luau;

    std::vector<LintWarning> found;
    for (const LintWarning& warning : lintModule("game/a").warnings)
        if (warning.code == LintWarning::Code_LuwuOnlyApi)
            found.push_back(warning);

    REQUIRE_EQ(found.size(), 3);
    CHECK_EQ(found[0].location.begin.line, 1);
    CHECK_EQ(found[1].location.begin.line, 2);
    CHECK_EQ(found[2].location.begin.line, 3);
}

// Luwu try expressions: `Ok`, `Err`, `Some` and `None` are Luwu-only globals. A local with one of their names is the
// module's own.
TEST_CASE_FIXTURE(BuiltinsFixture, "LuwuOnlyApiReportsResultGlobalsInLuauFiles")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    fileResolver.source["game/a"] = R"(
local good = Ok(1)
local bad = Err("no")
local hit = Some(2)
local empty = None
local function shadowed(Ok: (number) -> number)
    return Ok(1)
end
return good, bad, hit, empty, shadowed
)";
    configResolver.configFiles["game/a"].language = Language::Luau;

    std::vector<std::string> names;
    for (const LintWarning& warning : lintModule("game/a").warnings)
        if (warning.code == LintWarning::Code_LuwuOnlyApi)
            names.push_back(warning.text.substr(0, warning.text.find(' ')));

    CHECK_EQ(names, std::vector<std::string>{"'Ok'", "'Err'", "'Some'", "'None'"});
}

// Luwu Integers (rfcs/integers.md): the `integer` members upstream Luau 0.730 didn't have, and `Error`
TEST_CASE_FIXTURE(BuiltinsFixture, "LuwuOnlyApiReportsIntegerLibraryInLuauFiles")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuauIntegerType2, true},
        {FFlag::DebugLuwuIntegers, true},
    };

    fileResolver.source["game/a"] = R"(
local cast = integer.cast
local mode = integer.u8
local power = integer.pow
local band = integer.band
local overflow = Error.Overflow
return cast, mode, power, band, overflow
)";
    configResolver.configFiles["game/a"].language = Language::Luau;

    std::vector<std::string> names;
    for (const LintWarning& warning : lintModule("game/a").warnings)
        if (warning.code == LintWarning::Code_LuwuOnlyApi)
            names.push_back(warning.text.substr(0, warning.text.find(' ')));

    CHECK_EQ(names, std::vector<std::string>{"'integer.cast'", "'integer.u8'", "'integer.pow'", "'Error'"});
}

TEST_CASE_FIXTURE(BuiltinsFixture, "DiscardedResultErrorMessage")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    LintResult result = lint(R"(
--!strict
local missing = Error.NotFound("a.txt")
missing:message("no config")
missing:defect()
local named = missing:message("no config"):misuse()
return named
)");

    std::vector<unsigned> discarded;
    for (const LintWarning& warning : result.warnings)
    {
        if (warning.code == LintWarning::Code_DiscardedResult)
            discarded.push_back(warning.location.begin.line);
    }
    CHECK_EQ(discarded, std::vector<unsigned>{3, 4});
}

TEST_CASE_FIXTURE(BuiltinsFixture, "LuwuOnlyApiReportsErrorGlobalsInLuauFiles")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    fileResolver.source["game/a"] = R"(
local missing = Error.NotFound()
local function check(ok: boolean)
    if not ok then
        unreachable("checked above")
    end
    todo()
end
return missing, check
)";
    configResolver.configFiles["game/a"].language = Language::Luau;

    std::vector<std::string> names;
    for (const LintWarning& warning : lintModule("game/a").warnings)
        if (warning.code == LintWarning::Code_LuwuOnlyApi)
            names.push_back(warning.text.substr(0, warning.text.find(' ')));

    CHECK_EQ(names, std::vector<std::string>{"'Error'", "'unreachable'", "'todo'"});
}

// Luwu Serialization (rfcs/serialization.md): `serialization` is a Luwu-only library
TEST_CASE_FIXTURE(BuiltinsFixture, "LuwuOnlyApiReportsSerializationInLuauFiles")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuSerialization, true},
        {FFlag::LuwuGenericNominals, true},
    };

    fileResolver.source["game/a"] = R"(
local text = serialization.Json.encode({ 1, 2 })
return text
)";
    configResolver.configFiles["game/a"].language = Language::Luau;

    std::vector<std::string> names;
    for (const LintWarning& warning : lintModule("game/a").warnings)
        if (warning.code == LintWarning::Code_LuwuOnlyApi)
            names.push_back(warning.text.substr(0, warning.text.find(' ')));

    CHECK_EQ(names, std::vector<std::string>{"'serialization'"});
}

TEST_CASE_FIXTURE(BuiltinsFixture, "ErrorStringsPointAtUnreachableAndTodo")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    LintResult result = lint(R"(
local function f(n: number, why: string)
    if n == 1 then error("unreachable: n is never 1") end
    if n == 2 then error("Unreachable") end
    if n == 3 then assert(false, "UNREACHABLE: checked above") end
    if n == 4 then error("TODO") end
    if n == 5 then error("todo: parse octal") end
    if n == 6 then error("not implemented") end
    if n == 7 then error("Unimplemented") end
    -- not the forms the globals replace
    if n == 8 then error("todo list is empty") end
    if n == 9 then error("unreachable", 2) end
    if n == 10 then error(why) end
    if n == 11 then assert(n > 0, "unreachable") end
    if n == 12 then error("the unreachable branch") end
end
local function g()
    local error = print
    error("unreachable")
end
return f, g
)");

    std::vector<int> lines;
    std::vector<std::string> texts;
    for (const LintWarning& warning : result.warnings)
    {
        if (warning.code != LintWarning::Code_ErrorStrings)
            continue;
        lines.push_back(warning.location.begin.line);
        texts.push_back(warning.text);
    }

    REQUIRE_EQ(lines, std::vector<int>{2, 3, 4, 5, 6, 7, 8});
    CHECK(texts[0].find("unreachable(\"n is never 1\")") != std::string::npos);
    CHECK(texts[1].find("with a reason") != std::string::npos);
    CHECK(texts[2].find("unreachable(\"checked above\")") != std::string::npos);
    CHECK(texts[3].find("todo()") != std::string::npos);
    CHECK(texts[4].find("todo(\"parse octal\")") != std::string::npos);
    CHECK(texts[5].find("todo()") != std::string::npos);
    CHECK(texts[6].find("todo()") != std::string::npos);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "error_strings_fixes_call_the_global")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    auto fixed = [&](const std::string& source)
    {
        return applyLintFix(source, lint(source));
    };
    CHECK_EQ(fixed("error(\"unreachable: checked above\")\n"), "unreachable(\"checked above\")\n");
    CHECK_EQ(fixed("error(\"todo: parse octal\")\n"), "todo(\"parse octal\")\n");
    CHECK_EQ(fixed("error(\"not implemented\")\n"), "todo()\n");
    // the reason it can't happen is for the author to write
    CHECK_EQ(fixed("error(\"unreachable\")\n"), std::nullopt);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md)
TEST_CASE_FIXTURE(BuiltinsFixture, "ErrorStringsIgnoresWhatAPatternIsParsedInto")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::LuwuVisitPatternClauses, true},
    };
    LintResult result = lint(R"(
class A(n: number) end
class B(n: number) end
const function pick(v: unknown): number?
    if v is A(n) | B(n) then
        return n
    end
    error("unreachable")
end
print(pick(A(1)))
)");

    size_t count = 0;
    for (const LintWarning& warning : result.warnings)
    {
        if (warning.code != LintWarning::Code_ErrorStrings)
            continue;
        ++count;
        CHECK_EQ(warning.location.begin.line, 7);
    }
    CHECK_EQ(count, 1);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "ErrorStringsOnlyInLuwuModules")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    fileResolver.source["game/a"] = R"(
error("unreachable: never")
)";
    configResolver.configFiles["game/a"].language = Language::Luau;

    for (const LintWarning& warning : lintModule("game/a").warnings)
        CHECK_NE(warning.code, LintWarning::Code_ErrorStrings);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "typing_unreachable_and_todo")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    const char* before = "local function check(ok: boolean)\n    if not ok then\n        ";
    const char* after = "\n    end\n    print(ok)\nend\ncheck(true)\n";
    checkTypewriting(*this, before, "unreachable(\"ok is checked by the caller\")", after);
    checkTypewriting(*this, before, "todo(\"the false case\")", after);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "TodoSilencesUnusedBindingsItCanSee")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    LintResult result = lint(R"(
local function parse(text: string)
    local tokens = {}
    local function helper() end
    if #text > 0 then
        todo("parse it")
    end
    local after = 1
end

local function nested()
    local outer = 1
    local function inner()
        todo()
    end
    return inner
end

local function sibling()
    do
        local inside = 1
    end
    todo()
end

return parse, nested, sibling
)");

    std::vector<std::string> unused;
    for (const LintWarning& warning : result.warnings)
    {
        bool unusedBinding = warning.code == LintWarning::Code_LocalUnused || warning.code == LintWarning::Code_FunctionUnused;
        if (unusedBinding)
            unused.push_back(warning.text.substr(0, warning.text.find(';')));
    }

    // `after` comes after the call, `outer` only reaches it in a nested function and `inside`'s block ends before it
    std::sort(unused.begin(), unused.end());
    CHECK_EQ(
        unused,
        std::vector<std::string>{
            "Variable 'after' is never used",
            "Variable 'inside' is never used",
            "Variable 'outer' is never used",
        }
    );
}

TEST_CASE_FIXTURE(BuiltinsFixture, "TodoSilencesUnusedParametersAndLoopVariables")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
    };

    LintResult result = lint(R"(
local function count(xs: { number }, by: string): number
    todo("count")
end

local function each(xs: { number })
    for _, x in xs do
        todo()
    end
end

local function later(ys: { number })
    for _, y in ys do
        print("not yet")
    end
    todo()
end

local function inner(zs: { number })
    return function()
        todo()
    end
end

return count, each, later, inner
)");

    std::vector<std::string> unused;
    for (const LintWarning& warning : warningsWithCode(result, LintWarning::Code_LocalUnused))
        unused.push_back(warning.text.substr(0, warning.text.find(';')));

    // the loop's body ends before `later`'s todo, and `inner`'s todo is in a nested function
    std::sort(unused.begin(), unused.end());
    CHECK_EQ(
        unused,
        std::vector<std::string>{
            "Loop variable 'y' is never used",
            "Parameter 'zs' is never used",
        }
    );
}

TEST_CASE_FIXTURE(BuiltinsFixture, "TodoListsEveryTodoWhenAskedFor")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    const char* source = R"(
local function count(xs: { number }): number
    todo("count")
end
local function sum(xs: { number }): number
    todo()
end
local function g()
    local todo = print
    todo("a to-do list")
end
return count, sum, g
)";

    CHECK(warningsWithCode(lint(source), LintWarning::Code_Todo).empty());

    std::vector<LintWarning> found = warningsWithCode(lint(std::string("--!lint Todo\n") + source), LintWarning::Code_Todo);
    REQUIRE_EQ(found.size(), 2);
    CHECK_EQ(found[0].location.begin.line, 3);
    CHECK(found[0].text.find("count") != std::string::npos);
    CHECK_EQ(found[1].location.begin.line, 6);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "typing_a_todo_stub")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    const char* before = "--!lint Todo\nlocal function report(xs: { number })\n    ";
    const char* after = "\nend\nreport({ 1 })\n";
    checkTypewriting(*this, before, "todo(\"report\")", after);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "LuwuOnlyApiReportsBatchedBufferInLuauFiles")
{
    ScopedFastFlag sff{FFlag::DebugLuwuBufferBatched, true};

    fileResolver.source["game/a"] = R"(
local b = buffer.create(8)
buffer.packu8(b, 0, 1, 2)
return buffer.unpacku8(b, 0, 2)
)";
    configResolver.configFiles["game/a"].language = Language::Luau;

    std::vector<LintWarning> found;
    for (const LintWarning& warning : lintModule("game/a").warnings)
        if (warning.code == LintWarning::Code_LuwuOnlyApi)
            found.push_back(warning);

    REQUIRE_EQ(found.size(), 2);
    CHECK_EQ(found[0].text, "'buffer.packu8' only exists in Luwu, but this is a Luau file; rename it to '.luwu' if it's Luwu code");
    CHECK_EQ(found[1].text, "'buffer.unpacku8' only exists in Luwu, but this is a Luau file; rename it to '.luwu' if it's Luwu code");
}


TEST_CASE_FIXTURE(BuiltinsFixture, "LuwuOnlyApiReportsBufferComparisonInLuauFiles")
{
    ScopedFastFlag sff{FFlag::DebugLuwuBufferComparison, true};

    fileResolver.source["game/a"] = R"(
return buffer.equals(buffer.create(1), buffer.create(1))
)";
    configResolver.configFiles["game/a"].language = Language::Luau;

    std::vector<LintWarning> found;
    for (const LintWarning& warning : lintModule("game/a").warnings)
        if (warning.code == LintWarning::Code_LuwuOnlyApi)
            found.push_back(warning);

    REQUIRE_EQ(found.size(), 1);
    CHECK_EQ(found[0].text, "'buffer.equals' only exists in Luwu, but this is a Luau file; rename it to '.luwu' if it's Luwu code");
}

// Luwu Math Extensions (rfcs/math-extensions.md)
TEST_CASE_FIXTURE(BuiltinsFixture, "LuwuOnlyApiReportsMathExtensionsInLuauFiles")
{
    ScopedFastFlag mathExtensions{FFlag::LuwuMathExtensions, true};

    fileResolver.source["game/a"] = R"(
local limits = { math.inf, math.epsilon, math.exactlimit }
local close = math.isclose(0.1 + 0.2, 0.3)
local gap = math.ulp(1)
local gaps = vector.ulp(vector.one)
math.ulp(2)
return limits, close, gap, gaps, math.huge
)";
    configResolver.configFiles["game/a"].language = Language::Luau;

    LintResult result = lintModule("game/a");
    std::vector<LintWarning> found = warningsWithCode(result, LintWarning::Code_LuwuOnlyApi);
    REQUIRE_EQ(found.size(), 7);
    CHECK_EQ(found[0].text, "'math.inf' only exists in Luwu, but this is a Luau file; rename it to '.luwu' if it's Luwu code");
    CHECK_EQ(found[6].text, "'math.ulp' only exists in Luwu, but this is a Luau file; rename it to '.luwu' if it's Luwu code");

    // `math.ulp` only computes a result
    std::vector<LintWarning> discarded = warningsWithCode(result, LintWarning::Code_DiscardedResult);
    REQUIRE_EQ(discarded.size(), 1);
    CHECK_EQ(discarded[0].location.begin.line, 5);
}


TEST_CASE_FIXTURE(BuiltinsFixture, "LuwuOnlyApiReportsLuwuFunctionsInLuauFiles")
{
    const std::string source = R"(
local t = { 1, 2, 2 }
local removed = table.discard(t, 2)
local frozen = buffer.isfrozen(buffer.create(1))
local owner = class.of
local check = class.isinstance
local function shadowed(table: { discard: () -> () })
    table.discard()
end
return removed, frozen, shadowed, owner, check
)";

    // The module's language comes from its config, which the CLI and the language server set from the file extension
    auto luwuOnly = [&](const ModuleName& name, Language language)
    {
        fileResolver.source[name] = source;
        configResolver.configFiles[name].language = language;
        std::vector<LintWarning> found;
        for (const LintWarning& warning : lintModule(name).warnings)
            if (warning.code == LintWarning::Code_LuwuOnlyApi)
                found.push_back(warning);
        return found;
    };

    // A local named `table` isn't the library, and upstream's `class` library has `isinstance` too
    std::vector<LintWarning> inLuau = luwuOnly("game/a", Language::Luau);
    REQUIRE_EQ(inLuau.size(), 3);
    CHECK_EQ(inLuau[0].text, "'table.discard' only exists in Luwu, but this is a Luau file; rename it to '.luwu' if it's Luwu code");
    CHECK_EQ(inLuau[1].location, Location({3, 15}, {3, 30}));
    CHECK_EQ(inLuau[2].text, "'class.of' only exists in Luwu, but this is a Luau file; rename it to '.luwu' if it's Luwu code");

    CHECK(luwuOnly("game/b", Language::Luwu).empty());

    std::vector<LintWarning> inLua = luwuOnly("game/c", Language::Lua);
    REQUIRE_EQ(inLua.size(), 3);
    CHECK_EQ(inLua[0].text, "'table.discard' only exists in Luwu, but this is a Lua file; rename it to '.luwu' if it's Luwu code");

    // Luwu Nested Declarations (rfcs/nested-declarations.md)
    CHECK(isLuwuOnlyMember("class", "parent"));
    CHECK(isLuwuOnlyMember("class", "children"));
    CHECK(isLuwuOnlyMember("class", "path"));
    CHECK(isLuwuOnlyMember("class", "Path"));

    // Luwu class reflection (rfcs/classes)
    CHECK(isLuwuOnlyMember("class", "member"));
    CHECK(isLuwuOnlyMember("class", "members"));
    CHECK(isLuwuOnlyMember("class", "Member"));
    CHECK(isLuwuOnlyMember("class", "traits"));
}

// Luwu opaque values: `class.Opaque` is a Luwu trait
TEST_CASE_FIXTURE(BuiltinsFixture, "LuwuOnlyApiReportsClassOpaqueInLuauFiles")
{
    fileResolver.source["game/a"] = "local opaque = class.Opaque\nreturn opaque\n";
    configResolver.configFiles["game/a"].language = Language::Luau;

    std::vector<LintWarning> found;
    for (const LintWarning& warning : lintModule("game/a").warnings)
        if (warning.code == LintWarning::Code_LuwuOnlyApi)
            found.push_back(warning);

    REQUIRE_EQ(found.size(), 1);
    CHECK_EQ(found[0].text, "'class.Opaque' only exists in Luwu, but this is a Luau file; rename it to '.luwu' if it's Luwu code");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "LuwuOnlyAttributeReportsLuwuAttributesInLuauFiles")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuAttributesEverywhere, true},
        {FFlag::LuwuNoinlineAttribute, true},
        {FFlag::DebugLuwuEncourageInline, true},
    };

    const std::string source = R"(
@noinline
local function a() end
@nodiscard
local function b() return 1 end
@[nolint(LocalUnused)]
local function c() end
@native
local function d() end
@[deprecated { use = "a" }]
local function e() end

--@[noinline]
local function f() end
--@[deprecated, inline("called in a loop, often")]
local function g() end
--@[native]
local function h() end
--@[nolint(LocalUnused), nodiscard]
local function i() end
--@[inline this later]
local function j() end
)";

    auto luwuOnly = [&](const ModuleName& name, Language language)
    {
        fileResolver.source[name] = source;
        configResolver.configFiles[name].language = language;
        std::vector<LintWarning> found;
        for (const LintWarning& warning : lintModule(name).warnings)
        {
            if (warning.code == LintWarning::Code_LuwuOnlyAttribute)
                found.push_back(warning);
        }
        return found;
    };

    std::vector<LintWarning> inLuau = luwuOnly("game/a", Language::Luau);
    REQUIRE_EQ(inLuau.size(), 5);
    CHECK_EQ(inLuau[0].location, Location({1, 0}, {1, 9}));
    CHECK_EQ(inLuau[0].text, "'@noinline' isn't supported in Luau files. To use this Luwu attribute, rename the file to '.luwu'");
    CHECK_EQ(inLuau[1].text, "Prefix with a comment: '--@[nodiscard]' to write this Luwu-only attribute in Luau");
    CHECK_EQ(inLuau[2].text, "Prefix with a comment: '--@[nolint(..)]' to write this Luwu-only attribute in Luau");
    CHECK_EQ(inLuau[3].location, Location({12, 4}, {12, 12}));
    CHECK_EQ(inLuau[4].location, Location({14, 16}, {14, 22}));

    CHECK(inLuau[0].fixes.empty());

    CHECK_EQ(luwuOnly("game/b", Language::Lua).size(), 5);
    CHECK(luwuOnly("game/c", Language::Luwu).empty());
}

TEST_CASE_FIXTURE(BuiltinsFixture, "LuwuOnlyAttributeOffersTheCommentForm")
{
    ScopedFastFlag attributesEverywhere{FFlag::LuwuAttributesEverywhere, true};

    auto luwuOnly = [&](const std::string& source)
    {
        fileResolver.source["game/a"] = source;
        configResolver.configFiles["game/a"].language = Language::Luau;
        getFrontend().markDirty("game/a");
        LintResult found;
        for (const LintWarning& warning : lintModule("game/a").warnings)
        {
            if (warning.code == LintWarning::Code_LuwuOnlyAttribute)
                found.warnings.push_back(warning);
        }
        return found;
    };

    auto checkFix = [&](const std::string& source, const std::string& expected)
    {
        INFO("source:\n", source);
        LintResult found = luwuOnly(source);
        REQUIRE_EQ(found.warnings.size(), 1);
        CHECK_EQ(applyLintFix(source, found).value_or("no fix"), expected);
        CHECK(luwuOnly(expected).warnings.empty());
    };

    checkFix("@nodiscard\nlocal function f() return 1 end", "--@[nodiscard]\nlocal function f() return 1 end");
    checkFix("@nodiscard local function f() return 1 end", "--@[nodiscard]\nlocal function f() return 1 end");
    checkFix("do\n    @[nolint(LocalUnused)] local function f() end\nend", "do\n    --@[nolint(LocalUnused)]\n    local function f() end\nend");
    checkFix("@[lint(LocalUnused)]\nlocal function f() end", "--@[lint(LocalUnused)]\nlocal function f() end");
    checkFix("@[nodiscard(\"use it\")]\nlocal function f() return 1 end", "--@[nodiscard(\"use it\")]\nlocal function f() return 1 end");

    // Neither a comment before other code on its line nor one for arguments on several lines would work.
    for (const char* source :
         {"local f = @nodiscard function() return 1 end", "@[nolint(\nLocalUnused\n)]\nlocal function f() end"})
    {
        INFO("source:\n", source);
        LintResult found = luwuOnly(source);
        REQUIRE_EQ(found.warnings.size(), 1);
        CHECK(found.warnings[0].fixes.empty());
    }
}

// Luwu String Extensions (rfcs/string-extensions.md): the new string functions and methods are Luwu-only too
TEST_CASE_FIXTURE(BuiltinsFixture, "LuwuOnlyApiReportsStringExtensions")
{
    ScopedFastFlag stringExtensions{FFlag::LuwuStringExtensions, true};

    const std::string source = R"(
local s = "a.luau"
local a = string.startswith(s, "a")
local b = s:trim()
local c = ("x"):contains("x")
local str = { trim = function(x: string) return x end }
local d = str.trim(s)
local e = s:upper()
local f = s:cutstart("a")
local g = string.cutend(s, "u")
return a, b, c, d, e, f, g
)";

    auto luwuOnly = [&](const ModuleName& name, Language language)
    {
        fileResolver.source[name] = source;
        configResolver.configFiles[name].language = language;
        std::vector<LintWarning> found;
        for (const LintWarning& warning : lintModule(name).warnings)
            if (warning.code == LintWarning::Code_LuwuOnlyApi)
                found.push_back(warning);
        return found;
    };

    // `str` is the module's own table, and `upper` is upstream's
    std::vector<LintWarning> inLuau = luwuOnly("game/a", Language::Luau);
    REQUIRE_EQ(inLuau.size(), 5);
    CHECK_EQ(inLuau[0].text, "'string.startswith' only exists in Luwu, but this is a Luau file; rename it to '.luwu' if it's Luwu code");
    CHECK_EQ(inLuau[1].text, "'string.trim' only exists in Luwu, but this is a Luau file; rename it to '.luwu' if it's Luwu code");
    CHECK_EQ(inLuau[2].location.begin.line, 4);
    CHECK_EQ(inLuau[3].location.begin.line, 8);
    CHECK_EQ(inLuau[4].location.begin.line, 9);

    CHECK_EQ(luwuOnly("game/b", Language::Lua).size(), 5);
    CHECK(luwuOnly("game/c", Language::Luwu).empty());
}

// Luwu Text: `s:text()` gives a `collections.Text`, which only Luwu has
TEST_CASE_FIXTURE(BuiltinsFixture, "LuwuOnlyApiReportsStringText")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::LuauIntegerType2, true},
        {FFlag::DebugLuwuIntegers, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuUnicodeText, true},
    };

    fileResolver.source["game/a"] = R"(
local text = ("x"):text()
return text
)";
    configResolver.configFiles["game/a"].language = Language::Luau;

    std::vector<std::string> names;
    for (const LintWarning& warning : lintModule("game/a").warnings)
        if (warning.code == LintWarning::Code_LuwuOnlyApi)
            names.push_back(warning.text.substr(0, warning.text.find(' ')));

    CHECK_EQ(names, std::vector<std::string>{"'string.text'"});
}

// Luwu Integers (rfcs/integers.md): Lua 5.3's integer functions are a lint where nothing type checks them
TEST_CASE_FIXTURE(BuiltinsFixture, "LuaIntegerUseLintsUncheckedModules")
{
    auto luaIntegers = [&](const ModuleName& name, Language language, const std::string& source)
    {
        fileResolver.source[name] = source;
        configResolver.configFiles[name].language = language;
        std::vector<LintWarning> found;
        for (const LintWarning& warning : lintModule(name).warnings)
            if (warning.code == LintWarning::Code_LuaIntegerUse)
                found.push_back(warning);
        return found;
    };

    const std::string strict = "--!strict\nlocal a = math.tointeger(3)\nlocal b = math.ult(1, 2)\n";
    std::vector<LintWarning> inLua = luaIntegers("game/a", Language::Lua, strict);
    REQUIRE_EQ(inLua.size(), 2);
    CHECK_EQ(inLua[0].location, Location({1, 10}, {1, 24}));

    CHECK(luaIntegers("game/b", Language::Lua, "--!nolint LuaIntegerUse\nlocal a = math.tointeger(3)\n").empty());

    // A checked Luau or Luwu module gets a type error instead
    CHECK(luaIntegers("game/c", Language::Luau, strict).empty());

    const std::string nocheck = "--!nocheck\nlocal a = math.maxinteger\n";
    std::vector<LintWarning> inLuau = luaIntegers("game/d", Language::Luau, nocheck);
    REQUIRE_EQ(inLuau.size(), 1);
    CHECK(inLuau[0].text.find("Lua 5.1") != std::string::npos);

    std::vector<LintWarning> inLuwu = luaIntegers("game/e", Language::Luwu, nocheck);
    REQUIRE_EQ(inLuwu.size(), 1);
    CHECK(inLuwu[0].text.find("integer.i64.max") != std::string::npos);
}

// Luwu try expressions: `types.raises` in a type function
TEST_CASE_FIXTURE(BuiltinsFixture, "LuwuOnlyApiReportsTypesRaisesInLuauFiles")
{
    ScopedFastFlag sff{FFlag::DebugLuwuTryExpressions, true};

    fileResolver.source["game/a"] = R"(
type function errors(fn)
    return types.raises(fn)
end
return nil
)";
    configResolver.configFiles["game/a"].language = Language::Luau;

    std::vector<LintWarning> found;
    for (const LintWarning& warning : lintModule("game/a").warnings)
        if (warning.code == LintWarning::Code_LuwuOnlyApi)
            found.push_back(warning);

    REQUIRE_EQ(found.size(), 1);
    CHECK_EQ(found[0].location, Location({2, 11}, {2, 23}));
}

// Luwu try expressions: `debug.rescue` and `rawpcall`
TEST_CASE_FIXTURE(BuiltinsFixture, "LuwuOnlyApiReportsCatchingFunctionsInLuauFiles")
{
    ScopedFastFlag sff{FFlag::DebugLuwuTryExpressions, true};

    fileResolver.source["game/a"] = "return debug.rescue(print), rawpcall(print)";
    configResolver.configFiles["game/a"].language = Language::Luau;

    std::vector<LintWarning> found;
    for (const LintWarning& warning : lintModule("game/a").warnings)
        if (warning.code == LintWarning::Code_LuwuOnlyApi)
            found.push_back(warning);

    REQUIRE_EQ(found.size(), 2);
    CHECK_EQ(found[0].location.begin, Position({0, 7}));
    CHECK_EQ(found[1].location.begin, Position({0, 28}));
}

// Luwu try expressions: DuplicateCondition compares every condition of an `if` chain, `try` expressions included
TEST_CASE_FIXTURE(BuiltinsFixture, "DuplicateConditionComparesTryExpressions")
{
    ScopedFastFlag sff{FFlag::DebugLuwuTryExpressions, true};

    LintResult result = lint(R"(
local function g(): number
    return 1
end
local function f()
    if try g() then
        return 1
    elseif try g() then
        return 2
    end
    return 0
end
return f
)");

    CHECK(warningsWithCode(result, LintWarning::Code_DuplicateCondition).empty());
}

// Luwu opaque values: `class.Opaque` is a Luwu trait
// Luwu: `--@[nolint(...)]` is the attribute as a comment, for Luau and Lua files, which upstream couldn't parse with
// `@[nolint]` in them. It covers the statement after it.
TEST_CASE_FIXTURE(BuiltinsFixture, "LintAttributeComments")
{
    LintResult result = lint(R"(
local t = { a = 1 }
--@[nolint(Pairs)]
for k in pairs(t) do print(k) end
for k in pairs(t) do print(k) end
--@[nolint(LocalUnused)] the comment can explain why
local unused = 1
--@[nolint(Pairs, LocalUnsed)]
local x = 2
--@[lint]
print(x)
)");

    auto withCode = [&](LintWarning::Code code)
    {
        std::vector<LintWarning> found;
        for (const LintWarning& warning : result.warnings)
        {
            if (warning.code == code)
                found.push_back(warning);
        }
        return found;
    };

    // only the loop the comment isn't above
    std::vector<LintWarning> pairsWarnings = withCode(LintWarning::Code_Pairs);
    REQUIRE_EQ(pairsWarnings.size(), 1);
    CHECK_EQ(pairsWarnings[0].location.begin.line, 4);

    CHECK(withCode(LintWarning::Code_LocalUnused).empty());

    // the comments aren't directives placed after code; their names are checked like the attribute's
    std::vector<LintWarning> directives = withCode(LintWarning::Code_CommentDirective);
    REQUIRE_EQ(directives.size(), 2);
    CHECK_EQ(directives[0].text, "nolint attribute refers to unknown lint rule 'LocalUnsed'; did you mean 'LocalUnused'?");
    CHECK_EQ(directives[0].location, Location({7, 18}, {7, 28}));
    CHECK_EQ(directives[1].text, "Please specify the lints to enable (like '--@[lint(ConstLocal)]')");
}

// Luwu: pairs and ipairs are only reported where iterating the value directly does the same thing, or where `pairs`
// skips the `__iter` the value was made to be iterated with
TEST_CASE_FIXTURE(BuiltinsFixture, "LuaIteratorsOnlySuggestsWhatIteratesTheSame")
{
    LintResult result = lint(R"(
local list = { 1, 2 }
local record = { name = "nyla", age = 3 }
local holes: { number? } = { 1, nil, 3 }
local callable = setmetatable({ 1, 2 }, { __call = function() return nil end })
local iterable = setmetatable({ 1, 2 }, { __iter = function(t) return next, {} end })
local either = if math.random() > 0.5 then callable else list
for k in pairs(callable) do print(k) end
for i in ipairs(callable) do print(i) end
for k in pairs(either) do print(k) end
for i in ipairs(record) do print(i) end
for i in ipairs(holes) do print(i) end
for k in pairs(iterable) do print(k) end
for k in pairs(record) do print(k) end
for i in ipairs(list) do print(i) end
)");

    std::vector<const LintWarning*> pairsWarnings;
    std::vector<const LintWarning*> ipairsWarnings;
    for (const LintWarning& warning : result.warnings)
    {
        if (warning.code == LintWarning::Code_Pairs)
            pairsWarnings.push_back(&warning);
        else if (warning.code == LintWarning::Code_Ipairs)
            ipairsWarnings.push_back(&warning);
    }

    REQUIRE_EQ(pairsWarnings.size(), 2);
    CHECK_EQ(
        pairsWarnings[0]->text.substr(0, pairsWarnings[0]->text.find('\n')),
        "'pairs' skips the '__iter' of 'iterable'; iterate it with 'for key, value in iterable do'."
    );
    // reading the entries on purpose (a pretty printer) is told how to silence it
    CHECK(pairsWarnings[0]->text.find("add '--@[nolint(Pairs)]' above it") != std::string::npos);
    CHECK_EQ(pairsWarnings[1]->location.begin.line, 13);
    CHECK_EQ(
        pairsWarnings[1]->text.substr(0, pairsWarnings[1]->text.find('\n')),
        "'pairs' is deprecated; use 'for key, value in record do' directly."
    );

    REQUIRE_EQ(ipairsWarnings.size(), 1);
    CHECK_EQ(ipairsWarnings[0]->location.begin.line, 14);
}

// Luwu: a branch iterating a value directly beside one using `pairs` on it means `pairs` was chosen on purpose
TEST_CASE_FIXTURE(BuiltinsFixture, "LuaIteratorsLeavesPairsBesideDirectIteration")
{
    LintResult result = lint(R"(
local function caniteratenormally(t: any): boolean
    return getmetatable(t) == nil
end
local t: { [string]: number } = { a = 1 }
local u: { [string]: number } = { b = 2 }
if caniteratenormally(t) then
    for k in t do print(k) end
else
    for k in pairs(t) do print(k) end
end
if #u > 0 then
    for k in u do print(k) end
elseif caniteratenormally(t) then
    for _, v in ipairs({ 1 }) do print(v) end
end
-- still reported: the other branch iterates a different table
if caniteratenormally(t) then
    for k in u do print(k) end
else
    for k in pairs(t) do print(k) end
end
)");

    std::vector<LintWarning> pairsWarnings = warningsWithCode(result, LintWarning::Code_Pairs);
    REQUIRE_EQ(pairsWarnings.size(), 1);
    CHECK_EQ(pairsWarnings[0].location.begin.line, 20);
    // `ipairs({ 1 })` iterates a literal no other branch does
    CHECK_EQ(warningsWithCode(result, LintWarning::Code_Ipairs).size(), 1);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "LuaIteratorsReportsPairsAndIpairsSeparately")
{
    const std::string source = R"(
local t = { 1, 2 }
for k in pairs(t) do print(k) end
for i in ipairs(t) do print(i) end
local next_pair = pairs
return next_pair
)";

    LintResult all = lint(source);
    CHECK_EQ(countWarnings(all, LintWarning::Code_Pairs), 2);
    CHECK_EQ(countWarnings(all, LintWarning::Code_Ipairs), 1);

    // each part can be turned off alone, and turning off the group turns off both
    LintResult noPairs = lint("--!nolint Pairs\n" + source);
    CHECK_EQ(countWarnings(noPairs, LintWarning::Code_Pairs), 0);
    CHECK_EQ(countWarnings(noPairs, LintWarning::Code_Ipairs), 1);

    LintResult noGroup = lint("--!nolint LuaIterators\n" + source);
    CHECK_EQ(countWarnings(noGroup, LintWarning::Code_Pairs), 0);
    CHECK_EQ(countWarnings(noGroup, LintWarning::Code_Ipairs), 0);

    // a local named `pairs` is someone else's function
    LintResult shadowed = lint("local function pairs(t) return next, t end\nfor k in pairs({}) do print(k) end\n");
    CHECK_EQ(countWarnings(shadowed, LintWarning::Code_Pairs), 0);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "LuaIdiomLintsSkipLuaModules")
{
    const std::string source = R"(
local t = { 1, 2 }
for k, v in pairs(t) do print(k, v) end
for i, v in ipairs(t) do print(i, v) end
local flag = #t > 1
local label = flag and "many" or "one"
return label
)";

    auto luaIdioms = [&](const ModuleName& name, Language language)
    {
        fileResolver.source[name] = source;
        configResolver.configFiles[name].language = language;
        size_t count = 0;
        for (const LintWarning& warning : lintModule(name).warnings)
        {
            bool isLuaIdiom = warning.code == LintWarning::Code_Pairs || warning.code == LintWarning::Code_Ipairs ||
                              warning.code == LintWarning::Code_LuaAndOr;
            if (isLuaIdiom)
                count++;
        }
        return count;
    };

    // A Lua module has no generalized iteration or if-expressions to use instead
    CHECK_EQ(luaIdioms("game/a", Language::Luau), 3);
    CHECK_EQ(luaIdioms("game/b", Language::Lua), 0);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "MisleadingAndOrUsesTheMiddleOperandsType")
{
    LintResult result = lint(R"(
local function f(c: boolean, maybe: boolean?, count: number)
    local a = c and maybe or 1
    local b = c and count or 0
    return a, b
end
return f
)");

    std::vector<LintWarning> misleading;
    for (const LintWarning& warning : result.warnings)
        if (warning.code == LintWarning::Code_MisleadingAndOr)
            misleading.push_back(warning);

    // only `maybe` can be falsy; LuaAndOr reports both, at the same places
    REQUIRE_EQ(misleading.size(), 1);
    CHECK_EQ(misleading[0].location.begin.line, 2);
    CHECK_EQ(misleading[0].text, "an 'a and b or c' expression is misleading when 'b' is falsy, use 'if a then b else c' instead");
    CHECK_EQ(countWarnings(result, LintWarning::Code_LuaAndOr), 2);
}

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): an `or` that leaves has no value to pick
TEST_CASE_FIXTURE(BuiltinsFixture, "AndOrThatLeavesIsNotATernary")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    LintResult result = lint(R"(
for _, entry in { "hp=10", "broken" } do
    local key, value = string.match(entry, "^(%a+)=(%d+)$")
    key and value or continue
    print(key, value)
end

local function first(list: { string }): string?
    local item = list[1]
    item and #item > 0 or return nil
    local label = item and item:upper() or (do return nil)
    return label
end
local function describe(name: string?)
    return name and name:upper() or "nobody"
end
return first, describe
)");

    CHECK_EQ(countWarnings(result, LintWarning::Code_MisleadingAndOr), 0);
    // Only the ternary in `describe`
    std::vector<LintWarning> luaAndOr = warningsWithCode(result, LintWarning::Code_LuaAndOr);
    REQUIRE_EQ(luaAndOr.size(), 1);
    CHECK_EQ(luaAndOr[0].location.begin.line, 14);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "AndOrUsedAsBooleanLogicIsNotATernary")
{
    LintResult result = lint(R"(
local function f(err: string?, a: number, b: number, flag: boolean?)
    if err and err:match("ERR") or err and err:match("PANIC") then
        print(err)
    end
    local ordered = a == b and flag or a < b
    local negated = not (flag and err or nil)
    local ternary = a > 0 and flag or false
    local value = a > 0 and flag or 0
    return ordered, negated, ternary, value
end
return f
)");

    // only `value` is a ternary: the rest are conditions, or end in a comparison or a boolean, where falling through to
    // the last operand when the middle one is false is the point
    std::vector<LintWarning> found;
    for (const LintWarning& warning : result.warnings)
        if (warning.code == LintWarning::Code_LuaAndOr || warning.code == LintWarning::Code_MisleadingAndOr)
            found.push_back(warning);

    REQUIRE_EQ(found.size(), 2);
    CHECK_EQ(found[0].location.begin.line, 8);
    CHECK_EQ(found[1].location.begin.line, 8);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "MisleadingAndOrKnowsNoneIsFalsy")
{
    LintResult result = lint(R"(
local function f(c: boolean, gone: none | number)
    local a = c and none or 1
    local b = c and gone or 2
    return a, b
end
return f
)");

    std::vector<LintWarning> misleading;
    for (const LintWarning& warning : result.warnings)
        if (warning.code == LintWarning::Code_MisleadingAndOr)
            misleading.push_back(warning);

    REQUIRE_EQ(misleading.size(), 2);
    CHECK_EQ(misleading[0].text, "this 'a and b or c' always evaluates to 'c' because 'b' is None, use 'if a then b else c' instead");
    CHECK_EQ(misleading[1].text, "an 'a and b or c' expression is misleading when 'b' is falsy, use 'if a then b else c' instead");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "LuaAndOrReportsEveryAndOr")
{
    LintResult result = lint(R"(
local c = math.random() > 0.5
local a = c and 1 or 2
local b = c and false or true
local d = (c and 1) or 2
return a, b, d
)");

    // - the parenthesized form is left alone, as MisleadingAndOr does
    // - `c and false or true` ends in a boolean, so it's logic, not a ternary; MisleadingAndOr still reports the `false`
    REQUIRE_EQ(countWarnings(result, LintWarning::Code_LuaAndOr), 1);
    CHECK_EQ(countWarnings(result, LintWarning::Code_MisleadingAndOr), 1);

    for (const LintWarning& warning : result.warnings)
        if (warning.code == LintWarning::Code_LuaAndOr)
            CHECK_EQ(warning.text, "'a and b or c' gives 'c' whenever 'b' is falsy, not only when 'a' is; use 'if a then b else c'");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "SelfAssignmentReportsFieldsOnlyInStrict")
{
    const std::string source = R"(
local x = 1
local t = { x = 1 }
local a, b = 1, 2
x = x
t.x = t.x
a, b = b, a
a, b = a, 3
return x, t, a, b
)";

    LintResult nonstrict = lint("--!nonstrict" + source);
    REQUIRE_EQ(countWarnings(nonstrict, LintWarning::Code_SelfAssignment), 2);

    std::vector<LintWarning> found;
    for (const LintWarning& warning : nonstrict.warnings)
        if (warning.code == LintWarning::Code_SelfAssignment)
            found.push_back(warning);
    CHECK_EQ(found[0].text, "Assigning 'x' to itself does nothing; did you mean to assign something else?");
    CHECK_EQ(found[1].location.begin.line, 7);

    // a field can be assigned to itself to run its `__newindex`, so only strict reports it
    LintResult strict = lint("--!strict" + source);
    CHECK_EQ(countWarnings(strict, LintWarning::Code_SelfAssignment), 3);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "DeadStoreReportsComputedValuesOverwrittenUnread")
{
    LintResult result = lint(R"(
local function f(a: number, b: boolean)
    local x = a * 2
    x = a + 1

    local y = math.random()
    print(y)
    y = math.random()

    local z = 0
    z = math.random()

    local w = math.random()
    if b then print(w) end
    w = math.random()

    local u = math.random()
    local read_later = function() return u end
    u = math.random()

    local q = math.random()
    for _ = 1, 3 do
        if b then break end
    end
    q = math.random()

    local r = math.random()
    if b then return end
    r = math.random()

    return x, y, z, w, u, read_later, q, r
end
return f
)");

    std::vector<LintWarning> found;
    for (const LintWarning& warning : result.warnings)
        if (warning.code == LintWarning::Code_DeadStore)
            found.push_back(warning);

    // - `y` and `w` are read first, `z` starts as a plain default, `u` is read by a closure
    // - `q`: the `break` leaves the inner loop, not the block, so the store is still dead
    // - `r`: the `return` might be taken, so what follows it might not run
    REQUIRE_EQ(found.size(), 2);
    CHECK_EQ(found[0].text, "The value stored in 'x' here is never read: line 4 overwrites it first; did you forget to use it?");
    CHECK_EQ(found[0].location.begin.line, 2);
    CHECK_EQ(found[1].location.begin.line, 20);
}

TEST_CASE_FIXTURE(Fixture, "ForRangeReportsStepsAwayFromTheEnd")
{
    LintResult result = lint(R"(
local t = { 1, 2, 3 }
for i = 1, 10, -1 do print(i) end
for i = 1, #t, -1 do print(i) end
for i = 10, 1, 1 do print(i) end
for i = #t, 1, 1 do print(i) end
for i = 10, 1, -1 do print(i) end
for i = 1, 10, 2 do print(i) end
for i = #t, 1, -1 do print(i) end
)");

    // Luwu: OneLineStatement also reports each one-line loop
    result.warnings = warningsWithCode(result, LintWarning::Code_ForRange);

    REQUIRE_EQ(result.warnings.size(), 4);
    CHECK_EQ(
        result.warnings[0].text,
        "For loop counts down but ends above where it starts, so it never runs; did you mean to swap the bounds?"
    );
    CHECK_EQ(
        result.warnings[2].text,
        "For loop counts up but ends below where it starts, so it never runs; did you mean to swap the bounds, or step by -1?"
    );
}

TEST_CASE_FIXTURE(BuiltinsFixture, "OptimizationHintLoopPartsAreSilencedOverTheBinding")
{
    ScopedFastFlag attributes{FFlag::LuwuAttributesEverywhere, true};

    LintResult result = lint(R"(
local function f(lines: { string }, _queue: { number })
    @[nolint(LoopConcat)]
    local quiet = ""
    @[nolint(OptimizationHint)]
    const state = { text = "", queue = {} }
    local loud = ""
    for _, line in lines do
        quiet ..= line
        state.text ..= line
        table.remove(state.queue, 1)
        loud ..= line
    end
    return quiet, state, loud
end

return f
)");

    // only `loud` is reported, and the help names the binding to put the attribute over
    REQUIRE_EQ(result.warnings.size(), 1);
    CHECK_EQ(result.warnings[0].code, LintWarning::Code_LoopConcat);
    CHECK(result.warnings[0].text.find("'loud' in a loop is O(n²)") != std::string::npos);
    CHECK(result.warnings[0].text.find("  - Add '@[nolint(LoopConcat)]' over 'loud' to silence") != std::string::npos);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "OptimizationHintLoopPartsGiveTheCostOfTheLoopNest")
{
    LintResult result = lint(R"(
local function f(rows: { { string } }, queue: { number })
    local all = ""
    for _, row in rows do
        local line = ""
        for _, cell in row do
            all ..= cell
            line ..= cell
            table.remove(queue, 1)
        end
        all ..= "\n"
    end
    for _ = 1, 10 do
        for _ = 1, 10 do
            for _ = 1, 10 do
                for _ = 1, 10 do
                    for _ = 1, 10 do
                        all ..= "."
                    end
                end
            end
        end
    end
    return all
end

return f
)");

    REQUIRE_EQ(result.warnings.size(), 5);

    // outlives both loops: n² cells, each copying a string n² long
    CHECK_EQ(
        result.warnings[0].text,
        "Appending to 'all' in a loop is O(n⁴) because it copies the string every iteration\n\n"
        "Help (expensive loop concat):\n"
        "  - Consider building an array of strings and 'table.concat' when finished\n"
        "  - If size is known up front, use a `buffer` instead\n"
        "  - Add '@[nolint(LoopConcat)]' over 'all' to silence"
    );
    // declared in the outer loop, so it starts over every row
    CHECK(result.warnings[1].text.find("'line' in a loop is O(n³)") != std::string::npos);
    CHECK_EQ(
        result.warnings[2].text,
        "Removing the first element of 'queue' in a loop is O(n⁴) because it moves every other element every iteration\n\n"
        "Help (expensive loop remove):\n"
        "  - Keep the index of the next item instead of removing it: `local item = queue[head]; head += 1`\n"
        "  - Leave taken items in place: nils at the start of a table break `#queue`\n"
        "  - For a queue that keeps filling: push onto `inbox`, pop from the end of `outbox`, refill `outbox` from `inbox` reversed\n"
        "  - Add '@[nolint(InefficientTableRemove)]' over the function to silence"
    );
    CHECK(result.warnings[3].text.find("'all' in a loop is O(n²)") != std::string::npos);
    CHECK(result.warnings[4].text.find("'all' in a loop is O(n¹⁰)") != std::string::npos);
}

// Luwu: one loop's O(n²) is a hint unless the code asks for speed; O(n³) and worse are always full warnings
TEST_CASE_FIXTURE(BuiltinsFixture, "OptimizationHintSingleLoopsAreHintsUnlessTheCodeAsksForSpeed")
{
    const char* source = R"(
local function f(rows: { { string } }, jobs: { number })
    local text = ""
    for _, row in rows do
        text ..= row[1]
        table.remove(jobs, 1)
        for _, cell in row do
            text ..= cell
        end
    end
    @native
    local function g()
        local fast = ""
        for _, row in rows do
            fast ..= row[1]
        end
        return fast
    end
    return text, g
end
return f
)";

    LintResult quiet = lint(source);
    REQUIRE_EQ(quiet.warnings.size(), 4);
    // one loop
    CHECK(quiet.warnings[0].hint);
    CHECK(quiet.warnings[1].hint);
    // two loops
    CHECK_FALSE(quiet.warnings[2].hint);
    // in an `@native` function
    CHECK_FALSE(quiet.warnings[3].hint);
    CHECK_EQ(
        quiet.warnings[1].text,
        "Removing the first element of 'jobs' in a loop is O(n²) because it moves every other element every iteration\n\n"
        "Help (expensive loop remove):\n"
        "  - Keep the index of the next item instead of removing it: `local item = jobs[head]; head += 1`\n"
        "  - Leave taken items in place: nils at the start of a table break `#jobs`\n"
        "  - For a queue that keeps filling: push onto `inbox`, pop from the end of `outbox`, refill `outbox` from `inbox` reversed\n"
        "  - Add '@[nolint(InefficientTableRemove)]' over the function to silence"
    );

    for (const char* directive : {"--!optimize 2\n", "--!native\n"})
    {
        INFO(directive);
        LintResult fast = lint(std::string(directive) + source);
        size_t loopWarnings = 0;
        for (const LintWarning& warning : fast.warnings)
        {
            bool loopHint = warning.code == LintWarning::Code_LoopConcat || warning.code == LintWarning::Code_InefficientTableRemove;
            if (!loopHint)
                continue;
            ++loopWarnings;
            CHECK_FALSE(warning.hint);
        }
        CHECK_EQ(loopWarnings, 4);
    }
}

TEST_CASE_FIXTURE(BuiltinsFixture, "LintAttributesScopeWarnings")
{
    ScopedFastFlag cstAttr{FFlag::LuauCstAttr, true};
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    // attributes on classes and class members
    ScopedFastFlag attributesEverywhere{FFlag::LuwuAttributesEverywhere, true};

    LintResult result = lint(R"(--!nolint LocalUnused
local function build(names: { string }): string
    local s = ""
    for _, n in names do s ..= n end
    return s
end

@[nolint(LoopConcat)]
local function quiet(names: { string }): string
    local s = ""
    for _, n in names do s ..= n end
    return s
end

@[lint(LocalUnused)]
local function loud()
    local unused = 1
    @[nolint]
    local function inner()
        local alsoUnused = 2
    end
    return inner
end

class Cat(name: string)
    @[nolint(OptimizationHint)]
    function names(self, names: { string }): string
        local s = ""
        for _, n in names do s ..= n end
        return s
    end
end

@[nolint(LocalUnused)]
class Quiet(n: number)
    @[lint(LocalUnused)]
    function loudAgain(self)
        local unused = 1
    end
end

@[nolint(LoopConcats)]
local function typo() end

return build, quiet, loud, Cat, Quiet, typo
)");

    // - `build`: the module turns off LocalUnused, LoopConcat stays on
    // - `quiet`: LoopConcat turned off
    // - `loud`: LocalUnused turned back on, then everything off again in `inner`
    // - `Cat.names`: OptimizationHint turned off, which takes its parts with it
    // - `Quiet.loudAgain`: on again inside a class that turns it off
    // - `typo`: not a lint, with a suggestion
    // - `inner`'s bare `@[nolint]` is reported by BareNolint
    // Luwu: OneLineStatement also reports the one-line loops; this test is about the scopes, so those are left out
    result.warnings.erase(
        std::remove_if(
            result.warnings.begin(),
            result.warnings.end(),
            [](const LintWarning& warning)
            {
                return warning.code == LintWarning::Code_OneLineStatement;
            }
        ),
        result.warnings.end()
    );
    REQUIRE(5 == result.warnings.size());
    CHECK_EQ(result.warnings[0].code, LintWarning::Code_LoopConcat);
    CHECK_EQ(3, result.warnings[0].location.begin.line);
    CHECK_EQ(result.warnings[1].code, LintWarning::Code_LocalUnused);
    CHECK_EQ(16, result.warnings[1].location.begin.line);
    CHECK_EQ(result.warnings[2].code, LintWarning::Code_BareNolint);
    CHECK_EQ(17, result.warnings[2].location.begin.line);
    CHECK_EQ(result.warnings[3].code, LintWarning::Code_LocalUnused);
    CHECK_EQ(37, result.warnings[3].location.begin.line);
    CHECK_EQ(result.warnings[4].code, LintWarning::Code_CommentDirective);
    CHECK_EQ(result.warnings[4].text, "nolint attribute refers to unknown lint rule 'LoopConcats'; did you mean 'LoopConcat'?");
}

TEST_CASE_FIXTURE(Fixture, "BareNolintAsksForLintNames")
{
    ScopedFastFlag cstAttr{FFlag::LuauCstAttr, true};

    LintResult bare = lint(R"(--!nolint
local unused = 1
@nolint
local function f()
    local alsoUnused = 2
end
@[nolint]
local function g() end
return f, g
)");

    // everything else is off; only the three bare `nolint`s are reported
    REQUIRE(3 == bare.warnings.size());
    CHECK_EQ(bare.warnings[0].code, LintWarning::Code_BareNolint);
    CHECK_EQ(
        bare.warnings[0].text,
        "'--!nolint' without lint names turns off every lint; did you forget to specify lints? Name them ('--!nolint LocalUnused'), or write "
        "'--!nolint All' to turn them all off on purpose"
    );
    CHECK_EQ(bare.warnings[1].code, LintWarning::Code_BareNolint);
    CHECK_EQ(
        bare.warnings[1].text,
        "'@nolint' without lint names turns off every lint in here; did you forget to specify lints? Name them ('@[nolint(LocalUnused)]'), or "
        "write '@[nolint(All)]' to turn them all off on purpose"
    );
    CHECK_EQ(bare.warnings[2].code, LintWarning::Code_BareNolint);

    // on purpose: `--!nolint All`, before or after a bare one, turns off everything, BareNolint included
    LintResult allowed = lint(R"(--!nolint
--!nolint All
@nolint
local function f()
    local unused = 1
end
return f
)");
    CHECK(0 == allowed.warnings.size());

    // `@[nolint(All)]` does the same inside a function, and `@[lint(All)]` isn't allowed
    LintResult scoped = lint(R"(
local unused = 1
@[nolint(All)]
local function f()
    local alsoUnused = 2
end
@[lint(All)]
local function g() end
return f, g
)");
    REQUIRE(2 == scoped.warnings.size());
    CHECK_EQ(scoped.warnings[0].code, LintWarning::Code_LocalUnused);
    CHECK_EQ(1, scoped.warnings[0].location.begin.line);
    CHECK_EQ(scoped.warnings[1].code, LintWarning::Code_CommentDirective);
    CHECK_EQ(scoped.warnings[1].text, "'All' can only turn lints off; name the lints to turn on, like '@[lint(LocalUnused)]'");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "RemoveWhileIterating")
{
    LintResult result = lint(R"(
local function f(t: { number })
    for i, v in ipairs(t) do
        if v > 1 then table.remove(t, i) end
    end
    for i = 1, #t do
        if t[i] == 0 then table.remove(t, i) end
    end
    for i, v in t do
        table.remove(t, i)
    end

    -- leaving right after the remove, or iterating backwards, is fine
    for i = 1, #t do
        if t[i] == 0 then
            table.remove(t, i)
            break
        end
    end
    for i = #t, 1, -1 do
        if t[i] == 0 then table.remove(t, i) end
    end
end
return f
)");

    std::vector<LintWarning> found = warningsWithCode(result, LintWarning::Code_RemoveWhileIterating);
    REQUIRE(3 == found.size());
    CHECK_EQ(3, found[0].location.begin.line);
    CHECK_EQ(
        found[0].text,
        "Removing element 'i' from 't' while iterating it forwards skips the element after it, which moves into slot 'i'; iterate backwards "
        "('for i = #t, 1, -1 do') or build a new table"
    );
    CHECK_EQ(6, found[1].location.begin.line);
    CHECK_EQ(9, found[2].location.begin.line);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "LoopVariableWrite")
{
    LintResult result = lint(R"(
local function f(xs: { number }, m: { [string]: number })
    for i = 1, 10 do
        if i == 2 then i = 5 end
    end
    for _, v in xs do
        v += 1
    end
    for k, v in m do
        v = 0
    end

    -- reusing the variable as a scratch value is fine
    for _, line in m do
        line = line * 2
        print(line)
    end
end
return f
)");

    std::vector<LintWarning> found = warningsWithCode(result, LintWarning::Code_LoopVariableWrite);
    REQUIRE(3 == found.size());
    CHECK_EQ(
        found[0].text,
        "Assigning to the loop variable 'i' doesn't change which iteration runs next; use a 'while' loop to control the counter"
    );
    CHECK_EQ(
        found[1].text,
        "Assigning to 'v' only changes the loop's copy, and nothing reads it afterwards; to change the table, write through the table instead"
    );
    CHECK_EQ(
        found[2].text,
        "Assigning to 'v' only changes the loop's copy, and nothing reads it afterwards; to change the table, write through the table instead "
        "('m[k] = ...')"
    );
}

TEST_CASE_FIXTURE(BuiltinsFixture, "loop_variable_write_fix_writes_through_the_table")
{
    auto fixed = [this](const std::string& source)
    {
        LintResult result = lint(source);
        result.warnings = warningsWithCode(result, LintWarning::Code_LoopVariableWrite);
        return applyLintFix(source, result);
    };

    CHECK(
        fixed("return function(m: { [string]: number }) for k, v in m do v = 0 end end") ==
        "return function(m: { [string]: number }) for k, v in m do m[k] = 0 end end"
    );
    CHECK(
        fixed("return function(m: { [string]: number }) for k, v in m do v += 1 end end") ==
        "return function(m: { [string]: number }) for k, v in m do m[k] += 1 end end"
    );

    // the loop has no name for the key
    CHECK(fixed("return function(m: { [string]: number }) for _, v in m do v = 0 end end") == std::nullopt);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "misspelled_lint_names_have_a_fix")
{
    auto fixed = [this](const std::string& source)
    {
        LintResult result = lint(source);
        result.warnings = warningsWithCode(result, LintWarning::Code_CommentDirective);
        return applyLintFix(source, result);
    };

    CHECK(fixed("--!lint LocalUnsed\n") == "--!lint LocalUnused\n");
    CHECK(fixed("@[nolint(LocalUnsed)]\nlocal function f() end\nf()") == "@[nolint(LocalUnused)]\nlocal function f() end\nf()");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "IteratedTableWrite")
{
    LintResult result = lint(R"(
local function f(xs: { number }, m: { [string]: number })
    for k, v in pairs(m) do
        m[k] = nil
        m[k .. "x"] = v
    end
    for k, v in m do
        m.extra = v
    end

    -- the loop's own key, and the existing elements of an array, are fine
    for k, v in m do
        m[k] = v + 1
    end
    for i, v in xs do
        xs[i + 1] = v
    end
end
return f
)");

    std::vector<LintWarning> found = warningsWithCode(result, LintWarning::Code_IteratedTableWrite);
    REQUIRE(2 == found.size());
    CHECK_EQ(4, found[0].location.begin.line);
    CHECK_EQ(
        found[0].text,
        "Writing a key of 'm' other than 'k' while iterating it is undefined: the loop may skip or repeat entries; collect the changes and "
        "apply them after the loop"
    );
    CHECK_EQ(7, found[1].location.begin.line);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "ForeverLoopReadsIsPatterns")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::DebugLuwuMatchExpressions, true}};

    LintResult result = lint(R"(
class Done
end
local function wait(state: unknown)
    repeat
    until state is Done
    while state is not "done" | nil do
    end
end
local function poll(state: unknown, read: () -> unknown)
    repeat
        state = read()
    until state is Done
end
return wait, poll
)");

    std::vector<LintWarning> found = warningsWithCode(result, LintWarning::Code_ForeverLoop);
    REQUIRE(2 == found.size());
    CHECK_EQ(found[0].location.begin.line, 4);
    CHECK_EQ(found[1].location.begin.line, 6);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "ForeverLoop")
{
    LintResult result = lint(R"(
local function f(xs: { number }, n: number)
    local i = 1
    while i <= #xs do
        print(xs[i])
    end
    local done = false
    repeat print("x") until done

    -- quiet: the counter changes, a constant condition, a closure can change it, a yield, a call changes the length
    local j = 1
    while j <= n do j += 1 end
    while true do print("service") end
    local running = true
    local function stop() running = false end
    while running do print("y") end
    local k = 1
    while k <= n do coroutine.yield() end
    local queue = {1}
    while #queue > 0 do table.remove(queue) end
    repeat local line = tostring(n) until line == ""
    return stop
end
return f
)");

    std::vector<LintWarning> found = warningsWithCode(result, LintWarning::Code_ForeverLoop);
    REQUIRE(2 == found.size());
    CHECK_EQ(3, found[0].location.begin.line);
    CHECK_EQ(found[0].text, "Nothing in this loop changes 'i', so once it starts it never stops; did you forget to update it?");
    CHECK_EQ(7, found[1].location.begin.line);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "UselessLoop")
{
    LintResult result = lint(R"(
local function f(xs: { number }): number?
    for _, x in xs do
        if x > 1 then return x else return nil end
    end
    while true do
        print("a")
        break
    end
    for i = 1, #xs do
        return xs[i]
    end

    -- quiet: taking the first item, and a path that continues
    for _, x in xs do
        return x
    end
    for _, x in xs do
        if x > 1 then continue end
        return x
    end
    return nil
end
return f
)");

    std::vector<LintWarning> found = warningsWithCode(result, LintWarning::Code_UselessLoop);
    REQUIRE(3 == found.size());
    CHECK_EQ(2, found[0].location.begin.line);
    CHECK_EQ(5, found[1].location.begin.line);
    CHECK_EQ(9, found[2].location.begin.line);
}

// Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): the loop lints see a comprehension's loops
TEST_CASE_FIXTURE(BuiltinsFixture, "LoopLintsSeeTableComprehensions")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuTableComprehensions, true},
        {FFlag::LuwuDoExpr, true},
    };

    LintResult result = lint(R"(
local a = { for i = 1, 10 give (do break) }
local b = { for i = 10, 1 give i }
local c = { for i = 1, 10 give if i > 3 then (do break) else i }
local d = { for _, v in {1, 2} give v * 2 }
return a, b, c, d
)");

    std::vector<LintWarning> useless = warningsWithCode(result, LintWarning::Code_UselessLoop);
    REQUIRE(1 == useless.size());
    CHECK_EQ(1, useless[0].location.begin.line);

    std::vector<LintWarning> range = warningsWithCode(result, LintWarning::Code_ForRange);
    REQUIRE(1 == range.size());
    CHECK_EQ(2, range[0].location.begin.line);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "StringIndexZero")
{
    LintResult result = lint(R"(
local function f(s: string)
    return s:byte(0), string.sub(s, 0, 3), s:sub(1, 3), string.byte(s, 1)
end
return f
)");

    std::vector<LintWarning> found = warningsWithCode(result, LintWarning::Code_StringIndexZero);
    REQUIRE(2 == found.size());
    CHECK_EQ(found[0].text, "Strings are indexed from 1: 'byte' at 0 is before the first character and returns nothing");
    CHECK_EQ(
        found[1].text,
        "Strings are indexed from 1: 'sub' treats a start of 0 as 1, so an end index written for 0-based indexing is one character short"
    );
}

TEST_CASE_FIXTURE(BuiltinsFixture, "NewValueComparison")
{
    LintResult result = lint(R"(
local function f(t: { number }, g: () -> ())
    return t == {}, t ~= {}, g == function() end, t == t
end
return f
)");

    std::vector<LintWarning> found = warningsWithCode(result, LintWarning::Code_NewValueComparison);
    REQUIRE(3 == found.size());
    CHECK_EQ(
        found[0].text,
        "This comparison is always false: a table literal makes a new table, which is never equal to another value; to check whether a "
        "table is empty, use 'next(t) == nil'"
    );
    CHECK(found[1].text.find("always true") != std::string::npos);
    CHECK_EQ(
        found[2].text, "This comparison is always false: a function literal makes a new function, which is never equal to another value"
    );
}

TEST_CASE_FIXTURE(BuiltinsFixture, "TableTruthiness")
{
    LintResult result = lint(R"(
type Options = { verbose: boolean }

local function f(xs: { number }, m: { [string]: number }, opts: Options, maybe: { number }?, lookup: { [string]: { number } })
    if xs then print("a") end
    if not m then print("b") end
    local results = {}
    if results then print("c") end

    -- quiet: a record (a defensive check), an optional table, a map read and a local reassigned from one
    if opts then print("d") end
    if maybe then print("e") end
    if lookup.x then print("f") end
    local rows = lookup["k"]
    if rows then print("g") end
    local later = {}
    later = lookup["k"]
    if later then print("h") end
end
return f
)");

    std::vector<LintWarning> found = warningsWithCode(result, LintWarning::Code_TableTruthiness);
    REQUIRE(3 == found.size());
    CHECK_EQ(
        found[0].text,
        "'xs' is a table, which is truthy even when it's empty; to check whether it has entries, use 'next(xs) ~= nil' (or '#xs > 0' for an "
        "array)"
    );
    CHECK_EQ(found[1].text, "'not m' is always false: a table is truthy even when it's empty; to check whether 'm' is empty, use 'next(m) == nil'");
    CHECK_EQ(7, found[2].location.begin.line);
}

// Luwu If Local (rfcs/control-flow/if-local.md): a binding passes when its value is truthy, so binding a table always passes
TEST_CASE_FIXTURE(BuiltinsFixture, "TableTruthinessIfLocal")
{
    ScopedFastFlag luwuIfLocal{FFlag::LuwuIfLocal, true};

    LintResult result = lint(R"(
local function f(xs: { number }, maybe: { number }?)
    if local t = xs then print(t) end
    if local n = 1 when xs then print(n) end
    if local m = maybe then print(m) end
end
return f
)");

    std::vector<LintWarning> found = warningsWithCode(result, LintWarning::Code_TableTruthiness);
    REQUIRE_EQ(found.size(), 2);
    CHECK_EQ(found[0].location.begin.line, 2);
    CHECK_EQ(found[1].location.begin.line, 3);
}

// Luwu try expressions: hinted calls outside a `try`, where `@[lint(UncaughtErrors)]` turns the lint on
TEST_CASE_FIXTURE(BuiltinsFixture, "UncaughtErrors")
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
    };

    LintResult result = lint(R"(
type NotFound = { kind: "NotFound" }
local function read(path: string): string ! NotFound
    return path
end
local function guess(path: string): string ! unknown
    return path
end
local function check(path: string)
    if #path == 0 then
        error("empty path")
    end
    return path
end
local function run(f: () -> string)
    return f()
end

@[lint(UncaughtErrors)]
local function load(path: string)
    local a = read(path)
    local b = check(path)
    local c = try read(path)
    local d = guess(path)
    local e = try run(function()
        return read(path)
    end)
    return a, b, c, d, e
end

local outside = read("x")
return load, outside
)");

    std::vector<LintWarning> found = warningsWithCode(result, LintWarning::Code_UncaughtErrors);
    REQUIRE_EQ(found.size(), 3);
    CHECK_EQ(found[0].text.find("'read' can raise NotFound; write 'try' before the call to handle it"), 0);
    CHECK_NE(found[0].text.find("https://luwu.org/guide/error-handling.html#catching-failures"), std::string::npos);
    CHECK_EQ(found[0].location.begin.line, 20);
    CHECK_EQ(found[1].text.find("'check' can raise string; write 'try' before the call to handle it"), 0);
    // a `try` around the call that creates a function doesn't cover the function's body
    CHECK_EQ(found[2].location.begin.line, 25);
}

// Luwu try expressions: a condition that is only a `try` never fails because `Ok` and `Err` are both truthy
TEST_CASE_FIXTURE(BuiltinsFixture, "TryTruthiness")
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
    };

    LintResult result = lint(R"(
local function read(path: string): boolean
    return #path > 0
end
local n = 0
if try read("a") then
    n += 1
elseif not try read("a very long path that does not fit in a short message") then
    n += 2
end
while (try read("b")) do
    n += 3
end
repeat
    n += 4
until try read("c") and n > 2
local m = if n > 1 then 1 elseif try read("d") then 2 else 3

local kept = try read("e")
if n > 1 and try read("f") then
    n += 5
end
if read("g") then
    n += 6
end
if (try read("h")).ok then
    n += 7
end
return n, m, kept
)");

    std::vector<LintWarning> found = warningsWithCode(result, LintWarning::Code_TryTruthiness);
    REQUIRE_EQ(found.size(), 5);

    CHECK_EQ(found[0].location, Location{{5, 3}, {5, 16}});
    CHECK_NE(found[0].text.find("'try read(\"a\")' is always truthy"), std::string::npos);
    CHECK_NE(found[0].text.find("https://luwu.org/guide/error-handling.html#keeping-the-outcome-as-a-value"), std::string::npos);

    // the message shortens a long call and says that `not` makes the condition always false
    CHECK_EQ(found[1].location.begin, Position{7, 7});
    CHECK_NE(found[1].text.find("'not try read(...)' is always false"), std::string::npos);

    CHECK_EQ(found[2].location.begin, Position{10, 7});
    // `try` takes the whole `and`
    CHECK_NE(found[3].text.find("'try read(\"c\") and n > 2' is always truthy"), std::string::npos);
    CHECK_EQ(found[4].location.begin.line, 16);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `is Ok` is how to test the result when `?` is off, and a
// pattern inside the `try` moves out of it
TEST_CASE_FIXTURE(BuiltinsFixture, "TryTruthinessWithPatterns")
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
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::DebugLuwuMatchExpressions, true},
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
        {"if try foo() then end", "if (try foo()) is Ok then", true},
        {"if not try foo() then end", "if (try foo()) is not Ok then", true},
        {"while true do break if try foo() end", "break if (try foo()) is Ok", true},
        {"while true do continue if not try foo() end", "continue if (try foo()) is not Ok", true},
        {"do return if try foo() end", "return if (try foo()) is Ok", true},
        {"do return 1, 2 if try foo() end", "return ... if (try foo()) is Ok", true},

        {"if try foo() is Ok then end", "if (try foo()) is Ok then"},
        {"if try foo() is not Ok then end", "if (try foo()) is not Ok then"},
        {"if not try foo() is Ok then end", "if (try foo()) is not Ok then"},
        {"if not try foo() is not Err then end", "if (try foo()) is Err then"},
        {"if try foo() is Ok | Err then end", "if (try foo()) is Ok | Err then"},
        {"if try foo() is Ok and x then end", "if (try foo()) is Ok and x then"},
        {"while true do break if try foo() is Err end", "break if (try foo()) is Err"},
        {"repeat until try foo() is Err", "until (try foo()) is Err"},
        {"local y = if try foo() is Ok then 1 else 2", "if (try foo()) is Ok then"},

        {"if (try foo()) is Ok then end", nullptr},
        {"if (try foo()) is Ok(v) then foo(v) end", nullptr},
        {"while true do break if (try foo()) is Err end", nullptr},
        {"if const r = try foo() when r is Ok then end", nullptr},
        {"while const r = try foo() when r is Ok do end", nullptr},
        {"local y = if const r = try foo() when r is Ok then 1 else 2", nullptr},
        {"for i = 1, 3 when try foo() do end", nullptr},
        {"local y = try foo() case is Ok(v) then v else nil", nullptr},
    };

    for (const Case& c : cases)
    {
        INFO(c.source);
        LintResult result = lint(std::string("local function foo(...: unknown): string\n    return 'a'\nend\nlocal x = foo()\n") + c.source);

        std::vector<LintWarning> found = warningsWithCode(result, LintWarning::Code_TryTruthiness);
        REQUIRE_EQ(found.size(), c.suggested ? 1 : 0);
        if (!c.suggested)
            continue;

        CHECK_NE(found[0].text.find("'" + std::string(c.suggested) + "'"), std::string::npos);
        CHECK_EQ(found[0].text.find("always") != std::string::npos, c.explained);
    }

    // A pattern for what the call returned has no result to move to
    LintResult result = lint("local function foo(): unknown\n    return 1\nend\nif try foo() is string then end");
    std::vector<LintWarning> found = warningsWithCode(result, LintWarning::Code_TryTruthiness);
    REQUIRE_EQ(found.size(), 1);
    CHECK_NE(found[0].text.find("'try foo() is string' is always truthy"), std::string::npos);
    CHECK_EQ(found[0].text.find("Did you mean"), std::string::npos);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "DiscardedResult")
{
    LintResult result = lint(R"(
@nodiscard
local function copy(t: { number }): { number }
    return table.clone(t)
end

@[nodiscard("it returns the new list")]
local function appended(t: { number }, v: number): { number }
    return table.clone(t)
end

local function f(xs: { number }, s: string)
    s:upper()
    string.gsub(s, "a", "b")
    tostring(1)
    copy(xs)
    appended(xs, 1)

    -- quiet: calls with an effect, results that are used, and results discarded on purpose
    math.random(1, 2)
    table.insert(xs, 1)
    local kept = copy(xs)
    const _ = copy(xs)
    const _ = s:upper()
    return kept
end
return f
)");

    std::vector<LintWarning> found = warningsWithCode(result, LintWarning::Code_DiscardedResult);
    REQUIRE(5 == found.size());
    CHECK_EQ(
        found[0].text,
        "'s:upper' returns a new string and doesn't change 's', so calling it without using the result does nothing; did you mean 's = "
        "s:upper(...)'? To discard the result on purpose, write 'const _ = s:upper(...)'"
    );
    CHECK_EQ(
        found[1].text,
        "'string.gsub' only returns a result, so calling it without using the result does nothing; use the result, or write 'const _ = "
        "string.gsub(...)' to discard it on purpose"
    );
    CHECK_EQ(found[3].text, "The result of 'copy' shouldn't be discarded; to discard it on purpose, write 'const _ = copy(...)'");
    CHECK_EQ(
        found[4].text,
        "The result of 'appended' shouldn't be discarded: it returns the new list; to discard it on purpose, write 'const _ = appended(...)'"
    );
}

TEST_CASE_FIXTURE(Fixture, "ConstLocalIsOffUntilAskedFor")
{
    ScopedFastFlag cstAttr{FFlag::LuauCstAttr, true};

    const std::string source = R"(
local a, b = 1, 2
local c = 3
c += 1
local function f() return a + b end
local g = function() end
local function h() end
h = g
const d = 4
return f, c, d
)";

    // off by default
    CHECK(warningsWithCode(lint(source), LintWarning::Code_ConstLocal).empty());

    // `--!lint ConstLocal`: everything never reassigned, but not `c` or `h`
    std::vector<LintWarning> found = warningsWithCode(lint("--!lint ConstLocal" + source), LintWarning::Code_ConstLocal);
    REQUIRE(3 == found.size());
    CHECK_EQ(found[0].text, "'a' and 'b' are immutable and can be marked 'const'");
    CHECK_EQ(found[1].text, "'f' should be a 'const function'");
    CHECK_EQ(found[2].text, "'g' is immutable and can be marked 'const'");

    // `--!nolint` wins over `--!lint`
    CHECK(warningsWithCode(lint("--!lint ConstLocal\n--!nolint ConstLocal" + source), LintWarning::Code_ConstLocal).empty());

    // a function can ask for it too, and only gets it inside
    LintResult scoped = lint(R"(
local x = 1
@[lint(ConstLocal)]
local function inner()
    local y = 2
    return x + y
end
return inner
)");
    std::vector<LintWarning> inScope = warningsWithCode(scoped, LintWarning::Code_ConstLocal);
    REQUIRE(2 == inScope.size());
    CHECK_EQ(3, inScope[0].location.begin.line);
    CHECK_EQ(4, inScope[1].location.begin.line);
}

TEST_CASE_FIXTURE(Fixture, "LintDirectiveNeedsAKnownLint")
{
    LintResult result = lint(R"(--!lint
--!lint All
--!lint ConstLocl
return 1
)");

    REQUIRE(3 == result.warnings.size());
    CHECK_EQ(result.warnings[0].text, "lint directive needs the lint to turn on, like '--!lint ConstLocal'");
    CHECK_EQ(result.warnings[1].text, "'All' can only turn lints off; name the lint to turn on, like '--!lint ConstLocal'");
    CHECK_EQ(result.warnings[2].text, "lint directive refers to unknown lint rule 'ConstLocl'; did you mean 'ConstLocal'?");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "ExtraArgumentsReportsDirectCalls")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    LintResult result = lint(R"(
--!strict
class Box
    value: string = ""
    function __init(self, value: string?)
        self.value = value or ""
    end
    function set(self, value: string)
        self.value = value
    end
end
local function greet(name: string?)
    print(name)
end
local function reset()
    print("reset")
end
local box = Box("a", "b")
box:set("c", 1)
Box.set(box, "d", 2)
greet("e", 3)
reset(4)
reset(5, 6)
reset(7, 8, 9)
)");

    std::vector<LintWarning> found = warningsWithCode(result, LintWarning::Code_ExtraArguments);
    REQUIRE(7 == found.size());
    CHECK_EQ(found[0].text, "'Box' takes 1 argument but this call passes 2");
    CHECK_EQ(found[0].location, Location(Position(17, 21), Position(17, 24)));
    CHECK_EQ(found[1].text, "'box:set' takes 1 argument but this call passes 2");
    CHECK_EQ(found[2].text, "'Box.set' takes 2 arguments but this call passes 3");
    CHECK_EQ(found[3].location, Location(Position(20, 11), Position(20, 12)));
    CHECK_EQ(found[4].text, "'reset' takes no arguments but this call passes 1");
    CHECK_EQ(found[5].text, "'reset' takes no arguments but this call passes 2");
    CHECK_EQ(found[6].text, "'reset' takes no arguments but this call passes 3");
    CHECK_EQ(found[6].location, Location(Position(23, 6), Position(23, 13)));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "ExtraArgumentsSuggestsOneList")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    LintResult result = lint(R"(
--!strict
type Content = string | { string }
class Paragraph
    function __init(self, content: Content?)
        print(content)
    end
end
local function words(text: string | { string })
    print(text)
end
local a = Paragraph("a", "b", "c")
words("d", "e")
-- already a table: the extras aren't more of the array
words({ "f" }, "g")
-- a call last counts as one argument
local b = Paragraph("h", tostring(1))
return a, b
)");

    std::vector<LintWarning> found = warningsWithCode(result, LintWarning::Code_ExtraArguments);
    REQUIRE(4 == found.size());
    CHECK_EQ(found[0].text, "'Paragraph' takes 1 argument but this call passes 3. Write 'Paragraph({ ... })' to pass them as one array");
    CHECK_EQ(found[0].location, Location(Position(11, 20), Position(11, 33)));
    CHECK_EQ(found[1].text, "'words' takes 1 argument but this call passes 2. Write 'words({ ... })' to pass them as one array");
    CHECK_EQ(found[2].text, "'words' takes 1 argument but this call passes 2");
    CHECK_EQ(found[3].location, Location(Position(16, 20), Position(16, 36)));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "ExtraArgumentsLeavesUncountedCallsAlone")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    LintResult result = lint(R"(
--!strict
class Point(public x: number, public y: number) end
local function one(n: number?)
    print(n)
end
local function any(...: number)
    print(...)
end
local function forward(...: number)
    one(1, ...)
end
local typed: (number?) -> () = one

-- `...` passes whatever the caller passed
forward(1, 2)
any(1, 2, 3)
-- a function passed as a value can be given more arguments: that's arity subtyping
table.sort({ 3, 1 }, function(a: number, b: number): boolean
    return a < b
end)
local ok = pcall(one, 1)
-- the type checker reports these
typed(1, 2)
local p = Point(1, 2, 3)
return ok, p
)");

    CHECK(warningsWithCode(result, LintWarning::Code_ExtraArguments).empty());
}

// Luwu Traits (rfcs/classes/traits.md): calling a trait runs its `__create`, which may hand its arguments on
TEST_CASE_FIXTURE(BuiltinsFixture, "ExtraArgumentsLeavesTraitFactoriesAlone")
{
    ScopedFastFlag flags[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    LintResult result = lint(R"(
--!strict
trait Component
    expect function render(self): string
    function __create(name: string): Component
        return Button(name)
    end
end
class Button(label: string) implements Component
    function render(self): string
        return self.label
    end
end
return Component("submit", 1)
)");

    CHECK(warningsWithCode(result, LintWarning::Code_ExtraArguments).empty());
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): a local that holds the nested class names the same thing
TEST_CASE_FIXTURE(BuiltinsFixture, "NestedShadowAcceptsALocalHoldingTheNestedClass")
{
    ScopedFastFlag _[3]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuNestedDeclarations, true}};

    LintResult result = lint(R"(
class List
    class Node
        class Deep end
    end
    class Other end
end
local L = List
local Node = L.Node
local Deep = Node.Deep
local Other = List.Node
)");

    // `Other` holds another class
    std::vector<LintWarning> found = warningsWithCode(result, LintWarning::Code_NestedShadow);
    REQUIRE_EQ(found.size(), 1);
    CHECK_EQ(found[0].location.begin.line, 5);
}

// Luwu Nested Declarations (rfcs/nested-declarations.md)
// Luwu Tags (rfcs/tags.md): a comparison that can't match is an error. A tag that only leaves its call may be fine.
TEST_CASE_FIXTURE(BuiltinsFixture, "RecursiveTagFlagsATagLeavingARecursiveCall")
{
    ScopedFastFlag flags[] = {{FFlag::LuwuClasses, true}, {FFlag::DebugLuwuTags, true}};

    const std::string recursive = R"(
local function walk(n: number): unknown
    tag Done
    if n == 0 then
        return Done
    end
    return walk(n - 1)
end
print(walk(3))
)";
    LintResult result = lint(recursive);
    std::vector<LintWarning> found = warningsWithCode(result, LintWarning::Code_RecursiveTag);
    REQUIRE_EQ(found.size(), 1);
    CHECK_EQ(found[0].location.begin.line, 2);
    CHECK(warningsWithCode(lint("--!nolint RecursiveTag\n" + recursive), LintWarning::Code_RecursiveTag).empty());

    LintResult outside = lint("tag Done\nlocal function walk(n: number): unknown\n    if n == 0 then\n        return Done\n    end\n    return walk(n - 1)\nend\nprint(walk(3))\n");
    CHECK(warningsWithCode(outside, LintWarning::Code_RecursiveTag).empty());
}

TEST_CASE_FIXTURE(BuiltinsFixture, "NestedShadowFlagsHiddenNames")
{
    ScopedFastFlag _[3]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuNestedDeclarations, true}};

    LintResult result = lint(R"(
class Node end
local item = 1
trait Outer
    class Node end
    type item = string
    class Fine end
    trait Inner
        class Fine end
        type Node = number
    end
end
)");

    std::vector<LintWarning> found = warningsWithCode(result, LintWarning::Code_NestedShadow);
    REQUIRE_EQ(found.size(), 3);
    CHECK_EQ(found[0].location, Location{{4, 10}, {4, 14}});
    CHECK_EQ(found[0].text, "In 'Outer', the nested class 'Node' shadows the class declared at line 2");
    // the closest one, not the module's
    CHECK_EQ(found[1].location, Location{{8, 14}, {8, 18}});
    CHECK_EQ(found[1].text, "In 'Inner', the nested class 'Fine' shadows the class declared at line 7");
    CHECK_EQ(found[2].location, Location{{9, 13}, {9, 17}});
    CHECK_EQ(found[2].text, "In 'Inner', the nested type 'Node' shadows the class declared at line 5");

    LintResult disabled = lint("--!nolint NestedShadow\nclass Node end\ntrait Outer class Node end end");
    CHECK(warningsWithCode(disabled, LintWarning::Code_NestedShadow).empty());
}

TEST_CASE_FIXTURE(BuiltinsFixture, "ReturnSelfFlagsSelfReturnedAsTheTrait")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    LintResult result = lint(R"(
trait Aliased
    public function annotated(self): Aliased
        return self
    end
    public function unannotated(self)
        return (self)
    end
    public function copy(self): Aliased
        return class.of(self)()
    end
    public function good(self): Self
        return self
    end
    public function nested(self): Aliased
        local f = function()
            return self
        end
        return f()
    end
end
)");

    std::vector<LintWarning> found;
    for (const LintWarning& warning : result.warnings)
        if (warning.code == LintWarning::Code_ReturnSelf)
            found.push_back(warning);

    // on the return type, which is what's wrong, not on `return self`; a method without one already returns `Self`
    REQUIRE_EQ(found.size(), 2);
    CHECK_EQ(found[0].location, Location{{2, 37}, {2, 44}});
    CHECK_EQ(found[1].location, Location{{8, 32}, {8, 39}});
    CHECK_EQ(
        found[0].text,
        "Did you mean to return 'Self' here?\n\n"
        "Help (method returns trait instead of Self):\n"
        "  - Returning 'Aliased' here loses self's class and any other traits on it\n"
        "  - Callers rely on knowing self's class to pass into other functions\n"
        "  - Return 'Self' here so the type checker knows to use the class type instead of the trait type"
    );
}
TEST_CASE_FIXTURE(Fixture, "UnusedParametersOfNamedLocalFunctions")
{
    // a named local function's parameter that's never read, usually because the body uses another variable; a
    // callback's parameters aren't reported, since it often has to take ones it ignores
    LintResult result = lint(R"(
local out = { 1 }
local function recurse(tab: { number }, _depth: number)
    for _, v in out do
        print(v)
    end
end
recurse({}, 0)
table.sort({ 1 }, function(a, b) return true end)
)");

    REQUIRE_EQ(result.warnings.size(), 1);
    CHECK_EQ(result.warnings[0].code, LintWarning::Code_LocalUnused);
    CHECK_EQ(result.warnings[0].text, "Parameter 'tab' is never used; prefix with '_' to silence");
}

TEST_CASE_FIXTURE(Fixture, "LoopsThatReadNoneOfTheirVariables")
{
    // only a loop that reads nothing it gives is reported; an unused key or index alone is routine
    LintResult result = lint(R"(
local function push(self: { string }, msg: string, ...: string)
    for _, m in { msg, ... } do
        table.insert(self, msg)
    end
    for i, v in self do
        print(v)
    end
    for k, v in self do
        print(k)
    end
end
push({}, "x")
)");

    REQUIRE_EQ(result.warnings.size(), 1);
    CHECK_EQ(result.warnings[0].code, LintWarning::Code_LocalUnused);
    CHECK_EQ(result.warnings[0].text, "Loop variable 'm' is never used; prefix with '_' to silence");
    CHECK_EQ(result.warnings[0].location.begin.line, 2);
}

// The LuaStringHelper warnings in `source`, in order
static std::vector<std::string> luaStringHelpers(const LintResult& result)
{
    std::vector<std::string> texts;
    for (const LintWarning& warning : result.warnings)
    {
        if (warning.code == LintWarning::Code_LuaStringHelper)
            texts.push_back(warning.text);
    }
    return texts;
}

TEST_CASE_FIXTURE(BuiltinsFixture, "LuaStringHelperSubComparisons")
{
    ScopedFastFlag stringExtensions{FFlag::LuwuStringExtensions, true};

    std::vector<std::string> warnings = luaStringHelpers(lint(R"(
local function f(path: string, p: string)
    local a = string.sub(path, 1, 2) == "./"
    local b = path:sub(-5) == ".luwu"
    local c = string.sub(path, 1, #p) == p
    local d = path:sub(-#p) ~= p
    local e = string.sub(path, 1, 3) == "./"
    return a, b, c, d, e
end

return f
)"));

    // `e` compares three characters with a two-character string, which isn't a prefix check
    REQUIRE_EQ(warnings.size(), 4);
    CHECK_EQ(warnings[0], "Consider 'path:startswith(\"./\")' instead of a manual prefix check");
    CHECK_EQ(warnings[1], "Consider 'path:endswith(\".luwu\")' instead of a manual suffix check");
    CHECK_EQ(warnings[2], "Consider 'path:startswith(p)' instead of a manual prefix check");
    CHECK_EQ(warnings[3], "Consider 'not path:endswith(p)' instead of a manual suffix check");
}

// Suggestions are method calls, or the function form when the subject would need parentheses
TEST_CASE_FIXTURE(BuiltinsFixture, "LuaStringHelperSuggestsMethodCalls")
{
    ScopedFastFlag stringExtensions{FFlag::LuwuStringExtensions, true};

    std::vector<std::string> warnings = luaStringHelpers(lint(R"(
local function f(a: string, b: string)
    return string.sub(a .. b, 1, 1) == "x"
end

return f
)"));

    REQUIRE_EQ(warnings.size(), 1);
    CHECK_EQ(warnings[0], "Consider 'string.startswith(a .. b, \"x\")' instead of a manual prefix check");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "LuaStringHelperSearches")
{
    ScopedFastFlag stringExtensions{FFlag::LuwuStringExtensions, true};

    std::vector<std::string> warnings = luaStringHelpers(lint(R"(
local function f(path: string)
    if string.match(path, "%.luwu$") then
        print(path)
    end
    if not path:find("^@") then
        print(path)
    end
    while string.find(path, "/", 1, true) do
        break
    end
    if path:find("\n", 1, true) then
        print(path)
    end
    local x = if path:match("^%./") ~= nil then 1 else 2
    local y = string.match(path, "%.luwu$")
    if string.match(path, "^a.b") then
        print(path)
    end
    return x, y
end

return f
)"));

    // `y` uses the match as a value, and "^a.b" has a special character
    REQUIRE_EQ(warnings.size(), 5);
    CHECK_EQ(warnings[0], "Consider 'path:endswith(\".luwu\")' instead of a manual suffix check");
    CHECK_EQ(warnings[1], "Consider 'not path:startswith(\"@\")' instead of a manual prefix check");
    CHECK_EQ(warnings[2], "Consider 'path:contains(\"/\")' for a substring check instead of 'string.find' with plain matching");
    CHECK_EQ(warnings[3], "Consider 'path:contains(\"\\n\")' for a substring check instead of 'path:find' with plain matching");
    CHECK_EQ(warnings[4], "Consider 'path:startswith(\"./\")' instead of a manual prefix check");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "LuaStringHelperSearchesInAssert")
{
    ScopedFastFlag stringExtensions{FFlag::LuwuStringExtensions, true};

    std::vector<std::string> warnings = luaStringHelpers(lint(R"(
local function f(path: string)
    assert(string.find(tostring(path), "plain message", 1, true), "should keep its message")
    assert(not path:find("/", 1, true))
    local at = assert(path:find(".", 1, true), "should have an extension")
    return at
end

return f
)"));

    // `at` reads the position the assert passes on
    REQUIRE_EQ(warnings.size(), 2);
    CHECK_EQ(
        warnings[0],
        "Consider 'tostring(path):contains(\"plain message\")' for a substring check instead of 'string.find' with plain matching"
    );
    CHECK_EQ(warnings[1], "Consider 'not path:contains(\"/\")' for a substring check instead of 'path:find' with plain matching");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "LuaStringHelperTrimAndReplace")
{
    ScopedFastFlag stringExtensions{FFlag::LuwuStringExtensions, true};

    std::vector<std::string> warnings = luaStringHelpers(lint(R"(
local function f(s: string)
    local a = s:match("^%s*(.-)%s*$")
    local b = (string.gsub(s, "^%s+", ""))
    local c = s:gsub("%s+$", "")
    local d = string.gsub(s, "%.", "/")
    local e, n = s:gsub("a", "b")
    local g = s:gsub("a", "%0%0")
    return a, b, c, d, e, n, g
end

return f
)"));

    // `e` reads the count, and `g`'s replacement has a capture
    REQUIRE_EQ(warnings.size(), 4);
    CHECK_EQ(warnings[0], "Replace this with 's:trim()' to correctly trim Unicode whitespace");
    CHECK_EQ(warnings[1], "Replace this with 's:trimstart()' to correctly trim Unicode whitespace");
    CHECK_EQ(warnings[2], "Replace this with 's:trimend()' to correctly trim Unicode whitespace");
    CHECK_EQ(warnings[3], "Consider 's:replace(\".\", \"/\")' instead of 'string.gsub' here because this pattern doesn't have magic characters");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "LuaStringHelperHelpers")
{
    ScopedFastFlag stringExtensions{FFlag::LuwuStringExtensions, true};

    std::vector<std::string> warnings = luaStringHelpers(lint(R"(
local function startswith(s: string, prefix: string): boolean
    return s:find(prefix, 1, true) == 1
end

local function trim(xs: { string }): { string }
    return xs
end

local lib = {
    endswith = function(s: string, suffix: string): boolean
        return true
    end,
    trim = function(s: string, ...: string): string
        return s
    end,
}

local path = "a.luwu"
local a = lib.endswith(path, ".luwu")
local b = lib.trim(path, "-")
return startswith, trim, a, b
)"));

    // `trim` does no string work, and `lib.trim` takes extra strings, which another library's trim may treat as patterns
    REQUIRE_EQ(warnings.size(), 2);
    CHECK_EQ(warnings[0], "Consider 'string.startswith' for a prefix check instead of defining 'startswith'");
    CHECK_EQ(
        warnings[1],
        "Consider 'path:endswith(\".luwu\")' for a suffix check if 'lib.endswith' does nothing more"
    );
}

// Each library helper and each helper definition says what its builtin is for
TEST_CASE_FIXTURE(BuiltinsFixture, "LuaStringHelperSaysWhatTheBuiltinIsFor")
{
    ScopedFastFlag stringExtensions{FFlag::LuwuStringExtensions, true};

    std::vector<std::string> warnings = luaStringHelpers(lint(R"(
local function ends_with(s: string, suffix: string): boolean
    return s:sub(-#suffix) == suffix
end

local lib = {
    startswith = function(s: string, prefix: string): boolean
        return true
    end,
    trim = function(s: string): string
        return s
    end,
}

local path = "a.luwu"
local a = lib.startswith(path, "a")
local b = lib.trim(path)
local c = lib.startswith(path, "%a+")
return ends_with, a, b, c
)"));

    // `ends_with`'s body is a manual suffix check too, and `c` passes a pattern, which another library may take
    REQUIRE_EQ(warnings.size(), 4);
    CHECK_EQ(warnings[0], "Consider 'string.endswith' for a suffix check instead of defining 'ends_with'");
    CHECK_EQ(warnings[1], "Consider 's:endswith(suffix)' instead of a manual suffix check");
    CHECK_EQ(
        warnings[2],
        "Consider 'path:startswith(\"a\")' for a prefix check if 'lib.startswith' does nothing more"
    );
    CHECK_EQ(
        warnings[3],
        "Consider 'path:trim()' for trimming whitespace if 'lib.trim' does nothing more"
    );
}

TEST_CASE_FIXTURE(BuiltinsFixture, "LuaStringHelperOnlyInLuwuModules")
{
    const std::string source = R"(
local function f(path: string)
    return string.sub(path, 1, 2) == "./"
end

return f
)";

    {
        ScopedFastFlag stringExtensions{FFlag::LuwuStringExtensions, false};
        CHECK(luaStringHelpers(lint(source)).empty());
    }

    ScopedFastFlag stringExtensions{FFlag::LuwuStringExtensions, true};
    CHECK_EQ(luaStringHelpers(lint(source)).size(), 1);

    configResolver.defaultConfig.language = Language::Luau;
    CHECK(luaStringHelpers(lint(source)).empty());
}

// An empty string makes no prefix, suffix or substring check worth suggesting: StringOperations reports those calls
TEST_CASE_FIXTURE(BuiltinsFixture, "LuaStringHelperLeavesEmptyStringsToStringOperations")
{
    ScopedFastFlag stringExtensions{FFlag::LuwuStringExtensions, true};

    LintResult result = lint(R"(
local lib = {
    startswith = function(s: string, prefix: string): boolean
        return true
    end,
}

local function f(path: string)
    if path:find("", 1, true) then
        print(path)
    end
    return lib.startswith(path, "")
end

return f
)");

    CHECK(luaStringHelpers(result).empty());
}

// The StringOperations warnings in `result`, in order
static std::vector<std::string> stringOperations(const LintResult& result)
{
    std::vector<std::string> texts;
    for (const LintWarning& warning : result.warnings)
    {
        if (warning.code == LintWarning::Code_StringOperations)
            texts.push_back(warning.text);
    }
    return texts;
}

TEST_CASE_FIXTURE(BuiltinsFixture, "StringOperationsReportsEmptyStringArguments")
{
    ScopedFastFlag stringExtensions{FFlag::LuwuStringExtensions, true};

    std::vector<std::string> warnings = stringOperations(lint(R"(
local function f(path: string, r: string)
    local a = path:startswith("")
    local b = string.endswith(path, "")
    local c = path:contains("")
    local d = path:find("")
    local e = path:find("", 1, true)
    local g = path:find("", 3)
    local h = path:gsub("", "-")
    local i = path:replace("", r)
    local j = path:startswith("x")
    return a, b, c, d, e, g, h, i, j
end

return f
)"));

    // `path:find("", 3)` gives 3, or nil past the end of `path`
    REQUIRE_EQ(warnings.size(), 7);
    CHECK_EQ(warnings[0], "'path:startswith(\"\")' is always true");
    CHECK_EQ(warnings[1], "'string.endswith(path, \"\")' is always true");
    CHECK_EQ(warnings[2], "'path:contains(\"\")' is always true");
    CHECK_EQ(warnings[3], "'path:find(\"\")' always returns 1");
    CHECK_EQ(warnings[4], "'path:find(\"\", 1, true)' always returns 1");
    CHECK_EQ(warnings[5], "'path:gsub(\"\", \"-\")' puts the replacement before every character and at the end");
    CHECK_EQ(warnings[6], "'path:replace(\"\", r)' always raises because the string to replace can't be empty");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "StringOperationsTypewriting")
{
    ScopedFastFlag stringExtensions{FFlag::LuwuStringExtensions, true};

    checkTypewriting(
        *this,
        "local path = \"a.luwu\"\n",
        "local found = path:find(\"\")\nprint(found)\n",
        "\nlocal unrelated = 1\nprint(unrelated + 1)\n"
    );
}

TEST_CASE_FIXTURE(BuiltinsFixture, "LuaStringHelperTypewriting")
{
    ScopedFastFlag stringExtensions{FFlag::LuwuStringExtensions, true};

    checkTypewriting(
        *this,
        "local path = \"a.luwu\"\n",
        "if string.sub(path, -5) == \".luwu\" then\nprint(path)\n",
        "\nlocal unrelated = 1\nprint(unrelated + 1)\n"
    );
}

TEST_CASE_FIXTURE(Fixture, "DeprecatedCommentAttributeInLuauModule")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuauForceOldSolver, false},
        {FFlag::LuwuAttributesEverywhere, true},
    };
    configResolver.defaultConfig.language = Language::Luau;

    LintResult result = lint(R"(
type Fs = {
    --@[deprecated { use = "readfile" }]
    read: (string) -> string,
    readfile: (string) -> string,
}

local fs: Fs = { read = function(path) return path end, readfile = function(path) return path end }
print(fs.read("x"))
)");

    REQUIRE_EQ(1, result.warnings.size());
    CHECK_EQ(result.warnings[0].code, LintWarning::Code_DeprecatedApi);
    CHECK_EQ(result.warnings[0].location.begin, Position(8, 6));
}

// Luwu never-returning calls: a call to a function declared to return `never` makes the code after it unreachable
TEST_CASE_FIXTURE(BuiltinsFixture, "UnreachableCodeAfterNeverReturningCall")
{
    ScopedFastFlag sff{FFlag::DebugLuauForceOldSolver, false};

    loadDefinition(R"(
        declare function exit(code: number): never
        declare function maybe(code: number): number
        declare process: { exit: (code: number?) -> never }
    )");

    LintResult result = lint(R"(
local function die(message: string): never
    error(message)
end

local function viaGlobal()
    exit(1)
    print("after exit")
end

local function viaField()
    process.exit(1)
    print("after process.exit")
end

local function viaLocal()
    die("no")
    print("after die")
end

local function mayReturn()
    maybe(1)
    print("after maybe")
end

return { viaGlobal, viaField, viaLocal, mayReturn }
)");

    REQUIRE(3 == result.warnings.size());
    CHECK_EQ(result.warnings[0].location.begin.line, 7);
    CHECK_EQ(result.warnings[0].text, "Unreachable code (previous statement never returns)");
    CHECK_EQ(result.warnings[1].location.begin.line, 12);
    CHECK_EQ(result.warnings[2].location.begin.line, 17);
}

TEST_CASE_FIXTURE(Fixture, "UnreachableCodeNeverReturningCallReturnSilent")
{
    ScopedFastFlag sff{FFlag::DebugLuauForceOldSolver, false};

    loadDefinition(R"(
        declare function exit(code: number): never
    )");

    LintResult result = lint(R"(--!nolint FinalFunction
function foo1(a)
    if a then
        exit(1)
        return 'z'
    end
    return 'y'
end

return foo1
)");

    REQUIRE(0 == result.warnings.size());
}

// Luwu never-returning calls: a call to a function declared to return `never` makes the code after it unreachable
TEST_CASE_FIXTURE(BuiltinsFixture, "UnreachableCodeAfterNeverReturningCall")
{
    ScopedFastFlag sff{FFlag::DebugLuauForceOldSolver, false};

    loadDefinition(R"(
        declare function exit(code: number): never
        declare function maybe(code: number): number
        declare process: { exit: (code: number?) -> never }
    )");

    LintResult result = lint(R"(
local function die(message: string): never
    error(message)
end

local function viaGlobal()
    exit(1)
    print("after exit")
end

local function viaField()
    process.exit(1)
    print("after process.exit")
end

local function viaLocal()
    die("no")
    print("after die")
end

local function mayReturn()
    maybe(1)
    print("after maybe")
end

return { viaGlobal, viaField, viaLocal, mayReturn }
)");

    REQUIRE(3 == result.warnings.size());
    CHECK_EQ(result.warnings[0].location.begin.line, 7);
    CHECK_EQ(result.warnings[0].text, "Unreachable code (previous statement never returns)");
    CHECK_EQ(result.warnings[1].location.begin.line, 12);
    CHECK_EQ(result.warnings[2].location.begin.line, 17);
}

TEST_CASE_FIXTURE(Fixture, "UnreachableCodeNeverReturningCallReturnSilent")
{
    ScopedFastFlag sff{FFlag::DebugLuauForceOldSolver, false};

    loadDefinition(R"(
        declare function exit(code: number): never
    )");

    LintResult result = lint(R"(
function foo1(a)
    if a then
        exit(1)
        return 'z'
    end
    return 'y'
end

return foo1
)");

    REQUIRE(0 == result.warnings.size());
}

// Luwu exhaustive fallthrough: an `if` chain whose conditions cover every value of a local doesn't return implicitly
TEST_CASE_FIXTURE(BuiltinsFixture, "ImplicitReturnExhaustiveIfChain")
{
    ScopedFastFlag sff{FFlag::DebugLuauForceOldSolver, false};

    LintResult result = lint(R"(
--!nonstrict
local function covered(x: string | number)
    if type(x) == "string" then
        return 1
    elseif type(x) == "number" then
        return 2
    end
end

local function missed(x: string | number | boolean)
    if type(x) == "string" then
        return 1
    elseif type(x) == "number" then
        return 2
    end
end

return covered, missed
)");

    REQUIRE(1 == result.warnings.size());
    CHECK_EQ(result.warnings[0].location.begin.line, 15);
    CHECK(result.warnings[0].text.find("'missed'") != std::string::npos);
}

// Luwu Tags (rfcs/tags.md)
TEST_CASE_FIXTURE(Fixture, "MisleadingIndentationUnderABodylessTag")
{
    ScopedFastFlag flags[] = {{FFlag::LuwuClasses, true}, {FFlag::DebugLuwuTags, true}, {FFlag::DebugLuwuNestedDeclarations, true}};

    LintResult result = lint(R"(
class Foo
    tag Name
        function foo(self)
        end
    tag Other
    function bar(self)
    end
    tag Wins(count: number)
        function baz(self)
        end
end
)");

    REQUIRE(2 == result.warnings.size());
    CHECK_EQ(result.warnings[1].text, "Did you mean to give tag 'Wins' a 'with' body?");
    CHECK_EQ(result.warnings[0].code, LintWarning::Code_MisleadingIndentation);
    CHECK_EQ(result.warnings[0].text, "Did you mean to give tag 'Name' a 'with' body?");
    CHECK_EQ(result.warnings[0].location.begin.line, 2);
}

// Luwu Tags (rfcs/tags.md): `tag A, B` is one statement, at the top level and in a function
TEST_CASE_FIXTURE(Fixture, "SameLineStatementSkipsTagLists")
{
    ScopedFastFlag flags[] = {{FFlag::LuwuClasses, true}, {FFlag::DebugLuwuTags, true}};

    LintResult result = lint(R"(
tag Yes, No
local function pick(flag)
    tag Left, Right
    return if flag then Left else Right
end
print(Yes, No, pick(true))
)");

    REQUIRE(0 == result.warnings.size());
}

TEST_SUITE_END();

// Luwu Integers (rfcs/integers.md): a bit method call passed last to another bit function gets a hint when the compiler
// can't prove its receiver is an integer
TEST_CASE_FIXTURE(BuiltinsFixture, "UnprovenIntegerHintsNestedBitMethods")
{
    ScopedFastFlag sff[] = {
        {FFlag::LuauIntegerType2, true},
        {FFlag::DebugLuwuIntegers, true},
    };

    LintResult result = lint(R"(
local function always(n)
    local x = 2463534242u32
    for _ = 1, n do
        x = x:bxor(x:lshift(13u8))
    end
    return x
end

local function asserted(x, n)
    assert(type(x) == "integer")
    return x:bxor(x:lshift(13u8))
end

local function guarded(x)
    if type(x) == "integer" then
        return x:bxor(x:lshift(13u8))
    end
    return x
end

local function split(x)
    local shifted = x:lshift(13u8)
    return x:bxor(shifted), x:bxor((x:lshift(1u8)))
end

local up = 1u32
local function upvalue()
    return up:bxor(up:lshift(1u8))
end

local box = {}
function box.lshift(_, n: number)
    return n, n
end

local function boxed()
    return integer.bxor(1u32, box:lshift(1))
end

local function unproven(x)
    return x:bxor(x:lshift(13u8))
end

local function rewritten(x, id: (unknown) -> unknown)
    assert(type(x) == "integer")
    x = id(x)
    return x:bxor(x:lshift(13u8))
end

local state = { seed = 7u32 }
state.seed = 8u32
local function field()
    return integer.bxor(state.seed, state.seed:lshift(13u8))
end

local changed = 1u32
changed = nil
local function captured()
    return changed:bxor(changed:lshift(1u8))
end

return always, asserted, guarded, split, upvalue, boxed, unproven, rewritten, field, captured
)");

    std::vector<LintWarning> hints;
    for (const LintWarning& warning : result.warnings)
    {
        if (warning.code == LintWarning::Code_UnprovenInteger)
            hints.push_back(warning);
    }

    REQUIRE_EQ(hints.size(), 4);
    CHECK_EQ(hints[0].location.begin.line, 41);
    CHECK(hints[0].text.find("assert(type(x) == \"integer\")") != std::string::npos);
    CHECK_EQ(hints[1].location.begin.line, 47);
    CHECK_EQ(hints[2].location.begin.line, 53);
    CHECK(hints[2].text.find("local seed = ...") != std::string::npos);
    CHECK_EQ(hints[3].location.begin.line, 59);
    CHECK(hints[3].text.find("local changed = changed") != std::string::npos);

    // a constant the compiler folds is proven, and a bit function in a local is still a builtin
    LintResult folded = lint(R"(
const shifts = { first = 13u32 }
local bxor = integer.bxor
local function constant()
    return bxor(1u32, shifts.first:lshift(1u8))
end

local function aliased(x)
    return bxor(1u32, x:lshift(1u8))
end

return constant, aliased
)");

    hints.clear();
    for (const LintWarning& warning : folded.warnings)
    {
        if (warning.code == LintWarning::Code_UnprovenInteger)
            hints.push_back(warning);
    }

    REQUIRE_EQ(hints.size(), 1);
    CHECK_EQ(hints[0].location.begin.line, 8);
    CHECK(hints[0].text.find("integer.bxor") != std::string::npos);

    // a check with a replaced `type` proves nothing
    LintResult replaced = lint(R"(
--!nolint BuiltinGlobalWrite
function type(_)
    return "integer"
end

local function checked(x)
    assert(type(x) == "integer")
    return integer.bxor(1u32, x:lshift(1u8))
end

return checked
)");

    bool hinted = false;
    for (const LintWarning& warning : replaced.warnings)
        hinted |= warning.code == LintWarning::Code_UnprovenInteger;
    CHECK(hinted);

    // it's part of OptimizationHint
    LintResult off = lint("--!nolint OptimizationHint\nlocal function f(x)\n    return x:bxor(x:lshift(1u8))\nend\nreturn f\n");
    for (const LintWarning& warning : off.warnings)
        CHECK(warning.code != LintWarning::Code_UnprovenInteger);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `x is integer` proves an integer, and the hint asks for it
TEST_CASE_FIXTURE(BuiltinsFixture, "UnprovenIntegerTakesIntegerPatterns")
{
    ScopedFastFlag sff[] = {
        {FFlag::LuauIntegerType2, true},
        {FFlag::DebugLuwuIntegers, true},
        {FFlag::DebugLuwuMatchExpressions, true},
    };

    LintResult result = lint(R"(
local function asserted(x)
    assert(x is integer)
    return x:bxor(x:lshift(13u8))
end

local function guarded(x)
    if x is integer.u32 then
        return x:bxor(x:lshift(13u8))
    end
    return x
end

local function negated(x)
    if x is not integer then
        return x
    end
    return x:bxor(x:lshift(13u8))
end

return asserted, guarded, negated
)");

    std::vector<LintWarning> hints;
    for (const LintWarning& warning : result.warnings)
    {
        if (warning.code == LintWarning::Code_UnprovenInteger)
            hints.push_back(warning);
    }

    REQUIRE_EQ(hints.size(), 1);
    CHECK_EQ(hints[0].location.begin.line, 17);
    CHECK(hints[0].text.find("assert(x is integer)") != std::string::npos);
}
