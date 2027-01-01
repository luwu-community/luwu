// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/Common.h"
#include "Luau/Parser.h"
#include "Luau/PrettyPrinter.h"
#include "Luau/TypeAttach.h"

#include "Fixture.h"
#include "ScopedFlags.h"

#include "doctest.h"

LUAU_FASTFLAG(DebugLuwuFinalBindings)
LUAU_FASTFLAG(LuauExportValueSyntax)
LUAU_FASTFLAG(LuwuNoinlineAttribute)
LUAU_FASTFLAG(LuwuClasses)
LUAU_FASTFLAG(LuwuDestructuring)
LUAU_FASTFLAG(LuwuIfLocal)
LUAU_FASTFLAG(LuwuDoExpr)
LUAU_FASTFLAG(LuwuTableComprehensions)
LUAU_FASTFLAG(DebugLuwuPoperators)
LUAU_FASTFLAG(LuwuTableFunctionFields)
LUAU_FASTFLAG(DebugLuwuTags)
LUAU_FASTFLAG(LuwuTraits)
LUAU_FASTFLAG(DebugLuwuNestedDeclarations)
LUAU_FASTFLAG(LuauCstAttr)
LUAU_FASTFLAG(LuwuAttributesEverywhere)
LUAU_FASTFLAG(LuwuDefaultArguments)
LUAU_FASTFLAG(DebugLuwuTryExpressions)
LUAU_FASTFLAG(LuwuDeclareStatements)
LUAU_FASTFLAG(DebugLuwuNegationTypes)
LUAU_FASTFLAG(LuwuGenericNominals)
LUAU_FASTFLAG(DebugLuauForceOldSolver)
LUAU_FASTFLAG(DebugLuwuMatchExpressions)

using namespace Luau;

TEST_SUITE_BEGIN("PrettyPrinterTests");

TEST_CASE("test_1")
{
    const std::string example = R"(
local function isPortal(element)
    if type(element)~='table'then
        return false
    end

    return element.component == Core.Portal
end
)";

    CHECK_EQ(example, prettyPrint(example).code);
}

TEST_CASE("prettyPrint_AstStatBlock_overload")
{
    const std::string code = "local a = 1";
    ParseOptions options;
    Allocator allocator;
    AstNameTable names(allocator);
    ParseResult result = Parser::parse(code.c_str(), code.size(), names, allocator, options);
    REQUIRE(result.root != nullptr);

    std::string printed = prettyPrint(*result.root);
    CHECK_EQ("local a = 1", printed);
}

TEST_CASE("string_literals")
{
    const std::string code = R"( local S='abcdef\n\f\a\020' )";

    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("string_literals_containing_utf8")
{
    const std::string code = R"( local S='lalala こんにちは' )"; // Konichiwa!
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("if_stmt_spaces_around_tokens")
{
    const std::string one = R"( if     This then Once() end)";
    CHECK_EQ(one, prettyPrint(one).code);

    const std::string two = R"( if This     then Once() end)";
    CHECK_EQ(two, prettyPrint(two).code);

    const std::string three = R"( if This then     Once() end)";
    CHECK_EQ(three, prettyPrint(three).code);

    const std::string four = R"( if This then Once()     end)";
    CHECK_EQ(four, prettyPrint(four).code);

    const std::string five = R"( if This then Once()   else Other() end)";
    CHECK_EQ(five, prettyPrint(five).code);

    const std::string six = R"( if This then Once() else    Other() end)";
    CHECK_EQ(six, prettyPrint(six).code);

    const std::string seven = R"( if This then Once()    elseif true then Other() end)";
    CHECK_EQ(seven, prettyPrint(seven).code);

    const std::string eight = R"( if This then Once() elseif     true then Other() end)";
    CHECK_EQ(eight, prettyPrint(eight).code);

    const std::string nine = R"( if This then Once() elseif true    then Other() end)";
    CHECK_EQ(nine, prettyPrint(nine).code);
}

TEST_CASE("elseif_chains_indent_sensibly")
{
    const std::string code = R"(
        if This then
            Once()
        elseif That then
            Another()
        elseif SecondLast then
            Third()
        else
            IfAllElseFails()
        end
    )";

    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("strips_type_annotations")
{
    const std::string code = R"( local s: string= 'hello there' )";
    const std::string expected = R"( local s        = 'hello there' )";
    CHECK_EQ(expected, prettyPrint(code).code);
}

TEST_CASE("strips_type_assertion_expressions")
{
    const std::string code = R"( local s= some_function() :: any+ something_else() :: number )";
    const std::string expected = R"( local s= some_function()       + something_else()           )";
    CHECK_EQ(expected, prettyPrint(code).code);
}

TEST_CASE("function_taking_ellipsis")
{
    const std::string code = R"( function F(...) end )";

    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("omit_decimal_place_for_integers")
{
    const std::string code = R"( local a=5, 6, 7, 3.141, 1.1290000000000002e+45 )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("for_loop")
{
    const std::string one = R"( for i=1,10 do end )";
    CHECK_EQ(one, prettyPrint(one).code);

    const std::string code = R"( for i=5,6,7 do end )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("for_loop_spaces_around_tokens")
{
    const std::string one = R"( for index = 1, 10 do call(index) end )";
    CHECK_EQ(one, prettyPrint(one).code);

    const std::string two = R"( for index = 1  , 10 do call(index) end )";
    CHECK_EQ(two, prettyPrint(two).code);

    const std::string three = R"( for index = 1, 10  ,  3 do call(index) end )";
    CHECK_EQ(three, prettyPrint(three).code);

    const std::string four = R"( for index = 1, 10    do call(index) end )";
    CHECK_EQ(four, prettyPrint(four).code);

    const std::string five = R"( for index = 1, 10 do call(index)    end )";
    CHECK_EQ(five, prettyPrint(five).code);
}

TEST_CASE("for_in_loop")
{
    const std::string code = R"( for k, v in ipairs(x)do end )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("for_in_loop_spaces_around_tokens")
{
    const std::string one = R"( for k, v in ipairs(x)   do end )";
    CHECK_EQ(one, prettyPrint(one).code);

    const std::string two = R"( for k, v    in    ipairs(x) do end )";
    CHECK_EQ(two, prettyPrint(two).code);

    const std::string three = R"( for k  ,  v in ipairs(x) do end )";
    CHECK_EQ(three, prettyPrint(three).code);

    const std::string four = R"( for k, v in next  , t  do end )";
    CHECK_EQ(four, prettyPrint(four).code);

    const std::string five = R"( for k, v in ipairs(x) do   end )";
    CHECK_EQ(five, prettyPrint(five).code);
}

TEST_CASE("for_in_single_variable")
{
    const std::string one = R"( for key in pairs(x) do end )";
    CHECK_EQ(one, prettyPrint(one).code);
}

TEST_CASE("while_loop")
{
    const std::string code = R"( while f(x)do print() end )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("while_loop_spaces_around_tokens")
{
    const std::string one = R"( while     f(x) do print() end )";
    CHECK_EQ(one, prettyPrint(one).code);

    const std::string two = R"( while f(x)    do print() end )";
    CHECK_EQ(two, prettyPrint(two).code);

    const std::string three = R"( while f(x) do    print() end )";
    CHECK_EQ(three, prettyPrint(three).code);

    const std::string four = R"( while f(x) do print()    end )";
    CHECK_EQ(four, prettyPrint(four).code);
}

TEST_CASE("repeat_until_loop")
{
    const std::string code = R"( repeat print() until f(x) )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("repeat_until_loop_condition_on_new_line")
{
    const std::string code = R"(
    repeat
        print()
    until
        f(x) )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("lambda")
{
    const std::string one = R"( local p=function(o, m, g) return 77 end )";
    CHECK_EQ(one, prettyPrint(one).code);

    const std::string two = R"( local p=function(o, m, g,...)  return 77 end )";
    CHECK_EQ(two, prettyPrint(two).code);
}

TEST_CASE("local_assignment")
{
    const std::string one = R"( local x = 1 )";
    CHECK_EQ(one, prettyPrint(one).code);

    const std::string two = R"( local x, y, z = 1, 2, 3 )";
    CHECK_EQ(two, prettyPrint(two).code);

    const std::string three = R"( local x )";
    CHECK_EQ(three, prettyPrint(three).code);
}

TEST_CASE("local_assignment_spaces_around_tokens")
{
    const std::string one = R"( local    x = 1 )";
    CHECK_EQ(one, prettyPrint(one).code);

    const std::string two = R"( local x    = 1 )";
    CHECK_EQ(two, prettyPrint(two).code);

    const std::string three = R"( local x =    1 )";
    CHECK_EQ(three, prettyPrint(three).code);

    const std::string four = R"( local x   , y = 1, 2 )";
    CHECK_EQ(four, prettyPrint(four).code);

    const std::string five = R"( local x,    y = 1, 2 )";
    CHECK_EQ(five, prettyPrint(five).code);

    const std::string six = R"( local x, y = 1   , 2 )";
    CHECK_EQ(six, prettyPrint(six).code);

    const std::string seven = R"( local x, y = 1,    2 )";
    CHECK_EQ(seven, prettyPrint(seven).code);
}

TEST_CASE("local_function")
{
    const std::string one = R"( local function p(o, m, g) return 77 end )";
    CHECK_EQ(one, prettyPrint(one).code);

    const std::string two = R"( local function p(o, m, g,...)  return 77 end )";
    CHECK_EQ(two, prettyPrint(two).code);
}

TEST_CASE("local_function_spaces_around_tokens")
{
    const std::string one = R"( local     function p(o, m, ...) end )";
    CHECK_EQ(one, prettyPrint(one).code);

    const std::string two = R"( local function    p(o, m, ...) end )";
    CHECK_EQ(two, prettyPrint(two).code);
}

TEST_CASE("function")
{
    const std::string one = R"( function p(o, m, g) return 77 end )";
    CHECK_EQ(one, prettyPrint(one).code);

    const std::string two = R"( function p(o, m, g,...)  return 77 end )";
    CHECK_EQ(two, prettyPrint(two).code);
}

TEST_CASE("function_spaces_around_tokens")
{
    const std::string two = R"( function     p(o, m, ...) end )";
    CHECK_EQ(two, prettyPrint(two).code);

    const std::string three = R"( function p(   o, m, ...) end )";
    CHECK_EQ(three, prettyPrint(three).code);

    const std::string four = R"( function p(o   , m, ...) end )";
    CHECK_EQ(four, prettyPrint(four).code);

    const std::string five = R"( function p(o,   m, ...) end )";
    CHECK_EQ(five, prettyPrint(five).code);

    const std::string six = R"( function p(o, m   , ...) end )";
    CHECK_EQ(six, prettyPrint(six).code);

    const std::string seven = R"( function p(o, m,   ...) end )";
    CHECK_EQ(seven, prettyPrint(seven).code);

    const std::string eight = R"( function p(o, m, ...   ) end )";
    CHECK_EQ(eight, prettyPrint(eight).code);

    const std::string nine = R"( function p(o, m, ...)   end )";
    CHECK_EQ(nine, prettyPrint(nine).code);
}

TEST_CASE("function_with_types_spaces_around_tokens")
{
    std::string code = R"( function p<X, Y, Z...>(o: string, m: number, ...: any): string end )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( function p   <X, Y, Z...>(o: string, m: number, ...: any): string end )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( function p<X   , Y, Z...>(o: string, m: number, ...: any): string end )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( function p<X,   Y, Z...>(o: string, m: number, ...: any): string end )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( function p<X, Y,   Z...>(o: string, m: number, ...: any): string end )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( function p<X, Y, Z  ...>(o: string, m: number, ...: any): string end )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( function p<X, Y, Z...  >(o: string, m: number, ...: any): string end )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( function p<X, Y, Z...>  (o: string, m: number, ...: any): string end )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( function p<X, Y, Z...>(o  : string, m: number, ...: any): string end )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( function p<X, Y, Z...>(o:   string, m: number, ...: any): string end )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( function p<X, Y, Z...>(o: string  , m: number, ...: any): string end )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( function p<X, Y, Z...>(o: string,   m: number, ...: any): string end )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( function p<X, Y, Z...>(o: string, m: number,   ...: any): string end )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( function p<X, Y, Z...>(o: string, m: number, ...  : any): string end )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( function p<X, Y, Z...>(o: string, m: number, ...:   any): string end )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( function p<X, Y, Z...>(o: string, m: number, ...: any  ): string end )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( function p<X, Y, Z...>(o: string, m: number, ...: any)   :string end )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( function p<X, Y, Z...>(o: string, m: number, ...: any):    string end )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("returns_spaces_around_tokens")
{
    const std::string one = R"( return    1 )";
    CHECK_EQ(one, prettyPrint(one).code);

    const std::string two = R"( return 1   , 2 )";
    CHECK_EQ(two, prettyPrint(two).code);

    const std::string three = R"( return 1,  2 )";
    CHECK_EQ(three, prettyPrint(three).code);
}

TEST_CASE_FIXTURE(Fixture, "type_alias_spaces_around_tokens")
{
    std::string code = R"( type Foo = string )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type    Foo = string )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo    = string )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo =    string )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( export type Foo = string )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( export    type Foo = string )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo<X, Y, Z...> = string )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo  <X, Y, Z...> = string )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo<  X, Y, Z...> = string )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo<X  , Y, Z...> = string )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo<X,   Y, Z...> = string )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo<X, Y  , Z...> = string )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo<X, Y,   Z...> = string )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo<X, Y, Z  ...> = string )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo<X, Y, Z...  > = string )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "type_alias_with_defaults_spaces_around_tokens")
{
    std::string code = R"( type Foo<X = string, Z... = ...any> = string )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo<X   = string, Z... = ...any> = string )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo<X =   string, Z... = ...any> = string )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo<X = string, Z...   = ...any> = string )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo<X = string, Z... =   ...any> = string )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("table_literals")
{
    const std::string code = R"( local t={1, 2, 3, foo='bar', baz=99,[5.5]='five point five', 'end'} )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("more_table_literals")
{
    const std::string code = R"( local t={['Content-Type']='text/plain'} )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("table_literal_preserves_record_vs_general")
{
    const std::string code = R"( local t={['foo']='bar',quux=42} )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("table_literal_with_numeric_key")
{
    const std::string code = R"( local t={[5]='five',[6]='six'} )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("table_literal_with_keyword_key")
{
    const std::string code = R"( local t={['nil']=nil,['true']=true} )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("table_literal_closing_brace_at_correct_position")
{
    const std::string code = R"(
        local t={
            eggs='Tasty',
            avocado='more like awesomecavo amirite'
        }
    )";

    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("table_literal_with_semicolon_separators")
{
    const std::string code = R"(
        local t = { x = 1; y = 2 }
    )";

    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("table_literal_with_trailing_separators")
{
    const std::string code = R"(
        local t = { x = 1, y = 2, }
    )";

    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("table_literal_with_spaces_around_separator")
{
    const std::string code = R"(
        local t = { x = 1  , y = 2 }
    )";

    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("table_literal_with_spaces_around_equals")
{
    const std::string code = R"(
        local t = { x    =   1  }
    )";

    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("table_literal_multiline_with_indexers")
{
    const std::string code = R"(
        local t = {
            ["my first value"] = "x";
            ["my second value"] = "y";
        }
    )";

    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("method_calls")
{
    const std::string code = R"( foo.bar.baz:quux() )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("method_definitions")
{
    const std::string code = R"( function foo.bar.baz:quux() end )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("spaces_between_keywords_even_if_it_pushes_the_line_estimation_off")
{
    const std::string code = R"( if math.abs(raySlope) < 0.01 then return 0 end )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("numbers")
{
    const std::string code = R"( local a=2510238627 )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("infinity")
{
    const std::string code = R"( local a = 1e500    local b = 1e400 )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("numbers_with_separators")
{
    const std::string code = R"( local a = 123_456_789 )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("hexadecimal_numbers")
{
    const std::string code = R"( local a = 0xFFFF )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("binary_numbers")
{
    const std::string code = R"( local a = 0b0101 )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("single_quoted_strings")
{
    const std::string code = R"( local a = 'hello world' )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("double_quoted_strings")
{
    const std::string code = R"( local a = "hello world" )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("simple_interp_string")
{
    const std::string code = R"( local a = `hello world` )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("raw_strings")
{
    const std::string code = R"( local a = [[ hello world ]] )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("raw_strings_with_blocks")
{
    const std::string code = R"( local a = [==[ hello world ]==] )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("escaped_strings")
{
    const std::string code = R"( local s='\\b\\t\\n\\\\' )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("escaped_strings_2")
{
    const std::string code = R"( local s="\a\b\f\n\r\t\v\'\"\\" )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("escaped_strings_newline")
{
    const std::string code = R"(
    print("foo \
        bar")
    )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("escaped_strings_raw")
{
    const std::string code = R"( local x = [=[\v<((do|load)file|require)\s*\(?['"]\zs[^'"]+\ze['"]]=] )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("position_correctly_updated_when_writing_multiline_string")
{
    const std::string code = R"(
    call([[
        testing
    ]]) )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("need_a_space_between_number_literals_and_dots")
{
    const std::string code = R"( return point and math.ceil(point* 100000* 100)/ 100000 .. '%'or '' )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("binary_keywords")
{
    const std::string code = "local c = a0 ._ or b0 ._";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("function_call_parentheses_no_args")
{
    const std::string code = R"( call() )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("function_call_parentheses_one_arg")
{
    const std::string code = R"( call(arg) )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("function_call_parentheses_multiple_args")
{
    const std::string code = R"( call(arg1, arg3, arg3) )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("function_call_parentheses_multiple_args_no_space")
{
    const std::string code = R"( call(arg1,arg3,arg3) )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("function_call_parentheses_multiple_args_space_before_commas")
{
    const std::string code = R"( call(arg1 ,arg3 ,arg3) )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("function_call_spaces_before_parentheses")
{
    const std::string code = R"( call () )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("function_call_spaces_within_parentheses")
{
    const std::string code = R"( call(  ) )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("function_call_string_double_quotes")
{
    const std::string code = R"( call "string" )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("function_call_string_single_quotes")
{
    const std::string code = R"( call 'string' )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("function_call_string_no_space")
{
    const std::string code = R"( call'string' )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("function_call_table_literal")
{
    const std::string code = R"( call { x = 1 } )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("function_call_table_literal_no_space")
{
    const std::string code = R"( call{x=1} )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("do_blocks")
{
    const std::string code = R"(
        foo()

        do
            local bar=baz()
            quux()
        end

        foo2()
    )";

    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("nested_do_block")
{
    const std::string code = R"(
        do
            do
                local x = 1
            end
        end
    )";

    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("emit_a_do_block_in_cases_of_potentially_ambiguous_syntax")
{
    const std::string code = R"(
        f();
        (g or f)()
    )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE_FIXTURE(Fixture, "parentheses_multiline")
{
    std::string code = R"(
local test = (
    x
)
    )";

    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "stmt_semicolon")
{
    std::string code = R"( local test = 1; )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( local test = 1  ; )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "do_block_ending_with_semicolon")
{
    std::string code = R"(
        do
            return;
        end;
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "if_stmt_semicolon")
{
    std::string code = R"(
        if init then
            x = string.sub(x, utf8.offset(x, init));
        end;
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "if_stmt_semicolon_2")
{
    std::string code = R"(
        if (t < 1) then return c/2*t*t + b end;
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "for_loop_stmt_semicolon")
{
    std::string code = R"(
        for i,v in ... do
        end;
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "while_do_semicolon")
{
    std::string code = R"(
        while true do
        end;
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "function_definition_semicolon")
{
    std::string code = R"(
        function foo()
        end;
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("roundtrip_types")
{
    const std::string code = R"(
        local s:string='str'
        local t:{a:string,b:number,[string]:number}
        local fn:(string,string)->(number,number)
        local s2:typeof(s)='foo'
        local os:string?
        local sn:string|number
        local it:{x:number}&{y:number}
    )";
    auto allocator = Allocator{};
    auto names = AstNameTable{allocator};

    ParseOptions options;

    ParseResult parseResult = Parser::parse(code.data(), code.size(), names, allocator, options);
    REQUIRE(parseResult.errors.empty());

    CHECK_EQ(code, prettyPrintWithTypes(*parseResult.root));
}

TEST_CASE("roundtrip_generic_types")
{
    const std::string code = R"(
        export type A<T> = {v:T, next:A<T>}
    )";
    auto allocator = Allocator{};
    auto names = AstNameTable{allocator};

    ParseOptions options;

    ParseResult parseResult = Parser::parse(code.data(), code.size(), names, allocator, options);
    REQUIRE(parseResult.errors.empty());

    CHECK_EQ(code, prettyPrintWithTypes(*parseResult.root));
}

TEST_CASE("roundtrip_function_arg_defaults")
{
    ScopedFastFlag sff{FFlag::LuwuDefaultArguments, true};

    const std::string code = R"(
        local function foo(a:string=1)
        end
    )";
    auto allocator = Allocator{};
    auto names = AstNameTable{allocator};

    ParseOptions options;

    ParseResult parseResult = Parser::parse(code.data(), code.size(), names, allocator, options);
    REQUIRE(parseResult.errors.empty());

    CHECK_EQ(code, prettyPrintWithTypes(*parseResult.root));
}

TEST_CASE_FIXTURE(Fixture, "attach_types")
{
    const std::string code = R"(
        local s='str'
        local t={a=1,b=false}
        local function fn()
            return 10
        end
    )";
    const std::string expected = R"(
        local s:string='str'
        local t:{a:number,b:boolean}={a=1,b=false}
        local function fn(): number
            return 10
        end
    )";

    CHECK_EQ(expected, decorateWithTypes(code));
}

TEST_CASE("a_table_key_can_be_the_empty_string")
{
    std::string code = "local T = {[''] = true}";

    CHECK_EQ(code, prettyPrint(code).code);
}

// There's a bit of login in the prettyPrintr that always adds a space before a dot if the previous symbol ends in a digit.
// This was surfacing an issue where we might not insert a space after the 'local' keyword.
TEST_CASE("always_emit_a_space_after_local_keyword")
{
    std::string code = "do local aZZZZ = Workspace.P1.Shape local bZZZZ = Enum.PartType.Cylinder end";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE_FIXTURE(Fixture, "types_should_not_be_considered_cyclic_if_they_are_not_recursive")
{
    std::string code = R"(
        local common: {foo:string} = {foo = 'foo'}

        local t = {}
        t.x = common
        t.y = common
    )";

    std::string expected = R"(
        local common: {foo:string} = {foo = 'foo'}

        local t:{x:{foo:string},y:{foo:string}}={}
        t.x = common
        t.y = common
    )";

    CHECK_EQ(expected, decorateWithTypes(code));
}

TEST_CASE_FIXTURE(Fixture, "type_lists_should_be_emitted_correctly")
{
    std::string code = R"(
        local a = function(a: string, b: number, ...: string): (string, ...number)
        end

        local b = function(...: string): ...number
        end

        local c = function()
        end
    )";

    std::string expected = R"(
        local a:(a:string,b:number,...string)->(string,...number)=function(a:string,b:number,...:string): (string,...number)
        end

        local b:(...string)->(...number)=function(...:string): ...number
        end

        local c:()->()=function(): ()
        end
    )";

    std::string actual = decorateWithTypes(code);

    CHECK_EQ(expected, actual);
}

TEST_CASE_FIXTURE(Fixture, "function_type_location")
{
    std::string code = R"(
        local function foo(x: number): number
         return x
        end
        local g: (number)->number = foo
    )";

    std::string expected = R"(
        local function foo(x: number): number
         return x
        end
        local g: (number)->(number)=foo
    )";

    std::string actual = decorateWithTypes(code);

    CHECK_EQ(expected, actual);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_type_assertion")
{
    std::string code = "local a = 5 :: number";

    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "type_assertion_spaces_around_tokens")
{
    std::string code = "local a = 5   :: number";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = "local a = 5 ::   number";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_if_then_else")
{
    std::string code = "local a = if 1 then 2 else 3";

    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_if_then_else_multiple_conditions")
{
    std::string code = "local a = if 1 then 2 elseif 3 then 4 else 5";

    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_if_then_else_multiple_conditions_2")
{
    std::string code = R"(
        local x = if yes
            then nil
            else if no
                then if this
                    then that
                    else other
                else nil
    )";

    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE_FIXTURE(Fixture, "if_then_else_spaces_around_tokens")
{
    std::string code = "local a = if   1 then 2 else 3";
    CHECK_EQ(code, prettyPrint(code).code);

    code = "local a = if 1   then 2 else 3";
    CHECK_EQ(code, prettyPrint(code).code);

    code = "local a = if 1 then   2 else 3";
    CHECK_EQ(code, prettyPrint(code).code);

    code = "local a = if 1 then 2   else 3";
    CHECK_EQ(code, prettyPrint(code).code);

    code = "local a = if 1 then 2 else   3";
    CHECK_EQ(code, prettyPrint(code).code);

    code = "local a = if 1 then 2   elseif 3 then 4 else 5";
    CHECK_EQ(code, prettyPrint(code).code);

    code = "local a = if 1 then 2 elseif   3 then 4 else 5";
    CHECK_EQ(code, prettyPrint(code).code);

    code = "local a = if 1 then 2 elseif 3   then 4 else 5";
    CHECK_EQ(code, prettyPrint(code).code);

    code = "local a = if 1 then 2 elseif 3 then   4 else 5";
    CHECK_EQ(code, prettyPrint(code).code);

    code = "local a = if 1 then 2 elseif 3 then 4   else 5";
    CHECK_EQ(code, prettyPrint(code).code);

    code = "local a = if 1 then 2 elseif 3 then 4 else   5";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE_FIXTURE(Fixture, "if_then_else_spaces_between_else_if")
{
    std::string code = R"(
    return
        if a then "was a" else
        if b then "was b" else
        if c then "was c" else
        "was nothing!"
    )";
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_type_reference_import")
{
    fileResolver.source["game/A"] = R"(
export type Type = { a: number }
return {}
    )";

    std::string code = R"(
local Import = require(game.A)
local a: Import.Type
    )";

    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_type_reference_spaces_around_tokens")
{
    std::string code = R"( local _: Foo.Type )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( local _: Foo   .Type )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( local _: Foo.   Type )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( local _: Type  <> )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( local _: Type<  > )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( local _: Type<  number> )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( local _: Type<number  ,string> )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( local _: Type<number,  string  > )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_type_annotation_spaces_around_tokens")
{
    std::string code = R"( local _: Type )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( local _  : Type )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( local _:   Type )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( local x: Type, y = 1 )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( local x  : Type, y = 1 )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_for_loop_annotation_spaces_around_tokens")
{
    std::string code = R"( for i: number = 1, 10 do end )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( for i   : number = 1, 10 do end )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( for i:    number = 1, 10 do end )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( for x: number, y: number in ... do end )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( for x   : number, y: number in ... do end )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( for x:    number, y: number in ... do end )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( for x: number, y   : number in ... do end )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( for x: number, y:    number in ... do end )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_type_packs")
{
    std::string code = R"(
type Packed<T...> = (T...)->(T...)
local a: Packed<>
local b: Packed<(number, string)>
    )";

    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "type_packs_spaces_around_tokens")
{
    std::string code = R"( type _ = Packed<  T...> )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type _ = Packed<T  ...> )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type _ = Packed<   ...T> )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type _ = Packed<...   T> )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type _ = Packed<  ()> )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type _ = Packed<  (string, number)> )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type _ = Packed<(  string, number)> )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type _ = Packed<(string  , number)> )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type _ = Packed<(string,   number)> )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type _ = Packed<(string, number  )> )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type _ = Packed<(string, number)  > )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type _ = Packed<(  )> )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type _ = Packed<()  > )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_union_type_nested")
{
    std::string code = "local a: ((number)->(string))|((string)->(string))";

    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_union_type_nested_2")
{
    std::string code = "local a: (number&string)|(string&boolean)";

    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_union_type_nested_3")
{
    std::string code = "local a: nil | (string & number)";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_intersection_type_nested")
{
    std::string code = "local a: ((number)->(string))&((string)->(string))";

    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_intersection_type_nested_2")
{
    std::string code = "local a: (number|string)&(string|boolean)";

    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_intersection_type_with_function")
{
    std::string code = "type FnB<U...> = () -> U... & T";

    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_leading_union_pipe")
{
    std::string code = "local a: | string | number";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = "local a: | string";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_union_spaces_around_tokens")
{
    std::string code = "local a: string   | number";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = "local a: string |   number";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_leading_intersection_ampersand")
{
    std::string code = "local a: & string & number";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = "local a: & string";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_intersection_spaces_around_tokens")
{
    std::string code = "local a: string   & number";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = "local a: string &   number";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_mixed_union_intersection")
{
    std::string code = "local a: string | (Foo & Bar)";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = "local a: string |   (Foo & Bar)";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = "local a: string | (  Foo & Bar)";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = "local a: string | (Foo & Bar  )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = "local a: string &   (Foo | Bar)";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = "local a: string & (  Foo | Bar)";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = "local a: string & (Foo | Bar  )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_preserve_union_optional_style")
{
    std::string code = "local a: string | nil";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = "local a: string?";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = "local a: string???";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = "local a: string? | nil";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = "local a: string | nil | number";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = "local a: string | nil | number?";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = "local a: string? | number?";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_varargs")
{
    std::string code = "local function f(...) return ... end";

    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "index_name_spaces_around_tokens")
{
    std::string one = "local _ = a.name";
    CHECK_EQ(one, prettyPrint(one, {}, true).code);

    std::string two = "local _ = a   .name";
    CHECK_EQ(two, prettyPrint(two, {}, true).code);

    std::string three = "local _ = a.   name";
    CHECK_EQ(three, prettyPrint(three, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "index_name_ends_with_digit")
{
    std::string code = "sparkles.Color = Color3.new()";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_index_expr")
{
    std::string code = "local a = {1, 2, 3} local b = a[2]";

    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "index_expr_spaces_around_tokens")
{
    std::string one = "local _ = a[2]";
    CHECK_EQ(one, prettyPrint(one, {}, true).code);

    std::string two = "local _ = a   [2]";
    CHECK_EQ(two, prettyPrint(two, {}, true).code);

    std::string three = "local _ = a[   2]";
    CHECK_EQ(three, prettyPrint(three, {}, true).code);

    std::string four = "local _ = a[2   ]";
    CHECK_EQ(four, prettyPrint(four, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_unary")
{
    std::string code = R"(
local a = 1
local b = -1
local c = true
local d = not c
local e = 'hello'
local d = #e
    )";

    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "unary_spaces_around_tokens")
{
    std::string code = R"(
local _ =   -1
local _ = -  1
local _ =   not true
local _ = not   true
local _ =   #e
local _ = #  e
    )";

    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "binary_spaces_around_tokens")
{
    std::string code = R"(
local _ =    1+1
local _ = 1   +1
local _ = 1+   1
    )";

    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_break_continue")
{
    std::string code = R"(
local a, b, c
repeat
    if a then break end
    if b then continue end
until c
    )";

    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_compound_assignment")
{
    std::string code = R"(
local a = 1
a += 2
a -= 3
a *= 4
a /= 5
a //= 5
a %= 6
a ^= 7
a ..= ' - result'
    )";

    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "compound_assignment_spaces_around_tokens")
{
    std::string one = R"( a   += 1 )";
    CHECK_EQ(one, prettyPrint(one, {}, true).code);

    std::string two = R"( a +=   1 )";
    CHECK_EQ(two, prettyPrint(two, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_assign_multiple")
{
    std::string code = "a, b, c = 1, 2, 3";

    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_assign_spaces_around_tokens")
{
    std::string one = "a = 1";
    CHECK_EQ(one, prettyPrint(one).code);

    std::string two = "a    = 1";
    CHECK_EQ(two, prettyPrint(two).code);

    std::string three = "a =    1";
    CHECK_EQ(three, prettyPrint(three).code);

    std::string four = "a   , b = 1, 2";
    CHECK_EQ(four, prettyPrint(four).code);

    std::string five = "a,    b = 1, 2";
    CHECK_EQ(five, prettyPrint(five).code);

    std::string six = "a, b = 1   , 2";
    CHECK_EQ(six, prettyPrint(six).code);

    std::string seven = "a, b = 1,    2";
    CHECK_EQ(seven, prettyPrint(seven).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_generic_function")
{
    std::string code = R"(
local function foo<T,S...>(a: T, ...: S...) return 1 end
local f: <T,S...>(T, S...)->(number) = foo
    )";

    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_union_reverse")
{
    std::string code = "local a: nil | number";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_for_in_multiple")
{
    std::string code = "for k,v in next,{}do print(k,v) end";

    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_error_expr")
{
    std::string code = "local a = f:-";

    auto allocator = Allocator{};
    auto names = AstNameTable{allocator};
    ParseResult parseResult = Parser::parse(code.data(), code.size(), names, allocator, {});

    CHECK_EQ("local a = (error-expr: f:%error-id%)-(error-expr)", prettyPrintWithTypes(*parseResult.root));
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_error_stat")
{
    std::string code = "-";

    auto allocator = Allocator{};
    auto names = AstNameTable{allocator};
    ParseResult parseResult = Parser::parse(code.data(), code.size(), names, allocator, {});

    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): a statement can start with a value (`-n < 0 or return`), so the `-`
    // is parsed as a unary operator missing its operand
    if (FFlag::LuwuDoExpr)
        CHECK_EQ("(error-stat: -(error-expr))", prettyPrintWithTypes(*parseResult.root));
    else
        CHECK_EQ("(error-stat: (error-expr))", prettyPrintWithTypes(*parseResult.root));
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_error_type")
{
    std::string code = "local a: ";

    auto allocator = Allocator{};
    auto names = AstNameTable{allocator};
    ParseResult parseResult = Parser::parse(code.data(), code.size(), names, allocator, {});

    CHECK_EQ("local a:%error-type%", prettyPrintWithTypes(*parseResult.root));
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_parse_error")
{
    std::string code = "local a = -";

    auto result = prettyPrint(code);
    CHECK_EQ("", result.code);
    CHECK_EQ("Expected identifier when parsing expression, got <eof>", result.parseError);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_declare_global_stat")
{
    std::string code = "declare _G: any";

    ParseOptions options;
    options.allowDeclarationSyntax = true;

    auto allocator = Allocator{};
    auto names = AstNameTable{allocator};
    ParseResult parseResult = Parser::parse(code.data(), code.size(), names, allocator, options);

    auto result = prettyPrintWithTypes(*parseResult.root);

    CHECK_EQ(result, code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_declarations_in_source")
{
    ScopedFastFlag flags[] = {
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDefaultArguments, true},
        {FFlag::LuwuGenericNominals, true},
    };

    const std::string code = R"(
        declare limit: number
        declare anything
        declare function add(a: number, b: number): number
        declare function log<T, U...>(value: T, ...: U...)
        @native declare function spawn(...: string): ()
        declare extern type Box<T=string> extends Base with
            size: number
            read name: string
            write target: T
            ['a b']: boolean
            [number]: T
            function get(self, index: number): T
            function clear(self)
        end
        export declare extern type Empty
        end
        declare class Cat(public name: string, public age = number)
            public const id: number
            public nickname = string
            public function meow(self, times: number): string
        end
        export class type Dog
            public size: number
        end
    )";

    const PrettyPrintResult typed = prettyPrint(code, {}, /* withTypes */ true);
    CHECK_EQ("", typed.parseError);
    CHECK_EQ(code, typed.code);
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_declared_traits_in_source")
{
    ScopedFastFlag flags[] = {
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    const std::string code = R"(
        export trait type Container<T>
            expect public function size(self): number
            expect public function front?(self): T?
        end
        trait type Handler(public name = string) needs Container<string>
            public final tag: string
            public function describe(self): string
        end
        declare trait Pet
            expect public name: string
            public function speak(self): string
        end
        declare class Dog implements Pet
            public name: string
        end
    )";

    const PrettyPrintResult typed = prettyPrint(code, {}, /* withTypes */ true);
    CHECK_EQ("", typed.parseError);
    CHECK_EQ(code, typed.code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_to_string")
{
    std::string code = "local a: string = 'hello'";

    auto allocator = Allocator{};
    auto names = AstNameTable{allocator};
    ParseResult parseResult = Parser::parse(code.data(), code.size(), names, allocator, {});

    REQUIRE(parseResult.root);
    REQUIRE(parseResult.root->body.size == 1);
    AstStatLocal* statLocal = parseResult.root->body.data[0]->as<AstStatLocal>();
    REQUIRE(statLocal);
    CHECK_EQ("local a: string = 'hello'", toString(statLocal));
    REQUIRE(statLocal->vars.size == 1);
    AstLocal* local = statLocal->vars.data[0];
    REQUIRE(local->annotation);
    CHECK_EQ("string", toString(local->annotation));
    REQUIRE(statLocal->values.size == 1);
    AstExpr* expr = statLocal->values.data[0];
    CHECK_EQ("'hello'", toString(expr));
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_type_alias_default_type_parameters")
{
    std::string code = R"(
type Packed<T = string, U = T, V... = ...boolean, W... = (T, U, V...)> = (T, U, V...)->(W...)
local a: Packed<number>
    )";

    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_singleton_types")
{
    std::string code = R"(
type t1 = 'hello'
type t2 = true
type t3 = ''
type t4 = false
    )";

    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_array_types")
{
    std::string code = R"(
type t1 = {number}
type t2 = {[string]: number}
    )";

    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_for_in_multiple_types")
{
    std::string code = "for k:string,v:boolean in next,{}do end";

    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_string_interp")
{
    std::string code = R"( local _ = `hello {name}` )";

    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_string_interp_multiline")
{
    std::string code = R"( local _ = `hello {
        name
    }!` )";

    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_string_interp_on_new_line")
{
    std::string code = R"(
        error(
            `a {b} c`
        )
    )";

    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_string_interp_multiline_escape")
{
    std::string code = R"( local _ = `hello \
        world!` )";

    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_string_literal_escape")
{
    std::string code = R"( local _ = ` bracket = \{, backtick = \` = {'ok'} ` )";

    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_type_functions")
{
    std::string code = R"( type function foo(arg1, arg2) if arg1 == arg2 then return arg1 end return arg2 end )";

    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_type_functions_spaces_around_tokens")
{
    std::string code = R"( type   function foo() end )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type function   foo() end )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type function foo  () end )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( export   type function foo() end )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "prettyPrint_typeof_spaces_around_tokens")
{
    std::string code = R"( type X = typeof(x) )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type X =    typeof(x) )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type X = typeof   (x) )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type X = typeof(   x) )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type X = typeof(x   ) )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("prettyPrint_single_quoted_string_types")
{
    const std::string code = R"( type a = 'hello world' )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("prettyPrint_double_quoted_string_types")
{
    const std::string code = R"( type a = "hello world" )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("prettyPrint_raw_string_types")
{
    std::string code = R"( type a = [[ hello world ]] )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type a = [==[ hello world ]==] )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("prettyPrint_escaped_string_types")
{
    const std::string code = R"( type a = "\\b\\t\\n\\\\" )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("prettyPrint_type_table_semicolon_separators")
{
    const std::string code = R"(
        type Foo = {
            bar: number;
            baz: number;
        }
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("prettyPrint_type_table_access_modifiers")
{
    std::string code = R"(
        type Foo = {
            read  bar: number,
              write baz: number,
        }
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = { read string } )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = {
        read [string]: number,
        read ["property"]: number
    } )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("prettyPrint_type_table_spaces_between_tokens")
{
    std::string code = R"( type Foo = { bar: number, } )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = {   bar: number, } )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = { bar  : number, } )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = { bar:   number, } )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = { bar: number  , } )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = { bar: number,   } )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = { bar: number   } )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = { [string]: number } )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = {    [string]: number } )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = { [   string]: number } )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = { [string   ]: number } )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = { [string]   : number } )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = { [string]:   number } )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("prettyPrint_type_table_preserve_original_indexer_style")
{
    std::string code = R"(
        type Foo = {
            [number]: string
        }
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"(
        type Foo = { { number } }
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("prettyPrint_type_table_preserve_indexer_location")
{
    std::string code = R"(
        type Foo = {
            [number]: string,
            property: number,
        }
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"(
        type Foo = {
            property: number,
            [number]: string,
        }
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"(
        type Foo = {
            property: number,
            [number]: string,
            property2: number,
        }
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("prettyPrint_type_table_preserve_property_definition_style")
{
    std::string code = R"(
        type Foo = {
            ["$$typeof1"]: string,
            ['$$typeof2']: string,
        }
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("prettyPrint_type_table_string_properties_spaces_between_tokens")
{
    std::string code = R"(
        type Foo = {
            [  "$$typeof1"]: string,
            ['$$typeof2'  ]: string,
        }
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("prettyPrint_types_preserve_parentheses_style")
{
    std::string code = R"( type Foo = number )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = (number) )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = ((number)) )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = (  (number)  ) )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("fuzzer_prettyPrint_with_zero_location")
{
    const std::string example = R"(
if _ then
elseif _ then
elseif l0 then
else
local function l0<t0>(...):(t0<t0...>,(any)|(<t0>((any)|(<t0>(""[[[[[[[[[[[[[[[[[[[[[[[[!*t")->()))->()))
end
end
)";

    Luau::ParseOptions parseOptions;
    parseOptions.captureComments = true;

    auto allocator = std::make_unique<Luau::Allocator>();
    auto names = std::make_unique<Luau::AstNameTable>(*allocator);
    ParseResult parseResult = Parser::parse(example.data(), example.size(), *names, *allocator, parseOptions);

    prettyPrintWithTypes(*parseResult.root);
}

TEST_CASE("prettyPrint_type_function_unnamed_arguments")
{
    std::string code = R"( type Foo = () -> () )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo =   () -> () )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = (string) -> () )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = (string, number) -> () )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = (  string, number) -> () )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = (string  , number) -> () )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = (string,   number) -> () )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = (string, number  ) -> () )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = (string, number)   -> () )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = (string, number) ->   ()  )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("prettyPrint_type_function_named_arguments")
{
    std::string code = R"( type Foo = (x: string) -> () )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = (x: string, y: number) -> ()  )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = (  x: string, y: number) -> () )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = (x  : string, y: number) -> () )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = (x:   string, y: number) -> () )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = (x: string,   y: number) -> () )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = (number, info: string) -> () )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = (first: string, second: string, ...string) -> () )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("prettyPrint_type_function_generics")
{
    std::string code = R"( type Foo = <X, Y, Z...>() -> () )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo =   <X, Y, Z...>() -> () )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = <  X, Y, Z...>() -> () )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = <X  , Y, Z...>() -> () )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = <X,   Y, Z...>() -> () )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = <X, Y  , Z...>() -> () )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = <X, Y,   Z...>() -> () )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = <X, Y, Z  ...>() -> () )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = <X, Y, Z...  >() -> () )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = <X, Y, Z...>  () -> () )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("prettyPrint_type_function_return_types")
{
    std::string code = R"( type Foo = () ->   () )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = () -> (  ) )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = () -> string )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = () ->   string )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = () -> (string) )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = () ->   (string) )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = () -> ...any )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = () ->   ...any )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = () -> ...  any )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = () -> (...any) )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = () -> (  string, number) )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = () -> (string  , number) )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = () -> (string,   number) )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = () -> (string, number  ) )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("prettyPrint_chained_function_types")
{
    std::string code = R"( type Foo = () -> () -> () )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = () -> ()   -> () )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"( type Foo = () -> () ->   () )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("fuzzer_nil_optional")
{
    const std::string code = R"( local x: nil? )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("fuzzer_class")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    const std::string code = R"( class l0 end )";
    // should not crash
    prettyPrint(code, {}, true);
}

TEST_CASE("simple_class_example")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    std::string code = R"(
class Point
    x: number
    y: number
    function length(self)
        return 100
    end
    function new()
        return Point { x = 0, y = 0 }
    end
end
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): a nested class under another member name
TEST_CASE("nested_class_under_another_member_name")
{
    ScopedFastFlag flags[4]{
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuGenericNominals, true}
    };

    std::string code = R"(
trait Error
    public own const Argument = class InvalidArgument<T>(value: T)
    end
end
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

// Luwu Enums (rfcs/nested-declarations.md): a variant's entry for its enum isn't written, so it isn't printed
TEST_CASE("enums_and_variants_print_as_written")
{
    ScopedFastFlag flags[4]{
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuauExportValueSyntax, true}
    };

    std::string code = R"(
export enum Shape
    variant class Circle(radius: number) implements Drawable
    end
    associated class Helper end
    variant enum Polygon needs Drawable
        class Triangle end
    end
end
trait Error
    associated enum Blame end
    variant own const Io = trait IoError end
    variant: number = 0
end
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

// Luwu Traits (rfcs/classes/traits.md): `Self` prints as written, whether it's the class or a trait method's `class.of(self)`
TEST_CASE("self_class_values_print_as_written")
{
    ScopedFastFlag flags[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    std::string code = R"(
class Point
    function copy(self)
        return Self { x = self.x }
    end
end
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    std::string trait = R"(
trait Cloner
    function clone(self)
        return Self(self)
    end
end
    )";
    CHECK_EQ(trait, prettyPrint(trait, {}, true).code);
}

// Luwu Traits (rfcs/classes/traits.md): `inherit(...)` prints its words as written
TEST_CASE("inherit_patterns_print_as_written")
{
    ScopedFastFlag flags[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    std::string code = R"(
trait Counter
    inherit(own & classes) count = 0
    inherit( own&classes &   objects ) kind = "counter"
    inherit(own) function registry()
    end
    inherit = 1
end
)";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

// Luwu Traits (rfcs/classes/traits.md): traits, `needs` and `implements` lists, and every member modifier print as written
// Luwu Tags (rfcs/tags.md): the trait the parser makes from a `with` body prints as that body
TEST_CASE("tag_bodies_print_as_written")
{
    ScopedFastFlag flags[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuTags, true}};

    for (const std::string code : {
             "tag Meters(value: number) implements Length with\n    function get(self)\n        return self.value\n    end\nend\nlocal x = 1\n",
             "tag Start, Finish with\n    function name(self)\n        return 1\n    end\nend\n",
         })
        CHECK_EQ(code, prettyPrint(code, {}, /* withTypes= */ true).code);
}

TEST_CASE("traits_and_member_modifiers_print_as_written")
{
    ScopedFastFlag flags[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    std::string code = R"(
trait Animal
    shared sound = "..."
    static registry = {}
    own hooks = 0
    shared final kind = "animal"
    own function count()
        return Animal.hooks
    end
    scoped function encode(self)
        return "json"
    end
    expect scoped species: string
    scoped legs = 4
    scoped shared total = 0
    scoped static const tag = "a"
    scoped static function make()
        return 1
    end
end
trait Pet needs Animal
end
class Cat implements Pet, Animal
    shared sound = "meow"
    static const MAX = 10
    Animal.species = "Felis Catus"
    shared Animal.total = 1
    static Animal.tag = "b"
    static count = 0
    count = 1
    function make(Self)
        return Self
    end
    shared function noise()
        return "meow"
    end
    function Animal.encode(self)
        return "cat"
    end
end
local cat = Cat()
cat:Animal.legs = 3
cat:Animal.legs += 1
Cat:[traits.animal].total = 2
local json = cat:[traits[1]]:encode()
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("nested_declarations_print_as_written")
{
    ScopedFastFlag flags[3]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuNestedDeclarations, true}};

    std::string code = R"(
export type Response<T> =
    | Response<T>.Success
    | Response.Failure< T >

export type Response.Success = {
    export type Animal = { name: string },
    type Tag = | "a" | "b";
    ok: true,
    content: { Animal },
}
type Response . Failure = { type Reason = string, err: Reason }
local a: m.Response<number>.Success.Animal
class List
    public  type Value = number
    private static type Cached = { Self.Value }
    public class Node(public value: Self.Value)
        public  type Id = string
    end
    private  trait Visitor
        function visit(self) end
    end
    public head: List.Node? = nil
end
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("remixed_simple_class")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    std::string code = R"(
class Point
    function length(self)
        return 100
    end
    x
    function new(): Point
        return Point { x = 0, y = 0 }
    end
    y
end
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("simple_class_with_public_functions")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    std::string code = R"(
class Point
    public function length(self)
        return 100
    end
    public x
    public function new(): Point
        return Point { x = 0, y = 0 }
    end
    public y
end
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("class_with_method_attributes")
{
    ScopedFastFlag fflags[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuauCstAttr, true},
    };

    // Attributes on either side of the access specifier come back out where they were written.
    std::string code = R"(
class Point
    private x: number
    @native
    public function length(self)
        return 100
    end
    private @native function scaled(self)
        return 100
    end
end
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

// Luwu Tags (rfcs/tags.md)
TEST_CASE("tag_round_trip")
{
    ScopedFastFlag fflags[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuTags, true},
        {FFlag::LuauExportValueSyntax, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    std::string code = R"(
tag Continue
trait Named
end
export tag Idle implements Named
tag Busy implements  Named
export tag Wins(count: number)
tag Cats, Dogs
tag Birds, Fish implements Named
tag Losses(count: number);
export tag Draws(count: number) implements Named
class Status
    tag Start(date: number)
    tag Paused, Cancelled
end
local function f()
    tag Step(n: number)
    return Step
end
tag Meters(value: number) with
    function add(self, other: Meters): Meters
        return Meters(self.value + other.value)
    end
end
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("class_round_trip_keeps_generics_defaults_and_parameter_qualifiers")
{
    ScopedFastFlag fflags[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuDefaultArguments, true},
        {FFlag::LuauExportValueSyntax, true},
    };

    std::string code = R"(
export class Box<T, U = string>(public const a: number, private b = 2, public c)
    private const y = "s"
    public z: number = a + 1
    public w = {}
    public function get(self): T
        return self.a
    end
end
class Plain<T...>
    x: number = 1
end
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"(
class Account private (private const holder: string)
    public balance = 0
end
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("class_without_types_drops_generics")
{
    ScopedFastFlag fflags[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
    };

    std::string code = R"(
class Box<T>(a)
    x: T
end
    )";
    std::string expected = R"(
class Box   (a)
    x
end
    )";
    CHECK_EQ(expected, prettyPrint(code, {}, false).code);
}

TEST_CASE("prettyPrint_attributes_beyond_functions")
{
    ScopedFastFlag fflags[] = {
        {FFlag::LuauCstAttr, true},
        {FFlag::LuwuAttributesEverywhere, true},
        {FFlag::LuauExportValueSyntax, true},
    };

    // Type alias.
    std::string code = R"(
        @deprecated
        type Puppy = string
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    // Type functions.
    code = R"(
        @deprecated
        type function same(t)
            return t
        end
        @deprecated
        export type function exported(t) return t end
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    // Parameters of a function type.
    code = R"(
        type Speak = (@deprecated volume: number) -> ()
        type Sing = (string, @[deprecated { use = "pitch" }] volume: number, pitch: number) -> ()
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    // Local variable.
    code = R"(
        @deprecated
        local puppy = "whimper"
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    // Assignment.
    code = R"(
        local m = {}
        @deprecated m.dog = "woof"
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    // `if`, `match`, and `return`, as statements and as values.
    ScopedFastFlag matchExpressions{FFlag::DebugLuwuMatchExpressions, true};
    code = R"(
        @nonexhaustive
        if x then f() end
        @nonexhaustive
        match x
        case is 1 then f()
        end
        local a = @nonexhaustive if x then 1 else 2
        local b = @nonexhaustive match x case is 1 then 1 else 2
        @nonexhaustive
        return if x then a else b
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    // Table constructor entries, of all three kinds.
    code = R"(
        local pet_sounds = {
            @deprecated cat = "meow",
            @deprecated ["dog"] = "woof",
            @deprecated "parrot",
        }
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    // Table type fields and indexers.
    code = R"(
        type PetSounds = {
            @deprecated puppy: string,
            dog: string,
            @deprecated [string]: number,
        }
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    // Function parameters.
    code = R"(
        local function speak(@deprecated old: string, new: string)
            return old .. new
        end
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    // The parametrized form round-trips in the new positions too.
    code = R"(
        @[deprecated { use = "dog" }]
        type Puppy = string
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("prettyPrint_destructuring")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    // Printed from the source form the parser keeps, not from the statements it desugars to
    std::string code = R"(
local .{x, y, z} = v
const fs.{readfile as rf, path}: FsLib = require("@std/fs")
const archive.{zip, tar as .{gz as targz}, lib.{a}} = require("@std/archive"); print(zip)
local .{x: number, y as py: string, pos.{a}: Vec2, tar as .{gz}: Archive}: Whole = t
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("prettyPrint_if_local")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDestructuring, true},
    };

    std::string code = R"(
if local a = f() when a > 1 when const b: number = g(a) then
    print(a, b)
elseif ready when local  c = h() then
    print(c)
elseif const .{x, y as py} = p when x then
else
end
local v = if const a = f() then a elseif local b = g() when b then b else nil
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("prettyPrint_loop_when_chains_and_destructuring")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::LuwuTableComprehensions, true},
        {FFlag::LuwuDoExpr, true},
    };

    std::string code = R"(
x  or return nil
for _, v in t do v or continue; ok and  valid or (return 1, 2) end
return nil  if not x
for _, v in t do continue if  not v; return 1, 2 if not (ok and  valid) end
for i = 1,  10 when i % 2 == 0 do
    print(i)
end
for _, v in  xs when local  w = v.inner when w > 1 do print(w) end
for _ , .{name, age as years}: Person in people when years > 18 do
    print(name)
end
for k, entry.{kind}, x in iter do end
while local line = read() when line ~= "" do
    print(line)
end
while  ready when const job = queue:pop() do end
while running do end
local a = { for _, p.{x, y} in points when x > 0 give x + y }
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("prettyPrint_do_expressions")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    std::string code = R"(
local x = do
    local a = f()
    if a then
        give a
    end
    give  2
local function g()
    local b = x or return 1
    local c = x or (return 1, 2)
    local d = x or (do return)
    for i = 1, 2 do
        local e = x or break
        local h = x or do continue
    end
    return f(do give 1, 2)
end
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

// Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md)
TEST_CASE("prettyPrint_push_and_pop")
{
    ScopedFastFlag poperators{FFlag::DebugLuwuPoperators, true};

    std::string code = R"(
const t = {}
t <+ 1
t  <+ 1 ,  f()
self.items<+x
local x = <-t
local y = <-  t.items + #t
local z = a<-b
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("prettyPrint_table_comprehensions")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuTableComprehensions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    std::string code = R"(
local a = { for _, v in xs give v * 2 }
local b = {for i=1,10 , 2 when i > 2   when const j = i * 2 give [ i ]  = j}
local t = { for _, w in words give [w]  += 1 }
local c = {
    for _, row in grid
        when #row > 0
    for _ , x in row
    give x
}
local d = { for _, v in xs   do print(v); give v }
local e = { for _, v in xs give do print(v) give v }
local f = {
    for _, v in xs when v > 1 do
        local w = v * 2
        if w > 10 then
            give w
        end
        give -w
}
local g = {
    for k, v in t do
        give [v] = 0  if not k
        give [k] += v
}
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
    CHECK_EQ(code, prettyPrint(code).code);
}

TEST_CASE("prettyPrint_table_function_fields")
{
    ScopedFastFlag tableFunctions{FFlag::LuwuTableFunctionFields, true};

    std::string code = R"(
local t = {
    function   foo(a: number) : number
        return a
    end,
    function bar  () end ;
    baz = function() end
}
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("prettyPrint_class_attributes_beyond_methods")
{
    ScopedFastFlag fflags[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuauCstAttr, true},
        {FFlag::LuwuAttributesEverywhere, true},
    };

    // On the class itself, and on fields either side of the access specifier.
    std::string code = R"(
@deprecated
class Puppy
    @deprecated
    public sound: string
    private @deprecated age: number
    public function speak(self)
        return self.sound
    end
end
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE_FIXTURE(Fixture, "attach_types_to_a_property_with_different_read_and_write_types")
{
    ScopedFastFlag newSolver{FFlag::DebugLuauForceOldSolver, false};

    // `x` attaches as two entries, one for its read type and one for its write type.
    std::string code = R"(
        local function f(t: { read x: number, write x: string })
            local u = t
            return u
        end
    )";

    // The printer only writes `read`/`write` where the source had them, so the attached entries print
    // bare; what matters is that both are there.
    std::string decorated = decorateWithTypes(code);
    CHECK(decorated.find("local u:{x:number,x:string}=t") != std::string::npos);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "attach_types_to_a_function_whose_generics_are_bound")
{
    ScopedFastFlag newSolver{FFlag::DebugLuauForceOldSolver, false};

    // Luwu: taken from upstream 0.736 (after our last sync at 0.731). Generalization can leave a
    // function's generic list holding a bound type, and reading it without `follow` asserted, or read a
    // bound type as a generic and crashed in release builds.
    std::string code = R"(--!strict
        local Account = {}
        Account.__index = Account
        function Account.new(balance)
            local self = setmetatable({}, Account)
            self.balance = balance
            self.owner = "x"
            return self
        end
        function Account:deposit(n)
            self.balance = self.balance + n
        end
        function Account:withdraw(n)
            if n > self.balance then error("no") end
            self.balance -= n
        end
        local a = Account.new(10)
        a:deposit(5)
        a:withdraw(3)
        print(a.balance, a.owner)
    )";

    std::string decorated = decorateWithTypes(code);
    CHECK(decorated.find("local a:") != std::string::npos);
}

TEST_CASE("prettyPrint_attribute_lists_keep_their_positions")
{
    ScopedFastFlag fflags[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuauCstAttr, true},
        {FFlag::LuwuAttributesEverywhere, true},
    };

    // `@[...]` lists in every position that keeps no list of its own, with the spacing inside and
    // around them preserved.
    std::string code = R"(
        local function speak(x, @[deprecated] y, @[ deprecated { use = "x" } ] z) end
        @[ deprecated ]
        type Puppy = string
        @[deprecated]  local puppy = "whimper"
        local m = {}
        @[ deprecated ] m.dog = "woof"
        local t = { @[ deprecated ] a = 1, @[deprecated] "b" }
        type T = { @[ deprecated ] a: number, @[deprecated] [string]: number }
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"(
@[ deprecated ]
class Puppy(@[deprecated] public x: number, public @[ deprecated ] y: number, private @deprecated const z: number, public const @deprecated w: number)
    @[deprecated]
    public sound: string
    private @[ deprecated ] age: number
end
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("prettyPrint_try_expressions")
{
    ScopedFastFlag sff{FFlag::DebugLuwuTryExpressions, true};

    std::string code = R"(
        local r = try  read( path )
        local s = try   a +b
        local t = try(x)
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("prettyPrint_error_hints")
{
    ScopedFastFlag sff{FFlag::DebugLuwuTryExpressions, true};

    std::string code = R"(
        local function read(path: string): string  !  NotFound | Denied return path end
        local function meow():! string error("meow") end
        type Reader = (string) -> string ! NotFound
        type Result<T, E = string> = T  !  E
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("prettyPrint_bare_attribute_arguments_are_kept")
{
    ScopedFastFlag fflags[] = {{FFlag::LuauCstAttr, true}, {FFlag::LuwuAttributesEverywhere, true}};

    // Invalid, and reported by the parser, but printing must not drop the arguments.
    std::string code = R"(
        @deprecated { use = "dog" }
        local puppy = "whimper"
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true, /* ignoreParseErrors= */ true).code);
}

TEST_CASE("prettyPrint_attributes_beyond_functions_without_cst_attr")
{
    ScopedFastFlag fflags[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuauCstAttr, false},
        {FFlag::LuwuAttributesEverywhere, true},
    };

    // Without LuauCstAttr every position prints its attributes the way functions do.
    std::string code = R"(
        @deprecated
        type Puppy = string
        @deprecated
        local puppy = "whimper"
        local function speak(@deprecated old: string) end
        local t = { @deprecated a = 1 }
        type T = { @deprecated a: number }
        local m = {}
        @deprecated m.dog = "woof"
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"(
@deprecated
class Dog(@deprecated public x: number)
    @deprecated public sound: string
end
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("prettyPrint_positional_destructuring")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    std::string code = R"(
const .(name, age) = Cat("Taz", 12)
local pair.( a: number, .(b, c), entry.{kind}): Pair = t
local .{pos as .(x, y)} = u
for _, .(k, v) in list do end
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("prettyPrint_array_patterns_keys_and_positions")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    std::string code = R"(
const list.[head, .(x, y)] = t
local .{["content-type"] as kind, [i + 1] as next, 2 as age} = u
print(cat.1, screen.1.2)
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

LUAU_FASTFLAG(DebugLuwuBundles)

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a pattern prints back what it binds and tests, `_`
// placeholders included
TEST_CASE("prettyPrint_pattern_fields")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    std::string code = R"(
local function f(r)
    if r is Cat(is string, _ is number, age) then
        return age
    end
    return match r
        case is Box { inner as _ is Some(x) } then x
        case is Box { inner is Cat(name) } then name
        case is .(is string, .. as rest) then rest
        case is .(a, ..) then a
        case b is vector { x, y } | Cat(x, y) then x + y
        case Box(Some(local x), is string, 1 | 2, Error.NotFound, _) then x
        case Box(const name is number,  local count) then count
        case Box { const name, local age is number, as_ as Some(x), why as local y } then y
        case .(1, .. as local rest) then rest
        else nil
end
)";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("prettyPrint_dot_positional_values")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuDestructuring, true}, {FFlag::DebugLuwuBundles, true}};

    std::string code = R"(
local p = .(a, b + 1)
local q = . ( x,y, .(1, 2), z )
local r = .(table.unpack(t))
local s: .(number,  string) = p
type Row = . ( string, number, boolean, string, number, boolean )
type Big = .(a, b, c, d, e, f, g)
type Empty = .()
type Rest<T...> = .(number,  T...)
type Any = . ( ...unknown )
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("prettyPrint_exported_destructuring")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuDestructuring, true}, {FFlag::LuauExportValueSyntax, true}};

    std::string code = R"(
export .{x, y} = v
export   m.{z} = v
export .{w} = v
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("prettyPrint_glob_destructuring")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuDestructuring, true}, {FFlag::LuauExportValueSyntax, true}};

    std::string code = R"(
const .{ * } = v
local whole.{*}: T = v
export .{ a as .{ * }, b as inner.{ *} } = v
const .[c, .{* }] = v
const .{ a, *, ["b-c"] as d } = v
const .{ a,  * } = v
const .{*, a} = v
const .( *) = v
const .[a,  * ] = v
const .(a, .(*), *) = v
for _, .{ * } in v do end
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("prettyPrint_dot_tables")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    std::string code = R"(
local t = .{x, y = 2; z}
local c = Color . { r, g = 0 }
obj:configure.{ inner = .{a}, b, }
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("prettyPrint_destructured_loop_bindings")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    std::string code = R"(
for _ , .{name, age as years}: Person in people do
    print(name)
end
for k, entry.{kind}, x in iter do end
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("prettyPrint_type_destructuring")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    std::string code = R"(
type .{Metadata, Entry as FileEntry} = fs
export type  .{ Box }  =  fs; type Other = number
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("prettyPrint_function_attributes")
{
    ScopedFastFlag fflags[] = {{FFlag::LuauCstAttr, true}, {FFlag::LuauExportValueSyntax, true}};

    std::string code = R"(
        @native
        function foo()
        end
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"(
        @native
        local function foo()
        end
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"(
        @checked local function foo()
        end
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"(
        local foo = @native function() end
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"(
        @native
        function foo:bar()
        end
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"(
        @native   @checked
        function foo:bar()
        end
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    {
        ScopedFastFlag noInline{FFlag::LuwuNoinlineAttribute, true};
        code = R"(
        @noinline
        local function t() end
        )";
        CHECK_EQ(code, prettyPrint(code, {}, true).code);
    }

    code = R"=(
    @[deprecated {
        use = "newApi()",
        reason = "newApi is faster and supports all value types.",
    }]
    local function oldApi()
    end
    )=";

    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"=(
    @[deprecated {use = "newApi()"}, native]
    local function oldFastApi()
    end
    )=";

    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"=(
    @[deprecated({use = "newApi()"})]
    local function oldFastApi()
    end
    )=";

    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"=(
    @[deprecated {
        use = "newApi()",
        reason = "newApi is faster and supports all value types.",
    }, native]
    function oldApi()
    end
    )=";

    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"=(
    @checked
    @[    deprecated  , native    ]
    function oldApi()
    end
    )=";

    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = R"=(
    @checked
    @[    deprecated  , native    ]
    export function oldApi()
    end
    )=";

    CHECK_EQ(code, prettyPrint(code, {}, true).code);
    {
        // We don't currently have any attributes which accept a single string, so we ignore parse errors for this example.
        code = R"=(
    @checked
    @[    why  "it's bad"     , native    ]
    const function oldApi()
    end
    )=";

        CHECK_EQ(code, prettyPrint(code, {}, true, true).code);
    }

    code = R"=(
    local foo = @checked
    @[    deprecated  , native    ]
    function()
    end
    )=";

    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("pretty_print_explicit_type_instantiations")
{
    std::string code = "f<<A, B, C...>>() t.f<<A, B, C...>>() t:f<<A, B, C>>()";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    Allocator allocator;
    AstNameTable names = {allocator};
    ParseResult parseResult = Parser::parse(code.data(), code.size(), names, allocator, {});
    REQUIRE(parseResult.errors.empty());
    CHECK_EQ(code, prettyPrintWithTypes(*parseResult.root));

    // No types
    CHECK_EQ("f              () t.f              () t:f           ()", prettyPrint(code).code);

    code = "f < < A , B , C... > >( ) t.f < < A, B, C... > >  ( )  t:f< < A, B, C > > ( )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_CASE("attributes_on_exported_types_and_classes")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuauCstAttr, true},
        {FFlag::LuwuAttributesEverywhere, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuauExportValueSyntax, true},
    };

    std::string code = R"(
@[deprecated { use = "Dog" }]
export type Puppy = string

@deprecated   export   type Pup = string

@deprecated
export class Kitten
end

@deprecated   export   class Kit
end

@deprecated
export sound = "woof"

@deprecated   export   volume: number = 1
    )";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

// Luwu Export Values (rfcs/export-values.md): exports are always const, so upstream's `export local` and `export const`
// cases are plain exports here
TEST_CASE("export")
{
    // Final bindings make some of these lines errors
    ScopedFastFlag noFinalBindings{FFlag::DebugLuwuFinalBindings, false};
    ScopedFastFlag sffs[] = {{FFlag::LuauExportValueSyntax, true}};
    std::string code;

    code = (R"(
export                      version = "1.0.0"
export           tabbed = ...
export TAU = math.pi * 2
export settings: Settings = getSettings()
export a, b, c = 1, 2, 3
export implied = 1
export   implied2, implied3: number = 2, 3
    )");
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = (R"(
export function add(a: number, b: number): number
    return a + b
end

export function greet(name: string): string
    return "Hello, " .. name
end

export function noop()
end

export        function tabbed(): number
    return 1
end
    )");
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = (R"(
@native
export function foo()
end

@native
export                 function tabbed_attribute()
end
    )");
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = (R"(
local f, g

function f()
    return g()
end

function g()
    return 42
end

export f, g = f, g
    )");
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    code = (R"(
export type Config = {
    debug: boolean,
    timeout: number,
}

export function createConfig(debug: boolean, timeout: number): Config
    return {
        debug = debug,
        timeout = timeout,
    }
end

export currentConfig: Config = createConfig(false, 5)
    )");
    CHECK_EQ(code, prettyPrint(code, {}, true).code);

    // `export local` and `export const` are parse errors, but the keyword is still printed as written
    code = (R"(
export   local x = 5
export  const y = 6
    )");
    CHECK_EQ(code, prettyPrint(code, {}, true, /* ignoreParseErrors= */ true).code);
}

TEST_CASE("pretty_print_incomplete_expr_group")
{
    std::string code = "local x = (1 + 2";
    CHECK_EQ(code, prettyPrint(code, {}, true, true).code);

    code = "local x = (1 + 2                 )";
    CHECK_EQ(code, prettyPrint(code, {}, true, true).code);
}

TEST_CASE("pretty_print_incomplete_type_group")
{
    std::string code = "type t = (number";
    CHECK_EQ(code, prettyPrint(code, {}, true, true).code);

    code = "type t = (number           )";
    CHECK_EQ(code, prettyPrint(code, {}, true, true).code);
}

TEST_CASE("pretty_print_incomplete_explicit_type_instantiations")
{
    // Parser branch for explicit type instantiations is triggered by two '<' tokens
    std::string code = "f<<A, B, C...>() t.f<<A, B, C...>() t:f<<A, B, C>()";
    CHECK_EQ(code, prettyPrint(code, {}, true, true).code);

    code = "f < < A , B , C...  >( ) t.f < < A, B, C...  >  ( )  t:f< < A, B, C  > ( )";
    CHECK_EQ(code, prettyPrint(code, {}, true, true).code);
}

TEST_CASE("pretty_print_incomplete_function_call")
{
    // Parser branch for function call is triggered by a '(' token
    std::string code = "print('hello world'";
    CHECK_EQ(code, prettyPrint(code, {}, true, true).code);

    code = "t:hello('world'";
    CHECK_EQ(code, prettyPrint(code, {}, true, true).code);
}

TEST_CASE_FIXTURE(Fixture, "pretty_print_incomplete_index_expr")
{
    // Parser branch for index expr is triggered by a '[' token
    std::string code = "local a = {1, 2, 3} local b = a[2";

    CHECK_EQ(code, prettyPrint(code, {}, true, true).code);
}

TEST_CASE_FIXTURE(Fixture, "pretty_print_incomplete_function_expr")
{
    std::string code = R"(
local a = function<T(x : T, y: string, ... : number)
    return x
end)";

    CHECK_EQ(code, prettyPrint(code, {}, true, true).code);
}

TEST_CASE_FIXTURE(Fixture, "pretty_print_incomplete_table_expr")
{
    std::string code = R"(local a = { a = 1 ["b"] = 2 })";

    CHECK_EQ(code, prettyPrint(code, {}, true, true).code);

    code = R"(local a = { ["b" = 2, ["c"] 3, ["d" 4 })";

    CHECK_EQ(code, prettyPrint(code, {}, true, true).code);
}

TEST_CASE_FIXTURE(Fixture, "pretty_print_incomplete_if_else_expr")
{
    std::string code = R"(local a = if true 1 else 2)";

    CHECK_EQ(code, prettyPrint(code, {}, true, true).code);
}

TEST_CASE_FIXTURE(Fixture, "pretty_print_incomplete_do_stat")
{
    std::string code = R"(
do
    print("hello world")
)";

    CHECK_EQ(code, prettyPrint(code, {}, true, true).code);
}

TEST_CASE_FIXTURE(Fixture, "pretty_print_incomplete_repeat_stat")
{
    std::string code = R"(
repeat
    print("hello world")
)";
    // The parser tries to parse the condition even if "until" is missing
    std::string expected = R"(
repeat
    print("hello world")
(error-expr))";

    CHECK_EQ(expected, prettyPrint(code, {}, true, true).code);
}

TEST_CASE_FIXTURE(Fixture, "pretty_print_incomplete_for_stat")
{
    std::string code = R"(
for i : number = 1 10 do
    print(i)
end
)";

    CHECK_EQ(code, prettyPrint(code, {}, true, true).code);
}

TEST_CASE_FIXTURE(Fixture, "pretty_print_incomplete_assign_stat")
{
    std::string code = R"(
x , y 1, 2
)";

    CHECK_EQ(code, prettyPrint(code, {}, true, true).code);
}

TEST_CASE_FIXTURE(Fixture, "pretty_print_incomplete_generic_typepack")
{
    std::string code = "type foo<T, U..., V> = bar<T, U..., V>";

    CHECK_EQ(code, prettyPrint(code, {}, true, true).code);
}

TEST_CASE_FIXTURE(Fixture, "pretty_print_incomplete_type_alias")
{
    std::string code = "type foo number";

    CHECK_EQ(code, prettyPrint(code, {}, true, true).code);
}

TEST_CASE_FIXTURE(Fixture, "pretty_print_incomplete_type_reference")
{
    std::string code = "type foo = Bar<number";

    CHECK_EQ(code, prettyPrint(code, {}, true, true).code);
}

TEST_CASE_FIXTURE(Fixture, "pretty_print_incomplete_table_type")
{
    std::string code = R"(type foo = { ["hello" : number })";

    CHECK_EQ(code, prettyPrint(code, {}, true, true).code);

    code = R"(type foo = { ["hello"] number })";

    CHECK_EQ(code, prettyPrint(code, {}, true, true).code);

    code = R"(type foo = { ["hello" number })";

    CHECK_EQ(code, prettyPrint(code, {}, true, true).code);

    code = R"(type foo = { ["hello"] number, ["world"] number, ["i" : "rule" })";

    CHECK_EQ(code, prettyPrint(code, {}, true, true).code);

    code = R"(type foo = { [number] number })";

    CHECK_EQ(code, prettyPrint(code, {}, true, true).code);

    code = R"(type foo = { [number : number })";

    CHECK_EQ(code, prettyPrint(code, {}, true, true).code);

    code = R"(type foo = { [number  number })";

    CHECK_EQ(code, prettyPrint(code, {}, true, true).code);
}

TEST_CASE_FIXTURE(Fixture, "pretty_print_incomplete_function_type")
{
    std::string code = R"(
local function foo() : (number, string -> ()
end
)";

    CHECK_EQ(code, prettyPrint(code, {}, true, true).code);

    code = "type foo = <A(number) -> string";

    CHECK_EQ(code, prettyPrint(code, {}, true, true).code);

    code = "type foo = <A>number) -> string";

    CHECK_EQ(code, prettyPrint(code, {}, true, true).code);

    code = "type foo = <A>(number -> string";

    CHECK_EQ(code, prettyPrint(code, {}, true, true).code);
}

TEST_CASE_FIXTURE(Fixture, "pretty_print_incomplete_typeof_type")
{
    std::string code = "type foo = typeof x)";

    CHECK_EQ(code, prettyPrint(code, {}, true, true).code);

    code = "type foo = typeof(x";

    CHECK_EQ(code, prettyPrint(code, {}, true, true).code);

    code = "type foo = typeof x";

    CHECK_EQ(code, prettyPrint(code, {}, true, true).code);
}

TEST_CASE("pretty_print_incomplete_attr_list")
{
    ScopedFastFlag fflag{FFlag::LuauCstAttr, true};

    std::string code = R"=(
    @unknown
    @[deprecated  , native
    function oldApi()
    end
    )=";

    CHECK_EQ(code, prettyPrint(code, {}, true, true).code);
}

TEST_CASE("pretty_print_incomplete_attr_args")
{
    ScopedFastFlag fflag{FFlag::LuauCstAttr, true};

    std::string code = R"=(
    @[deprecated ({ use = "newApi()"} ]
    function oldApi()
    end
    )=";

    CHECK_EQ(code, prettyPrint(code, {}, true, true).code);
}

TEST_CASE_FIXTURE(Fixture, "attach_types_to_a_property_with_different_read_and_write_types")
{
    ScopedFastFlag newSolver{FFlag::DebugLuauForceOldSolver, false};

    // `x` attaches as two entries, one for its read type and one for its write type.
    std::string code = R"(
        local function f(t: { read x: number, write x: string })
            local u = t
            return u
        end
    )";

    // The printer only writes `read`/`write` where the source had them, so the attached entries print
    // bare; what matters is that both are there.
    std::string decorated = decorateWithTypes(code);
    CHECK(decorated.find("local u:{x:number,x:string}=t") != std::string::npos);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "attach_types_to_a_function_whose_generics_are_bound")
{
    ScopedFastFlag newSolver{FFlag::DebugLuauForceOldSolver, false};

    // Luwu: taken from upstream 0.736 (after our last sync at 0.731). Generalization can leave a
    // function's generic list holding a bound type. Reading that list without `follow` failed an assert,
    // and in release builds it read the bound type as a generic and crashed.
    std::string code = R"(--!strict
        local Account = {}
        Account.__index = Account
        function Account.new(balance)
            local self = setmetatable({}, Account)
            self.balance = balance
            self.owner = "x"
            return self
        end
        function Account:deposit(n)
            self.balance = self.balance + n
        end
        function Account:withdraw(n)
            if n > self.balance then error("no") end
            self.balance -= n
        end
        local a = Account.new(10)
        a:deposit(5)
        a:withdraw(3)
        print(a.balance, a.owner)
    )";

    std::string decorated = decorateWithTypes(code);
    CHECK(decorated.find("local a:") != std::string::npos);
}

TEST_CASE("prettyPrint_drops_comment_attributes")
{
    ScopedFastFlag fflags[] = {{FFlag::LuauCstAttr, true}, {FFlag::LuwuAttributesEverywhere, true}};

    // Printing a `--@[...]` comment back as `@[...]` would turn a Luau file into a Luwu one
    std::string code = R"(
        --@[deprecated]
        local puppy = "whimper"
    )";
    std::string printed = prettyPrint(code, {}, true).code;
    CHECK(printed.find('@') == std::string::npos);
    CHECK(printed.find("local puppy = \"whimper\"") != std::string::npos);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the `end` closing indented arms prints back where it was
TEST_CASE("prettyPrint_match_with_an_end_for_its_arms")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    std::string code = R"(
local function f(v)
    match v
        case is 1 then
            return "one"
        end
    end
end
)";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a pattern prints with its `is` only when it was written,
// and a binding with its `const` or `local`
TEST_CASE("prettyPrint_patterns_without_is_and_binding_keywords")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    std::string code = R"(
local function f(v)
    return match v
        case 1 | "uno" | "one" then 1
        case nil | kinds.point | function then 2
        case is nil | string then 3
        case const n is number then n
        case local  other when other then other
        case const rest then rest
end
)";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a `case` arm's alternatives print with their `|`
TEST_CASE("prettyPrint_case_arm_alternatives")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    std::string code = R"(
local function f(v)
    return match v
        case _ is 1 | "uno" | "one" then 1
        case _ is string | number when v ~= 0 then 2
        else 2
end
)";
    CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

// A union can reach itself through a negation without a table in between. Writing it as an annotation recursed until
// the stack ran out.
TEST_CASE_FIXTURE(Fixture, "rehydrating_a_cyclic_union_writes_a_cycle_marker")
{
    TypeArena arena;
    TypeId u = arena.addType(BlockedType{});
    TypeId negation = arena.addType(NegationType{u});
    TypeId intersection = arena.addType(IntersectionType{{negation, getBuiltins()->stringType}});
    asMutable(u)->ty.emplace<UnionType>(UnionType{{getBuiltins()->numberType, intersection}});

    Allocator allocator;
    AstType* annotation = rehydrateAnnotation(u, &allocator);
    CHECK(toString(annotation).find("*CYCLE*") != std::string::npos);
}

namespace
{

// Annotates a program with its inferred types, then checks the annotated program like any other source
struct ReannotateFixture : BuiltinsFixture
{
    ScopedFastFlag newSolver{FFlag::DebugLuauForceOldSolver, false};

    std::string annotate(const std::string& code)
    {
        std::string annotated = decorateWithTypes(code);
        INFO(annotated);
        LUAU_REQUIRE_NO_ERRORS(check(annotated));
        return annotated;
    }

    static bool contains(const std::string& text, const char* part)
    {
        return text.find(part) != std::string::npos;
    }
};

} // namespace

TEST_CASE_FIXTURE(ReannotateFixture, "annotating_a_recursive_alias_writes_its_name_at_the_cycle")
{
    std::string annotated = annotate(R"(
        type Tree = number | { Tree }
        type Both = { a: Both? } & { b: number }
        type Next = () -> Next
        local function f(tree: Tree, both: Both, next: Next)
            local t = tree
            local b = both
            local n = next
        end
    )");

    CHECK(contains(annotated, "local t:number|{Tree}="));
    CHECK(contains(annotated, "&{b:number}="));
    CHECK(contains(annotated, "local n:()->(Next)="));
}

TEST_CASE_FIXTURE(ReannotateFixture, "annotating_a_generic_recursive_alias_writes_its_type_arguments")
{
    std::string annotated = annotate(R"(
        type Nested<T> = T | { Nested<T> }
        type Callback<T...> = number | { f: (T...) -> Callback<T...> }
        type Mixed<U, T...> = U | { f: (T...) -> Mixed<U, T...> }
        local function f(nested: Nested<string>, callback: Callback<string, boolean>, mixed: Mixed<boolean, string, number>)
            local n = nested
            local c = callback
            local m = mixed
        end
    )");

    CHECK(contains(annotated, "{Nested<string>}"));
    CHECK(contains(annotated, "Callback<(string,boolean)>"));
    CHECK(contains(annotated, "Mixed<boolean,(string,number)>"));
}

TEST_CASE_FIXTURE(ReannotateFixture, "annotating_a_table_alias_writes_its_type_pack_arguments")
{
    std::string annotated = annotate(R"(
        type Signal<U, T...> = { value: U, connect: (T...) -> () }
        local function f(signal: Signal<boolean, string, number>)
            local s = signal
        end
    )");

    CHECK(contains(annotated, "local s:Signal<boolean,(string,number)> ="));
}

// Starting inside the alias, the first type to repeat is the unnamed table
TEST_CASE_FIXTURE(ReannotateFixture, "annotating_part_of_a_recursive_alias_writes_the_alias")
{
    std::string annotated = annotate(R"(
        type Tree = number | { Tree }
        local function f(tree: Tree)
            if type(tree) == "table" then
                local t = tree
            end
        end
    )");

    CHECK(contains(annotated, "local t:{Tree}="));
}

TEST_CASE_FIXTURE(ReannotateFixture, "annotating_an_imported_recursive_alias_writes_the_module_prefix")
{
    fileResolver.source["game/Trees"] = R"(
        export type Tree = number | { Tree }
        export type Nested<T> = T | { Nested<T> }
        local function tree(): Tree
            return 1
        end
        local function nested(): Nested<string>
            return "leaf"
        end
        return { tree = tree, nested = nested }
    )";

    std::string annotated = annotate(R"(
        local Trees = require(game.Trees)
        local t = Trees.tree()
        local n = Trees.nested()
    )");

    CHECK(contains(annotated, "local Trees = require("));
    CHECK(contains(annotated, "local t:number|{Trees.Tree}="));
    CHECK(contains(annotated, "{Trees.Nested<string>}"));
}

TEST_CASE_FIXTURE(ReannotateFixture, "annotating_keeps_the_cycle_marker_where_the_alias_is_not_visible")
{
    // The return annotation of `make` is outside the body that declares `Inner`. `shadowed` is where `Tree` means
    // another type.
    std::string annotated = decorateWithTypes(R"(
        type Tree = number | { Tree }
        local outer: Tree = 1
        local function make()
            type Inner = number | { Inner }
            local inner: Inner = 1
            local visible = inner
            return inner
        end
        do
            type Tree = string | { Tree }
            local mine: Tree = "leaf"
            local kept = mine
            local shadowed = outer
        end
    )");
    INFO(annotated);

    CHECK(contains(annotated, "make(): number|{*CYCLE*}"));
    CHECK(contains(annotated, "local visible:number|{Inner}="));
    CHECK(contains(annotated, "local kept:string|{Tree}="));
    CHECK(contains(annotated, "local shadowed:number|{*CYCLE*}="));
}

TEST_CASE_FIXTURE(Fixture, "rehydrating_a_recursive_alias_honours_banned_names")
{
    ScopedFastFlag newSolver{FFlag::DebugLuauForceOldSolver, false};

    LUAU_REQUIRE_NO_ERRORS(check("type Tree = number | { Tree }"));

    ScopePtr scope = getMainModule()->getModuleScope();
    std::optional<TypeFun> tree = scope->lookupType("Tree");
    REQUIRE(tree);

    TypeRehydrationOptions options;
    options.site = TypeAnnotationSite{scope.get(), Position{0, 0}};

    Allocator allocator;
    CHECK(toString(rehydrateAnnotation(follow(tree->type), &allocator, options)).find("*CYCLE*") == std::string::npos);

    options.bannedNames.insert("Tree");
    CHECK(toString(rehydrateAnnotation(follow(tree->type), &allocator, options)).find("*CYCLE*") != std::string::npos);
}

TEST_CASE("type_negation")
{
    ScopedFastFlag sff{FFlag::DebugLuwuNegationTypes, true};

    for (
        const char* code : {
            "type T = (~ vector)",
            "type T = ~string | ~ number",
            "type T = ~( string | number )?",
            "type T = ~~\"a\"",
            "type T = ~(string) -> number",
        }
    )
        CHECK_EQ(code, prettyPrint(code, {}, true).code);
}

TEST_SUITE_END();
