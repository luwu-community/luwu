// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Fixture.h"

#include "ScopedFlags.h"
#include "doctest.h"

using namespace Luau;

LUAU_FASTFLAG(DebugLuauForceOldSolver)
LUAU_FASTFLAG(DebugLuwuRuntimeTypesLibrary)
LUAU_FASTFLAG(DebugLuwuRuntimeAnalysis)
LUAU_FASTFLAG(DebugLuwuFFlagsReflection)

TEST_SUITE_BEGIN("RuntimeTypes");

TEST_CASE_FIXTURE(BuiltinsFixture, "a_type_function_reading_a_runtime_types_name_says_it_only_exists_at_runtime")
{
    ScopedFastFlag newSolver{FFlag::DebugLuauForceOldSolver, false};

    CheckResult result = check(R"(
        type function pick()
            local _ = types.lightuserdata
            return types.number
        end
        local x: pick<> = 1
    )");

    // The type checker reports the missing key first, then running the function raises
    const UserDefinedTypeFunctionError* raised = nullptr;
    for (const TypeError& error : result.errors)
    {
        if (const UserDefinedTypeFunctionError* udtf = get<UserDefinedTypeFunctionError>(error))
            raised = udtf;
    }
    REQUIRE(raised);
    CHECK(raised->message.find("'types.lightuserdata' only exists at runtime") != std::string::npos);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "a_type_function_still_reads_the_names_both_libraries_have")
{
    ScopedFastFlag newSolver{FFlag::DebugLuauForceOldSolver, false};

    CheckResult result = check(R"(
        type function pick()
            return types.number
        end
        local x: pick<> = 1
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "runtime_types_holds_the_primitive_types")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuauForceOldSolver, false},
        {FFlag::DebugLuwuRuntimeTypesLibrary, true},
    };

    CheckResult result = check(R"(
        local number: types.PrimitiveType = types.number
        local same = types.number == types.string
        local nothing: types.PrimitiveType = types["nil"]
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "runtime_types_lacks_the_type_function_library")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuauForceOldSolver, false},
        {FFlag::DebugLuwuRuntimeTypesLibrary, true},
    };

    CheckResult result = check(R"(
        local union = types.unionof
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(result.errors[0].location.begin.line == 1);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "runtime_types_is_unknown_without_its_flag")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuauForceOldSolver, false},
        {FFlag::DebugLuwuRuntimeTypesLibrary, false},
    };

    CheckResult result = check(R"(
        local number = types.number
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(get<UnknownSymbol>(result.errors[0]));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "runtime_types_declares_the_analysis_functions_with_their_flag")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuauForceOldSolver, false},
        {FFlag::DebugLuwuRuntimeTypesLibrary, true},
        {FFlag::DebugLuwuRuntimeAnalysis, true},
        {FFlag::DebugLuwuFFlagsReflection, true},
    };

    CheckResult result = check(R"(
        local main: types.Module = { kind = "Module", path = "src/main", src = "return nil", language = "luau" }
        local defs: types.Definitions = { kind = "Definitions", namespace = "app", src = "declare app: number" }
        local needed: { string }? = types.register({ main, defs })
        local ok, found = types.analyze("src/main", { moduletimelimit = 1 })
        if found then
            local first: types.Diagnostic = found[1]
            if first.kind == "Lint" then
                local name: string = first.name
            end
        end
        local type_text: string? = types.at("src/main", 1, 1)
        local labels = types.completions("src/main", 1, 1)
        local modules: { string } = types.modules()
        local flags: { string } = debug.fflags("enabled")
        local result = types.analyze("src/main", { fflags = { LuwuClasses = false } })
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "runtime_types_names_its_types_through_types_only")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuauForceOldSolver, false},
        {FFlag::DebugLuwuRuntimeTypesLibrary, true},
        {FFlag::DebugLuwuRuntimeAnalysis, true},
    };

    CheckResult result = check(R"(
        local primitive: PrimitiveType = types.number
        local diagnostic: Diagnostic? = nil
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK(get<UnknownSymbol>(result.errors[0]));
    CHECK(get<UnknownSymbol>(result.errors[1]));
}

TEST_SUITE_END();
