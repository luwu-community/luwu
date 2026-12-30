// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
// Luwu object notation: how Analysis checks `.luwon` data files. serialization_luwon.luwu tests reading and writing them.
#include "Luau/StringUtils.h"

#include "Fixture.h"
#include "ScopedFlags.h"
#include "Typewriter.h"

#include "doctest.h"

#include <algorithm>
#include <string>
#include <string.h>
#include <vector>

LUAU_FASTFLAG(LuauIntegerType2)
LUAU_FASTFLAG(DebugLuwuIntegers)
LUAU_FASTFLAG(LuwuClasses)
LUAU_FASTFLAG(LuauExportValueSyntax)
LUAU_FASTFLAG(LuauExportValueTypecheck)
LUAU_FASTFLAG(LuwuDeclareStatements)
LUAU_FASTFLAG(LuwuTraits)
LUAU_FASTFLAG(DebugLuwuTags)
LUAU_FASTFLAG(DebugLuwuNestedDeclarations)
LUAU_FASTFLAG(LuwuGenericNominals)
LUAU_FASTFLAG(LuwuNonePrimitive)
LUAU_FASTFLAG(DebugLuwuBuiltinClasses)
LUAU_FASTFLAG(DebugLuwuBundles)
LUAU_FASTFLAG(DebugLuwuRuntimeTypesLibrary)

using namespace Luau;

TEST_SUITE_BEGIN("Luwon");

TEST_CASE_FIXTURE(BuiltinsFixture, "luwon_requires_get_the_type_the_file_declares")
{
    fileResolver.source["game/settings.luwon"] = R"(
type Settings = {
    threads: number,
    name: string,
}

return { threads = 4, name = "main" } :: Settings
)";

    CheckResult result = check(R"(
local settings = require(game["settings.luwon"])
local threads: number = settings.threads
local name: number = settings.name
)");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(toString(result.errors[0]).find("number") != std::string::npos);
    CHECK(result.errors[0].location.begin.line == 3);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "luwon_syntax_errors_are_reported_by_analysis")
{
    fileResolver.source["game/settings.luwon"] = "local x = 1\nreturn x";

    CheckResult result = getFrontend().check("game/settings.luwon");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    const SyntaxError* error = get<SyntaxError>(result.errors[0]);
    REQUIRE(error);
    CHECK(error->message == "Declare 'x' with 'const': data files have no 'local' bindings");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "luwon_reports_calling_a_function_as_a_class")
{
    fileResolver.source["game/config.luwon"] = R"(
const x = 2
return { y = print(x), origin = Point(1, 2) }
)";

    CheckResult result = getFrontend().check("game/config.luwon");

    std::vector<std::string> messages;
    for (const TypeError& error : result.errors)
        messages.push_back(toString(error));

    // `Point` may be a class the reader passes in, which analysis can't see: it's only an unknown global
    REQUIRE_EQ(messages.size(), 2);
    CHECK(std::find(
              messages.begin(),
              messages.end(),
              "'print' is a function, and only 'vector.create', 'buffer.fromstring' and classes can be called in a data file"
          ) != messages.end());
    bool reportsPointAsUnknown = get<UnknownSymbol>(result.errors[0]) || get<UnknownSymbol>(result.errors[1]);
    CHECK(reportsPointAsUnknown);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "luwon_declarations_type_a_data_file")
{
    ScopedFastFlag flags[] = {
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuClasses, true},
    };

    const std::string source = R"(
declare class Semver(public const major: number, public const minor: number, public const patch: number)
end

return { version = Semver(0, 2, 0), wrong = Semver("a", 2, 0) }
)";

    fileResolver.source["game/package.luwon"] = source;
    CheckResult result = getFrontend().check("game/package.luwon");

    // The constructor's arguments are checked through the declaration
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(result.errors[0].location.begin.line == 4);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "luwon_typewriting")
{
    fileResolver.luwonModules.insert("MainModule");

    // The cases type a field's value. Typing a keyword or `x.` above another statement cascades in any Luwu file.
    const char* before = "const root = \"./src\"\nconst size = 4\n\nreturn {\n    value = ";
    const char* after = ",\n    root = root,\n    size = size,\n}\n";

    checkTypewriting(*this, before, "{ cache = `{root}/.cache`, logs = root .. \"/logs\" }", after);
    checkTypewriting(*this, before, "vector.create(size, size * 2, 0)", after);
    checkTypewriting(*this, before, "buffer.fromstring(root)", after);
}

// Luwu Tags (rfcs/tags.md)
struct LuwonTagsFixture : BuiltinsFixture
{
    ScopedFastFlag sffs[4] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTags, true},
    };
};

TEST_CASE_FIXTURE(LuwonTagsFixture, "luwon_data_files_declare_tags")
{
    fileResolver.source["game/api.luwon"] = R"(
tag Common, Library
tag Score(count: number)

return { category = Common, other = Library, wins = Score(3) }
)";
    CheckResult result = getFrontend().check("game/api.luwon");
    LUAU_REQUIRE_NO_ERRORS(result);

    fileResolver.source["game/wrong.luwon"] = R"(
tag Score(count: number)

return { wins = Score("three") }
)";
    CheckResult wrong = getFrontend().check("game/wrong.luwon");
    LUAU_REQUIRE_ERROR_COUNT(1, wrong);
    CHECK(wrong.errors[0].location.begin.line == 3);
}

TEST_CASE_FIXTURE(LuwonTagsFixture, "luwon_data_files_refuse_tags_with_code")
{
    const char* refused[] = {
        "tag class Score(count: number)\nreturn 1\n",
        "tag Score(count: number) with\nend\nreturn 1\n",
        "tag Score(count: number) implements Luwon\nreturn 1\n",
        "tag Score(count: number = 3)\nreturn 1\n",
        "class Score(count: number) end\nreturn 1\n",
    };
    for (const char* source : refused)
    {
        fileResolver.source["game/refused.luwon"] = source;
        getFrontend().markDirty("game/refused.luwon");
        CheckResult result = getFrontend().check("game/refused.luwon");
        CAPTURE(source);
        REQUIRE(!result.errors.empty());
        CHECK(get<SyntaxError>(result.errors[0]));
    }
}

TEST_CASE_FIXTURE(LuwonTagsFixture, "luwon_tag_typewriting")
{
    fileResolver.luwonModules.insert("MainModule");
    checkTypewriting(*this, "", "tag Common, Library\ntag Score(count: number)\n", "\nreturn { value = 1 }\n");
    checkTypewriting(*this, "tag Common\ntag Score(count: number)\n\nreturn {\n    value = ", "Score(3)", ",\n    other = Common,\n}\n");
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): enums a data file declares for the editor
TEST_CASE_FIXTURE(LuwonTagsFixture, "luwon_data_files_use_declared_enums")
{
    ScopedFastFlag nested{FFlag::DebugLuwuNestedDeclarations, true};
    const std::string declared = R"(
declare enum c
    tag size, char
    tag ConstPtr(to: unknown)
end
)";
    fileResolver.source["game/types.luwon"] = declared + "return { c.size, c.ConstPtr(c.char) }\n";
    CheckResult result = getFrontend().check("game/types.luwon");
    LUAU_REQUIRE_NO_ERRORS(result);

    const char* refused[] = {"return { c.itn }\n", "return { other.int }\n", "return { c:size() }\n", "enum E\n    tag A\nend\nreturn 1\n"};
    for (const char* source : refused)
    {
        fileResolver.source["game/wrong.luwon"] = declared + source;
        getFrontend().markDirty("game/wrong.luwon");
        CheckResult wrong = getFrontend().check("game/wrong.luwon");
        CAPTURE(source);
        CHECK(!wrong.errors.empty());
    }

    fileResolver.luwonModules.insert("MainModule");
    checkTypewriting(*this, "", declared.c_str(), "\nreturn { value = 1 }\n");
    checkTypewriting(*this, (declared + "\nreturn {\n    value = ").c_str(), "c.ConstPtr(c.size)", ",\n    other = c.char,\n}\n");
}

// Luwu Integers (rfcs/integers.md): the `integer` library's types need declarations and generic nominals
struct LuwonIntegersFixture : BuiltinsFixture
{
    ScopedFastFlag sffs[6] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuauIntegerType2, true},
        {FFlag::DebugLuwuIntegers, true},
    };
};

TEST_CASE_FIXTURE(LuwonIntegersFixture, "luwon_data_files_hold_integers_and_their_arithmetic")
{
    fileResolver.source["game/limits.luwon"] = R"(
const big = 2int ^ 80int
return {
    small = 1u8 + 2u8,
    big = big,
    negative = -128i8,
    top = integer.dynamic.max,
    [5int] = "five",
    label = `{big}`,
}
)";

    CheckResult result = getFrontend().check("game/limits.luwon");
    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(LuwonIntegersFixture, "luwon_integer_typewriting")
{
    fileResolver.luwonModules.insert("MainModule");

    const char* before = "const size = 4u16\n\nreturn {\n    value = ";
    const char* after = ",\n    size = size,\n}\n";

    checkTypewriting(*this, before, "2int ^ 80int", after);
    checkTypewriting(*this, before, "size * 2u16 + 1u16", after);
    checkTypewriting(*this, before, "integer.dynamic.max", after);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "luwon_builds_collections_with_the_calls_lossless_encodes_write")
{
    ScopedFastFlag flags[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuRuntimeTypesLibrary, true},
    };

    fileResolver.source["game/data.luwon"] = R"(
return {
    v = collections.Vec.from { 1, 2 },
    d = collections.VecDeque(1, 2),
    s = collections.Vec.of(types.string),
    p = collections.Vec.of(Point),
    q = collections.Vec.from({}, Point),
    t = collections.Text("hé"),
    o = collections.OrderedMap {},
}
)";

    CheckResult result = getFrontend().check("game/data.luwon");
    for (const TypeError& error : result.errors)
        CHECK_MESSAGE(!get<SyntaxError>(error), toString(error));

    fileResolver.source["game/wrong.luwon"] = "return collections.Vec.presized(2)";
    CheckResult wrong = getFrontend().check("game/wrong.luwon");
    LUAU_REQUIRE_ERROR_COUNT(1, wrong);
    const SyntaxError* error = get<SyntaxError>(wrong.errors[0]);
    REQUIRE(error);
    CHECK(error->message.find("can be called in a data file") != std::string::npos);

    fileResolver.luwonModules.insert("MainModule");
    const char* before = "const size = 4\n\nreturn {\n    value = ";
    const char* after = ",\n    size = size,\n}\n";
    checkTypewriting(*this, before, "collections.Vec.from { size, size }", after);
    checkTypewriting(*this, before, "collections.Vec.of(types.number)", after);
}

TEST_SUITE_END();
