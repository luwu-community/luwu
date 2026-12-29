// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details

// Luwu Final Bindings (rfcs/final-bindings.md): parsing, bytecode, types, and lints. See tests/conformance/final_bindings.luwu for behavior.
#include "Luau/Ast.h"
#include "Luau/BytecodeBuilder.h"
#include "Luau/Compiler.h"
#include "Luau/Parser.h"
#include "Luau/PrettyPrinter.h"

#include "ClassesFixture.h"
#include "Fixture.h"
#include "ScopedFlags.h"
#include "Typewriter.h"

#include "Luau/Autocomplete.h"

#include "doctest.h"

#include <algorithm>
#include <string>
#include <vector>

using namespace Luau;

LUAU_FASTFLAG(DebugLuwuFinalBindings)
LUAU_FASTFLAG(LuauExportValueSyntax)
LUAU_FASTFLAG(DebugLuwuClassesInFunctions)
LUAU_FASTFLAG(DebugLuwuNestedDeclarations)
LUAU_FASTFLAG(DebugLuwuTags)
LUAU_FASTFLAG(LuwuClasses)
LUAU_FASTFLAG(LuwuDefaultArguments)
LUAU_FASTFLAG(LuwuTraits)

namespace
{

struct FinalBindingsFixture
{
    ScopedFastFlag finalBindings{FFlag::DebugLuwuFinalBindings, true};
    ScopedFastFlag classes{FFlag::LuwuClasses, true};
    ScopedFastFlag defaultArguments{FFlag::LuwuDefaultArguments, true};
    ScopedFastFlag exportValues{FFlag::LuauExportValueSyntax, true};
    Allocator allocator;
    AstNameTable names{allocator};

    ParseResult parse(const std::string& source, Language language = Language::Luwu)
    {
        ParseOptions options;
        options.language = language;
        return Parser::parse(source.data(), source.size(), names, allocator, options);
    }

    // Each error as "line: message", with lines counted from 1
    std::vector<std::string> errors(const std::string& source, Language language = Language::Luwu)
    {
        std::vector<std::string> found;
        for (const ParseError& error : parse(source, language).errors)
            found.push_back(std::to_string(error.getLocation().begin.line + 1) + ": " + error.getMessage());
        return found;
    }

    // The instructions of every function in the source
    static std::string compile(const std::string& source, int optimizationLevel)
    {
        BytecodeBuilder bytecode;
        bytecode.setDumpFlags(BytecodeBuilder::Dump_Code);
        CompileOptions options;
        options.optimizationLevel = optimizationLevel;
        compileOrThrow(bytecode, source, options);
        return bytecode.dumpEverything();
    }

    void checkParses(const std::string& source)
    {
        INFO(source);
        for (const std::string& error : errors(source))
            FAIL_CHECK(error);
    }

    // The source has one error, on `line`, that contains `text`
    void checkError(const std::string& source, unsigned line, const std::string& text)
    {
        INFO(source);
        std::vector<std::string> found = errors(source);
        for (const std::string& error : found)
            INFO(error);

        REQUIRE(found.size() == 1);
        CHECK(found[0].rfind(std::to_string(line) + ": ", 0) == 0);
        CHECK(found[0].find(text) != std::string::npos);
    }
};

// Collects the reads of `name` in source order
struct ReadFinder : AstVisitor
{
    std::string name;
    std::vector<AstExprLocal*> locals;
    std::vector<AstExprGlobal*> globals;

    explicit ReadFinder(std::string name)
        : name(std::move(name))
    {
    }

    bool visit(AstExprLocal* node) override
    {
        if (node->local->name == name.c_str())
            locals.push_back(node);
        return true;
    }

    bool visit(AstExprGlobal* node) override
    {
        if (node->name == name.c_str())
            globals.push_back(node);
        return true;
    }
};

} // namespace

TEST_SUITE_BEGIN("FinalBindings");

TEST_CASE_FIXTURE(FinalBindingsFixture, "every_form_of_the_declaration_parses")
{
    ParseResult result = parse(R"(
final x = 3
final a, b = f()
final c: number, d: string = 1, "two"
final function g(n: number): number return n end
@native final function h() end
)");

    REQUIRE(result.errors.empty());
    REQUIRE(result.root->body.size == 5);

    for (size_t i = 0; i < 3; ++i)
    {
        AstStatLocal* stat = result.root->body.data[i]->as<AstStatLocal>();
        REQUIRE(stat);
        CHECK(stat->isConst);
        for (AstLocal* var : stat->vars)
        {
            CHECK(var->isFinal);
            CHECK(var->isConst);
            CHECK(!var->hoistedUntil);
        }
    }

    for (size_t i = 3; i < 5; ++i)
    {
        AstStatLocalFunction* stat = result.root->body.data[i]->as<AstStatLocalFunction>();
        REQUIRE(stat);
        CHECK(stat->name->isFinal);
        CHECK(stat->name->isConst);
    }
}

TEST_CASE_FIXTURE(FinalBindingsFixture, "final_is_still_a_name")
{
    checkParses("local final = 1");
    checkParses("const final = 1");
    checkParses("final = 1");
    checkParses("final += 1");
    checkParses("final, x = 1, 2");
    checkParses("x, final = 1, 2");
    checkParses("final.x = 1");
    checkParses("final['x'] = 1");
    checkParses("final.x()");
    checkParses("final:x()");
    checkParses("final()");
    checkParses("final(x)");
    checkParses("final { 1, 2 }");
    checkParses("final 'x'");
    checkParses("final [[x]]");
    checkParses("function final() end");
    checkParses("local function final(final) return final end");
    checkParses("const function final() end");
    checkParses("function t.final() end");
    checkParses("function final.t() end");
    checkParses("local t = { final = final, [final] = final }");
    checkParses("for final = 1, 2 do print(final) end");
    checkParses("for final, x in final do print(final) end");
    checkParses("type final = number");
    checkParses("return final");
    checkParses("local x = final\nlocal y = final");
    checkParses("if final then return final end");
    checkParses("final final = 1\nprint(final)");
    checkParses("final function final() end");
    checkParses("while true do continue end\nconst y = 1\ntype T = number\nfinal continue, const, type = 1, 2, 3");
}

TEST_CASE_FIXTURE(FinalBindingsFixture, "final_declarations_need_the_flag_and_a_luwu_module")
{
    CHECK(errors("final x = 1", Language::Luau).size() == 1);
    // the module still parses the declaration
    CHECK(parse("final x = 1", Language::Luau).root->body.data[0]->is<AstStatLocal>());

    ScopedFastFlag off{FFlag::DebugLuwuFinalBindings, false};
    checkError("final x = 1", 1, "Incomplete statement");
    checkParses("print(Cat)\nlocal Cat = 1\nclass Cat end");
}

TEST_CASE_FIXTURE(FinalBindingsFixture, "a_final_binding_needs_a_value")
{
    checkError("final x", 1, "Missing initializer in final declaration");
    checkError("final x, y = 1", 1, "Missing initializer in final declaration");
    checkParses("final x, y = f()");
    checkParses("final x, y = ...");
}

TEST_CASE_FIXTURE(FinalBindingsFixture, "assigning_to_a_final_binding")
{
    for (const char* assignment : {"x = 2", "x += 1", "y, x = 1, 2", "function x() end"})
    {
        INFO(assignment);
        const std::string text = assignment;
        const std::string message = "'x' is final and can't be reassigned (declared on line ";

        checkError("final x = 1\n" + text, 2, message + "1)");
        checkError(text + "\nfinal x = 1", 1, message + "2)");
        checkError("local function f()\n" + text + "\nend\nfinal x = 1", 2, message + "4)");
        checkError("local x = 0\ndo\n" + text + "\nfinal x = 1\nend", 3, message + "4)");
        checkParses("local x = 0\n" + text + "\ndo\nfinal x = 1\nend");
    }

    checkParses("x.y = 1\nfinal function f() x.y = 1 end");
    checkParses("local function f() x.y = 1 end\nfinal x = {}");
}

TEST_CASE_FIXTURE(FinalBindingsFixture, "one_block_cannot_declare_a_final_name_twice")
{
    const std::vector<std::string> finals = {"final x = 1", "final x, y = 1, 2", "final y, x = 1, 2", "final function x() end"};
    const std::vector<std::string> others = {
        "local x = 1", "local x", "local z, x = 1, 2", "const x = 1", "local function x() end", "const function x() end", "export x = 1"
    };

    auto checkPair = [&](const std::string& first, const std::string& second, bool topLevelOnly)
    {
        checkError(first + "\n" + second, 2, "('x' is also declared on line 1)");
        if (topLevelOnly)
            return;

        checkError("do\n" + first + "\n" + second + "\nend", 3, "('x' is also declared on line 2)");
        checkError("local function f()\n" + first + "\n" + second + "\nend", 3, "('x' is also declared on line 2)");
        checkError("repeat\n" + first + "\n" + second + "\nuntil true", 3, "('x' is also declared on line 2)");

        checkParses(first + "\ndo\n" + second + "\nend");
        checkParses("do\n" + first + "\nend\n" + second);
        checkParses("do\n" + first + "\nend\ndo\n" + second + "\nend");
    };

    for (const std::string& declaration : finals)
    {
        for (const std::string& other : others)
        {
            checkPair(declaration, other, other.rfind("export", 0) == 0);
            checkPair(other, declaration, other.rfind("export", 0) == 0);
        }
    }

    for (const char* declaration : {"final x = 1", "final function x() end"})
    {
        for (const char* other : {"final x = 1", "final function x() end"})
            checkPair(declaration, other, false);

        checkPair("class x end", declaration, true);
        checkPair(declaration, "class x end", true);
    }

    for (const std::string& other : others)
    {
        checkPair("class x end", other, true);
        checkPair(other, "class x end", true);
    }

    // `export function` gives a local declared above it a value
    for (const std::string& declaration : finals)
    {
        checkError(declaration + "\nexport function x() end", 2, "'x' is final and can't be reassigned (declared on line 1)");
        checkError("export function x() end\n" + declaration, 2, "('x' is also declared on line 1)");
    }
    checkError("class x end\nexport function x() end", 2, "('x' is also declared on line 1)");
    checkError("export function x() end\nclass x end", 2, "('x' is also declared on line 1)");

    checkError("class x end\nclass x end", 2, "A class named 'x' has already been declared in this module");
    checkError("final x, x = 1, 2", 1, "('x' is also declared on line 1)");

    // `local` and `const` still redeclare each other
    checkParses("local x = 1\nconst x = 2\nlocal function x() end\nlocal x = 3");
}

TEST_CASE_FIXTURE(FinalBindingsFixture, "inner_blocks_and_parameters_can_shadow_a_final_binding")
{
    checkParses("final x = 1\ndo local x = 2 end\nfor x = 1, 2 do end\nfor x in f do end\nlocal function g(x) end");
    checkParses("class Cat end\ndo local Cat = 1 end\nlocal function g(Cat) end");
    // a parameter is in a block around the function's body, as it is for `local`
    checkParses("local function g(x)\nfinal x = 1\nreturn x\nend");
    checkError("local function g(x)\nprint(x)\nfinal x = 1\nend", 2, "'x' is always nil here");
    checkParses("for x = 1, 2 do\nfinal x = 1\nprint(x)\nend");
}

TEST_CASE_FIXTURE(FinalBindingsFixture, "reading_a_final_binding_above_its_declaration")
{
    const std::string message = "'x' is always nil here. Move this code below the declaration on line ";
    checkError("print(x)\nfinal x = 1", 1, message + "2 or read 'x' inside a function");
    checkError("do print(x) end\nfinal x = 1", 1, message + "2");
    checkError("while x do end\nfinal x = 1", 1, message + "2");
    checkError("local y = x\nfinal function x() end", 1, message + "2");
    checkError("final x = x", 1, "'x' is always nil in its declaration");
    checkError("final y, x = 1, y", 1, "'y' is always nil in its declaration");
    checkError("local x = 0\ndo\nprint(x)\nfinal x = 1\nend", 3, message + "4");
    checkError("local function f()\nprint(x)\nfinal x = 1\nend", 2, message + "3");
    checkError("x.y = 1\nfinal x = {}", 1, message + "2");
    checkError("print(Cat)\nclass Cat end", 1, "'Cat' is always nil here. Move this code below the declaration on line 2");
    checkError("Cat = 1\nclass Cat end", 1, "'Cat' is final and can't be reassigned (declared on line 2)");

    checkParses("local function f() return x end\nfinal x = 1");
    checkParses("final x = function() return x end");
    checkParses("local function f(y = x) end\nfinal x = 1");
    checkParses("class Cat\nfriend = Dog()\nend\nclass Dog end");
    checkParses("local function f() return Cat() end\nclass Cat end");
    checkParses("type X = typeof(x)\nfinal x = 1");
    checkParses("do print(x) end\ndo final x = 1 end\nprint(x)");
    checkParses("print(x)\nlocal function f() final x = 1 end");
}

TEST_CASE_FIXTURE(FinalBindingsFixture, "until_conditions_after_a_skipped_declaration")
{
    checkError(
        "repeat\nif f() then continue end\nfinal x = 1\nuntil x == 1",
        4,
        "'x' can be nil here because the 'continue' on line 2 skips the declaration on line 3"
    );
    checkError("repeat\nif f() then continue end\nfinal x = 1\nuntil f(function() return x end)", 4, "'x' can be nil here");

    checkParses("repeat\nfinal x = 1\nif f() then continue end\nuntil x == 1");
    checkParses("repeat\nfinal x = 1\nuntil x == 1");
    checkParses("repeat\nfor i = 1, 2 do continue end\nfinal x = 1\nuntil x == 1");
    checkParses("repeat\nlocal function f() while true do continue end end\nfinal x = 1\nuntil x == 1");
    checkParses("while true do\nif f() then continue end\nrepeat\nfinal x = 1\nuntil x == 1\nend");
}

TEST_CASE_FIXTURE(FinalBindingsFixture, "reads_above_the_declaration_name_the_final_binding")
{
    ParseResult result = parse(R"(
local x = 0
do
    local function outer()
        do local x = 1; print(x) end
        return function() return x end
    end
    final x = 2
    print(x)
end
print(x)
)");
    REQUIRE(result.errors.empty());

    ReadFinder reads{"x"};
    result.root->visit(&reads);
    REQUIRE(reads.globals.empty());
    REQUIRE(reads.locals.size() == 4);

    AstLocal* binding = reads.locals[2]->local;
    CHECK(binding->isFinal);
    REQUIRE(binding->hoistedUntil);
    CHECK(binding->hoistedUntil->line == 7);
    CHECK(binding->mayBeNilAt(reads.locals[1]->location));
    CHECK(!binding->mayBeNilAt(reads.locals[2]->location));

    CHECK(reads.locals[1]->local == binding);
    CHECK(reads.locals[1]->upvalue);
    CHECK(!reads.locals[2]->upvalue);

    // the inner local shadows the final binding, not the outer one
    CHECK(!reads.locals[0]->local->isFinal);
    CHECK(reads.locals[0]->local->shadow == binding);
    CHECK(reads.locals[3]->local == binding->shadow);
}

TEST_CASE_FIXTURE(FinalBindingsFixture, "a_function_reading_itself_is_not_hoisted")
{
    ParseResult result = parse("final function f() return f() end\nfinal g = function() return g() end");
    REQUIRE(result.errors.empty());
    CHECK(!result.root->body.data[0]->as<AstStatLocalFunction>()->name->hoistedUntil);
    CHECK(result.root->body.data[1]->as<AstStatLocal>()->vars.data[0]->hoistedUntil);
}

TEST_CASE_FIXTURE(FinalBindingsFixture, "type_functions_cannot_read_a_final_binding")
{
    checkError("type function f() return x end\nfinal x = 1", 1, "Type function cannot reference outer local 'x'");
    checkError("final x = 1\ntype function f() return x end", 2, "Type function cannot reference outer local 'x'");
}

TEST_CASE_FIXTURE(FinalBindingsFixture, "exports_cannot_be_final")
{
    checkError("export final x = 1", 1, "'export' can't be combined with 'final'");
    checkError("export final function f() end", 1, "'export' can't be combined with 'final'");
}

TEST_CASE_FIXTURE(FinalBindingsFixture, "bindings_nothing_above_reads_compile_like_const")
{
    const std::string source = R"(
%s limit = 10
%s floor = math.floor
%s a, b = f()
%s function double(n) return n * 2 end
%s config = { size = 3, get = function() return 1 end }
print(limit * 2, floor(a), double(b), config.get())
for i = 1, 3 do
    %s step = i * 2
    print(function() return step + limit end)
end
%s function count(n) return if n == 0 then 0 else 1 + count(n - 1) end
local function g(x) %s y = x + 1 return y end
print(g(1), count(2))
repeat %s done = f() until done
)";

    auto withKeyword = [&](const std::string& keyword)
    {
        std::string result = source;
        for (size_t at = result.find("%s"); at != std::string::npos; at = result.find("%s"))
            result.replace(at, 2, keyword);
        return result;
    };

    for (int optimizationLevel = 0; optimizationLevel <= 2; ++optimizationLevel)
        CHECK_EQ(compile(withKeyword("final"), optimizationLevel), compile(withKeyword("const"), optimizationLevel));
}

TEST_CASE_FIXTURE(FinalBindingsFixture, "bindings_read_above_start_as_nil_and_fold_below")
{
    CHECK_EQ("\n" + compile(R"(
const function main() return helper(limit) end
final limit = 10
final function helper(n) return n + 1 end
print(main, helper(limit))
)", 2), R"(
Function 0 (main):
GETUPVAL R0 0
GETUPVAL R1 1
CALL R0 1 -1
RETURN R0 -1

Function 1 (helper):
ADDK R1 R0 K0 [1]
RETURN R1 1

Function 2 (??):
LOADNIL R0
LOADNIL R1
NEWCLOSURE R2 P0
CAPTURE REF R1
CAPTURE REF R0
LOADN R0 10
DUPCLOSURE R1 K0 ['helper']
GETIMPORT R3 2 [print]
MOVE R4 R2
LOADN R5 11
CALL R3 2 0
CLOSEUPVALS R0
RETURN R0 0

)");
}

TEST_CASE_FIXTURE(FinalBindingsFixture, "a_hoisted_function_captures_itself_by_value")
{
    std::string code = compile(R"(
const function main() return count(3) end
final function count(n) return if n == 0 then 0 else count(n - 1) end
)", 1);

    CHECK(code.find("NEWCLOSURE R1 P0\nCAPTURE REF R0\nDUPCLOSURE R0 K0 ['count']\nCAPTURE VAL R0\n") != std::string::npos);
}

TEST_CASE_FIXTURE(FinalBindingsFixture, "final_declarations_print_back")
{
    const std::string source = "final x, y: number = 1, 2\nfinal function f() return x end\nlocal z = 1\nconst w = 1";
    ParseOptions options;
    options.storeCstData = true;
    ParseResult result = Parser::parse(source.data(), source.size(), names, allocator, options);
    REQUIRE(result.errors.empty());
    CHECK(prettyPrintWithTypes(*result.root, result.cstNodeMap) == source);
}

namespace
{

struct FinalBindingTypesFixture : BuiltinsFixture
{
    ScopedFastFlag finalBindings{FFlag::DebugLuwuFinalBindings, true};
};

} // namespace

TEST_CASE_FIXTURE(FinalBindingTypesFixture, "functions_above_read_the_type_without_nil")
{
    LUAU_REQUIRE_NO_ERRORS(check(R"(
--!strict
const function main()
    const n = limit + 1
    const s: string = name
    const twice = double(n)
    return n, s, twice, config.size, first, second
end
final limit = 10
final name: string = "Nanuk"
final function double(n: number)
    return n * 2
end
final config = { size = 3 }
final first, second = (function(): (boolean, string) return true, "b" end)()
const n, s, twice, size, a, b = main()
)"));

    CHECK_EQ("number", toString(requireType("n")));
    CHECK_EQ("string", toString(requireType("s")));
    CHECK_EQ("number", toString(requireType("twice")));
    CHECK_EQ("number", toString(requireType("size")));
    CHECK_EQ("boolean", toString(requireType("a")));
    CHECK_EQ("string", toString(requireType("b")));
}

TEST_CASE_FIXTURE(FinalBindingTypesFixture, "functions_above_report_wrong_uses")
{
    CheckResult result = check(R"(
--!strict
const function main()
    const text: string = limit
    return double("a"), text
end
final limit = 10
final function double(n: number)
    return n * 2
end
)");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK(get<TypeMismatch>(result.errors[0]));
    CHECK_EQ(result.errors[0].location.begin.line, 3);
    CHECK(get<TypeMismatch>(result.errors[1]));
    CHECK_EQ(result.errors[1].location.begin.line, 4);
}

TEST_CASE_FIXTURE(FinalBindingTypesFixture, "functions_that_call_each_other_have_types")
{
    LUAU_REQUIRE_NO_ERRORS(check(R"(
--!strict
final function is_even(n: number): boolean
    return n == 0 or is_odd(n - 1)
end
final function is_odd(n: number): boolean
    return n ~= 0 and is_even(n - 1)
end
const even, odd = is_even(2), is_odd(2)

const function make()
    final function ping(n: number)
        return if n == 0 then "ping" else pong(n - 1)
    end
    final function pong(n: number)
        return if n == 0 then "pong" else ping(n - 1)
    end
    return ping(3)
end
const last = make()
)"));

    CHECK_EQ("boolean", toString(requireType("even")));
    CHECK_EQ("boolean", toString(requireType("odd")));
    CHECK_EQ("string", toString(requireType("last")));
}

TEST_CASE_FIXTURE(FinalBindingTypesFixture, "types_match_const_when_nothing_above_reads")
{
    const std::string source = R"(
%s point = { x = 1, y = "a" }
point.x = 2
%s maybe = if point.x > 1 then "text" else nil
%s function id(value) return value end
%s recursive = function(n: number): number return n end
)";

    std::vector<std::string> types[2];
    const std::string keywords[2] = {"const", "final"};
    for (int i = 0; i < 2; ++i)
    {
        std::string text = source;
        for (size_t at = text.find("%s"); at != std::string::npos; at = text.find("%s"))
            text.replace(at, 2, keywords[i]);

        LUAU_REQUIRE_NO_ERRORS(check(text));
        for (const char* name : {"point", "maybe", "id", "recursive"})
            types[i].push_back(toString(requireType(name)));
    }

    CHECK(types[0] == types[1]);
}

TEST_CASE_FIXTURE(FinalBindingTypesFixture, "typeof_in_an_annotation_can_name_a_binding_below")
{
    LUAU_REQUIRE_NO_ERRORS(check(R"(
--!strict
type Config = typeof(defaults)
type Size = typeof(defaults.size)
const function size(config: Config): Size
    return config.size
end
final defaults = { size = 3 }
const n = size(defaults)
)"));

    CHECK_EQ("number", toString(requireType("n")));
}

TEST_CASE_FIXTURE(FinalBindingTypesFixture, "loops_and_nested_blocks_have_types")
{
    LUAU_REQUIRE_NO_ERRORS(check(R"(
--!strict
const readers: { () -> number } = {}
for i = 1, 3 do
    table.insert(readers, function() return value end)
    do
        const function nested() return value + 1 end
    end
    final value = i * 2
end
repeat
    const function read() return done end
    final done = #readers > 2
until done
)"));
}

TEST_CASE_FIXTURE(FinalBindingTypesFixture, "assigning_reports_the_syntax_error")
{
    for (const char* assignment : {"limit = 5", "limit += 1", "function limit() end", "limit, other = 1, 2"})
    {
        for (const char* source : {"const function set() %s end\nfinal limit = 10", "final limit = 10\n%s", "%s\nfinal limit = 10"})
        {
            std::string text = std::string("--!nonstrict\nlocal other = 1\n") + source + "\nconst n: number = other";
            text.replace(text.find("%s"), 2, assignment);
            INFO(text);

            CheckResult result = check(text);
            REQUIRE(!result.errors.empty());
            CHECK(get<SyntaxError>(result.errors[0]));
        }
    }
}

TEST_CASE_FIXTURE(FinalBindingTypesFixture, "autocomplete_offers_final_bindings")
{
    // The entries at the `@` in the source
    auto entries = [&](std::string source)
    {
        size_t at = source.find('@');
        source.erase(at, 1);
        unsigned line = unsigned(std::count(source.begin(), source.begin() + at, '\n'));
        unsigned column = unsigned(at - (source.rfind('\n', at - 1) + 1));

        fileResolver.source["MainModule"] = source;
        FrontendOptions options;
        options.forAutocomplete = true;
        options.retainFullTypeGraphs = true;
        getFrontend().markDirty("MainModule");
        getFrontend().check("MainModule", options);
        return autocomplete(
                   getFrontend(),
                   "MainModule",
                   Position{line, column},
                   [](std::string, std::optional<const ExternType*>, std::optional<std::string>)
                   {
                       return std::nullopt;
                   }
        )
            .entryMap;
    };

    AutocompleteEntryMap inFunction = entries("const function main()\n    @\nend\nfinal limit = 10\nlocal other = 1\n");
    CHECK(inFunction.count("final"));
    CHECK(inFunction.count("limit"));
    CHECK(!inFunction.count("other"));

    AutocompleteEntryMap inArgument = entries("const function main()\n    print(@)\nend\nfinal limit = 10\n");
    CHECK(inArgument.count("limit"));

    AutocompleteEntryMap atTopLevel = entries("local a = 1\n@\nfinal limit = 10\n");
    CHECK(!atTopLevel.count("limit"));
}

TEST_CASE_FIXTURE(FinalBindingTypesFixture, "typing_final_bindings")
{
    const char* before = "local a = 1\n";
    const char* after = "\nlocal unrelated = 1\nprint(unrelated + 1)\n";
    for (const char* text : {
             "final limit = 10",
             "final limit: number = a",
             "final first, second = 1, 2",
             "final double = function(n: number) return n * 2 end",
             "final function double(n: number): number\n    return n * 2\nend",
             "const function main()\n    return a\nend",
         })
    {
        INFO(text);
        checkTypewriting(*this, before, text, after);
    }

}

namespace
{

struct FinalBindingLintsFixture : ClassesFixture
{
    ScopedFastFlag finalBindings{FFlag::DebugLuwuFinalBindings, true};

    // Each warning from the two lints as "line: message". Lines count from 1.
    std::vector<std::string> warnings(const std::string& source)
    {
        LintOptions options;
        options.enableWarning(LintWarning::Code_FinalFunction);
        options.enableWarning(LintWarning::Code_MisplacedTraitFunction);

        std::vector<std::string> found;
        for (const LintWarning& warning : lint(source, options).warnings)
            found.push_back(std::to_string(warning.location.begin.line + 1) + ": " + warning.text);
        return found;
    }

    void checkQuiet(const std::string& source)
    {
        INFO(source);
        for (const std::string& warning : warnings(source))
            FAIL_CHECK(warning);
    }

    // The source has one warning, on `line`, that contains `text`
    void checkWarning(const std::string& source, unsigned line, const std::string& text)
    {
        INFO(source);
        std::vector<std::string> found = warnings(source);
        for (const std::string& warning : found)
            INFO(warning);
        REQUIRE_EQ(found.size(), 1);
        CHECK_EQ(found[0].substr(0, found[0].find(':')), std::to_string(line));
        CHECK(found[0].find(text) != std::string::npos);
    }
};

} // namespace

TEST_CASE_FIXTURE(FinalBindingLintsFixture, "lint_global_functions_that_can_be_final")
{
    checkWarning("function foo() end", 1, "'final function foo'");
    checkWarning("const function main() return foo() end\nfunction foo() end\nmain()\nfoo()", 2, "'final function foo'");
    checkWarning("function foo() return foo() end", 1, "'final function foo'");
    checkWarning("function foo() end\ndo local foo = 1 end", 1, "'final function foo'");

    // reassigned
    checkQuiet("function foo() end\nfoo = nil");
    checkQuiet("function foo() end\nfunction foo() end");
    checkQuiet("function foo() end\nconst function reset() foo = nil end");
    checkQuiet("function foo() end\nfoo += 1");
    // a final binding can't be read here
    checkQuiet("foo()\nfunction foo() end");
    checkQuiet("if foo then foo() end\nfunction foo() end");
    // or share its name
    checkQuiet("function foo() end\nlocal foo = foo");
    checkQuiet("function foo() end\nclass foo end");
    // not at the top level, or not a variable
    checkQuiet("do function foo() end end");
    checkQuiet("const t = {}\nfunction t.foo() end\nfunction t:bar() end");
    // the host's functions
    checkQuiet("function print() end");
    // already hoisted
    checkQuiet("final function foo() end\nconst function bar() end\nlocal function baz() end");
}

TEST_CASE_FIXTURE(FinalBindingLintsFixture, "lint_functions_hoisted_by_hand")
{
    checkWarning("local foo\nconst function main() return foo() end\nfunction foo() end", 3, "remove 'local foo' on line 1");
    checkWarning("local foo\nconst function main() return foo() end\nfoo = function() end", 3, "remove 'local foo' on line 1");
    checkWarning("const function outer()\n    local foo, bar\n    bar = 1\n    function foo() return bar end\n    return foo\nend", 4, "line 2");
    checkWarning("class Cat\n    function f(self)\n        local g\n        function g() return g() end\n        return g\n    end\nend", 4, "line 3");

    checkQuiet("local foo\nfunction foo() end\nfoo = nil");
    checkQuiet("local foo = nil\nfunction foo() end");
    checkQuiet("local foo\nif math then function foo() end end");
    checkQuiet("local foo\nprint(foo)\nfunction foo() end");
    checkQuiet("local foo\nfoo = 1");
    checkQuiet("local foo\nlocal bar\nfoo, bar = function() end, function() end");
    checkQuiet("local foo\nfunction foo() end\nlocal foo = 1");
}

TEST_CASE_FIXTURE(FinalBindingLintsFixture, "lint_final_functions_meant_for_a_trait")
{
    checkWarning("final function greet(self) return self.name end", 1, "'const function greet'");
    checkWarning("do\n    final function make(Self, name) return Self(name) end\nend", 2, "'const function make'");

    checkQuiet("const function greet(self) return self.name end");
    checkQuiet("local function greet(self) return self.name end");
    checkQuiet("function greet(self) return self.name end");
    checkQuiet("final function greet(cat, self) return self.name end");
    checkQuiet("final greet = function(self) return self.name end");
    checkQuiet("class Cat\n    function greet(self) return self end\nend");
}

TEST_CASE_FIXTURE(FinalBindingLintsFixture, "lints_skip_luau_modules_and_the_flag")
{
    LintOptions options;
    options.enableWarning(LintWarning::Code_FinalFunction);
    options.enableWarning(LintWarning::Code_MisplacedTraitFunction);

    fileResolver.source["Module.luau"] = "function foo() end";
    configResolver.defaultConfig.language = Language::Luau;
    CHECK(lintModule("Module.luau", options).warnings.empty());

    configResolver.defaultConfig.language = Language::Luwu;
    ScopedFastFlag off{FFlag::DebugLuwuFinalBindings, false};
    CHECK(warnings("function foo() end").empty());
}

TEST_CASE_FIXTURE(FinalBindingLintsFixture, "lint_an_inner_block_that_shadows_a_final_binding")
{
    LintOptions options;
    options.enableWarning(LintWarning::Code_LocalShadow);

    for (const char* source : {
             "final limit = 10\ndo\n    local limit = 5\n    print(limit)\nend\nprint(limit)",
             "do\n    local limit = 5\n    print(limit)\nend\nfinal limit = 10\nprint(limit)",
         })
    {
        INFO(source);
        LintResult result = lint(source, options);
        REQUIRE_EQ(result.warnings.size(), 1);
        CHECK_EQ(result.warnings[0].code, LintWarning::Code_LocalShadow);
    }
}

TEST_CASE_FIXTURE(FinalBindingLintsFixture, "typing_functions_the_lints_report")
{
    const char* after = "\nlocal unrelated = 1\nprint(unrelated + 1)\n";
    checkTypewriting(*this, "local a = 1\n", "function double(n: number): number\n    return n * 2\nend", after);
    checkTypewriting(*this, "local a = 1\n", "final function double(self: number): number\n    return self * 2\nend", after);

}

namespace
{

struct ClassFlags
{
    ScopedFastFlag flags[6] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuDefaultArguments, true},
        {FFlag::DebugLuwuTags, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::DebugLuwuClassesInFunctions, true},
    };
};

struct FinalClassesFixture : FinalBindingsFixture
{
    ClassFlags classFlags;

    // Declares `x` in every way that isn't a function or an ordinary binding, and gives the word for it in messages
    const std::vector<std::pair<std::string, std::string>> declarations = {
        {"class x end", "class"},
        {"class x(value: number) end", "class"},
        {"trait x end", "trait"},
        {"enum x tag Only end", "enum"},
        {"tag x", "tag"},
        {"tag x(value: number)", "tag"},
        {"tag x with end", "tag"},
        {"tag x(value: number) with end", "tag"},
        {"tag y, x", "tag"},
        {"tag x, y with end", "tag"},
    };

    // The openings of the blocks that can hold a declaration, each on one line
    const std::vector<std::string> blocks = {
        "do", "local function f()", "for i = 1, 2 do", "for _, v in t do", "while f() do", "if f() then", "if f() then else", "final function f()"
    };

    static std::string article(const std::string& kind)
    {
        return (kind == "enum" ? "An " : "A ") + kind + " can't share its name";
    }
};

struct FinalClassTypesFixture : FinalBindingTypesFixture
{
    ClassFlags classFlags;
};

} // namespace

TEST_CASE_FIXTURE(FinalClassesFixture, "one_block_cannot_declare_a_class_name_twice")
{
    const std::vector<std::string> others = {
        "local x = 1", "local z, x = 1, 2", "const x = 1", "local function x() end", "const function x() end", "final x = 1", "final function x() end"
    };

    for (const auto& [declaration, kind] : declarations)
    {
        for (const std::string& other : others)
        {
            const bool otherIsFinal = other.rfind("final", 0) == 0;
            const std::string classFirst = otherIsFinal ? "can't share its name" : article(kind);

            checkError(declaration + "\n" + other, 2, "('x' is also declared on line 1)");
            checkError(other + "\n" + declaration, 2, article(kind));

            for (const std::string& block : blocks)
            {
                checkError(block + "\n" + declaration + "\n" + other + "\nend", 3, classFirst);
                checkError(block + "\n" + other + "\n" + declaration + "\nend", 3, article(kind));
            }
            checkError("repeat\n" + declaration + "\n" + other + "\nuntil true", 3, "('x' is also declared on line 2)");

            checkParses(declaration + "\ndo\n" + other + "\nend");
            checkParses("do\n" + declaration + "\ndo\n" + other + "\nend\nend");
            checkParses("do\n" + other + "\ndo\n" + declaration + "\nend\nend");
        }

        for (const auto& [second, secondKind] : declarations)
        {
            // `y` would be declared twice too
            if (declaration.find('y') != std::string::npos && second.find('y') != std::string::npos)
                continue;

            for (const std::string& block : blocks)
                checkError(block + "\n" + declaration + "\n" + second + "\nend", 3, article(secondKind));
        }

        // a parameter or loop variable is in a block around the declaration
        checkParses("local function f(x)\n" + declaration + "\nend");
        checkParses("for x = 1, 2 do\n" + declaration + "\nend");
    }
}

TEST_CASE_FIXTURE(FinalClassesFixture, "reading_a_class_above_its_declaration")
{
    for (const auto& [declaration, kind] : declarations)
    {
        checkError("print(x)\n" + declaration, 1, "'x' is always nil here. Move this code below the declaration on line 2");
        checkError("do print(x) end\n" + declaration, 1, "'x' is always nil here");
        checkError("class Other\nstatic value = x\nend\n" + declaration, 2, "'x' is always nil here");
        checkError("local x = 1\ndo\nprint(x)\n" + declaration + "\nend", 3, "'x' is always nil here");
        checkError("x = 1\n" + declaration, 1, "'x' is final and can't be reassigned (declared on line 2)");
        checkError("local function f() x = 1 end\n" + declaration, 1, "'x' is final and can't be reassigned (declared on line 2)");
        checkError(declaration + "\nx = 1", 2, "'x' is final and can't be reassigned (declared on line 1)");
        checkError(declaration + "\nfunction x() end", 2, "'x' is final and can't be reassigned (declared on line 1)");

        for (const std::string& block : blocks)
        {
            checkError(block + "\nprint(x)\n" + declaration + "\nend", 2, "'x' is always nil here. Move this code below the declaration on line 3");
            checkError(block + "\nclass Other\nstatic value = x\nend\n" + declaration + "\nend", 3, "'x' is always nil here");
            checkError(block + "\nx = 1\n" + declaration + "\nend", 2, "'x' is final and can't be reassigned (declared on line 3)");
            checkError(block + "\n" + declaration + "\nx = 1\nend", 3, "'x' is final and can't be reassigned (declared on line 2)");
            checkParses(block + "\nlocal function g() return x end\n" + declaration + "\nend");
            checkParses(block + "\nlocal y1: typeof(x)\n" + declaration + "\nend");
        }

        checkParses("local function g() return x end\n" + declaration);
        checkParses("local y1: typeof(x)\n" + declaration);
        checkParses("print(x)\nlocal function f()\n" + declaration + "\nend");
    }
}

TEST_CASE_FIXTURE(FinalClassesFixture, "until_conditions_after_a_skipped_class")
{
    for (const auto& [declaration, kind] : declarations)
    {
        checkError(
            "repeat\nif f() then continue end\n" + declaration + "\nuntil x",
            4,
            "'x' can be nil here because the 'continue' on line 2 skips the declaration on line 3"
        );
        checkParses("repeat\n" + declaration + "\nif f() then continue end\nuntil x");
    }
}

TEST_CASE_FIXTURE(FinalClassesFixture, "declarations_can_refer_to_the_ones_below")
{
    for (const char* source : {
             "trait A needs B end\ntrait B end\nclass C implements B, A end",
             "tag A(value: number) with\nfunction f(self) return B(self.value) end\nend\ntag B(value: number)",
             "class A\nfield = B()\nend\nclass B end",
             "class A(field = B()) end\nclass B end",
             "trait T(field: unknown) end\nclass A implements T(B()) end\nclass B end",
             "class A\nstatic make = function() return B() end\nend\nclass B end",
             "class A\nfunction f(self): B return B() end\nend\nclass B end",
             "class A\nfunction f(self) return E.Red end\nend\nenum E tag Red end",
             // a class exists by the time its static fields get their values
             "class A\nstatic all = { A }\nend",
         })
    {
        checkParses(source);
        for (const std::string& block : blocks)
            checkParses(block + "\n" + source + "\nend");
    }
}

TEST_CASE_FIXTURE(FinalClassesFixture, "a_class_goes_below_the_traits_it_implements")
{
    for (const char* declaration : {"class A implements T end", "tag A implements T", "tag A(value: number) implements T with end"})
    {
        const std::string kind = declaration[0] == 'c' ? "class" : "tag";
        checkError(std::string(declaration) + "\ntrait T end", 1, "Move this " + kind + " below trait 'T' (line 2)");
        for (const std::string& block : blocks)
        {
            checkError(block + "\n" + declaration + "\ntrait T end\nend", 2, "Move this " + kind + " below trait 'T' (line 3)");
            checkParses(block + "\ntrait T end\n" + declaration + "\nend");
        }
        checkError(std::string("do\n") + declaration + "\nend\ntrait T end", 2, "'T' is always nil here");
    }
}

TEST_CASE_FIXTURE(FinalClassesFixture, "classes_in_a_block_hoist_without_the_flag")
{
    ScopedFastFlag off{FFlag::DebugLuwuFinalBindings, false};

    for (const auto& [declaration, kind] : declarations)
    {
        checkParses("do\nprint(x)\n" + declaration + "\nend");
        checkParses("do\nlocal x = 1\n" + declaration + "\nend");
        checkParses("do\n" + declaration + "\nlocal x = 1\nend");
        checkParses("repeat\nif f() then continue end\n" + declaration + "\nuntil x");

        ReadFinder finder{"x"};
        parse("do\nprint(x)\n" + declaration + "\nend").root->visit(&finder);
        REQUIRE(finder.locals.size() >= 1);
        CHECK(finder.locals[0]->local->classStat);
        CHECK(finder.locals[0]->local->hoistedUntil);
    }
}

TEST_CASE_FIXTURE(FinalClassesFixture, "tags_nothing_above_reads_are_not_hoisted")
{
    const std::string source = R"(
const function make()
    tag Go implements Named
    tag Meters(value: number)
    return Go, Meters(3)
end
for i = 1, 3 do
    tag Step
    print(Step, make())
end
)";
    const std::string named = "trait Named\nfunction name(self) return 1 end\nend\n";

    for (int optimizationLevel = 0; optimizationLevel <= 2; ++optimizationLevel)
    {
        std::string on = compile(named + source, optimizationLevel);
        ScopedFastFlag off{FFlag::DebugLuwuFinalBindings, false};
        CHECK_EQ(on, compile(named + source, optimizationLevel));
        // the trait is hoisted
        CHECK_EQ(on.find("LOADNIL"), on.rfind("LOADNIL"));
    }
}

TEST_CASE_FIXTURE(FinalClassTypesFixture, "functions_above_read_the_type_of_a_class")
{
    LUAU_REQUIRE_NO_ERRORS(check(R"(
--!strict
local function f()
    const function main()
        const cat = Cat("Nanuk")
        return cat, cat:describe(), Go, Meters(3).value
    end
    class Cat(public const name: string)
        public function describe(self): string
            return self.name
        end
    end
    tag Go
    tag Meters(value: number)
    const cat, text, go, meters = main()
    return cat, text, go, meters
end
const cat, text, go, meters = f()
)"));

    CHECK_EQ("Cat", toString(requireType("cat")));
    CHECK_EQ("string", toString(requireType("text")));
    CHECK_EQ("Go", toString(requireType("go")));
    CHECK_EQ("number", toString(requireType("meters")));
}

TEST_CASE_FIXTURE(FinalClassTypesFixture, "typing_a_class_in_a_block")
{
    for (const char* text : {
             "class Cat\n    name: string\n    end",
             "trait Named\n    end",
             "enum Color\n        tag Red\n        tag Blue\n    end",
             "tag Go",
             "tag Meters(value: number)",
         })
    {
        INFO(text);
        checkTypewriting(*this, "local a = 1\ndo\n    ", text, "\n    local unrelated = 1\n    print(unrelated + 1)\nend\n");
    }
}

TEST_SUITE_END();
