// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/Parser.h"

#include "AstQueryDsl.h"
#include "Typewriter.h"
#include "Fixture.h"
#include "ParseFix.h"
#include "Luau/Ast.h"
#include "Luau/Common.h"
#include "Luau/GlobDestructure.h"
#include "ScopedFlags.h"
#include "Typewriter.h"

#include "doctest.h"

#include <iterator>
#include <limits.h>

using namespace Luau;

LUAU_FASTINT(LuauRecursionLimit)
LUAU_FASTINT(LuauTypeLengthLimit)
LUAU_FASTINT(LuauParseErrorLimit)
LUAU_DYNAMIC_FASTFLAG(DebugLuauReportReturnTypeVariadicWithTypeSuffix)
LUAU_FASTFLAG(DebugLuauUserDefinedClasses)
LUAU_FASTFLAG(DebugLuwuLuauClassCompat)
LUAU_FASTFLAG(LuauExportValueSyntax)
LUAU_FASTFLAG(LuwuNoinlineAttribute)
LUAU_FASTFLAG(LuauCstAttr)
LUAU_FASTFLAG(DebugLuwuIntegers)
LUAU_FASTFLAG(DebugLuwuUnicodeText)
LUAU_FASTFLAG(DebugLuwuEncourageInline)
LUAU_FASTFLAG(DebugLuwuUnicodeIdentifiers)
LUAU_FASTFLAG(LuauIntegerType2)
LUAU_FASTFLAG(LuwuClasses)
LUAU_FASTFLAG(LuwuTraits)
LUAU_FASTFLAG(LuwuIfLocal)
LUAU_FASTFLAG(LuwuDoExpr)
LUAU_FASTFLAG(DebugLuwuMatchExpressions)
LUAU_FASTFLAG(LuwuTableComprehensions)
LUAU_FASTFLAG(LuwuTableFunctionFields)
LUAU_FASTFLAG(DebugLuwuTags)
LUAU_FASTFLAG(DebugLuwuClassesInFunctions)
LUAU_FASTFLAG(DebugLuwuFinalBindings)
LUAU_FASTFLAG(LuwuDeclareStatements)
LUAU_FASTFLAG(LuwuAttributesEverywhere)
LUAU_FASTFLAG(LuwuDestructuring)
LUAU_FASTFLAG(DebugLuwuPoperators)
LUAU_FASTFLAG(DebugLuwuNamelessFields)
LUAU_FASTFLAG(LuauAllowGlobalDeclarationToBeCalledClass)
LUAU_FASTFLAG(LuwuDefaultArguments)
LUAU_FASTFLAG(DebugLuwuTryExpressions)
LUAU_FASTFLAG(DebugLuwuNegationTypes)
LUAU_FASTFLAG(LuwuExternTypeGenericMethods)
LUAU_FASTFLAG(LuwuGenericNominals)
LUAU_FASTFLAG(DebugLuwuNestedDeclarations)
LUAU_FASTFLAG(LuauIntegerType2)
LUAU_FASTFLAG(LuwuOctalLiterals)
LUAU_FASTFLAG(LuwuDecimalsNeedLeadingZero)

// Clip with DebugLuauReportReturnTypeVariadicWithTypeSuffix
extern bool luau_telemetry_parsed_return_type_variadic_with_type_suffix;

namespace
{

struct Counter
{
    static int instanceCount;

    int id;

    Counter()
    {
        ++instanceCount;
        id = instanceCount;
    }
};

int Counter::instanceCount = 0;

std::string_view stringAtLocation(std::string_view source, const Location& location)
{
    std::vector<std::string_view> lines = Luau::split(source, '\n');
    LUAU_ASSERT(lines.size() > location.begin.line && lines.size() > location.end.line);

    int byteStart = -1;
    int byteEnd = -1;
    int bytesSum = 0;

    for (size_t lineNo = 0; lineNo < lines.size(); ++lineNo)
    {
        std::string_view line = lines.at(lineNo);

        if (lineNo == location.begin.line)
        {
            byteStart = bytesSum + location.begin.column;
        }

        if (lineNo == location.end.line)
        {
            byteEnd = bytesSum + location.end.column;
            break;
        }

        bytesSum += static_cast<int>(line.size()) + 1;
    }

    LUAU_ASSERT(byteStart != -1);
    LUAU_ASSERT(byteEnd != -1);

    return source.substr(byteStart, byteEnd - byteStart);
}

} // namespace

TEST_SUITE_BEGIN("AllocatorTests");

TEST_CASE("allocator_can_be_moved")
{
    Counter* c = nullptr;
    auto inner = [&]()
    {
        Luau::Allocator allocator;
        c = allocator.alloc<Counter>();
        Luau::Allocator moved{std::move(allocator)};
        return moved;
    };

    Counter::instanceCount = 0;
    Luau::Allocator a{inner()};

    CHECK_EQ(1, c->id);
}

TEST_CASE("moved_out_Allocator_can_still_be_used")
{
    Luau::Allocator outer;
    Luau::Allocator inner{std::move(outer)};

    // NOLINTNEXTLINE(bugprone-use-after-move) -- verifying moved-from state
    int* i = outer.alloc<int>();
    REQUIRE(i != nullptr);
    *i = 55;
    REQUIRE_EQ(*i, 55);
}

TEST_CASE("aligns_things")
{
    Luau::Allocator alloc;

    char* one = alloc.alloc<char>();
    double* two = alloc.alloc<double>();
    (void)one;
    CHECK_EQ(0, reinterpret_cast<intptr_t>(two) & (alignof(double) - 1));
}

TEST_CASE("initial_double_is_aligned")
{
    Luau::Allocator alloc;

    double* one = alloc.alloc<double>();
    CHECK_EQ(0, reinterpret_cast<intptr_t>(one) & (alignof(double) - 1));
}

TEST_SUITE_END();

TEST_SUITE_BEGIN("ParserTests");

TEST_CASE_FIXTURE(Fixture, "basic_parse")
{
    AstStat* stat = parse("print(\"Hello World!\")");
    REQUIRE(stat != nullptr);
}

TEST_CASE_FIXTURE(Fixture, "can_haz_annotations")
{
    AstStatBlock* block = parse("local foo: string = \"Hello Types!\"");
    REQUIRE(block != nullptr);
}

TEST_CASE_FIXTURE(Fixture, "local_with_annotation")
{
    std::string code = R"(
        local foo: string = "Hello Types!"
    )";

    AstStatBlock* block = parse(code);

    REQUIRE(block != nullptr);

    REQUIRE(block->body.size > 0);

    AstStatLocal* local = block->body.data[0]->as<AstStatLocal>();
    REQUIRE(local != nullptr);

    REQUIRE_EQ(1, local->vars.size);

    AstLocal* l = local->vars.data[0];
    REQUIRE(l->annotation != nullptr);

    REQUIRE_EQ(1, local->values.size);

    REQUIRE_EQ(stringAtLocation(code, l->location), "foo");
}

TEST_CASE_FIXTURE(Fixture, "local_keyword_location_is_populated_without_export")
{
    std::string code = "local x = 1";

    AstStatBlock* block = parse(code);
    AstStatLocal* local = block->body.data[0]->as<AstStatLocal>();
    REQUIRE(local != nullptr);

    REQUIRE(local->keywordLocation.has_value());
    CHECK_EQ(stringAtLocation(code, *local->keywordLocation), "local");
}

TEST_CASE_FIXTURE(Fixture, "local_function_keyword_locations_on_same_line")
{
    // 'local' and 'function' on one line: functionLocation must still cover only 'function'.
    std::string code = "local function foo() end";

    AstStatBlock* block = parse(code);
    AstStatLocalFunction* fn = block->body.data[0]->as<AstStatLocalFunction>();
    REQUIRE(fn != nullptr);

    CHECK_EQ(stringAtLocation(code, fn->keywordLocation), "local");
    CHECK_EQ(stringAtLocation(code, fn->functionLocation), "function");
}

TEST_CASE_FIXTURE(Fixture, "if_elseif_else_keyword_locations_cover_only_the_keyword")
{
    std::string code = R"(
if a then
    b()
elseif c then
    d()
else
    e()
end
    )";

    AstStatBlock* block = parse(code);
    AstStatIf* topIf = block->body.data[0]->as<AstStatIf>();
    REQUIRE(topIf != nullptr);

    CHECK_EQ(stringAtLocation(code, topIf->ifLocation), "if");

    AstStatIf* elseifStat = topIf->elsebody->as<AstStatIf>();
    REQUIRE(elseifStat != nullptr);
    CHECK_EQ(stringAtLocation(code, elseifStat->ifLocation), "elseif");
}

TEST_CASE_FIXTURE(Fixture, "type_names_can_contain_dots")
{
    AstStatBlock* block = parse(R"(
        local foo: SomeModule.CoolType
    )");

    REQUIRE(block != nullptr);
}

TEST_CASE_FIXTURE(Fixture, "functions_can_have_return_annotations")
{
    AstStatBlock* block = parse(R"(
        function foo(): number return 55 end
    )");

    REQUIRE(block != nullptr);
    REQUIRE(block->body.size > 0);

    AstStatFunction* statFunction = block->body.data[0]->as<AstStatFunction>();
    REQUIRE(statFunction != nullptr);

    REQUIRE(statFunction->func->returnAnnotation);
    auto typePack = statFunction->func->returnAnnotation->as<AstTypePackExplicit>();
    REQUIRE(typePack);
    CHECK_EQ(typePack->typeList.types.size, 1);
    CHECK(typePack->typeList.tailType == nullptr);
}

TEST_CASE_FIXTURE(Fixture, "functions_can_have_a_function_type_annotation")
{
    AstStatBlock* block = parse(R"(
        function f(): (number) -> nil return nil end
    )");

    REQUIRE(block != nullptr);
    REQUIRE(block->body.size > 0);

    AstStatFunction* statFunc = block->body.data[0]->as<AstStatFunction>();
    REQUIRE(statFunc != nullptr);

    REQUIRE(statFunc->func->returnAnnotation);
    auto typePack = statFunc->func->returnAnnotation->as<AstTypePackExplicit>();
    REQUIRE(typePack);
    CHECK(typePack->typeList.tailType == nullptr);
    AstArray<AstType*>& retTypes = typePack->typeList.types;
    REQUIRE(retTypes.size == 1);

    AstTypeFunction* funTy = retTypes.data[0]->as<AstTypeFunction>();
    REQUIRE(funTy != nullptr);
}

TEST_CASE_FIXTURE(Fixture, "function_return_type_should_disambiguate_from_function_type_and_multiple_returns")
{
    AstStatBlock* block = parse(R"(
        function f(): (number, string) return 1, "foo" end
    )");

    REQUIRE(block != nullptr);
    REQUIRE(block->body.size > 0);

    AstStatFunction* statFunc = block->body.data[0]->as<AstStatFunction>();
    REQUIRE(statFunc != nullptr);

    REQUIRE(statFunc->func->returnAnnotation);
    auto typePack = statFunc->func->returnAnnotation->as<AstTypePackExplicit>();
    REQUIRE(typePack);
    CHECK(typePack->typeList.tailType == nullptr);
    AstArray<AstType*>& retTypes = typePack->typeList.types;
    REQUIRE(retTypes.size == 2);

    AstTypeReference* ty0 = retTypes.data[0]->as<AstTypeReference>();
    REQUIRE(ty0 != nullptr);
    REQUIRE(ty0->name == "number");

    AstTypeReference* ty1 = retTypes.data[1]->as<AstTypeReference>();
    REQUIRE(ty1 != nullptr);
    REQUIRE(ty1->name == "string");
}

TEST_CASE_FIXTURE(Fixture, "function_return_type_should_parse_as_function_type_annotation_with_no_args")
{
    AstStatBlock* block = parse(R"(
        function f(): () -> nil return nil end
    )");

    REQUIRE(block != nullptr);
    REQUIRE(block->body.size > 0);

    AstStatFunction* statFunc = block->body.data[0]->as<AstStatFunction>();
    REQUIRE(statFunc != nullptr);

    REQUIRE(statFunc->func->returnAnnotation);
    auto typePack = statFunc->func->returnAnnotation->as<AstTypePackExplicit>();
    REQUIRE(typePack);
    CHECK(typePack->typeList.tailType == nullptr);
    AstArray<AstType*>& retTypes = typePack->typeList.types;
    REQUIRE(retTypes.size == 1);

    AstTypeFunction* funTy = retTypes.data[0]->as<AstTypeFunction>();
    REQUIRE(funTy != nullptr);
    REQUIRE(funTy->argTypes.types.size == 0);
    CHECK(funTy->argTypes.tailType == nullptr);

    auto funReturnPack = funTy->returnTypes->as<AstTypePackExplicit>();
    REQUIRE(funReturnPack);
    CHECK(funReturnPack->typeList.tailType == nullptr);

    AstTypeReference* ty = funReturnPack->typeList.types.data[0]->as<AstTypeReference>();
    REQUIRE(ty != nullptr);
    REQUIRE(ty->name == "nil");
}

TEST_CASE_FIXTURE(Fixture, "annotations_can_be_tables")
{
    AstStatBlock* stat = parse(R"(
        local zero: number
        local one: {x: number, y: string}
    )");

    REQUIRE(stat != nullptr);
}

TEST_CASE_FIXTURE(Fixture, "tables_should_have_an_indexer_and_keys")
{
    AstStatBlock* stat = parse(R"(
        local t: {
            [string]: number,
            f: () -> nil
        }
    )");

    REQUIRE(stat != nullptr);
}

TEST_CASE_FIXTURE(Fixture, "tables_can_have_trailing_separator")
{
    AstStatBlock* stat = parse(R"(
        local zero: number
        local one: {x: number, y: string, }
    )");

    REQUIRE(stat != nullptr);
}

TEST_CASE_FIXTURE(Fixture, "tables_can_use_semicolons")
{
    AstStatBlock* stat = parse(R"(
        local zero: number
        local one: {x: number; y: string; }
    )");

    REQUIRE(stat != nullptr);
}

TEST_CASE_FIXTURE(Fixture, "other_places_where_type_annotations_are_allowed")
{
    AstStatBlock* stat = parse(R"(
        for i: number = 0, 50 do end
        for i: number, s: string in expr() do end
    )");

    REQUIRE(stat != nullptr);
}

TEST_CASE_FIXTURE(Fixture, "nil_is_a_valid_type_name")
{
    AstStatBlock* stat = parse(R"(
        local n: nil
    )");

    REQUIRE(stat != nullptr);
}

TEST_CASE_FIXTURE(Fixture, "function_type_annotation")
{
    AstStatBlock* stat = parse(R"(
        local f: (number, string) -> nil
    )");

    REQUIRE(stat != nullptr);
}

TEST_CASE_FIXTURE(Fixture, "functions_can_return_multiple_values")
{
    AstStatBlock* stat = parse(R"(
        local f: (number) -> (number, number)
    )");

    REQUIRE(stat != nullptr);
}

TEST_CASE_FIXTURE(Fixture, "functions_can_have_0_arguments")
{
    AstStatBlock* stat = parse(R"(
        local f: () -> number
    )");

    REQUIRE(stat != nullptr);
}

TEST_CASE_FIXTURE(Fixture, "functions_can_return_0_values")
{
    AstStatBlock* block = parse(R"(
        local f: (number) -> ()
    )");

    REQUIRE(block != nullptr);
}

TEST_CASE_FIXTURE(Fixture, "intersection_of_two_function_types_if_no_returns")
{
    AstStatBlock* block = parse(R"(
        local f: (string) -> () & (number) -> ()
    )");

    REQUIRE(block != nullptr);

    AstStatLocal* local = block->body.data[0]->as<AstStatLocal>();
    AstTypeIntersection* annotation = local->vars.data[0]->annotation->as<AstTypeIntersection>();
    REQUIRE(annotation != nullptr);
    CHECK(annotation->types.data[0]->as<AstTypeFunction>());
    CHECK(annotation->types.data[1]->as<AstTypeFunction>());
}

TEST_CASE_FIXTURE(Fixture, "intersection_of_two_function_types_if_two_or_more_returns")
{
    AstStatBlock* block = parse(R"(
        local f: (string) -> (string, number) & (number) -> (number, string)
    )");

    REQUIRE(block != nullptr);

    AstStatLocal* local = block->body.data[0]->as<AstStatLocal>();
    AstTypeIntersection* annotation = local->vars.data[0]->annotation->as<AstTypeIntersection>();
    REQUIRE(annotation != nullptr);
    CHECK(annotation->types.data[0]->as<AstTypeFunction>());
    CHECK(annotation->types.data[1]->as<AstTypeFunction>());
}

TEST_CASE_FIXTURE(Fixture, "return_type_is_an_intersection_type_if_led_with_one_parenthesized_type")
{
    AstStatBlock* block = parse(R"(
        local f: (string) -> (string) & (number) -> (number)
    )");

    REQUIRE(block != nullptr);

    AstStatLocal* local = block->body.data[0]->as<AstStatLocal>();
    AstTypeFunction* annotation = local->vars.data[0]->annotation->as<AstTypeFunction>();
    REQUIRE(annotation != nullptr);

    auto returnTypePack = annotation->returnTypes->as<AstTypePackExplicit>();
    REQUIRE(returnTypePack);
    AstTypeIntersection* returnAnnotation = returnTypePack->typeList.types.data[0]->as<AstTypeIntersection>();
    REQUIRE(returnAnnotation != nullptr);
    CHECK(returnAnnotation->types.data[0]->as<AstTypeGroup>());
    CHECK(returnAnnotation->types.data[1]->as<AstTypeFunction>());
}

TEST_CASE_FIXTURE(Fixture, "type_alias_to_a_typeof")
{
    AstStatBlock* block = parse(R"(
        type A = typeof(1)
    )");

    REQUIRE(block != nullptr);
    REQUIRE(block->body.size > 0);

    auto typeAliasStat = block->body.data[0]->as<AstStatTypeAlias>();
    REQUIRE(typeAliasStat != nullptr);
    CHECK_EQ(typeAliasStat->location, (Location{{1, 8}, {1, 26}}));
}

TEST_CASE_FIXTURE(Fixture, "type_alias_should_point_to_string")
{
    AstStatBlock* block = parse(R"(
        type A = string
    )");

    REQUIRE(block != nullptr);
    REQUIRE(block->body.size > 0);
    REQUIRE(block->body.data[0]->is<AstStatTypeAlias>());
}

TEST_CASE_FIXTURE(Fixture, "type_alias_should_not_interfere_with_type_function_call_or_assignment")
{
    AstStatBlock* block = parse(R"(
        type("a")
        type = nil
    )");

    REQUIRE(block != nullptr);
    REQUIRE(block->body.size > 0);

    AstStatExpr* stat = block->body.data[0]->as<AstStatExpr>();
    REQUIRE(stat != nullptr);
    REQUIRE(stat->expr->as<AstExprCall>());

    REQUIRE(block->body.data[1]->is<AstStatAssign>());
}

TEST_CASE_FIXTURE(Fixture, "type_alias_should_work_when_name_is_also_local")
{
    AstStatBlock* block = parse(R"(
        local A = nil
        type A = string
    )");

    REQUIRE(block != nullptr);
    REQUIRE(block->body.size == 2);
    REQUIRE(block->body.data[0]->is<AstStatLocal>());
    REQUIRE(block->body.data[1]->is<AstStatTypeAlias>());
}

TEST_CASE_FIXTURE(Fixture, "type_alias_span_is_correct")
{
    AstStatBlock* block = parse(R"(
        type Packed1<T...> = (T...) -> (T...)
        type Packed2<T...> = (Packed1<T...>, T...) -> (Packed1<T...>, T...)
    )");

    REQUIRE(block != nullptr);
    REQUIRE(2 == block->body.size);
    AstStatTypeAlias* t1 = block->body.data[0]->as<AstStatTypeAlias>();
    REQUIRE(t1);
    REQUIRE(Location{Position{1, 8}, Position{1, 45}} == t1->location);

    AstStatTypeAlias* t2 = block->body.data[1]->as<AstStatTypeAlias>();
    REQUIRE(t2);
    REQUIRE(Location{Position{2, 8}, Position{2, 75}} == t2->location);
}

TEST_CASE_FIXTURE(Fixture, "prefixed_type_reference_links_to_local")
{
    AstStatBlock* block = parse(R"(
        local Types = nil
        type Foo = Types.Bar
    )");

    REQUIRE(block != nullptr);
    REQUIRE(2 == block->body.size);

    AstStatLocal* local = block->body.data[0]->as<AstStatLocal>();
    REQUIRE(local);
    REQUIRE(1 == local->vars.size);

    AstStatTypeAlias* alias = block->body.data[1]->as<AstStatTypeAlias>();
    REQUIRE(alias);

    AstTypeReference* ref = alias->type->as<AstTypeReference>();
    REQUIRE(ref);
    REQUIRE(ref->prefix);
    CHECK(ref->prefix->value == std::string("Types"));
    CHECK(ref->name == "Bar");
    REQUIRE(ref->prefixLocal != nullptr);
    CHECK(ref->prefixLocal == local->vars.data[0]);
}

TEST_CASE_FIXTURE(Fixture, "unknown_prefixed_type_reference_has_no_local")
{
    AstStatBlock* block = parse(R"(
        type Foo = Unknown.Bar
    )");

    REQUIRE(block != nullptr);
    REQUIRE(1 == block->body.size);

    AstStatTypeAlias* alias = block->body.data[0]->as<AstStatTypeAlias>();
    REQUIRE(alias);

    AstTypeReference* ref = alias->type->as<AstTypeReference>();
    REQUIRE(ref);
    REQUIRE(ref->prefix);
    CHECK(ref->prefix->value == std::string("Unknown"));
    CHECK(ref->prefixLocal == nullptr);
}

TEST_CASE_FIXTURE(Fixture, "prefixed_type_reference_shadowing")
{
    AstStatBlock* block = parse(R"(
        local Types = nil
        do
            local Types = nil
            type Foo = Types.Bar
        end
        type Bar = Types.Baz
    )");

    REQUIRE(block != nullptr);
    REQUIRE(3 == block->body.size);

    AstStatLocal* outerLocal = block->body.data[0]->as<AstStatLocal>();
    REQUIRE(outerLocal);

    AstStatBlock* doBlock = block->body.data[1]->as<AstStatBlock>();
    REQUIRE(doBlock);
    REQUIRE(2 == doBlock->body.size);

    AstStatLocal* innerLocal = doBlock->body.data[0]->as<AstStatLocal>();
    REQUIRE(innerLocal);

    AstStatTypeAlias* innerAlias = doBlock->body.data[1]->as<AstStatTypeAlias>();
    REQUIRE(innerAlias);

    AstTypeReference* innerRef = innerAlias->type->as<AstTypeReference>();
    REQUIRE(innerRef);
    REQUIRE(innerRef->prefixLocal != nullptr);
    CHECK(innerRef->prefixLocal == innerLocal->vars.data[0]);

    AstStatTypeAlias* outerAlias = block->body.data[2]->as<AstStatTypeAlias>();
    REQUIRE(outerAlias);

    AstTypeReference* outerRef = outerAlias->type->as<AstTypeReference>();
    REQUIRE(outerRef);
    REQUIRE(outerRef->prefixLocal != nullptr);
    CHECK(outerRef->prefixLocal == outerLocal->vars.data[0]);

    CHECK(innerRef->prefixLocal != outerRef->prefixLocal);
}

TEST_CASE_FIXTURE(Fixture, "parse_error_messages")
{
    matchParseError(
        R"(
        local a: (number, number) -> (string
    )",
        "Expected ')' (to close '(' at line 2), got <eof>"
    );

    matchParseError(
        R"(
        local a: (number, number) -> (
            string
    )",
        "Expected ')' (to close '(' at line 2), got <eof>"
    );

    matchParseError(
        R"(
        local a: (number, number)
    )",
        "Expected '->' when parsing function type, got <eof>"
    );

    matchParseError(
        R"(
        local a: (number, number
    )",
        "Expected ')' (to close '(' at line 2), got <eof>"
    );

    matchParseError(
        R"(
        local a: {foo: string,
    )",
        "Expected identifier when parsing table field, got <eof>"
    );

    matchParseError(
        R"(
        local a: {foo: string
    )",
        "Expected '}' (to close '{' at line 2), got <eof>"
    );

    matchParseError(
        R"(
        local a: { [string]: number, [number]: string }
    )",
        "Cannot have more than one table indexer"
    );

    matchParseError(
        R"(
        type T = <a>foo
    )",
        "Expected '(' when parsing function parameters, got 'foo'"
    );
}

TEST_CASE_FIXTURE(Fixture, "mixed_intersection_and_union_not_allowed")
{
    matchParseError("type A = number & string | boolean", "Mixing union and intersection types is not allowed; consider wrapping in parentheses.");
}

TEST_CASE_FIXTURE(Fixture, "mixed_intersection_and_union_allowed_when_parenthesized")
{
    try
    {
        parse("type A = (number & string) | boolean");
    }
    catch (const ParseErrors& e)
    {
        FAIL(e.what());
    }
}

TEST_CASE_FIXTURE(Fixture, "cannot_write_multiple_values_in_type_groups")
{
    matchParseError("type F = ((string, number))", "Expected '->' when parsing function type, got ')'");
    matchParseError("type F = () -> ((string, number))", "Expected '->' when parsing function type, got ')'");
}

TEST_CASE_FIXTURE(Fixture, "type_alias_error_messages")
{
    matchParseError("type 5 = number", "Expected identifier when parsing type name, got '5'");
    matchParseError("type A", "Expected '=' when parsing type alias, got <eof>");
    matchParseError("type A<", "Expected identifier, got <eof>");
    matchParseError("type A<B", "Expected '>' (to close '<' at column 7), got <eof>");
}

TEST_CASE_FIXTURE(Fixture, "type_assertion_expression")
{
    (void)parse(R"(
        local a = something() :: any
    )");
}

// The bug that motivated this test was an infinite loop.
// TODO: Set a timer and crash if the timeout is exceeded.
TEST_CASE_FIXTURE(Fixture, "last_line_does_not_have_to_be_blank")
{
    (void)parse("-- print('hello')");
}

TEST_CASE_FIXTURE(Fixture, "type_assertion_expression_binds_tightly")
{
    AstStatBlock* stat = parse(R"(
        local a = one :: any + two :: any
    )");

    REQUIRE(stat != nullptr);

    AstStatBlock* block = stat->as<AstStatBlock>();
    REQUIRE(block != nullptr);
    REQUIRE_EQ(1, block->body.size);

    AstStatLocal* local = block->body.data[0]->as<AstStatLocal>();
    REQUIRE(local != nullptr);
    REQUIRE_EQ(1, local->values.size);

    AstExprBinary* bin = local->values.data[0]->as<AstExprBinary>();
    REQUIRE(bin != nullptr);

    CHECK(nullptr != bin->left->as<AstExprTypeAssertion>());
    CHECK(nullptr != bin->right->as<AstExprTypeAssertion>());
}

TEST_CASE_FIXTURE(Fixture, "mode_is_unset_if_no_hot_comment")
{
    ParseResult result = parseEx("print('Hello World!')");
    CHECK(result.hotcomments.empty());
}

TEST_CASE_FIXTURE(Fixture, "sense_hot_comment_on_first_line")
{
    ParseOptions options;
    options.captureComments = true;

    ParseResult result = parseEx("   --!strict ", options);
    std::optional<Mode> mode = parseMode(result.hotcomments);
    REQUIRE(bool(mode));
    CHECK_EQ(int(*mode), int(Mode::Strict));
}

TEST_CASE_FIXTURE(Fixture, "non_header_hot_comments")
{
    ParseOptions options;
    options.captureComments = true;

    ParseResult result = parseEx("do end --!strict", options);
    std::optional<Mode> mode = parseMode(result.hotcomments);
    REQUIRE(!mode);
}

TEST_CASE_FIXTURE(Fixture, "stop_if_line_ends_with_hyphen")
{
    CHECK_THROWS_AS(parse("   -"), std::exception);
}

TEST_CASE_FIXTURE(Fixture, "nonstrict_mode")
{
    ParseOptions options;
    options.captureComments = true;

    ParseResult result = parseEx("--!nonstrict", options);
    CHECK(result.errors.empty());
    std::optional<Mode> mode = parseMode(result.hotcomments);
    REQUIRE(bool(mode));
    CHECK_EQ(int(*mode), int(Mode::Nonstrict));
}

TEST_CASE_FIXTURE(Fixture, "nocheck_mode")
{
    ParseOptions options;
    options.captureComments = true;

    ParseResult result = parseEx("--!nocheck", options);
    CHECK(result.errors.empty());
    std::optional<Mode> mode = parseMode(result.hotcomments);
    REQUIRE(bool(mode));
    CHECK_EQ(int(*mode), int(Mode::NoCheck));
}

TEST_CASE_FIXTURE(Fixture, "vertical_space")
{
    ParseResult result = parseEx("a()\vb()");
    CHECK(result.errors.empty());
}

TEST_CASE_FIXTURE(Fixture, "parse_error_type_name")
{
    matchParseError(
        R"(
        local a: Foo.=
    )",
        "Expected identifier when parsing field name, got '='"
    );
}

TEST_CASE_FIXTURE(Fixture, "parse_numbers_decimal")
{
    // Luwu: `.5` is an error in a Luwu module
    ParseOptions luau;
    luau.language = Language::Luau;

    AstStat* stat = parse("return 1, .5, 1.5, 1e-5, 1.5e-5, 12_345.1_25", luau);
    REQUIRE(stat != nullptr);

    AstStatReturn* str = stat->as<AstStatBlock>()->body.data[0]->as<AstStatReturn>();
    CHECK(str->list.size == 6);
    CHECK_EQ(str->list.data[0]->as<AstExprConstantNumber>()->value, 1.0);
    CHECK_EQ(str->list.data[1]->as<AstExprConstantNumber>()->value, 0.5);
    CHECK_EQ(str->list.data[2]->as<AstExprConstantNumber>()->value, 1.5);
    CHECK_EQ(str->list.data[3]->as<AstExprConstantNumber>()->value, 1.0e-5);
    CHECK_EQ(str->list.data[4]->as<AstExprConstantNumber>()->value, 1.5e-5);
    CHECK_EQ(str->list.data[5]->as<AstExprConstantNumber>()->value, 12345.125);

    if (FFlag::DebugLuwuIntegers)
    {
        stat = parse("return 1int, 1_000_000int");
        REQUIRE(stat != nullptr);

        str = stat->as<AstStatBlock>()->body.data[0]->as<AstStatReturn>();
        CHECK(str->list.size == 2);
        CHECK(str->list.data[0]->is<AstExprConstantInteger>());
        CHECK_EQ(str->list.data[0]->as<AstExprConstantInteger>()->value, 1);
        CHECK(str->list.data[1]->is<AstExprConstantInteger>());
        CHECK_EQ(str->list.data[1]->as<AstExprConstantInteger>()->value, 1000000);
    }
}

TEST_CASE_FIXTURE(Fixture, "parse_numbers_rounding_up_to_two_to_the_64_are_imprecise")
{
    AstStat* stat = parse("return 0xfffffffffffff800, 0xfffffffffffffc00, 0xffffffffffffffff, 0b1111111111111111111111111111111111111111111111111111111111111111");
    REQUIRE(stat != nullptr);

    AstStatReturn* str = stat->as<AstStatBlock>()->body.data[0]->as<AstStatReturn>();
    REQUIRE(str->list.size == 4);
    CHECK(str->list.data[0]->as<AstExprConstantNumber>()->parseResult == ConstantNumberParseResult::Ok);
    CHECK(str->list.data[1]->as<AstExprConstantNumber>()->parseResult == ConstantNumberParseResult::Imprecise);
    CHECK(str->list.data[2]->as<AstExprConstantNumber>()->parseResult == ConstantNumberParseResult::Imprecise);
    CHECK(str->list.data[3]->as<AstExprConstantNumber>()->parseResult == ConstantNumberParseResult::Imprecise);
}

TEST_CASE_FIXTURE(Fixture, "parse_numbers_hexadecimal")
{
    AstStat* stat = parse("return 0xab, 0xAB05, 0xff_ff, 0xffffffffffffffff");
    REQUIRE(stat != nullptr);

    AstStatReturn* str = stat->as<AstStatBlock>()->body.data[0]->as<AstStatReturn>();
    CHECK(str->list.size == 4);
    CHECK_EQ(str->list.data[0]->as<AstExprConstantNumber>()->value, 0xab);
    CHECK_EQ(str->list.data[1]->as<AstExprConstantNumber>()->value, 0xAB05);
    CHECK_EQ(str->list.data[2]->as<AstExprConstantNumber>()->value, 0xFFFF);
    CHECK_EQ(str->list.data[3]->as<AstExprConstantNumber>()->value, double(ULLONG_MAX));

    if (FFlag::DebugLuwuIntegers)
    {
        stat = parse("return 0xabint, 0XAB05int, 0xff_ffint, 0x7fffffffffffffffint, 0x8000000000000000u64, 0xffffffffffffffffu64");
        REQUIRE(stat != nullptr);

        str = stat->as<AstStatBlock>()->body.data[0]->as<AstStatReturn>();
        CHECK(str->list.size == 6);
        CHECK_EQ(str->list.data[0]->as<AstExprConstantInteger>()->value, 0xab);
        CHECK_EQ(str->list.data[1]->as<AstExprConstantInteger>()->value, 0xAB05);
        CHECK_EQ(str->list.data[2]->as<AstExprConstantInteger>()->value, 0xFFFF);
        CHECK_EQ(str->list.data[3]->as<AstExprConstantInteger>()->value, LLONG_MAX);
        CHECK_EQ(str->list.data[4]->as<AstExprConstantInteger>()->value, LLONG_MIN);
        CHECK_EQ(str->list.data[5]->as<AstExprConstantInteger>()->value, -1);
    }
}

TEST_CASE_FIXTURE(Fixture, "parse_numbers_binary")
{
    AstStat* stat = parse("return 0b1, 0b0, 0b101010, 0b1111111111111111111111111111111111111111111111111111111111111111");
    REQUIRE(stat != nullptr);

    AstStatReturn* str = stat->as<AstStatBlock>()->body.data[0]->as<AstStatReturn>();
    CHECK(str->list.size == 4);
    CHECK_EQ(str->list.data[0]->as<AstExprConstantNumber>()->value, 1);
    CHECK_EQ(str->list.data[1]->as<AstExprConstantNumber>()->value, 0);
    CHECK_EQ(str->list.data[2]->as<AstExprConstantNumber>()->value, 42);
    CHECK_EQ(str->list.data[3]->as<AstExprConstantNumber>()->value, double(ULLONG_MAX));

    if (FFlag::DebugLuwuIntegers)
    {
        AstStat* stat = parse(
            "return 0b1int, 0b0int, 0b101010int, 0b111111111111111111111111111111111111111111111111111111111111111int, "
            "0b1000000000000000000000000000000000000000000000000000000000000000u64, 0b1111111111111111111111111111111111111111111111111111111111111111u64"
        );
        REQUIRE(stat != nullptr);

        str = stat->as<AstStatBlock>()->body.data[0]->as<AstStatReturn>();
        CHECK(str->list.size == 6);
        CHECK_EQ(str->list.data[0]->as<AstExprConstantInteger>()->value, 1);
        CHECK_EQ(str->list.data[1]->as<AstExprConstantInteger>()->value, 0);
        CHECK_EQ(str->list.data[2]->as<AstExprConstantInteger>()->value, 42);
        CHECK_EQ(str->list.data[3]->as<AstExprConstantInteger>()->value, LLONG_MAX);
        CHECK_EQ(str->list.data[4]->as<AstExprConstantInteger>()->value, LLONG_MIN);
        CHECK_EQ(str->list.data[5]->as<AstExprConstantInteger>()->value, -1);
    }
}

TEST_CASE_FIXTURE(Fixture, "parse_numbers_error")
{
    matchParseError("return 0b123", "Malformed number");
    matchParseError("return 0b0b1", "Malformed number");
    matchParseError("return 123x", "Malformed number");
    matchParseError("return 0xg", "Malformed number");
    matchParseError("return 0x0x123", "Malformed number");
    matchParseError("return 0xffffffffffffffffffffllllllg", "Malformed number");
    matchParseError("return 0x0xffffffffffffffffffffffffffff", "Malformed number");
    if (FFlag::DebugLuwuIntegers)
    {
        matchParseError("return 0x0xABCint", "Malformed integer");
        matchParseError("return 0xABCMint", "Malformed integer");
        matchParseError("return 0b250int", "Malformed integer");
        matchParseError("return 0bbbbint", "Malformed integer");
        matchParseError("return 0b0b1int", "Malformed integer");
        matchParseError("return 123iint", "Malformed integer");
        matchParseError("return 0xABiint", "Malformed integer");
    }
}

// Luwu Integers (rfcs/integers.md)
TEST_CASE_FIXTURE(Fixture, "integer_literal_suffixes")
{
    ScopedFastFlag integers{FFlag::DebugLuwuIntegers, true};

    AstStat* stat = parse("return 7int, 7_int, 7u64, 7_u64, 255u8, 0x7fi8, 0b1_0000_0000u16, 0xffffffffffffffffu64, 7i64, 99999999999999999999int");
    REQUIRE(stat != nullptr);

    AstStatReturn* ret = stat->as<AstStatBlock>()->body.data[0]->as<AstStatReturn>();
    REQUIRE(ret->list.size == 10);

    struct Expected
    {
        int64_t value;
        IntegerMode mode;
    };
    const Expected expected[] = {
        {7, IntegerMode_Dynamic},
        {7, IntegerMode_Dynamic},
        {7, IntegerMode_U64},
        {7, IntegerMode_U64},
        {255, IntegerMode_U8},
        {127, IntegerMode_I8},
        {256, IntegerMode_U16},
        {-1, IntegerMode_U64},
        {7, IntegerMode_I64},
    };

    for (size_t i = 0; i < std::size(expected); ++i)
    {
        AstExprConstantInteger* literal = ret->list.data[i]->as<AstExprConstantInteger>();
        REQUIRE(literal);
        CHECK_EQ(literal->value, expected[i].value);
        CHECK_EQ(literal->mode, expected[i].mode);
    }

    AstExprConstantInteger* big = ret->list.data[9]->as<AstExprConstantInteger>();
    REQUIRE(big);
    CHECK(big->parseResult == ConstantNumberParseResult::HeapInteger);
    CHECK_EQ(std::string(big->stringValue), "99999999999999999999");

    // `n` was the dynamic suffix before `int`
    matchParseError("return 7n", "Malformed number");
    matchParseError("return 1.5int", "'1.5int' isn't a whole number: integer literals can't have a fraction");
}

// Luwu Integers (rfcs/integers.md): a decimal literal can have a point and an exponent when its value is whole
TEST_CASE_FIXTURE(Fixture, "integer_literals_with_exponents")
{
    ScopedFastFlag integers{FFlag::DebugLuwuIntegers, true};

    ParseResult result = tryParse("return 1e8int, 1.4e3int, 100e-2u8, 0x1e8int, 1e23int");
    REQUIRE(result.errors.empty());
    AstStatReturn* ret = result.root->body.data[0]->as<AstStatReturn>();
    REQUIRE(ret);

    const int64_t expected[] = {100000000, 1400, 1, 0x1e8};
    for (size_t i = 0; i < 4; i++)
    {
        AstExprConstantInteger* literal = ret->list.data[i]->as<AstExprConstantInteger>();
        REQUIRE(literal);
        CHECK_EQ(literal->value, expected[i]);
    }

    AstExprConstantInteger* big = ret->list.data[4]->as<AstExprConstantInteger>();
    REQUIRE(big);
    CHECK_EQ(std::string(big->stringValue), "100000000000000000000000");

    matchParseError("return 1.4e0int", "'1.4e0int' isn't a whole number: integer literals can't have a fraction");
    matchParseError("return 1e-3int", "'1e-3int' isn't a whole number: integer literals can't have a fraction");
    matchParseError("return 1e3u8", "'1e3u8' is out of range for u8 (0 to 255)");
    matchParseError("return 1e999999999int", "The exponent of '1e999999999int' is too large for an integer literal");
    matchParseError("return 1eint", "Malformed integer");
}

// Luwu Integers (rfcs/integers.md): a negated literal can be the smallest value of its mode
TEST_CASE_FIXTURE(Fixture, "integer_literal_smallest_values")
{
    ScopedFastFlag integers{FFlag::DebugLuwuIntegers, true};

    ParseResult result = tryParse("return -128i8, -9223372036854775808i64, -0x80_i8");
    CHECK(result.errors.empty());
}

// Luwu Integers (rfcs/integers.md): an unsigned literal can't be negated, and the error suggests a signed mode that holds the value
TEST_CASE_FIXTURE(Fixture, "integer_literal_negated_unsigned")
{
    ScopedFastFlag integers{FFlag::DebugLuwuIntegers, true};

    matchParseError("return -5u8", "Write '-5i8' instead of '-5u8': unsigned integers can't be negative", Location({0, 7}, {0, 11}));
    matchParseError("return -200u8", "Write '-200i16' instead of '-200u8': unsigned integers can't be negative");
    matchParseError("return -0xff_u8", "Write '-0xff_i16' instead of '-0xff_u8': unsigned integers can't be negative");
    matchParseError("return -5u32", "Write '-5i32' instead of '-5u32': unsigned integers can't be negative");
    matchParseError("return -9223372036854775808u64", "Write '-9223372036854775808i64' instead of '-9223372036854775808u64': unsigned integers can't be negative");
    matchParseError("return -18446744073709551615u64", "Write '-18446744073709551615int' instead of '-18446744073709551615u64': unsigned integers can't be negative");
    matchParseError("return -0u8", "Write '0u8' instead of '-0u8': unsigned integers can't be negative");

    // A negated unsigned literal out of its range gets only the one error
    ParseResult result = tryParse("return -300u8 + 1u8");
    REQUIRE(result.errors.size() == 1);
    CHECK_EQ(result.errors[0].getMessage(), "Write '-300i16' instead of '-300u8': unsigned integers can't be negative");

    // A minus that isn't right before the literal is a runtime negation, not a negative literal
    result = tryParse("return -(5u8), 1u8 - 5u8");
    CHECK(result.errors.empty());
}

TEST_CASE("negated_unsigned_literal_fix")
{
    ScopedFastFlag luwuIntegers{FFlag::DebugLuwuIntegers, true};
    ScopedFastFlag luauIntegerType2{FFlag::LuauIntegerType2, true};

    checkParseFix("Replace '-5u8' with '-5i8'", "local x = -5u8", "local x = -5i8");
}

// Luwu Integers (rfcs/integers.md): a sized literal must fit its mode, and the literal still parses
TEST_CASE_FIXTURE(Fixture, "integer_literal_out_of_range")
{
    ScopedFastFlag integers{FFlag::DebugLuwuIntegers, true};

    matchParseError("return 300u8", "'300u8' is out of range for u8 (0 to 255)");
    matchParseError("return 128i8", "'128i8' is out of range for i8 (-128 to 127)");
    matchParseError("return -129i8", "'129i8' is out of range for i8 (-128 to 127)");
    matchParseError("return 0xff_i8", "'0xff_i8' is out of range for i8 (-128 to 127)");
    matchParseError("return 18446744073709551616u64", "'18446744073709551616u64' is out of range for u64 (0 to 18446744073709551615)");
    matchParseError("return 0x1_0000_0000_0000_0000int", "Write '0x1_0000_0000_0000_0000int' in decimal: only decimal integer literals can be larger than 64 bits");

    ParseResult result = tryParse("return 300u8 + 1u8");
    REQUIRE(result.errors.size() == 1);
    AstStatReturn* ret = result.root->body.data[0]->as<AstStatReturn>();
    REQUIRE(ret);
    CHECK(ret->list.data[0]->is<AstExprBinary>());
}

// Luwu Integers (rfcs/integers.md): upstream Luau's `7i` is an error, recovered as `7int`
TEST_CASE_FIXTURE(Fixture, "integer_literal_upstream_suffix")
{
    ScopedFastFlag integers{FFlag::DebugLuwuIntegers, true};

    matchParseError(
        "return 0xffi",
        "Write '0xffint' or '0xffi64' instead of '0xffi': Luwu sizes integers with 'u8' and 'i8' up to 'u64' and 'i64', or 'int' for "
        "integers of dynamic size",
        Location({0, 7}, {0, 12})
    );

    ParseResult result = tryParse("return 7i");
    REQUIRE(result.errors.size() == 1);
    AstStatReturn* ret = result.root->body.data[0]->as<AstStatReturn>();
    REQUIRE(ret);
    AstExprConstantInteger* literal = ret->list.data[0]->as<AstExprConstantInteger>();
    REQUIRE(literal);
    CHECK_EQ(literal->value, 7);
    CHECK_EQ(literal->mode, IntegerMode_Dynamic);
}

// Luwu Integers (rfcs/integers.md): Luwu doesn't keep upstream Luau's `7i` for Luau or Lua modules, with or without integers
TEST_CASE_FIXTURE(Fixture, "luau_integer_literals_point_at_migrating_to_luwu")
{
    for (bool integers : {true, false})
    {
        ScopedFastFlag sff{FFlag::DebugLuwuIntegers, integers};

        ParseOptions luau;
        luau.language = Language::Luau;
        ParseResult result = tryParse("local a = 17i\nlocal b = 0xffi", luau);
        REQUIRE_EQ(result.errors.size(), 2);
        CHECK_EQ(
            result.errors[0].getMessage(),
            "Luau integers such as '17i' are no longer supported by the Luwu VM nor by Luau. Consider migrating this module to Luwu to "
            "use Luwu's integers"
        );
        CHECK_EQ(result.errors[0].getLocation(), Location({0, 10}, {0, 13}));
        CHECK(result.errors[1].getMessage().find("'0xffi'") != std::string::npos);

        // a Lua module's message doesn't mention Luau
        ParseOptions lua;
        lua.language = Language::Lua;
        ParseResult luaResult = tryParse("return 7i", lua);
        REQUIRE_EQ(luaResult.errors.size(), 1);
        CHECK_EQ(
            luaResult.errors[0].getMessage(),
            "Integers such as '7i' aren't supported in Lua modules. Consider migrating this module to Luwu to use Luwu's integers"
        );
    }

    // a Luwu suffix in a Luau module is the usual Luwu-only feature error
    ScopedFastFlag sff{FFlag::DebugLuwuIntegers, true};
    ParseOptions luau;
    luau.language = Language::Luau;
    ParseResult result = tryParse("return 7u8", luau);
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK(result.errors[0].getMessage().find("Luwu-only feature") != std::string::npos);
}

// Luwu Integers (rfcs/integers.md): with integers off, an integer literal says which flag enables them
TEST_CASE_FIXTURE(Fixture, "integer_literal_suffixes_need_integers")
{
    ScopedFastFlag integers{FFlag::DebugLuwuIntegers, false};

    matchParseError("return 7u8", "attempt to use disabled Luwu feature integers; enable via FFlag 'DebugLuwuIntegers'");
    matchParseError("return 7int", "attempt to use disabled Luwu feature integers; enable via FFlag 'DebugLuwuIntegers'");
}

// Luwu Octal Literals (rfcs/octal-literals.md)
TEST_CASE_FIXTURE(Fixture, "parse_numbers_octal")
{
    ScopedFastFlag sff{FFlag::LuwuOctalLiterals, true};

    AstStat* stat = parse("return 0o755, 0O17, 0o7_5_5, 0o_644, 0o0, 0o1777777777777777777777");
    REQUIRE(stat != nullptr);

    AstStatReturn* str = stat->as<AstStatBlock>()->body.data[0]->as<AstStatReturn>();
    REQUIRE(str->list.size == 6);
    CHECK_EQ(str->list.data[0]->as<AstExprConstantNumber>()->value, 493);
    CHECK_EQ(str->list.data[1]->as<AstExprConstantNumber>()->value, 15);
    CHECK_EQ(str->list.data[2]->as<AstExprConstantNumber>()->value, 493);
    CHECK_EQ(str->list.data[3]->as<AstExprConstantNumber>()->value, 420);
    CHECK_EQ(str->list.data[4]->as<AstExprConstantNumber>()->value, 0);
    CHECK_EQ(str->list.data[5]->as<AstExprConstantNumber>()->value, double(ULLONG_MAX));
}

TEST_CASE_FIXTURE(Fixture, "parse_numbers_octal_error")
{
    ScopedFastFlag sff{FFlag::LuwuOctalLiterals, true};

    matchParseError("return 0o8", "Malformed number");
    matchParseError("return 0o79", "Malformed number");
    matchParseError("return 0o", "Malformed number");
    matchParseError("return 0o_", "Malformed number");
    matchParseError("return 0o0o7", "Malformed number");
    matchParseError("return 0o7e1", "Malformed number");
}

TEST_CASE_FIXTURE(Fixture, "parse_numbers_octal_flag_off")
{
    ScopedFastFlag sff{FFlag::LuwuOctalLiterals, false};

    matchParseError("return 0o7", "Malformed number");
    matchParseError("return 0O17", "Malformed number");
}

TEST_CASE_FIXTURE(Fixture, "parse_numbers_octal_in_a_luau_module")
{
    ScopedFastFlag sff{FFlag::LuwuOctalLiterals, true};

    ParseOptions runtime;
    runtime.language = Language::Luau;

    ParseResult result = tryParse("return 0o755", runtime);
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.errors[0].getMessage(), "attempt to use a Luwu-only feature in a Luau module: octal number literals");
    CHECK_EQ(result.errors[0].getLocation(), Location{{0, 7}, {0, 12}});

    // A malformed literal gets only the malformed number error
    result = tryParse("return 0o8", runtime);
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.errors[0].getMessage(), "Malformed number");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "typing_octal_literals")
{
    ScopedFastFlag sff{FFlag::LuwuOctalLiterals, true};

    const char* const after = R"(
local unrelated = 1
print(unrelated + 1)
)";

    checkTypewriting(*this, "", "local mode = 0o755", after);
    checkTypewriting(*this, "", "local mode = 0o7_5_5 + 0O17", after);
}

TEST_CASE_FIXTURE(Fixture, "break_return_not_last_error")
{
    matchParseError("return 0 print(5)", "Expected <eof>, got 'print'");
    matchParseError("while true do break print(5) end", "Expected 'end' (to close 'do' at column 12), got 'print'");
}

TEST_CASE_FIXTURE(Fixture, "error_on_unicode")
{
    matchParseError(
        R"(
            local ☃ = 10
        )",
        "Expected identifier when parsing variable name, got Unicode character U+2603"
    );
}

TEST_CASE_FIXTURE(Fixture, "allow_unicode_in_string")
{
    ParseResult result = parseEx("local snowman = \"☃\"");
    CHECK(result.errors.empty());
}

TEST_CASE_FIXTURE(Fixture, "error_on_confusable")
{
    matchParseError(
        R"(
        local pi = 3․13
    )",
        "Expected identifier when parsing expression, got Unicode character U+2024 (did you mean '.'?)"
    );
}

TEST_CASE_FIXTURE(Fixture, "error_on_non_utf8_sequence")
{
    const char* expected = "Expected identifier when parsing expression, got invalid UTF-8 sequence";

    matchParseError("local pi = \xFF!", expected);
    matchParseError("local pi = \xE2!", expected);
}

TEST_CASE_FIXTURE(Fixture, "lex_broken_unicode")
{
    const std::string testInput = std::string("\xFF\xFE☃․");

    Luau::Allocator alloc;
    AstNameTable table(alloc);
    Lexer lexer(testInput.c_str(), testInput.size(), table);
    Lexeme lexeme = lexer.current();

    lexeme = lexer.next();
    CHECK_EQ(lexeme.type, Lexeme::BrokenUnicode);
    CHECK_EQ(lexeme.codepoint, 0);
    CHECK_EQ(lexeme.location, Luau::Location(Luau::Position(0, 0), Luau::Position(0, 1)));

    lexeme = lexer.next();
    CHECK_EQ(lexeme.type, Lexeme::BrokenUnicode);
    CHECK_EQ(lexeme.codepoint, 0);
    CHECK_EQ(lexeme.location, Luau::Location(Luau::Position(0, 1), Luau::Position(0, 2)));

    lexeme = lexer.next();
    CHECK_EQ(lexeme.type, Lexeme::BrokenUnicode);
    CHECK_EQ(lexeme.codepoint, 0x2603);
    CHECK_EQ(lexeme.location, Luau::Location(Luau::Position(0, 2), Luau::Position(0, 5)));

    lexeme = lexer.next();
    CHECK_EQ(lexeme.type, Lexeme::BrokenUnicode);
    CHECK_EQ(lexeme.codepoint, 0x2024);
    CHECK_EQ(lexeme.location, Luau::Location(Luau::Position(0, 5), Luau::Position(0, 8)));

    lexeme = lexer.next();
    CHECK_EQ(lexeme.type, Lexeme::Eof);
}

TEST_CASE_FIXTURE(Fixture, "parse_continue")
{
    AstStatBlock* stat = parse(R"(
        while true do
            continue()
            continue = 5
            continue, continue = continue
            continue
        end
    )");

    REQUIRE(stat != nullptr);

    AstStatBlock* block = stat->as<AstStatBlock>();
    REQUIRE(block != nullptr);
    REQUIRE_EQ(1, block->body.size);

    AstStatWhile* wb = block->body.data[0]->as<AstStatWhile>();
    REQUIRE(wb != nullptr);

    AstStatBlock* wblock = wb->body->as<AstStatBlock>();
    REQUIRE(wblock != nullptr);
    REQUIRE_EQ(4, wblock->body.size);

    REQUIRE(wblock->body.data[0]->is<AstStatExpr>());
    REQUIRE(wblock->body.data[1]->is<AstStatAssign>());
    REQUIRE(wblock->body.data[2]->is<AstStatAssign>());
    REQUIRE(wblock->body.data[3]->is<AstStatContinue>());
}

TEST_CASE_FIXTURE(Fixture, "continue_not_last_error")
{
    matchParseError("while true do continue print(5) end", "Expected 'end' (to close 'do' at column 12), got 'print'");
}

TEST_CASE_FIXTURE(Fixture, "parse_export_type")
{
    AstStatBlock* stat = parse(R"(
        export()
        export = 5
        export, export = export
        export type A = number
        type A = number
    )");

    REQUIRE(stat != nullptr);

    AstStatBlock* block = stat->as<AstStatBlock>();
    REQUIRE(block != nullptr);
    REQUIRE_EQ(5, block->body.size);

    REQUIRE(block->body.data[0]->is<AstStatExpr>());
    REQUIRE(block->body.data[1]->is<AstStatAssign>());
    REQUIRE(block->body.data[2]->is<AstStatAssign>());
    REQUIRE(block->body.data[3]->is<AstStatTypeAlias>());
    REQUIRE(block->body.data[4]->is<AstStatTypeAlias>());
}

TEST_CASE_FIXTURE(Fixture, "export_is_an_identifier_only_when_followed_by_type")
{
    // this test actually should work under export value syntax, for obvious reasons
    ScopedFastFlag sff{FFlag::LuauExportValueSyntax, false};
    try
    {
        parse(R"(
            export function a() end
        )");
        FAIL("Expected ParseErrors to be thrown");
    }
    catch (const ParseErrors& e)
    {
        CHECK_EQ("Incomplete statement: expected assignment or a function call", e.getErrors().front().getMessage());
    }
}

TEST_CASE_FIXTURE(Fixture, "incomplete_statement_error")
{
    matchParseError("fiddlesticks", "Incomplete statement: expected assignment or a function call");
}

TEST_CASE_FIXTURE(Fixture, "parse_compound_assignment")
{
    AstStatBlock* block = parse(R"(
        a += 5
    )");

    REQUIRE(block != nullptr);
    REQUIRE(block->body.size == 1);
    REQUIRE(block->body.data[0]->is<AstStatCompoundAssign>());
    REQUIRE(block->body.data[0]->as<AstStatCompoundAssign>()->op == AstExprBinary::Add);
}

TEST_CASE_FIXTURE(Fixture, "parse_compound_assignment_error_call")
{
    try
    {
        parse(R"(
            a() += 5
        )");
        FAIL("Expected ParseErrors to be thrown");
    }
    catch (const ParseErrors& e)
    {
        CHECK_EQ("Expected identifier when parsing expression, got '+='", e.getErrors().front().getMessage());
    }
}

TEST_CASE_FIXTURE(Fixture, "parse_compound_assignment_error_not_lvalue")
{
    try
    {
        parse(R"(
            (a) += 5
        )");
        FAIL("Expected ParseErrors to be thrown");
    }
    catch (const ParseErrors& e)
    {
        CHECK_EQ("Assigned expression must be a variable or a field", e.getErrors().front().getMessage());
    }
}

TEST_CASE_FIXTURE(Fixture, "parse_compound_assignment_error_multiple")
{
    try
    {
        parse(R"(
            a, b += 5
        )");
        FAIL("Expected ParseErrors to be thrown");
    }
    catch (const ParseErrors& e)
    {
        CHECK_EQ("Expected '=' when parsing assignment, got '+='", e.getErrors().front().getMessage());
    }
}

TEST_CASE_FIXTURE(Fixture, "parse_interpolated_string_double_brace_begin")
{
    try
    {
        parse(R"(
            _ = `{{oops}}`
        )");
        FAIL("Expected ParseErrors to be thrown");
    }
    catch (const ParseErrors& e)
    {
        CHECK_EQ("Double braces are not permitted within interpolated strings; did you mean '\\{'?", e.getErrors().front().getMessage());
    }
}

TEST_CASE_FIXTURE(Fixture, "parse_interpolated_string_double_brace_mid")
{
    try
    {
        parse(R"(
            _ = `{nice} {{oops}}`
        )");
        FAIL("Expected ParseErrors to be thrown");
    }
    catch (const ParseErrors& e)
    {
        CHECK_EQ("Double braces are not permitted within interpolated strings; did you mean '\\{'?", e.getErrors().front().getMessage());
    }
}

TEST_CASE_FIXTURE(Fixture, "parse_interpolated_string_without_end_brace")
{
    auto columnOfEndBraceError = [this](const char* code)
    {
        try
        {
            parse(code);
            FAIL("Expected ParseErrors to be thrown");
            return UINT_MAX;
        }
        catch (const ParseErrors& e)
        {
            CHECK_EQ(e.getErrors().size(), 1);

            auto error = e.getErrors().front();
            CHECK_EQ("Malformed interpolated string; did you forget to add a '}'?", error.getMessage());
            return error.getLocation().begin.column;
        }
    };

    // This makes sure that the error is coming from the closing brace itself
    CHECK_EQ(columnOfEndBraceError("_ = `{a`"), 7);
    CHECK_EQ(columnOfEndBraceError("_ = `{abcdefg`"), 13);
    CHECK_EQ(columnOfEndBraceError("_ =       `{a`"), columnOfEndBraceError("_ = `{abcdefg`"));
}

TEST_CASE_FIXTURE(Fixture, "parse_interpolated_string_without_end_brace_in_table")
{
    try
    {
        parse(R"(
            _ = { `{a` }
        )");
        FAIL("Expected ParseErrors to be thrown");
    }
    catch (const ParseErrors& e)
    {
        CHECK_EQ(e.getErrors().size(), 2);

        CHECK_EQ("Malformed interpolated string; did you forget to add a '}'?", e.getErrors().front().getMessage());
        CHECK_EQ("Expected '}' (to close '{' at line 2), got <eof>", e.getErrors().back().getMessage());
    }
}

TEST_CASE_FIXTURE(Fixture, "parse_interpolated_string_mid_without_end_brace_in_table")
{
    try
    {
        parse(R"(
            _ = { `x {"y"} {z` }
        )");
        FAIL("Expected ParseErrors to be thrown");
    }
    catch (const ParseErrors& e)
    {
        CHECK_EQ(e.getErrors().size(), 2);

        CHECK_EQ("Malformed interpolated string; did you forget to add a '}'?", e.getErrors().front().getMessage());
        CHECK_EQ("Expected '}' (to close '{' at line 2), got <eof>", e.getErrors().back().getMessage());
    }
}

TEST_CASE_FIXTURE(Fixture, "parse_interpolated_string_as_type_fail")
{
    try
    {
        parse(R"(
            local a: `what` = `???`
            local b: `what {"the"}` = `???`
            local c: `what {"the"} heck` = `???`
        )");
        FAIL("Expected ParseErrors to be thrown");
    }
    catch (const ParseErrors& parseErrors)
    {
        CHECK_EQ(parseErrors.getErrors().size(), 3);

        for (ParseError error : parseErrors.getErrors())
            CHECK_EQ(error.getMessage(), "Interpolated string literals cannot be used as types");
    }
}

TEST_CASE_FIXTURE(Fixture, "parse_interpolated_string_call_without_parens")
{
    try
    {
        parse(R"(
            _ = print `{42}`
        )");
        FAIL("Expected ParseErrors to be thrown");
    }
    catch (const ParseErrors& e)
    {
        // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): a statement can start with a value (`#t > 0 or return`), so the
        // string is parsed as one that doesn't leave
        if (FFlag::LuwuDoExpr)
            CHECK_EQ(
                "Incomplete statement: expected assignment, a function call, or an expression ending in 'or return', 'or break' or 'or continue'",
                e.getErrors().front().getMessage()
            );
        else
            CHECK_EQ("Expected identifier when parsing expression, got `{", e.getErrors().front().getMessage());
    }
}

TEST_CASE_FIXTURE(Fixture, "parse_interpolated_string_without_expression")
{
    try
    {
        parse(R"(
            print(`{}`)
        )");
        FAIL("Expected ParseErrors to be thrown");
    }
    catch (const ParseErrors& e)
    {
        CHECK_EQ("Malformed interpolated string, expected expression inside '{}'", e.getErrors().front().getMessage());
    }

    try
    {
        parse(R"(
            print(`{}{1}`)
        )");
        FAIL("Expected ParseErrors to be thrown");
    }
    catch (const ParseErrors& e)
    {
        CHECK_EQ("Malformed interpolated string, expected expression inside '{}'", e.getErrors().front().getMessage());
    }
}

TEST_CASE_FIXTURE(Fixture, "parse_interpolated_string_malformed_escape")
{
    try
    {
        parse(R"(
            local a = `???\xQQ {1}`
        )");
        FAIL("Expected ParseErrors to be thrown");
    }
    catch (const ParseErrors& e)
    {
        CHECK_EQ("Interpolated string literal contains malformed escape sequence", e.getErrors().front().getMessage());
    }
}

TEST_CASE_FIXTURE(Fixture, "parse_interpolated_string_weird_token")
{
    try
    {
        parse(R"(
            local a = `??? {42 !!}`
        )");
        FAIL("Expected ParseErrors to be thrown");
    }
    catch (const ParseErrors& e)
    {
        CHECK_EQ("Malformed interpolated string, got '!'", e.getErrors().front().getMessage());
    }
}

TEST_CASE_FIXTURE(Fixture, "parse_nesting_based_end_detection")
{
    try
    {
        parse(R"(-- i am line 1
function BottomUpTree(item, depth)
  if depth > 0 then
    local i = item + item
    depth = depth - 1
    local left, right = BottomUpTree(i-1, depth), BottomUpTree(i, depth)
    return { item, left, right }
  else
    return { item }
end

function ItemCheck(tree)
  if tree[2] then
    return tree[1] + ItemCheck(tree[2]) - ItemCheck(tree[3])
  else
    return tree[1]
  end
end
        )");
        FAIL("Expected ParseErrors to be thrown");
    }
    catch (const ParseErrors& e)
    {
        CHECK_EQ(
            "Expected 'end' (to close 'function' at line 2), got <eof>; did you forget to close 'else' at line 8?", e.getErrors().front().getMessage()
        );
    }
}

TEST_CASE_FIXTURE(Fixture, "parse_nesting_based_end_detection_single_line")
{
    try
    {
        parse(R"(-- i am line 1
function ItemCheck(tree)
  if tree[2] then return tree[1] + ItemCheck(tree[2]) - ItemCheck(tree[3]) else return tree[1]
end

function BottomUpTree(item, depth)
  if depth > 0 then
    local i = item + item
    depth = depth - 1
    local left, right = BottomUpTree(i-1, depth), BottomUpTree(i, depth)
    return { item, left, right }
  else
    return { item }
  end
end
        )");
        FAIL("Expected ParseErrors to be thrown");
    }
    catch (const ParseErrors& e)
    {
        CHECK_EQ(
            "Expected 'end' (to close 'function' at line 2), got <eof>; did you forget to close 'else' at line 3?", e.getErrors().front().getMessage()
        );
    }
}

TEST_CASE_FIXTURE(Fixture, "parse_nesting_based_end_detection_local_repeat")
{
    try
    {
        parse(R"(-- i am line 1
repeat
  print(1)
  repeat
    print(2)
  print(3)
until false
        )");
        FAIL("Expected ParseErrors to be thrown");
    }
    catch (const ParseErrors& e)
    {
        CHECK_EQ(
            "Expected 'until' (to close 'repeat' at line 2), got <eof>; did you forget to close 'repeat' at line 4?",
            e.getErrors().front().getMessage()
        );
    }
}

TEST_CASE_FIXTURE(Fixture, "parse_nesting_based_end_detection_local_function")
{
    try
    {
        parse(R"(-- i am line 1
local function BottomUpTree(item, depth)
  if depth > 0 then
    local i = item + item
    depth = depth - 1
    local left, right = BottomUpTree(i-1, depth), BottomUpTree(i, depth)
    return { item, left, right }
  else
    return { item }
end

local function ItemCheck(tree)
  if tree[2] then
    return tree[1] + ItemCheck(tree[2]) - ItemCheck(tree[3])
  else
    return tree[1]
  end
end
        )");
        FAIL("Expected ParseErrors to be thrown");
    }
    catch (const ParseErrors& e)
    {
        CHECK_EQ(
            "Expected 'end' (to close 'function' at line 2), got <eof>; did you forget to close 'else' at line 8?", e.getErrors().front().getMessage()
        );
    }
}

TEST_CASE_FIXTURE(Fixture, "parse_nesting_based_end_detection_failsafe_earlier")
{
    try
    {
        parse(R"(-- i am line 1
local function ItemCheck(tree)
  if tree[2] then
    return tree[1] + ItemCheck(tree[2]) - ItemCheck(tree[3])
  else
    return tree[1]
      end
end

local function BottomUpTree(item, depth)
  if depth > 0 then
    local i = item + item
    depth = depth - 1
    local left, right = BottomUpTree(i-1, depth), BottomUpTree(i, depth)
    return { item, left, right }
  else
    return { item }
  end
        )");
        FAIL("Expected ParseErrors to be thrown");
    }
    catch (const ParseErrors& e)
    {
        CHECK_EQ("Expected 'end' (to close 'function' at line 10), got <eof>", e.getErrors().front().getMessage());
    }
}

TEST_CASE_FIXTURE(Fixture, "parse_nesting_based_end_detection_nested")
{
    try
    {
        parse(R"(-- i am line 1
function stringifyTable(t)
    local entries = {}
    for k, v in pairs(t) do
        -- if we find a nested table, convert that recursively
        if type(v) == "table" then
            v = stringifyTable(v)
        else
            v = tostring(v)
        k = tostring(k)

        -- add another entry to our stringified table
        entries[#entries + 1] = ("s = s"):format(k, v)
    end

    -- the memory location of the table
    local id = tostring(t):sub(8)

    return ("{s}@s"):format(table.concat(entries, ", "), id)
end
        )");
        FAIL("Expected ParseErrors to be thrown");
    }
    catch (const ParseErrors& e)
    {
        CHECK_EQ(
            "Expected 'end' (to close 'function' at line 2), got <eof>; did you forget to close 'else' at line 8?", e.getErrors().front().getMessage()
        );
    }
}

TEST_CASE_FIXTURE(Fixture, "parse_error_table_literal")
{
    try
    {
        parse(R"(
function stringifyTable(t)
    local foo = (name = t)
    return foo
end
        )");
        FAIL("Expected ParseErrors to be thrown");
    }
    catch (const ParseErrors& e)
    {
        CHECK_EQ(
            "Expected ')' (to close '(' at column 17), got '='; did you mean to use '{' when defining a table?", e.getErrors().front().getMessage()
        );
    }
}

TEST_CASE_FIXTURE(Fixture, "parse_error_function_call")
{
    try
    {
        parse(R"(
function stringifyTable(t)
    local foo = t:Parse 2
    return foo
end
        )");
        FAIL("Expected ParseErrors to be thrown");
    }
    catch (const ParseErrors& e)
    {
        CHECK_EQ(e.getErrors().front().getLocation().begin.line, 2);
        CHECK_EQ("Expected '(', '{' or <string> when parsing function call, got '2'", e.getErrors().front().getMessage());
    }
}

TEST_CASE_FIXTURE(Fixture, "parse_error_function_call_newline")
{
    try
    {
        parse(R"(
function stringifyTable(t)
    local foo = t:Parse
    return foo
end
        )");
        FAIL("Expected ParseErrors to be thrown");
    }
    catch (const ParseErrors& e)
    {
        CHECK_EQ(e.getErrors().front().getLocation().begin.line, 2);
        CHECK_EQ("Expected function call arguments after '('", e.getErrors().front().getMessage());
    }
}

TEST_CASE_FIXTURE(Fixture, "parse_error_with_too_many_nested_type_group")
{
    ScopedFastInt sfis{FInt::LuauRecursionLimit, 10};

    matchParseError(
        "function f(): ((((((((((Fail)))))))))) end", "Exceeded allowed recursion depth; simplify your type annotation to make the code compile"
    );

    matchParseError(
        "function f(): () -> () -> () -> () -> () -> () -> () -> () -> () -> () -> () end",
        "Exceeded allowed recursion depth; simplify your type annotation to make the code compile"
    );

    matchParseError(
        "local t: {a: {b: {c: {d: {e: {f: {g: {h: {i: {j: {}}}}}}}}}}}",
        "Exceeded allowed recursion depth; simplify your type annotation to make the code compile"
    );

    matchParseError("local f: ((((((((((Fail))))))))))", "Exceeded allowed recursion depth; simplify your type annotation to make the code compile");

    matchParseError(
        "local t: a & (b & (c & (d & (e & (f & (g & (h & (i & (j & nil)))))))))",
        "Exceeded allowed recursion depth; simplify your type annotation to make the code compile"
    );
}

TEST_CASE_FIXTURE(Fixture, "can_parse_complex_unions_successfully")
{
    ScopedFastInt sfis[] = {{FInt::LuauRecursionLimit, 10}, {FInt::LuauTypeLengthLimit, 10}};

    parse(R"(
local f:
() -> ()
|
() -> ()
|
{a: number}
|
{b: number}
|
((number))
|
((number))
|
(a & (b & nil))
|
(a & (b & nil))
)");

    parse(R"(
local f: a? | b? | c? | d? | e? | f? | g? | h?
)");

    matchParseError(
        "local t: a & b & c & d & e & f & g & h & i & j & nil", "Exceeded allowed type length; simplify your type annotation to make the code compile"
    );
}

TEST_CASE_FIXTURE(Fixture, "parse_error_with_too_many_nested_if_statements")
{
    ScopedFastInt sfis{FInt::LuauRecursionLimit, 10};

    matchParseErrorPrefix(
        "function f() if true then if true then if true then if true then if true then if true then if true then if true then if true "
        "then if true then if true then end end end end end end end end end end end end",
        "Exceeded allowed recursion depth;"
    );
}

TEST_CASE_FIXTURE(Fixture, "parse_error_with_too_many_changed_elseif_statements")
{
    ScopedFastInt sfis{FInt::LuauRecursionLimit, 10};

    matchParseErrorPrefix(
        "function f() if false then elseif false then elseif false then elseif false then elseif false then elseif false then elseif "
        "false then elseif false then elseif false then elseif false then elseif false then end end",
        "Exceeded allowed recursion depth;"
    );
}

TEST_CASE_FIXTURE(Fixture, "parse_error_with_too_many_nested_ifelse_expressions1")
{
    ScopedFastInt sfis{FInt::LuauRecursionLimit, 10};

    matchParseError(
        "function f() return if true then 1 elseif true then 2 elseif true then 3 elseif true then 4 elseif true then 5 elseif true then "
        "6 elseif true then 7 elseif true then 8 elseif true then 9 elseif true then 10 else 11 end",
        "Exceeded allowed recursion depth; simplify your expression to make the code compile"
    );
}

TEST_CASE_FIXTURE(Fixture, "parse_error_with_too_many_nested_ifelse_expressions2")
{
    ScopedFastInt sfis{FInt::LuauRecursionLimit, 10};

    matchParseError(
        "function f() return if if if if if if if if if if true then false else true then false else true then false else true then false else true "
        "then false else true then false else true then false else true then false else true then false else true then 1 else 2 end",
        "Exceeded allowed recursion depth; simplify your expression to make the code compile"
    );
}

TEST_CASE_FIXTURE(Fixture, "unparenthesized_function_return_type_list")
{
    matchParseError(
        "function foo(): string, number end", "Expected a statement, got ','; did you forget to wrap the list of return types in parentheses?"
    );

    matchParseError(
        "function foo(): (number) -> string, string", "Expected a statement, got ','; did you forget to wrap the list of return types in parentheses?"
    );

    // Will throw if the parse fails
    parse(R"(
        type Vector3MT = {
            __add: (Vector3MT, Vector3MT) -> Vector3MT,
            __mul: (Vector3MT, Vector3MT|number) -> Vector3MT
        }
    )");
}

TEST_CASE_FIXTURE(Fixture, "short_array_types")
{
    AstStatBlock* stat = parse(R"(
        local n: {string}
    )");

    REQUIRE(stat != nullptr);
    AstStatLocal* local = stat->body.data[0]->as<AstStatLocal>();
    AstTypeTable* annotation = local->vars.data[0]->annotation->as<AstTypeTable>();
    REQUIRE(annotation != nullptr);
    CHECK(annotation->props.size == 0);
    REQUIRE(annotation->indexer);
    REQUIRE(annotation->indexer->indexType->is<AstTypeReference>());
    CHECK(annotation->indexer->indexType->as<AstTypeReference>()->name == "number");
    REQUIRE(annotation->indexer->resultType->is<AstTypeReference>());
    CHECK(annotation->indexer->resultType->as<AstTypeReference>()->name == "string");
}

TEST_CASE_FIXTURE(Fixture, "short_array_types_must_be_alone")
{
    matchParseError("local n: {string, number}", "Expected '}' (to close '{' at column 10), got ','");
    matchParseError("local n: {[number]: string, number}", "Expected ':' when parsing table field, got '}'");
    matchParseError("local n: {x: string, number}", "Expected ':' when parsing table field, got '}'");
    matchParseError("local n: {x: string, nil}", "Expected identifier when parsing table field, got 'nil'");
}

TEST_CASE_FIXTURE(Fixture, "short_array_types_do_not_break_field_names")
{
    AstStatBlock* stat = parse(R"(
        local n: {string: number}
    )");

    REQUIRE(stat != nullptr);
    AstStatLocal* local = stat->body.data[0]->as<AstStatLocal>();
    AstTypeTable* annotation = local->vars.data[0]->annotation->as<AstTypeTable>();
    REQUIRE(annotation != nullptr);
    REQUIRE(annotation->props.size == 1);
    CHECK(!annotation->indexer);
    REQUIRE(annotation->props.data[0].name == "string");
    REQUIRE(annotation->props.data[0].type->is<AstTypeReference>());
    REQUIRE(annotation->props.data[0].type->as<AstTypeReference>()->name == "number");
}

TEST_CASE_FIXTURE(Fixture, "short_array_types_are_not_field_names_when_complex")
{
    matchParseError("local n: {string | number: number}", "Expected '}' (to close '{' at column 10), got ':'");
}

TEST_CASE_FIXTURE(Fixture, "nil_can_not_be_a_field_name")
{
    matchParseError("local n: {nil: number}", "Expected '}' (to close '{' at column 10), got ':'");
}

TEST_CASE_FIXTURE(Fixture, "string_literal_call")
{
    AstStatBlock* stat = parse("do foo 'bar' end");
    REQUIRE(stat != nullptr);
    AstStatBlock* dob = stat->body.data[0]->as<AstStatBlock>();
    AstStatExpr* stc = dob->body.data[0]->as<AstStatExpr>();
    REQUIRE(stc != nullptr);
    AstExprCall* ec = stc->expr->as<AstExprCall>();
    CHECK(ec->args.size == 1);
    AstExprConstantString* arg = ec->args.data[0]->as<AstExprConstantString>();
    REQUIRE(arg != nullptr);
    CHECK(std::string(arg->value.data, arg->value.size) == "bar");
}

TEST_CASE_FIXTURE(Fixture, "multiline_strings_newlines")
{
    AstStatBlock* stat = parse("return [=[\nfoo\r\nbar\n\nbaz\n]=]");
    REQUIRE(stat != nullptr);

    AstStatReturn* ret = stat->body.data[0]->as<AstStatReturn>();
    REQUIRE(ret != nullptr);

    AstExprConstantString* str = ret->list.data[0]->as<AstExprConstantString>();
    REQUIRE(str != nullptr);
    CHECK(std::string(str->value.data, str->value.size) == "foo\nbar\n\nbaz\n");
}

TEST_CASE_FIXTURE(Fixture, "string_literals_escape")
{
    AstStatBlock* stat = parse(R"(
return
"foo\n\r",
"foo\0324",
"foo\x204",
"foo\u{20}",
"foo\u{0451}"
)");

    REQUIRE(stat != nullptr);

    AstStatReturn* ret = stat->body.data[0]->as<AstStatReturn>();
    REQUIRE(ret != nullptr);
    CHECK(ret->list.size == 5);

    AstExprConstantString* str;

    str = ret->list.data[0]->as<AstExprConstantString>();
    REQUIRE(str != nullptr);
    CHECK_EQ(std::string(str->value.data, str->value.size), "foo\n\r");

    str = ret->list.data[1]->as<AstExprConstantString>();
    REQUIRE(str != nullptr);
    CHECK_EQ(std::string(str->value.data, str->value.size), "foo 4");

    str = ret->list.data[2]->as<AstExprConstantString>();
    REQUIRE(str != nullptr);
    CHECK_EQ(std::string(str->value.data, str->value.size), "foo 4");

    str = ret->list.data[3]->as<AstExprConstantString>();
    REQUIRE(str != nullptr);
    CHECK_EQ(std::string(str->value.data, str->value.size), "foo ");

    str = ret->list.data[4]->as<AstExprConstantString>();
    REQUIRE(str != nullptr);
    CHECK_EQ(std::string(str->value.data, str->value.size), "foo\xd1\x91");
}

TEST_CASE_FIXTURE(Fixture, "string_literals_escape_newline")
{
    AstStatBlock* stat = parse("return \"foo\\z\n   bar\", \"foo\\\n    bar\", \"foo\\\r\nbar\"");

    REQUIRE(stat != nullptr);

    AstStatReturn* ret = stat->body.data[0]->as<AstStatReturn>();
    REQUIRE(ret != nullptr);
    CHECK(ret->list.size == 3);

    AstExprConstantString* str;

    str = ret->list.data[0]->as<AstExprConstantString>();
    REQUIRE(str != nullptr);
    CHECK_EQ(std::string(str->value.data, str->value.size), "foobar");

    str = ret->list.data[1]->as<AstExprConstantString>();
    REQUIRE(str != nullptr);
    CHECK_EQ(std::string(str->value.data, str->value.size), "foo\n    bar");

    str = ret->list.data[2]->as<AstExprConstantString>();
    REQUIRE(str != nullptr);
    CHECK_EQ(std::string(str->value.data, str->value.size), "foo\nbar");
}

TEST_CASE_FIXTURE(Fixture, "string_literals_escapes")
{
    AstStatBlock* stat = parse(R"(
return
"\xAB",
"\u{2024}",
"\121",
"\1x",
"\t",
"\n"
)");

    REQUIRE(stat != nullptr);

    AstStatReturn* ret = stat->body.data[0]->as<AstStatReturn>();
    REQUIRE(ret != nullptr);
    CHECK(ret->list.size == 6);

    AstExprConstantString* str;

    str = ret->list.data[0]->as<AstExprConstantString>();
    REQUIRE(str != nullptr);
    CHECK_EQ(std::string(str->value.data, str->value.size), "\xAB");

    str = ret->list.data[1]->as<AstExprConstantString>();
    REQUIRE(str != nullptr);
    CHECK_EQ(std::string(str->value.data, str->value.size), "\xE2\x80\xA4");

    str = ret->list.data[2]->as<AstExprConstantString>();
    REQUIRE(str != nullptr);
    CHECK_EQ(std::string(str->value.data, str->value.size), "\x79");

    str = ret->list.data[3]->as<AstExprConstantString>();
    REQUIRE(str != nullptr);
    CHECK_EQ(std::string(str->value.data, str->value.size), "\x01x");

    str = ret->list.data[4]->as<AstExprConstantString>();
    REQUIRE(str != nullptr);
    CHECK_EQ(std::string(str->value.data, str->value.size), "\t");

    str = ret->list.data[5]->as<AstExprConstantString>();
    REQUIRE(str != nullptr);
    CHECK_EQ(std::string(str->value.data, str->value.size), "\n");
}

TEST_CASE_FIXTURE(Fixture, "parse_error_broken_comment")
{
    const char* expected = "Expected identifier when parsing expression, got unfinished comment";

    matchParseError("--[[unfinished work", expected);
    matchParseError("--!strict\n--[[unfinished work", expected);
    matchParseError("local x = 1 --[[unfinished work", expected);
}

// Luwu: a pasted Markdown code fence is one error, and the code between fences parses
TEST_CASE_FIXTURE(Fixture, "markdown_code_fences_are_reported_and_skipped")
{
    const char* message =
        "Got unexpected markdown codeblock or malformed interpolated string; did you mean to remove this code fence or put it in a doc comment "
        "(--[=[)?";

    ParseResult result = tryParse("```lua\nlocal x = 1\n  ```\nprint(x)\n");
    REQUIRE_EQ(result.errors.size(), 2);
    CHECK_EQ(result.errors[0].getMessage(), message);
    CHECK_EQ(result.errors[0].getLocation(), Location({0, 0}, {0, 6}));
    CHECK_EQ(result.errors[1].getLocation(), Location({2, 2}, {2, 5}));
    CHECK_EQ(result.root->body.size, 2);

    // two backticks are still an empty interpolated string, and backticks after code on a line are code
    CHECK(tryParse("local s = ``\n.. `a`\nreturn s").errors.empty());
    matchParseError("local s = ```", "Expected identifier when parsing expression, got malformed string");
}

// Luwu: a merge conflict is one error at its `<<<<<<<`, and only its first side is parsed
TEST_CASE_FIXTURE(Fixture, "merge_conflict_markers_are_reported_and_skipped")
{
    const char* message =
        "Unresolved merge conflict: keep the code you want from each side, then remove the '<<<<<<<', '|||||||', '=======' and '>>>>>>>' lines";

    ParseResult result = tryParse(R"(local function f()
<<<<<<< HEAD
    return 1
||||||| base
    return 0
=======
    return 2
>>>>>>> feature
end
return f
)");
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.errors[0].getMessage(), message);
    CHECK_EQ(result.errors[0].getLocation().begin.line, 1);
    REQUIRE_EQ(result.root->body.size, 2);
    AstStatLocalFunction* function = result.root->body.data[0]->as<AstStatLocalFunction>();
    REQUIRE(function);
    CHECK_EQ(function->func->body->body.size, 1);

    // a marker with no `<<<<<<<` before it is reported where it is
    matchParseError("local x = 1\n=======\nlocal y = 2\n>>>>>>> feature\n", message, Location({1, 0}, {3, 15}));

    // seven `>` with no `<<<<<<<` before them close nested generics
    CHECK(tryParse("type A<T> = { T }\nlocal x: A<A<A<A<A<A<A<number\n>>>>>>> = {}\nreturn x").errors.empty());
    CHECK(tryParse("local x: A<A<A<A<A<A<A<number\n>>>>>>>\nreturn x").errors.empty());

    // only a marker at the start of a line, followed by a space or the line's end, is one
    CHECK(tryParse("local a, b = 1, 2\nlocal c = a\n== b\nreturn c").errors.empty());
    for (const ParseError& error : tryParse("local x = 1 <<<<<<< y").errors)
        CHECK_NE(error.getMessage(), message);
}

// Luwu: the lexer looks for a conflict's `<<<<<<<` and `>>>>>>>` once, not again for every marker line. Rescanning made these
// sources take minutes to parse.
TEST_CASE_FIXTURE(Fixture, "merge_conflict_marker_checks_are_linear")
{
    std::string generics = "type A<T> = { T }\n";
    for (int i = 0; i < 100000; ++i)
        generics += "local x: A<A<A<A<A<A<A<number\n>>>>>>> = {}\n";
    CHECK(tryParse(generics).errors.empty());

    std::string conflict = "<<<<<<< HEAD\n";
    for (int i = 0; i < 100000; ++i)
        conflict += "=======\n";
    CHECK_EQ(tryParse(conflict).errors.size(), 1);

    // a `>>>>>>>` before the first `<<<<<<<` closes generics, and the conflict's `>>>>>>>` after it ends the conflict
    ParseResult result = tryParse("local x: A<A<A<A<A<A<A<number\n>>>>>>> = {}\n<<<<<<< a\nlocal y = 1\n=======\nlocal y = 2\n>>>>>>> b\nreturn y");
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.errors[0].getLocation().begin.line, 2);
    CHECK_EQ(result.root->body.size, 3);
}

TEST_CASE_FIXTURE(Fixture, "string_literals_escapes_broken")
{
    const char* expected = "String literal contains malformed escape sequence";

    matchParseError("return \"\\u{\"", expected);
    matchParseError("return \"\\u{FO}\"", expected);
    matchParseError("return \"\\u{123456789}\"", expected);
    matchParseError("return \"\\359\"", expected);
    matchParseError("return \"\\xFO\"", expected);
    matchParseError("return \"\\xF\"", expected);
    matchParseError("return \"\\x\"", expected);
}

TEST_CASE_FIXTURE(Fixture, "string_literals_broken")
{
    matchParseError("return \"", "Malformed string; did you forget to finish it?");
    matchParseError("return \"\\", "Malformed string; did you forget to finish it?");
    matchParseError("return \"\r\r", "Malformed string; did you forget to finish it?");
}

TEST_CASE_FIXTURE(Fixture, "number_literals")
{
    // Luwu: `.5` is an error in a Luwu module
    ParseOptions luau;
    luau.language = Language::Luau;

    AstStatBlock* stat = parse(R"(
return
1,
1.5,
.5,
12_34_56,
0x1234,
 0b010101
)", luau);

    REQUIRE(stat != nullptr);

    AstStatReturn* ret = stat->body.data[0]->as<AstStatReturn>();
    REQUIRE(ret != nullptr);
    CHECK(ret->list.size == 6);

    AstExprConstantNumber* num;

    num = ret->list.data[0]->as<AstExprConstantNumber>();
    REQUIRE(num != nullptr);
    CHECK_EQ(num->value, 1.0);

    num = ret->list.data[1]->as<AstExprConstantNumber>();
    REQUIRE(num != nullptr);
    CHECK_EQ(num->value, 1.5);

    num = ret->list.data[2]->as<AstExprConstantNumber>();
    REQUIRE(num != nullptr);
    CHECK_EQ(num->value, 0.5);

    num = ret->list.data[3]->as<AstExprConstantNumber>();
    REQUIRE(num != nullptr);
    CHECK_EQ(num->value, 123456);

    num = ret->list.data[4]->as<AstExprConstantNumber>();
    REQUIRE(num != nullptr);
    CHECK_EQ(num->value, 0x1234);

    num = ret->list.data[5]->as<AstExprConstantNumber>();
    REQUIRE(num != nullptr);
    CHECK_EQ(num->value, 0x15);
}

TEST_CASE_FIXTURE(Fixture, "end_extent_of_functions_unions_and_intersections")
{
    AstStatBlock* block = parse(R"(
        type F = (string) -> string
        type G = string | number | boolean
        type H = string & number & boolean
        print('hello')
    )");

    REQUIRE_EQ(4, block->body.size);
    CHECK_EQ((Position{1, 35}), block->body.data[0]->location.end);
    CHECK_EQ((Position{2, 42}), block->body.data[1]->location.end);
    CHECK_EQ((Position{3, 42}), block->body.data[2]->location.end);
}

TEST_CASE_FIXTURE(Fixture, "end_extent_doesnt_consume_comments")
{
    AstStatBlock* block = parse(R"(
        type F = number
        --comment
        print('hello')
    )");

    REQUIRE_EQ(2, block->body.size);
    CHECK_EQ((Position{1, 23}), block->body.data[0]->location.end);
}

TEST_CASE_FIXTURE(Fixture, "end_extent_doesnt_consume_comments_even_with_capture")
{
    // Same should hold when comments are captured
    ParseOptions opts;
    opts.captureComments = true;

    AstStatBlock* block = parse(
        R"(
        type F = number
        --comment
        print('hello')
    )",
        opts
    );

    REQUIRE_EQ(2, block->body.size);
    CHECK_EQ((Position{1, 23}), block->body.data[0]->location.end);
}

TEST_CASE_FIXTURE(Fixture, "parse_error_loop_control")
{
    matchParseError("break", "break statement must be inside a loop");
    matchParseError("repeat local function a() break end until false", "break statement must be inside a loop");
    matchParseError("continue", "continue statement must be inside a loop");
    matchParseError("repeat local function a() continue end until false", "continue statement must be inside a loop");
}

TEST_CASE_FIXTURE(Fixture, "parse_error_confusing_function_call")
{
    auto result1 = matchParseError(
        R"(
        function add(x, y) return x + y end
        add
        (4, 7)
    )",
        "Ambiguous syntax: this looks like an argument list for a function call, but could also be a start of new statement; use ';' to separate "
        "statements"
    );

    CHECK(result1.errors.size() == 1);

    auto result2 = matchParseError(
        R"(
        function add(x, y) return x + y end
        local f = add
        (f :: any)['x'] = 2
    )",
        "Ambiguous syntax: this looks like an argument list for a function call, but could also be a start of new statement; use ';' to separate "
        "statements"
    );

    CHECK(result2.errors.size() == 1);

    auto result3 = matchParseError(
        R"(
        local x = {}
        function x:add(a, b) return a + b end
        x:add
        (1, 2)
    )",
        "Ambiguous syntax: this looks like an argument list for a function call, but could also be a start of new statement; use ';' to separate "
        "statements"
    );

    CHECK(result3.errors.size() == 1);

    auto result4 = matchParseError(
        R"(
        local t = {}
        function f() return t end
        t.x, (f)
        ().y = 5, 6
    )",
        "Ambiguous syntax: this looks like an argument list for a function call, but could also be a start of new statement; use ';' to separate "
        "statements"
    );

    CHECK(result4.errors.size() == 1);
}

TEST_CASE_FIXTURE(Fixture, "parse_error_varargs")
{
    matchParseError("function add(x, y) return ... end", "Cannot use '...' outside of a vararg function");
}

TEST_CASE_FIXTURE(Fixture, "parse_error_assignment_lvalue")
{
    matchParseError(
        R"(
        local a, b
        (2), b = b, a
    )",
        "Assigned expression must be a variable or a field"
    );

    matchParseError(
        R"(
        local a, b
        a, (3) = b, a
    )",
        "Assigned expression must be a variable or a field"
    );
}

TEST_CASE_FIXTURE(Fixture, "parse_error_type_annotation")
{
    matchParseError("local a : 2 = 2", "Expected type, got '2'");
}

TEST_CASE_FIXTURE(Fixture, "parse_error_missing_type_annotation")
{
    {
        ParseResult result = tryParse("local x:");
        CHECK(result.errors.size() == 1);
        Position begin = result.errors[0].getLocation().begin;
        Position end = result.errors[0].getLocation().end;
        CHECK(begin.line == end.line);
        int width = end.column - begin.column;
        CHECK(width == 0);
        CHECK(result.errors[0].getMessage() == "Expected type, got <eof>");
    }

    {
        ParseResult result = tryParse(R"(
local x:=42
    )");
        CHECK(result.errors.size() == 1);
        Position begin = result.errors[0].getLocation().begin;
        Position end = result.errors[0].getLocation().end;
        CHECK(begin.line == end.line);
        int width = end.column - begin.column;
        CHECK(width == 1); // Length of `=`
        CHECK(result.errors[0].getMessage() == "Expected type, got '='");
    }

    {
        ParseResult result = tryParse(R"(
function func():end
    )");
        CHECK(result.errors.size() == 1);
        Position begin = result.errors[0].getLocation().begin;
        Position end = result.errors[0].getLocation().end;
        CHECK(begin.line == end.line);
        int width = end.column - begin.column;
        CHECK(width == 3); // Length of `end`
        CHECK(result.errors[0].getMessage() == "Expected type, got 'end'");
    }
}

TEST_CASE_FIXTURE(Fixture, "parse_declarations")
{
    AstStatBlock* stat = parseEx(R"(
        declare foo: number
        declare function bar(x: number): string
        declare function var(...: any)
    )")
                             .root;

    REQUIRE(stat);
    REQUIRE_EQ(stat->body.size, 3);

    AstStatDeclareGlobal* global = stat->body.data[0]->as<AstStatDeclareGlobal>();
    REQUIRE(global);
    CHECK(global->name == "foo");
    CHECK(global->nameLocation == Location({1, 16}, {1, 19}));
    CHECK(global->type);

    AstStatDeclareFunction* func = stat->body.data[1]->as<AstStatDeclareFunction>();
    REQUIRE(func);
    CHECK(func->name == "bar");
    CHECK(func->nameLocation == Location({2, 25}, {2, 28}));
    REQUIRE_EQ(func->params.types.size, 1);

    auto retTypePack = func->retTypes->as<AstTypePackExplicit>();
    REQUIRE(retTypePack);
    REQUIRE_EQ(retTypePack->typeList.types.size, 1);

    AstStatDeclareFunction* varFunc = stat->body.data[2]->as<AstStatDeclareFunction>();
    REQUIRE(varFunc);
    CHECK(varFunc->name == "var");
    CHECK(varFunc->nameLocation == Location({3, 25}, {3, 28}));
    CHECK(varFunc->params.tailType);
    CHECK(varFunc->vararg);
    CHECK(varFunc->varargLocation == Location({3, 29}, {3, 32}));

    {
        // Luwu Declare Statements (rfcs/declare-statements.md) lets a declared value leave its types out
        ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, false};
        matchParseError("declare function foo(x)", "All declaration parameters must be annotated");
        matchParseError("declare foo", "Expected ':' when parsing global variable declaration, got <eof>");
    }
}

TEST_CASE_FIXTURE(Fixture, "default_arguments_are_gated")
{
    {
        ScopedFastFlag sff{FFlag::LuwuDefaultArguments, false};
        // Luwu: upstream reports "Expected ')' (to close '(' at column 19), got '='"
        matchParseError(
            "local function foo(x = 1) end",
            "attempt to use disabled Luwu feature default arguments; enable via FFlag 'LuwuDefaultArguments'",
            Location{{0, 21}, {0, 22}}
        );
    }

    ScopedFastFlag sff{FFlag::LuwuDefaultArguments, true};

    parse("local function foo(x = 1) end");
}

TEST_CASE_FIXTURE(Fixture, "luwu_unicode_names")
{
    ScopedFastFlag unicodeNames{FFlag::DebugLuwuUnicodeIdentifiers, true};

    AstStatBlock* block = parse(R"(
local größe = 12
local 名前 = "Luwu"
local Δt2 = 0.5
local point = { ÿ = 1 }
print(point.ÿ, größe, 名前, Δt2)
)");
    REQUIRE(block);
    REQUIRE_EQ(block->body.size, 5);

    AstStatLocal* local = block->body.data[1]->as<AstStatLocal>();
    REQUIRE(local);
    CHECK_EQ(std::string(local->vars.data[0]->name.value), "名前");
}

TEST_CASE_FIXTURE(Fixture, "luwu_unicode_names_are_nfc")
{
    ScopedFastFlag unicodeNames{FFlag::DebugLuwuUnicodeIdentifiers, true};

    // the first name is e followed by U+0301, the second U+00E9
    AstStatBlock* block = parse("local cafe\xCC\x81 = 1\nprint(caf\xC3\xA9)");
    REQUIRE(block);
    REQUIRE_EQ(block->body.size, 2);

    AstStatLocal* local = block->body.data[0]->as<AstStatLocal>();
    REQUIRE(local);
    CHECK_EQ(std::string(local->vars.data[0]->name.value), "caf\xC3\xA9");

    AstStatExpr* print = block->body.data[1]->as<AstStatExpr>();
    REQUIRE(print);
    AstExprCall* call = print->expr->as<AstExprCall>();
    REQUIRE(call);
    REQUIRE_EQ(call->args.size, 1);
    AstExprLocal* argument = call->args.data[0]->as<AstExprLocal>();
    REQUIRE(argument);
    CHECK_EQ(argument->local, local->vars.data[0]);
}

TEST_CASE_FIXTURE(Fixture, "luwu_unicode_names_reject_symbols")
{
    ScopedFastFlag unicodeNames{FFlag::DebugLuwuUnicodeIdentifiers, true};

    // emoji aren't XID_Start, and digits of other scripts can't start a name
    CHECK_FALSE(tryParse("local 🙂 = 1").errors.empty());
    CHECK_FALSE(tryParse("local ٣x = 1").errors.empty());
    CHECK(tryParse("local x٣ = 1").errors.empty());
}

TEST_CASE_FIXTURE(Fixture, "luwu_unicode_names_in_a_luau_module")
{
    ScopedFastFlag unicodeNames{FFlag::DebugLuwuUnicodeIdentifiers, true};

    ParseOptions runtime;
    runtime.language = Language::Luau;

    ParseResult result = tryParse("local größe = 12", runtime);
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.errors[0].getMessage(), "attempt to use a Luwu-only feature in a Luau module: Unicode names");
}

TEST_CASE_FIXTURE(Fixture, "luwu_source_is_utf8")
{
    ScopedFastFlag unicodeNames{FFlag::DebugLuwuUnicodeIdentifiers, true};

    // a Luwu module is UTF-8 text, in its strings and comments too
    const char* invalid = "local s = \"a\xff\"\n-- fine\nprint(s)";
    ParseResult result = tryParse(invalid);
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(
        result.errors[0].getMessage(),
        "Byte 0xff isn't part of a UTF-8 character; Luwu code is UTF-8 text, so write a byte that isn't text as an escape like '\\255' "
        "in a string, or use a .luau file"
    );
    CHECK_EQ(result.errors[0].getLocation(), Location{{0, 12}, {0, 13}});
    CHECK_EQ(tryParse("print(1)\n-- \xc0\xaf").errors.size(), 1);

    // escapes still make any bytes, and valid UTF-8 is fine
    CHECK(tryParse("local s = \"a\\255 \\xff \xc3\xa9 \xf0\x9f\x98\x80\"").errors.empty());

    // a Luau or Lua module can hold any bytes
    for (Language language : {Language::Luau, Language::Lua})
    {
        ParseOptions options;
        options.language = language;
        CHECK(tryParse(invalid, options).errors.empty());
    }
}

TEST_CASE_FIXTURE(Fixture, "luwu_unicode_names_flag_off")
{
    ScopedFastFlag unicodeNames{FFlag::DebugLuwuUnicodeIdentifiers, false};

    ParseResult result = tryParse("local größe = 12");
    CHECK_FALSE(result.errors.empty());
}

TEST_CASE_FIXTURE(Fixture, "luwu_features_are_errors_in_a_luau_module")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuDefaultArguments, true},
        {FFlag::LuwuClasses, true},
    };

    ParseOptions runtime;
    runtime.language = Language::Luau;

    // A runtime gets one line, even with the feature's FFlag on
    ParseResult result = tryParse("local function f(x = 1) end", runtime);
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.errors[0].getMessage(), "attempt to use a Luwu-only feature in a Luau module: default arguments");

    result = tryParse("class Point end", runtime);
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.errors[0].getMessage(), "attempt to use a Luwu-only feature in a Luau module: classes");

    // Static analysis also gets the ways out
    ParseOptions analysis = runtime;
    analysis.analysisErrors = true;
    result = tryParse("local function f(x = 1) end", analysis);
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(
        result.errors[0].getMessage(),
        "Default arguments are a Luwu-only feature.\n"
        "\n"
        "Help (Luwu-only feature):\n"
        "  • Consider migrating to a .luwu module if this environment supports Luwu\n"
        "  • Alternatively, you may transpile Luwu code to Luau code via the 'ast' library; see Luwu documentation on existing "
        "transpilers and usage"
    );
}

TEST_CASE_FIXTURE(Fixture, "disabled_luwu_features_say_which_fflag_enables_them")
{
    ScopedFastFlag sff{FFlag::LuwuClasses, false};

    ParseOptions analysis;
    analysis.analysisErrors = true;

    ParseResult result = tryParse("class Point end", analysis);
    REQUIRE(!result.errors.empty());
    CHECK_EQ(
        result.errors[0].getMessage(),
        "Classes are currently disabled.\n"
        "\n"
        "Help (Disabled Luwu feature):\n"
        "  • If this environment supports classes at runtime, enable the 'LuwuClasses' FFlag in your editor's configuration options"
    );

    result = tryParse("class Point end");
    REQUIRE(!result.errors.empty());
    CHECK_EQ(result.errors[0].getMessage(), "attempt to use disabled Luwu feature classes; enable via FFlag 'LuwuClasses'");
}

TEST_CASE_FIXTURE(Fixture, "luau_modules_with_class_compat_parse_upstream_class_syntax")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // upstream Luau's classes leave methods unqualified next to `public` fields
    const std::string source = R"(
class Point
    public x
    function magnitude(self) return self.x end
end
)";

    ParseOptions luau;
    luau.language = Language::Luau;

    {
        ScopedFastFlag classCompat{FFlag::DebugLuwuLuauClassCompat, true};
        CHECK(tryParse(source, luau).errors.empty());

        // a Luwu module keeps Luwu's rule
        ParseResult luwu = tryParse(source);
        REQUIRE_EQ(luwu.errors.size(), 1);
        CHECK(luwu.errors[0].getMessage().find("This class mixes explicit and implicit 'public'") == 0);
    }

    // upstream's own class flag asks for the same
    {
        ScopedFastFlag upstreamClasses{FFlag::DebugLuauUserDefinedClasses, true};
        CHECK(tryParse(source, luau).errors.empty());
    }

    // without class compat, classes are Luwu-only in a Luau module
    ParseResult withoutCompat = tryParse(source, luau);
    REQUIRE(!withoutCompat.errors.empty());
    CHECK_EQ(withoutCompat.errors[0].getMessage(), "attempt to use a Luwu-only feature in a Luau module: classes");
}

// Luwu try expressions: the whole value of a local, if it's a `try` expression
static AstExprTry* tryExprOf(AstStatBlock* block, size_t index)
{
    if (!block || index >= block->body.size)
        return nullptr;
    AstStatLocal* local = block->body.data[index]->as<AstStatLocal>();
    if (!local || local->values.size != 1)
        return nullptr;
    return local->values.data[0]->as<AstExprTry>();
}

TEST_CASE_FIXTURE(Fixture, "try_takes_the_whole_expression_after_it")
{
    ScopedFastFlag sff{FFlag::DebugLuwuTryExpressions, true};

    AstStatBlock* block = parse(R"(
        local function f(...)
            local a = try g(x)
            local b = try x + y * z
            local c = try not x
            local d = try #t
            local e = try ...
            local f = try 1
            local g = try nil
            local h = try `x{y}`
            local i = try none
        end
    )");
    REQUIRE(block);
    AstStatLocalFunction* f = block->body.data[0]->as<AstStatLocalFunction>();
    REQUIRE(f);
    AstStatBlock* body = f->func->body;
    REQUIRE_EQ(body->body.size, 9);

    for (size_t i = 0; i < body->body.size; i++)
        CHECK_MESSAGE(tryExprOf(body, i), "local " << i << " isn't a try expression");

    AstExprTry* sum = tryExprOf(body, 1);
    REQUIRE(sum);
    CHECK(sum->expr->is<AstExprBinary>());
    CHECK_EQ(sum->tryLocation, Location{{3, 22}, {3, 25}});
}

// Luwu try expressions: wherever Luau reads `try` as a name, so does Luwu
TEST_CASE_FIXTURE(Fixture, "try_stays_a_name_where_luau_reads_one")
{
    ScopedFastFlag sff{FFlag::DebugLuwuTryExpressions, true};

    AstStatBlock* block = parse(R"(
        local a = try(x)
        local b = try.x
        local c = try:m()
        local d = try - 1
        local e = try "s"
        local f = try { 1 }
        local g = try[1]
        local h = try
    )");
    REQUIRE(block);
    REQUIRE_EQ(block->body.size, 8);

    for (size_t i = 0; i < block->body.size; i++)
        CHECK_MESSAGE(!tryExprOf(block, i), "statement " << i << " parsed as a try expression");

    // In a Luwu file the tokens decide, not the lines: this is `local j = try f()`
    block = parse(R"(
        local j = try
            f()
    )");
    REQUIRE(block);
    REQUIRE_EQ(block->body.size, 1);
    CHECK(tryExprOf(block, 0));
}

// Luwu try expressions: in a Luau module, `try` before something that can start a statement is a variable followed by
// that statement, as in Luau, on the same line or the next
TEST_CASE_FIXTURE(Fixture, "try_before_a_statement_stays_a_name_in_a_luau_module")
{
    ScopedFastFlag sff{FFlag::DebugLuwuTryExpressions, true};

    ParseOptions luau;
    luau.language = Language::Luau;
    ParseResult result = tryParse("local a = try x()\nlocal b = try\nf()\nlocal c = try do end", luau);
    CHECK(result.errors.empty());
    REQUIRE(result.root);
    REQUIRE_EQ(result.root->body.size, 6);
    CHECK(!tryExprOf(result.root, 0));
}

// Luwu try expressions: `case` arms after a `try` expression match on its result, as after `match (try e)`. A
// `case` that can't start an arm stays a statement.
TEST_CASE_FIXTURE(Fixture, "try_followed_by_case_arms_is_a_match")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuDoExpr, true},
    };

    ParseResult result = tryParse(R"(
local r = try f()
    case is 1 then "one"
    case other then "other"
local s = match (try f())
    case is 1 then "one"
    else "other"
local t = try f()
case = 2
)");
    CHECK(result.errors.empty());
    REQUIRE(result.root);
    REQUIRE_EQ(result.root->body.size, 4);

    for (size_t i = 0; i < 2; i++)
    {
        AstStatLocal* local = result.root->body.data[i]->as<AstStatLocal>();
        REQUIRE(local);
        AstExprMatch* match = local->values.data[0]->as<AstExprMatch>();
        REQUIRE(match);
        CHECK_EQ(match->subject.value->is<AstExprTry>(), i == 0);
    }

    AstStatLocal* plain = result.root->body.data[2]->as<AstStatLocal>();
    REQUIRE(plain);
    CHECK(plain->values.data[0]->is<AstExprTry>());
    CHECK(result.root->body.data[3]->is<AstStatAssign>());
}

// Luwu try expressions: a `try` inside brackets in a `match` subject takes the `case` arms before the bracket closes
TEST_CASE_FIXTURE(Fixture, "try_in_brackets_in_a_match_subject_takes_its_own_arms")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuDoExpr, true},
    };

    ParseResult result = tryParse(R"(
local r = match (try f() case is 1 then 1 catch err then 2) case is 1 then "one" else "other"
local s = match g(try f() case is 1 then 1 catch err then 2) case is 1 then "one" else "other"
local t = match { try f() case is 1 then 1 catch err then 2 } case is 1 then "one" else "other"
)");
    CHECK(result.errors.empty());
    REQUIRE(result.root);
    REQUIRE_EQ(result.root->body.size, 3);

    AstStatLocal* local = result.root->body.data[0]->as<AstStatLocal>();
    REQUIRE(local);
    AstExprMatch* outer = local->values.data[0]->as<AstExprMatch>();
    REQUIRE(outer);
    AstExprGroup* group = outer->subject.value->as<AstExprGroup>();
    REQUIRE(group);
    CHECK(group->expr->is<AstExprMatch>());
}

// Luwu try expressions: `try match e case ...` asks for `try e case ...` and is parsed as that, so the arms match on the
// result and nothing cascades. A named subject can't be tried that way, so the whole match stays protected.
TEST_CASE_FIXTURE(Fixture, "try_before_match_asks_for_try_alone")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuDoExpr, true},
    };

    ParseResult result = tryParse(R"(
local r = try match f()
    case is 1 then "one"
    else "other"
local s = try match const n = f()
    case is 1 then n
    else 0
)");
    REQUIRE(result.root);
    REQUIRE_EQ(result.errors.size(), 2);
    CHECK_EQ(result.errors[0].getLocation(), Location(Position(1, 10), Position(1, 19)));
    CHECK(result.errors[0].getMessage().find("Replace both keywords with 'try'") != std::string::npos);
    CHECK_EQ(result.errors[1].getLocation().begin, Position(4, 10));
    REQUIRE_EQ(result.root->body.size, 2);

    AstStatLocal* recovered = result.root->body.data[0]->as<AstStatLocal>();
    REQUIRE(recovered);
    AstExprMatch* match = recovered->values.data[0]->as<AstExprMatch>();
    REQUIRE(match);
    CHECK(match->subject.value->is<AstExprTry>());

    AstStatLocal* named = result.root->body.data[1]->as<AstStatLocal>();
    REQUIRE(named);
    CHECK(named->values.data[0]->is<AstExprTry>());
}

// Luwu try expressions: the suggested parentheses keep the pattern as written
TEST_CASE_FIXTURE(Fixture, "try_around_a_pattern_suggests_parentheses")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
    };

    auto suggestion = [](const char* value, const char* pattern)
    {
        return format("Put the 'try' in parentheses: '(try %s) is %s'. Without them, 'try' takes the whole test", value, pattern);
    };

    const std::pair<const char*, std::string> cases[] = {
        {"if try may_fail(n) is Ok(value) when value > 100 then end", suggestion("may_fail(...)", "Ok(value)")},
        {"if try may_fail(n) is Ok(value) then end", suggestion("may_fail(...)", "Ok(value)")},
        {"if try may_fail(n) is Err {kind, path} then end", suggestion("may_fail(...)", "Err {kind, path}")},
        {"if try may_fail(n) is Error.NotFound(path) then end", suggestion("may_fail(...)", "Error.NotFound(path)")},
        {"if try n is Point(x, y) then end", suggestion("n", "Point(x, y)")},
        {"if try may_fail(n) is .(a, b) then end", suggestion("may_fail(...)", ".(a, b)")},
        {"if try may_fail(n) is 1 | Cat(name) then end", suggestion("may_fail(...)", "... | Cat(name)")},
    };

    for (const auto& entry : cases)
    {
        const char* source = entry.first;
        INFO(source);
        ParseResult result = tryParse(source);
        REQUIRE_EQ(result.errors.size(), 1);
        CHECK_EQ(result.errors[0].getMessage(), entry.second);
    }
}

TEST_CASE("try_around_a_pattern_fix")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag luwuIfLocal{FFlag::LuwuIfLocal, true};
    ScopedFastFlag luwuTryExpressions{FFlag::DebugLuwuTryExpressions, true};
    ScopedFastFlag luwuMatchExpressions{FFlag::DebugLuwuMatchExpressions, true};
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    checkParseFix(
        "Put 'try f()' in parentheses",
        R"(
        if try f() is Err(e) then
        end
    )",
        R"(
        if (try f()) is Err(e) then
        end
    )"
    );
}

// Luwu try expressions: putting `try` in front of a `match` reports that one error while the arms are typed. The finished
// code keeps the error, so this calls typewrite instead of checkTypewriting, which wants it clean.
TEST_CASE_FIXTURE(Fixture, "typing_try_before_match")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuDoExpr, true},
    };

    for (bool autocompleteEnd : {true, false})
    {
        INFO("autocompleteEnd " << autocompleteEnd);
        CHECK_EQ(
            "",
            typewrite(
                *this,
                "local function f(): number\n    return 1\nend\n",
                "local r = try match f()\n    case v then v",
                "\nlocal unrelated = 1\nreturn unrelated + 1\n",
                autocompleteEnd,
                {"Replace both keywords with 'try'"}
            )
        );
    }
}

// Luwu try expressions: `try e` with arms is a statement that ends in `end`. `try match e` asks for `try` and is
// parsed as that to keep the arms' blocks from cascading. A `try` without arms is an incomplete statement.
TEST_CASE_FIXTURE(Fixture, "try_statement_with_arms")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuDoExpr, true},
    };

    ParseResult result = tryParse(R"(
try f()
case is 1 then
    g()
catch err then
    h()
end
try match f()
case is 1 then
    g()
else
    h()
end
try f()
)");
    REQUIRE(result.root);
    REQUIRE_EQ(result.errors.size(), 2);
    CHECK_EQ(result.errors[0].getLocation(), Location(Position(7, 0), Position(7, 9)));
    CHECK(result.errors[0].getMessage().find("Replace both keywords with 'try'") != std::string::npos);
    CHECK_EQ(result.errors[1].getLocation().begin, Position(13, 0));
    REQUIRE_EQ(result.root->body.size, 3);

    for (size_t i = 0; i < 2; i++)
    {
        AstStatMatch* match = result.root->body.data[i]->as<AstStatMatch>();
        REQUIRE(match);
        CHECK(match->subject.value->is<AstExprTry>());
    }
}


TEST_CASE("parse_error_fixes_try")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag luwuTryExpressions{FFlag::DebugLuwuTryExpressions, true};
    ScopedFastFlag luwuMatchExpressions{FFlag::DebugLuwuMatchExpressions, true};

    checkParseFix(
        "Replace 'try match' with 'try'",
        R"(
        try match f()
        case is Err then
            print(1)
        end
    )",
        R"(
        try f()
        case is Err then
            print(1)
        end
    )"
    );
    checkParseFix("Replace 'try match' with 'try'", "local x = try match f() case is Err then 1", "local x = try f() case is Err then 1");
}

// Luwu try expressions: a `try` right after `match` is an error because both take arms. Its arms don't add more errors.
// A `try` in parentheses, a named subject, and a variable named `try` are allowed.
TEST_CASE_FIXTURE(Fixture, "match_try_is_an_error")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    ParseResult result = tryParse(R"(
local a = match try f() case is 1 then 1 else 2
match try f()
case is 1 then
    g()
when h then
    g()
else
    g()
end
print(a)
)");
    REQUIRE_EQ(result.errors.size(), 2);
    CHECK_EQ(result.errors[0].getLocation(), Location(Position(1, 10), Position(1, 19)));
    CHECK(result.errors[0].getMessage().find("Remove 'match'") != std::string::npos);
    CHECK_EQ(result.errors[1].getLocation(), Location(Position(2, 0), Position(2, 9)));
    CHECK(result.errors[1].getMessage().find("'try const value = ... then'") != std::string::npos);
    CHECK_EQ(result.root->body.size, 3);

    for (const char* source :
         {"local a = match (try f()) case is 1 then 1 else 2",
          "local a = match const r = try f() case is 1 then r else 2",
          "match (try f())\ncase is 1 then\n    g()\nend",
          "local a = match try.x case is 1 then 1 else 2"})
    {
        CAPTURE(source);
        CHECK(tryParse(source).errors.empty());
    }

    checkParseFix(
        "Put 'try f()' in parentheses",
        "local a = match try f() case is 1 then 1 else 2",
        "local a = match (try f()) case is 1 then 1 else 2"
    );
    checkParseFix("Remove 'match'", "local a = match try f() case v then v", "local a = try f() case v then v");
    checkParseFix("Put 'try f()' in parentheses", "match try f()\ncase is 1 then\n    g()\nend", "match (try f())\ncase is 1 then\n    g()\nend");

    for (const char* line : {"local a = match try f()\n    case is 1 then 1\n    else 2", "match try f()\ncase is 1 then\n    g()\nend"})
    {
        CAPTURE(line);
        CHECK_EQ(
            "",
            typewrite(*this, "", line, "\nlocal unrelated = 1\nreturn unrelated + 1\n", /* autocompleteEnd= */ false, {"parentheses around the 'try'"})
        );
    }
}

TEST_CASE_FIXTURE(Fixture, "try_expressions_are_gated_and_luwu_only")
{
    {
        ScopedFastFlag sff{FFlag::DebugLuwuTryExpressions, false};
        matchParseError("local r = try f()", "attempt to use disabled Luwu feature 'try' expressions; enable via FFlag 'DebugLuwuTryExpressions'");
    }

    ScopedFastFlag sff{FFlag::DebugLuwuTryExpressions, true};

    // `try not` can't be Luau, so it's a `try` expression a Luau module can't have
    ParseOptions luau;
    luau.language = Language::Luau;
    ParseResult result = tryParse("local r = try not f()", luau);
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.errors[0].getMessage(), "attempt to use a Luwu-only feature in a Luau module: 'try' expressions");

    // a Luau module's `try` function still works
    result = tryParse("local r = try(f) - try.x", luau);
    CHECK(result.errors.empty());
}

// Luwu try expressions: `! E` after a return type, alone, in a function type and in a declaration
TEST_CASE_FIXTURE(Fixture, "error_hints_follow_the_return_type")
{
    ScopedFastFlag sff{FFlag::DebugLuwuTryExpressions, true};

    ParseResult result = tryParse(R"(
        local function read(path: string): string ! NotFound | Denied
            return path
        end
        local function meow(): ! string
            error("meow")
        end
        type Reader = (string) -> string ! NotFound
        type Returner = (string) -> ((string) -> number) ! NotFound
        declare function open(path: string): number ! NotFound
    )");
    CHECK(result.errors.empty());
    AstStatBlock* block = result.root;
    REQUIRE(block);
    REQUIRE_EQ(block->body.size, 5);

    AstStatLocalFunction* read = block->body.data[0]->as<AstStatLocalFunction>();
    REQUIRE(read);
    REQUIRE(read->func->returnAnnotation);
    REQUIRE(read->func->errorHint);
    CHECK(read->func->errorHint->is<AstTypeUnion>());

    AstStatLocalFunction* meow = block->body.data[1]->as<AstStatLocalFunction>();
    REQUIRE(meow);
    CHECK(!meow->func->returnAnnotation);
    CHECK(meow->func->errorHint);

    AstStatTypeAlias* reader = block->body.data[2]->as<AstStatTypeAlias>();
    REQUIRE(reader);
    AstTypeFunction* readerType = reader->type->as<AstTypeFunction>();
    REQUIRE(readerType);
    CHECK(readerType->errorHint);

    // the hint belongs to the outer function: the inner one is parenthesized
    AstStatTypeAlias* returner = block->body.data[3]->as<AstStatTypeAlias>();
    REQUIRE(returner);
    AstTypeFunction* returnerType = returner->type->as<AstTypeFunction>();
    REQUIRE(returnerType);
    CHECK(returnerType->errorHint);

    AstStatDeclareFunction* open = block->body.data[4]->as<AstStatDeclareFunction>();
    REQUIRE(open);
    CHECK(open->errorHint);
}

TEST_CASE_FIXTURE(Fixture, "error_hints_on_type_aliases")
{
    ScopedFastFlag sff{FFlag::DebugLuwuTryExpressions, true};

    ParseResult result = tryParse(R"(
        type Result<T, E = string> = T ! E
        type Lookup = string? ! NotFound | Denied
        type Reader = (string) -> string ! NotFound
    )");
    CHECK(result.errors.empty());
    REQUIRE_EQ(result.root->body.size, 3);

    AstStatTypeAlias* resultAlias = result.root->body.data[0]->as<AstStatTypeAlias>();
    REQUIRE(resultAlias);
    REQUIRE(resultAlias->errorHint);
    CHECK(resultAlias->errorHint->is<AstTypeReference>());
    CHECK_EQ(resultAlias->location.end, resultAlias->errorHint->location.end);

    AstStatTypeAlias* lookup = result.root->body.data[1]->as<AstStatTypeAlias>();
    REQUIRE(lookup);
    REQUIRE(lookup->errorHint);
    CHECK(lookup->errorHint->is<AstTypeUnion>());

    // a hint after a function type is the function's
    AstStatTypeAlias* reader = result.root->body.data[2]->as<AstStatTypeAlias>();
    REQUIRE(reader);
    CHECK(!reader->errorHint);
}

TEST_CASE_FIXTURE(Fixture, "error_hints_are_gated_and_luwu_only")
{
    {
        ScopedFastFlag sff{FFlag::DebugLuwuTryExpressions, false};
        matchParseError(
            "local function f(): string ! number return '' end",
            "attempt to use disabled Luwu feature error hints; enable via FFlag 'DebugLuwuTryExpressions'"
        );
    }

    ScopedFastFlag sff{FFlag::DebugLuwuTryExpressions, true};

    ParseOptions luau;
    luau.language = Language::Luau;
    ParseResult result = tryParse("local function f(): string ! number return '' end", luau);
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.errors[0].getMessage(), "attempt to use a Luwu-only feature in a Luau module: error hints");
}

TEST_CASE_FIXTURE(Fixture, "default_arguments_are_luwu_only")
{
    ScopedFastFlag sff{FFlag::LuwuDefaultArguments, true};

    AstStatBlock* stat = parse(R"(
        local function withDefault(x, y = 1) end
        local function withoutDefault(x, y) end
    )");
    REQUIRE(stat != nullptr);
    REQUIRE_EQ(2, stat->body.size);

    AstStatLocalFunction* withDefault = stat->body.data[0]->as<AstStatLocalFunction>();
    REQUIRE(withDefault != nullptr);
    CHECK(withDefault->func->luwuOnly);
    CHECK(!withDefault->luwuOnly);

    AstStatLocalFunction* withoutDefault = stat->body.data[1]->as<AstStatLocalFunction>();
    REQUIRE(withoutDefault != nullptr);
    CHECK(!withoutDefault->func->luwuOnly);
}

TEST_CASE_FIXTURE(Fixture, "default_arguments_are_not_allowed_in_declarations")
{
    // Luwu Declare Statements (rfcs/declare-statements.md) writes a declared default as its type, `x = number`
    ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, false};

    ScopedFastFlag sff{FFlag::LuwuDefaultArguments, true};

    matchParseError("declare function foo(x: number = 1)", "Expected ')' (to close '(' at column 21), got '='");
    matchParseError(
        R"(
            declare extern type Foo with
                function bar(self, x: number = 1)
            end
        )",
        "Expected ')' (to close '(' at column 29), got '='"
    );
}

LUAU_FASTFLAG(LuwuComparisonChaining)

TEST_CASE_FIXTURE(Fixture, "comparison_chains")
{
    ScopedFastFlag sff{FFlag::LuwuComparisonChaining, true};

    AstStatBlock* stat = parse(R"(
        local a = 1 < x <= 3
        local b = 4 >= x > y >= 1
        local c = 1 < x
        local d = (1 < x) < 3
        local e = 1 < x < 3 and y
        local f = 1 + 1 < x .. "" < 3 * 2
    )");
    REQUIRE(stat != nullptr);
    REQUIRE_EQ(6, stat->body.size);

    auto value = [&](size_t i)
    {
        AstStatLocal* local = stat->body.data[i]->as<AstStatLocal>();
        REQUIRE(local != nullptr);
        REQUIRE_EQ(1, local->values.size);
        return local->values.data[0];
    };

    AstExprCompareChain* a = value(0)->as<AstExprCompareChain>();
    REQUIRE(a != nullptr);
    REQUIRE_EQ(3, a->operands.size);
    REQUIRE_EQ(2, a->ops.size);
    CHECK_EQ(AstExprBinary::CompareLt, a->ops.data[0]);
    CHECK_EQ(AstExprBinary::CompareLe, a->ops.data[1]);
    CHECK(a->operands.data[1]->is<AstExprGlobal>());
    CHECK_EQ(Location{{1, 18}, {1, 28}}, a->location);
    CHECK_EQ(Location{{1, 18}, {1, 23}}, a->comparisonLocation(0));
    CHECK_EQ(Location{{1, 22}, {1, 28}}, a->comparisonLocation(1));
    CHECK(a->luwuOnly);

    AstExprCompareChain* b = value(1)->as<AstExprCompareChain>();
    REQUIRE(b != nullptr);
    REQUIRE_EQ(4, b->operands.size);
    CHECK_EQ(AstExprBinary::CompareGe, b->ops.data[0]);
    CHECK_EQ(AstExprBinary::CompareGt, b->ops.data[1]);
    CHECK_EQ(AstExprBinary::CompareGe, b->ops.data[2]);

    // A single comparison is still an AstExprBinary
    AstExprBinary* c = value(2)->as<AstExprBinary>();
    REQUIRE(c != nullptr);
    CHECK_EQ(AstExprBinary::CompareLt, c->op);
    CHECK(!c->luwuOnly);

    // Parentheses keep their grouping
    AstExprBinary* d = value(3)->as<AstExprBinary>();
    REQUIRE(d != nullptr);
    CHECK(d->left->is<AstExprGroup>());

    // Lower priority operators take the whole chain as an operand
    AstExprBinary* e = value(4)->as<AstExprBinary>();
    REQUIRE(e != nullptr);
    CHECK_EQ(AstExprBinary::And, e->op);
    CHECK(e->left->is<AstExprCompareChain>());

    // Higher priority operators stay inside an operand
    AstExprCompareChain* f = value(5)->as<AstExprCompareChain>();
    REQUIRE(f != nullptr);
    REQUIRE_EQ(3, f->operands.size);
    for (AstExpr* operand : f->operands)
        CHECK(operand->is<AstExprBinary>());
}

TEST_CASE_FIXTURE(Fixture, "comparison_chains_compare_in_one_direction")
{
    ScopedFastFlag sff{FFlag::LuwuComparisonChaining, true};

    matchParseError(
        "local x = a < b > c", "Comparison chains must compare in one direction; '>' cannot be chained with '<'", Location{{0, 16}, {0, 17}}
    );
    matchParseError(
        "local x = a >= b <= c", "Comparison chains must compare in one direction; '<=' cannot be chained with '>='", Location{{0, 17}, {0, 19}}
    );
    matchParseError(
        "local x = a <= b <= c > d", "Comparison chains must compare in one direction; '>' cannot be chained with '<='", Location{{0, 22}, {0, 23}}
    );

    // The operands still get parsed, so the rest of the module does too
    ParseResult result = tryParse("local x = a < b > c\nlocal y = 1 < 2 < 3");
    REQUIRE_EQ(1, result.errors.size());
    AstStatLocal* x = result.root->body.data[0]->as<AstStatLocal>();
    REQUIRE(x != nullptr);
    AstExprError* error = x->values.data[0]->as<AstExprError>();
    REQUIRE(error != nullptr);
    CHECK_EQ(3, error->expressions.size);
    CHECK(result.root->body.data[1]->as<AstStatLocal>()->values.data[0]->is<AstExprCompareChain>());
}

TEST_CASE_FIXTURE(Fixture, "comparison_chains_cannot_be_next_to_equality_without_parentheses")
{
    ScopedFastFlag sff{FFlag::LuwuComparisonChaining, true};

    matchParseError(
        "local x = a == b < c < d", "Comparison chains cannot be combined with '==' without parentheses", Location{{0, 12}, {0, 14}}
    );
    matchParseError(
        "local x = a ~= b < c < d", "Comparison chains cannot be combined with '~=' without parentheses", Location{{0, 12}, {0, 14}}
    );
    matchParseError(
        "local x = a < b < c == d", "Comparison chains cannot be combined with '==' without parentheses", Location{{0, 20}, {0, 22}}
    );
    matchParseError(
        "local x = a > b > c ~= d", "Comparison chains cannot be combined with '~=' without parentheses", Location{{0, 20}, {0, 22}}
    );

    // One relational operator isn't a chain, so it keeps upstream's grouping next to equality
    parse(R"(
        local x = a == b < c
        local y = a < b == c
        local z = a == b == c
        local w = (a == b) < c < d
        local v = a < b < c and d == e
    )");
}

TEST_CASE_FIXTURE(Fixture, "comparison_chains_are_luwu_only_and_behind_a_flag")
{
    // Luau modules keep upstream's grouping, with no error: `a < b < c` is valid Luau
    {
        ScopedFastFlag sff{FFlag::LuwuComparisonChaining, true};

        ParseOptions luau;
        luau.language = Language::Luau;

        ParseResult result = tryParse("local x = a < b < c\nlocal y = a < b > c", luau);
        CHECK(result.errors.empty());

        AstExprBinary* outer = result.root->body.data[0]->as<AstStatLocal>()->values.data[0]->as<AstExprBinary>();
        REQUIRE(outer != nullptr);
        CHECK_EQ(AstExprBinary::CompareLt, outer->op);
        CHECK(outer->left->is<AstExprBinary>());
    }

    // So do Luwu modules with the flag off
    {
        ScopedFastFlag sff{FFlag::LuwuComparisonChaining, false};

        ParseResult result = tryParse("local x = a < b < c\nlocal y = a < b > c");
        CHECK(result.errors.empty());

        AstExprBinary* outer = result.root->body.data[0]->as<AstStatLocal>()->values.data[0]->as<AstExprBinary>();
        REQUIRE(outer != nullptr);
        CHECK(outer->left->is<AstExprBinary>());
    }
}

TEST_CASE_FIXTURE(Fixture, "parse_global_declaration_called_class")
{
    ScopedFastFlag sff{FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true};

    AstStatBlock* stat = parseEx(R"(
        declare class: { x: number }
    )")
                             .root;

    REQUIRE(stat);
    REQUIRE_EQ(stat->body.size, 1);

    AstStatDeclareGlobal* global = stat->body.data[0]->as<AstStatDeclareGlobal>();
    REQUIRE(global);
    CHECK(global->name == "class");
    REQUIRE(global->type);
    CHECK(global->type->is<AstTypeTable>());
}

TEST_CASE_FIXTURE(Fixture, "parse_class_declarations_unaffected_by_global_flag")
{
    ScopedFastFlag sff{FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true};

    AstStatBlock* stat = parseEx(R"(
        declare extern type Foo with
            prop: number
        end
    )")
                             .root;

    REQUIRE(stat);
    REQUIRE_EQ(stat->body.size, 1);
    AstStatDeclareExternType* declared = stat->body.data[0]->as<AstStatDeclareExternType>();
    REQUIRE(declared);
    CHECK(declared->name == "Foo");
}

TEST_CASE_FIXTURE(Fixture, "parse_class_declarations")
{
    AstStatBlock* stat = parseEx(R"(
        declare extern type Foo with
            prop: number
            function method(self, foo: number): string
        end

        declare extern type Bar extends Foo with
            prop2: string
        end
    )")
                             .root;

    REQUIRE_EQ(stat->body.size, 2);

    AstStatDeclareExternType* declaredExternType = stat->body.data[0]->as<AstStatDeclareExternType>();
    REQUIRE(declaredExternType);
    CHECK(declaredExternType->name == "Foo");
    CHECK(!declaredExternType->superName);

    REQUIRE_EQ(declaredExternType->props.size, 2);

    AstDeclaredExternTypeProperty& prop = declaredExternType->props.data[0];
    CHECK(prop.name == "prop");
    CHECK(prop.nameLocation == Location({2, 12}, {2, 16}));
    CHECK(prop.ty->is<AstTypeReference>());
    CHECK(prop.location == Location({2, 12}, {2, 24}));

    AstDeclaredExternTypeProperty& method = declaredExternType->props.data[1];
    CHECK(method.name == "method");
    CHECK(method.nameLocation == Location({3, 21}, {3, 27}));
    CHECK(method.ty->is<AstTypeFunction>());
    CHECK(method.location == Location({3, 12}, {3, 54}));
    CHECK(method.isMethod);

    AstStatDeclareExternType* subclass = stat->body.data[1]->as<AstStatDeclareExternType>();
    REQUIRE(subclass);
    REQUIRE(subclass->superName);
    CHECK(subclass->name == "Bar");
    CHECK(*subclass->superName == "Foo");

    REQUIRE_EQ(subclass->props.size, 1);
    AstDeclaredExternTypeProperty& prop2 = subclass->props.data[0];
    CHECK(prop2.name == "prop2");
    CHECK(prop2.nameLocation == Location({7, 12}, {7, 17}));
    CHECK(prop2.ty->is<AstTypeReference>());
    CHECK(prop2.location == Location({7, 12}, {7, 25}));
}

TEST_CASE_FIXTURE(Fixture, "parse_extern_type_declarations")
{
    AstStatBlock* stat = parseEx(R"(
        declare extern type Foo with
            prop: number
            function method(self, foo: number): string
        end

        declare extern type Bar extends Foo with
            prop2: string
        end
    )")
                             .root;

    REQUIRE_EQ(stat->body.size, 2);

    AstStatDeclareExternType* declaredExternType = stat->body.data[0]->as<AstStatDeclareExternType>();
    REQUIRE(declaredExternType);
    CHECK(declaredExternType->name == "Foo");
    CHECK(!declaredExternType->superName);

    REQUIRE_EQ(declaredExternType->props.size, 2);

    AstDeclaredExternTypeProperty& prop = declaredExternType->props.data[0];
    CHECK(prop.name == "prop");
    CHECK(prop.nameLocation == Location({2, 12}, {2, 16}));
    CHECK(prop.ty->is<AstTypeReference>());
    CHECK(prop.location == Location({2, 12}, {2, 24}));

    AstDeclaredExternTypeProperty& method = declaredExternType->props.data[1];
    CHECK(method.name == "method");
    CHECK(method.nameLocation == Location({3, 21}, {3, 27}));
    CHECK(method.ty->is<AstTypeFunction>());
    CHECK(method.location == Location({3, 12}, {3, 54}));
    CHECK(method.isMethod);

    AstStatDeclareExternType* subclass = stat->body.data[1]->as<AstStatDeclareExternType>();
    REQUIRE(subclass);
    REQUIRE(subclass->superName);
    CHECK(subclass->name == "Bar");
    CHECK(*subclass->superName == "Foo");

    REQUIRE_EQ(subclass->props.size, 1);
    AstDeclaredExternTypeProperty& prop2 = subclass->props.data[0];
    CHECK(prop2.name == "prop2");
    CHECK(prop2.nameLocation == Location({7, 12}, {7, 17}));
    CHECK(prop2.ty->is<AstTypeReference>());
    CHECK(prop2.location == Location({7, 12}, {7, 25}));
}

TEST_CASE_FIXTURE(Fixture, "parse_extern_type_declarations_missing_with")
{
    // Luwu Declare Statements (rfcs/declare-statements.md) makes `with` optional; this is upstream's rule
    ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, false};

    ParseResult result = tryParse(R"(
        declare extern type Foo
            prop: number
            function method(self, foo: number): string
        end

        declare extern type Bar extends Foo
            prop2: string
        end
    )");

    REQUIRE_EQ(result.errors.size(), 2);
    CHECK("Expected `with` keyword before listing properties of the external type, but got prop instead" == result.errors[0].getMessage());
    CHECK("Expected `with` keyword before listing properties of the external type, but got prop2 instead" == result.errors[1].getMessage());

    AstStatBlock* stat = result.root;

    REQUIRE_EQ(stat->body.size, 2);

    AstStatDeclareExternType* declaredExternType = stat->body.data[0]->as<AstStatDeclareExternType>();
    REQUIRE(declaredExternType);
    CHECK(declaredExternType->name == "Foo");
    CHECK(!declaredExternType->superName);

    REQUIRE_EQ(declaredExternType->props.size, 2);

    AstDeclaredExternTypeProperty& prop = declaredExternType->props.data[0];
    CHECK(prop.name == "prop");
    CHECK(prop.nameLocation == Location({2, 12}, {2, 16}));
    CHECK(prop.ty->is<AstTypeReference>());
    CHECK(prop.location == Location({2, 12}, {2, 24}));

    AstDeclaredExternTypeProperty& method = declaredExternType->props.data[1];
    CHECK(method.name == "method");
    CHECK(method.nameLocation == Location({3, 21}, {3, 27}));
    CHECK(method.ty->is<AstTypeFunction>());
    CHECK(method.location == Location({3, 12}, {3, 54}));
    CHECK(method.isMethod);

    AstStatDeclareExternType* subclass = stat->body.data[1]->as<AstStatDeclareExternType>();
    REQUIRE(subclass);
    REQUIRE(subclass->superName);
    CHECK(subclass->name == "Bar");
    CHECK(*subclass->superName == "Foo");

    REQUIRE_EQ(subclass->props.size, 1);
    AstDeclaredExternTypeProperty& prop2 = subclass->props.data[0];
    CHECK(prop2.name == "prop2");
    CHECK(prop2.nameLocation == Location({7, 12}, {7, 17}));
    CHECK(prop2.ty->is<AstTypeReference>());
    CHECK(prop2.location == Location({7, 12}, {7, 25}));
}

TEST_CASE_FIXTURE(Fixture, "parse_extern_type_declarations")
{
    AstStatBlock* stat = parseEx(R"(
        declare extern type Foo with
            prop: number
            function method(self, foo: number): string
        end

        declare extern type Bar extends Foo with
            prop2: string
        end
    )")
                             .root;

    REQUIRE_EQ(stat->body.size, 2);

    AstStatDeclareExternType* declaredExternType = stat->body.data[0]->as<AstStatDeclareExternType>();
    REQUIRE(declaredExternType);
    CHECK(declaredExternType->name == "Foo");
    CHECK(!declaredExternType->superName);

    REQUIRE_EQ(declaredExternType->props.size, 2);

    AstDeclaredExternTypeProperty& prop = declaredExternType->props.data[0];
    CHECK(prop.name == "prop");
    CHECK(prop.nameLocation == Location({2, 12}, {2, 16}));
    CHECK(prop.ty->is<AstTypeReference>());
    CHECK(prop.location == Location({2, 12}, {2, 24}));

    AstDeclaredExternTypeProperty& method = declaredExternType->props.data[1];
    CHECK(method.name == "method");
    CHECK(method.nameLocation == Location({3, 21}, {3, 27}));
    CHECK(method.ty->is<AstTypeFunction>());
    CHECK(method.location == Location({3, 12}, {3, 54}));
    CHECK(method.isMethod);

    AstStatDeclareExternType* subclass = stat->body.data[1]->as<AstStatDeclareExternType>();
    REQUIRE(subclass);
    REQUIRE(subclass->superName);
    CHECK(subclass->name == "Bar");
    CHECK(*subclass->superName == "Foo");

    REQUIRE_EQ(subclass->props.size, 1);
    AstDeclaredExternTypeProperty& prop2 = subclass->props.data[0];
    CHECK(prop2.name == "prop2");
    CHECK(prop2.nameLocation == Location({7, 12}, {7, 17}));
    CHECK(prop2.ty->is<AstTypeReference>());
    CHECK(prop2.location == Location({7, 12}, {7, 25}));
}

TEST_CASE_FIXTURE(Fixture, "parse_extern_type_declarations_missing_with")
{
    // Luwu Declare Statements (rfcs/declare-statements.md) makes `with` optional; this is upstream's rule
    ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, false};

    ParseResult result = tryParse(R"(
        declare extern type Foo
            prop: number
            function method(self, foo: number): string
        end

        declare extern type Bar extends Foo
            prop2: string
        end
    )");

    REQUIRE_EQ(result.errors.size(), 2);
    CHECK("Expected `with` keyword before listing properties of the external type, but got prop instead" == result.errors[0].getMessage());
    CHECK("Expected `with` keyword before listing properties of the external type, but got prop2 instead" == result.errors[1].getMessage());

    AstStatBlock* stat = result.root;

    REQUIRE_EQ(stat->body.size, 2);

    AstStatDeclareExternType* declaredExternType = stat->body.data[0]->as<AstStatDeclareExternType>();
    REQUIRE(declaredExternType);
    CHECK(declaredExternType->name == "Foo");
    CHECK(!declaredExternType->superName);

    REQUIRE_EQ(declaredExternType->props.size, 2);

    AstDeclaredExternTypeProperty& prop = declaredExternType->props.data[0];
    CHECK(prop.name == "prop");
    CHECK(prop.nameLocation == Location({2, 12}, {2, 16}));
    CHECK(prop.ty->is<AstTypeReference>());
    CHECK(prop.location == Location({2, 12}, {2, 24}));

    AstDeclaredExternTypeProperty& method = declaredExternType->props.data[1];
    CHECK(method.name == "method");
    CHECK(method.nameLocation == Location({3, 21}, {3, 27}));
    CHECK(method.ty->is<AstTypeFunction>());
    CHECK(method.location == Location({3, 12}, {3, 54}));
    CHECK(method.isMethod);

    AstStatDeclareExternType* subclass = stat->body.data[1]->as<AstStatDeclareExternType>();
    REQUIRE(subclass);
    REQUIRE(subclass->superName);
    CHECK(subclass->name == "Bar");
    CHECK(*subclass->superName == "Foo");

    REQUIRE_EQ(subclass->props.size, 1);
    AstDeclaredExternTypeProperty& prop2 = subclass->props.data[0];
    CHECK(prop2.name == "prop2");
    CHECK(prop2.nameLocation == Location({7, 12}, {7, 17}));
    CHECK(prop2.ty->is<AstTypeReference>());
    CHECK(prop2.location == Location({7, 12}, {7, 25}));
}

TEST_CASE_FIXTURE(Fixture, "deprecated_declare_class_syntax_is_rejected")
{
    // Luwu Declare Statements (rfcs/declare-statements.md) reads `declare class Foo` as a declared class missing `type`
    ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, false};

    const char* source = R"(
        declare class Foo
            prop: number
        end
        )";

    // Luwu: upstream reports "Expected ':' when parsing global variable declaration, got 'Foo'" here. Luwu names the fix.
    ParseResult result = tryParse(source);
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.errors[0].getMessage(), "In Luwu, 'declare class' does not declare an extern type; write 'declare extern type' instead");
    REQUIRE_EQ(result.root->body.size, 1);
    AstStatDeclareExternType* declaration = result.root->body.data[0]->as<AstStatDeclareExternType>();
    REQUIRE(declaration);
    CHECK_EQ(declaration->props.size, 1);
}

TEST_CASE_FIXTURE(Fixture, "class_method_properties")
{
    const ParseResult p1 = matchParseError(
        R"(
        declare extern type Foo with
            -- method's first parameter must be 'self'
            function method(foo: number)
            function method2(self)
        end
        )",
        "'self' must be present as the unannotated first parameter"
    );

    REQUIRE_EQ(1, p1.root->body.size);

    AstStatDeclareExternType* klass = p1.root->body.data[0]->as<AstStatDeclareExternType>();
    REQUIRE(klass != nullptr);

    CHECK_EQ(2, klass->props.size);

    const ParseResult p2 = matchParseError(
        R"(
        declare extern type Foo with
            function method(self, foo)
            function method2()
        end
        )",
        "All declaration parameters aside from 'self' must be annotated"
    );

    REQUIRE_EQ(1, p2.root->body.size);

    AstStatDeclareExternType* klass2 = p2.root->body.data[0]->as<AstStatDeclareExternType>();
    REQUIRE(klass2 != nullptr);

    CHECK_EQ(2, klass2->props.size);
}

TEST_CASE_FIXTURE(Fixture, "class_indexer")
{
    AstStatBlock* stat = parseEx(R"(
        declare extern type Foo with
            prop: boolean
            [string]: number
        end
    )")
                             .root;

    REQUIRE_EQ(stat->body.size, 1);

    AstStatDeclareExternType* declaredExternType = stat->body.data[0]->as<AstStatDeclareExternType>();
    REQUIRE(declaredExternType);
    REQUIRE(declaredExternType->indexer);
    REQUIRE(declaredExternType->indexer->indexType->is<AstTypeReference>());
    CHECK(declaredExternType->indexer->indexType->as<AstTypeReference>()->name == "string");
    REQUIRE(declaredExternType->indexer->resultType->is<AstTypeReference>());
    CHECK(declaredExternType->indexer->resultType->as<AstTypeReference>()->name == "number");

    const ParseResult p1 = matchParseError(
        R"(
        declare extern type Foo with
            [string]: number
            -- can only have one indexer
            [number]: number
        end
        )",
        "Cannot have more than one indexer on an extern type"
    );

    REQUIRE_EQ(1, p1.root->body.size);

    AstStatDeclareExternType* klass = p1.root->body.data[0]->as<AstStatDeclareExternType>();
    REQUIRE(klass != nullptr);
    CHECK(klass->indexer);
}

TEST_CASE_FIXTURE(Fixture, "parse_variadics")
{
    AstStatBlock* stat = parseEx(R"(
        function foo(bar, ...: number): ...string
        end

        type Foo = (string, number, ...number) -> ...boolean
        type Bar = () -> (number, ...boolean)
    )")
                             .root;

    REQUIRE(stat);
    REQUIRE_EQ(stat->body.size, 3);

    AstStatFunction* fn = stat->body.data[0]->as<AstStatFunction>();
    REQUIRE(fn);
    CHECK(fn->func->vararg);
    CHECK(fn->func->varargAnnotation);

    AstStatTypeAlias* foo = stat->body.data[1]->as<AstStatTypeAlias>();
    REQUIRE(foo);
    AstTypeFunction* fnFoo = foo->type->as<AstTypeFunction>();
    REQUIRE(fnFoo);
    CHECK_EQ(fnFoo->argTypes.types.size, 2);
    CHECK(fnFoo->argTypes.tailType);
    CHECK(fnFoo->returnTypes->is<AstTypePackVariadic>());

    AstStatTypeAlias* bar = stat->body.data[2]->as<AstStatTypeAlias>();
    REQUIRE(bar);
    AstTypeFunction* fnBar = bar->type->as<AstTypeFunction>();
    REQUIRE(fnBar);
    CHECK_EQ(fnBar->argTypes.types.size, 0);
    CHECK(!fnBar->argTypes.tailType);
    auto returnTypePack = fnBar->returnTypes->as<AstTypePackExplicit>();
    REQUIRE(returnTypePack);
    CHECK_EQ(returnTypePack->typeList.types.size, 1);
    CHECK(returnTypePack->typeList.tailType);
}

TEST_CASE_FIXTURE(Fixture, "variadics_must_be_last")
{
    matchParseError("function foo(): (...number, string) end", "Expected ')' (to close '(' at column 17), got ','");
    matchParseError("type Foo = (...number, string) -> (...string, number)", "Expected ')' (to close '(' at column 12), got ','");
}

TEST_CASE_FIXTURE(Fixture, "variadic_definition_parsing")
{
    AstStatBlock* stat = parseEx(R"(
        declare function foo(...: string): ...string
        declare extern type Foo with
            function a(self, ...: string): ...string
        end
    )")
                             .root;

    REQUIRE(stat != nullptr);

    {
        // Luwu Declare Statements (rfcs/declare-statements.md) lets a declared value leave its types out
        ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, false};
        matchParseError("declare function foo(...)", "All declaration parameters must be annotated");
    }
    matchParseError("declare extern type Foo with function a(self, ...) end", "All declaration parameters aside from 'self' must be annotated");
}

TEST_CASE_FIXTURE(Fixture, "extern_type_generic_methods_are_gated")
{
    ScopedFastFlag sff{FFlag::LuwuExternTypeGenericMethods, false};

    matchParseError(
        R"(
        declare extern type Cat with
            function meow<T>(self): T
        end
        )",
        "Expected '(' when parsing function parameter list start, got '<'"
    );
}

TEST_CASE_FIXTURE(Fixture, "extern_type_generic_methods")
{
    ScopedFastFlag sff{FFlag::LuwuExternTypeGenericMethods, true};

    AstStatBlock* stat = parseEx(R"(
        declare extern type Cat with
            function meow<T>(self): T
            function purr(self): number
        end
    )")
                             .root;

    REQUIRE(stat != nullptr);
    REQUIRE_EQ(1, stat->body.size);

    AstStatDeclareExternType* cat = stat->body.data[0]->as<AstStatDeclareExternType>();
    REQUIRE(cat != nullptr);
    CHECK(cat->luwuOnly);
    REQUIRE_EQ(2, cat->props.size);

    AstTypeFunction* meow = cat->props.data[0].ty->as<AstTypeFunction>();
    REQUIRE(meow != nullptr);
    REQUIRE_EQ(1, meow->generics.size);
    CHECK_EQ(meow->generics.data[0]->name, "T");
    CHECK_EQ(0, meow->genericPacks.size);

    // Non-generic methods are unaffected by the flag.
    AstTypeFunction* purr = cat->props.data[1].ty->as<AstTypeFunction>();
    REQUIRE(purr != nullptr);
    CHECK_EQ(0, purr->generics.size);
}

TEST_CASE_FIXTURE(Fixture, "extern_type_generic_method_packs")
{
    ScopedFastFlag sff{FFlag::LuwuExternTypeGenericMethods, true};

    AstStatBlock* stat = parseEx(R"(
        declare extern type Cat with
            function meow<T...>(self, ...: T...): (T...)
        end
    )")
                             .root;

    REQUIRE(stat != nullptr);
    REQUIRE_EQ(1, stat->body.size);

    AstStatDeclareExternType* cat = stat->body.data[0]->as<AstStatDeclareExternType>();
    REQUIRE(cat != nullptr);
    REQUIRE_EQ(1, cat->props.size);

    AstTypeFunction* meow = cat->props.data[0].ty->as<AstTypeFunction>();
    REQUIRE(meow != nullptr);
    CHECK_EQ(0, meow->generics.size);
    REQUIRE_EQ(1, meow->genericPacks.size);
    CHECK_EQ(meow->genericPacks.data[0]->name, "T");
}

TEST_CASE_FIXTURE(Fixture, "extern_type_generic_methods_support_multiple_params")
{
    ScopedFastFlag sff{FFlag::LuwuExternTypeGenericMethods, true};

    AstStatBlock* stat = parseEx(R"(
        declare extern type Cat with
            function meow<T, U>(self, whatever: U): T
        end
    )")
                             .root;

    REQUIRE(stat != nullptr);
    REQUIRE_EQ(1, stat->body.size);

    AstStatDeclareExternType* cat = stat->body.data[0]->as<AstStatDeclareExternType>();
    REQUIRE(cat != nullptr);
    REQUIRE_EQ(1, cat->props.size);

    AstTypeFunction* meow = cat->props.data[0].ty->as<AstTypeFunction>();
    REQUIRE(meow != nullptr);
    REQUIRE_EQ(2, meow->generics.size);
    CHECK_EQ(meow->generics.data[0]->name, "T");
    CHECK_EQ(meow->generics.data[1]->name, "U");
}

TEST_CASE_FIXTURE(Fixture, "extern_type_generic_property_syntax_workaround_is_unaffected_by_the_flag")
{
    // Properties declared with `name: <T>(...) -> ...` syntax (rather than the `function name<T>(...)` sugar)
    // go through the general-purpose parseType() -> parseFunctionType() path, which has always supported
    // its own generics. This is the workaround referenced in issue #8 for getting generic methods on extern
    // types prior to LuwuExternTypeGenericMethods; it works today regardless of the flag, and continues to
    // work once class-level generics land, since it's parsed independently of `function`-sugared methods.
    AstStatBlock* stat = parseEx(R"(
        declare extern type Cat with
            meow: <T>(self: Cat, whatever: T) -> T
        end
    )")
                             .root;

    REQUIRE(stat != nullptr);
    REQUIRE_EQ(1, stat->body.size);

    AstStatDeclareExternType* cat = stat->body.data[0]->as<AstStatDeclareExternType>();
    REQUIRE(cat != nullptr);
    REQUIRE_EQ(1, cat->props.size);

    // Property-syntax members are not implicitly treated as methods: no 'self' is injected,
    // so the annotation must (and does, above) spell it out explicitly.
    CHECK(!cat->props.data[0].isMethod);

    // and a generic function type as a property is upstream Luau syntax
    CHECK(!cat->luwuOnly);

    AstTypeFunction* meow = cat->props.data[0].ty->as<AstTypeFunction>();
    REQUIRE(meow != nullptr);
    REQUIRE_EQ(1, meow->generics.size);
    CHECK_EQ(meow->generics.data[0]->name, "T");
}

TEST_CASE_FIXTURE(Fixture, "extern_type_generics_are_gated")
{
    ScopedFastFlag sff{FFlag::LuwuGenericNominals, false};

    const char* source = R"(
        declare extern type Box<T> with
            value: T
        end
        )";

    {
        ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, false};
        matchParseError(source, "Expected `with` keyword before listing properties of the external type, but got (null) instead");
    }

    {
        // Luwu Declare Statements (rfcs/declare-statements.md) makes `with` optional, so the `<` is read as the body
        ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, true};
        matchParseError(source, "Expected identifier when parsing property name, got '<'");
    }
}

TEST_CASE_FIXTURE(Fixture, "extern_type_generics")
{
    ScopedFastFlag sff{FFlag::LuwuGenericNominals, true};

    AstStatBlock* stat = parseEx(R"(
        declare extern type Box<T> with
            value: T
        end
    )")
                             .root;

    REQUIRE(stat != nullptr);
    REQUIRE_EQ(1, stat->body.size);

    AstStatDeclareExternType* box = stat->body.data[0]->as<AstStatDeclareExternType>();
    REQUIRE(box != nullptr);
    CHECK(box->luwuOnly);
    REQUIRE_EQ(1, box->generics.size);
    CHECK_EQ(box->generics.data[0]->name, "T");
    CHECK_EQ(0, box->genericPacks.size);
}

TEST_CASE_FIXTURE(Fixture, "extern_type_generics_support_defaults")
{
    ScopedFastFlag sff{FFlag::LuwuGenericNominals, true};

    AstStatBlock* stat = parseEx(R"(
        declare extern type Pair<A, B = A, Rest... = ...number> with
            first: A
            second: B
        end
    )")
                             .root;

    REQUIRE(stat != nullptr);
    REQUIRE_EQ(1, stat->body.size);

    AstStatDeclareExternType* pair = stat->body.data[0]->as<AstStatDeclareExternType>();
    REQUIRE(pair != nullptr);
    REQUIRE_EQ(2, pair->generics.size);
    CHECK_EQ(pair->generics.data[0]->name, "A");
    CHECK(pair->generics.data[0]->defaultValue == nullptr);
    CHECK_EQ(pair->generics.data[1]->name, "B");
    REQUIRE(pair->generics.data[1]->defaultValue != nullptr);
    REQUIRE_EQ(1, pair->genericPacks.size);
    CHECK_EQ(pair->genericPacks.data[0]->name, "Rest");
    CHECK(pair->genericPacks.data[0]->defaultValue != nullptr);
}

TEST_CASE_FIXTURE(Fixture, "extern_type_generic_default_must_come_last")
{
    ScopedFastFlag sff{FFlag::LuwuGenericNominals, true};

    matchParseError(
        R"(
        declare extern type Pair<A = string, B> with
            first: A
        end
        )",
        "Expected default type after type name"
    );
}

TEST_CASE_FIXTURE(Fixture, "extern_type_generics_support_multiple_params_and_packs")
{
    ScopedFastFlag sff{FFlag::LuwuGenericNominals, true};

    AstStatBlock* stat = parseEx(R"(
        declare extern type Result<T, E, Rest...> with
            value: T
        end
    )")
                             .root;

    REQUIRE(stat != nullptr);
    REQUIRE_EQ(1, stat->body.size);

    AstStatDeclareExternType* result = stat->body.data[0]->as<AstStatDeclareExternType>();
    REQUIRE(result != nullptr);
    REQUIRE_EQ(2, result->generics.size);
    CHECK_EQ(result->generics.data[0]->name, "T");
    CHECK_EQ(result->generics.data[1]->name, "E");
    REQUIRE_EQ(1, result->genericPacks.size);
    CHECK_EQ(result->genericPacks.data[0]->name, "Rest");
}

TEST_CASE_FIXTURE(Fixture, "extern_type_and_method_generics_together")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuExternTypeGenericMethods, true},
    };

    AstStatBlock* stat = parseEx(R"(
        declare extern type Box<T> with
            value: T
            function map<U>(self, f: (T) -> U): Box<U>
        end
    )")
                             .root;

    REQUIRE(stat != nullptr);
    REQUIRE_EQ(1, stat->body.size);

    AstStatDeclareExternType* box = stat->body.data[0]->as<AstStatDeclareExternType>();
    REQUIRE(box != nullptr);
    REQUIRE_EQ(1, box->generics.size);
    CHECK_EQ(box->generics.data[0]->name, "T");
    REQUIRE_EQ(2, box->props.size);

    AstTypeFunction* map = box->props.data[1].ty->as<AstTypeFunction>();
    REQUIRE(map != nullptr);
    REQUIRE_EQ(1, map->generics.size);
    CHECK_EQ(map->generics.data[0]->name, "U");
}

TEST_CASE_FIXTURE(Fixture, "missing_declaration_prop")
{
    matchParseError(
        R"(
        declare extern type Foo with
            a: number,
        end
    )",
        "Expected identifier when parsing property name, got ','"
    );
}

TEST_CASE_FIXTURE(Fixture, "generic_pack_parsing")
{
    ParseResult result = parseEx(R"(
        function f<a...>(...: a...)
        end

        type A = (a...) -> b...
    )");

    AstStatBlock* stat = result.root;
    REQUIRE(stat != nullptr);

    AstStatFunction* fn = stat->body.data[0]->as<AstStatFunction>();
    REQUIRE(fn != nullptr);
    REQUIRE(fn->func->varargAnnotation != nullptr);

    AstTypePackGeneric* annot = fn->func->varargAnnotation->as<AstTypePackGeneric>();
    REQUIRE(annot != nullptr);
    CHECK(annot->genericName == "a");

    AstStatTypeAlias* alias = stat->body.data[1]->as<AstStatTypeAlias>();
    REQUIRE(alias != nullptr);
    AstTypeFunction* fnTy = alias->type->as<AstTypeFunction>();
    REQUIRE(fnTy != nullptr);

    AstTypePackGeneric* argAnnot = fnTy->argTypes.tailType->as<AstTypePackGeneric>();
    REQUIRE(argAnnot != nullptr);
    CHECK(argAnnot->genericName == "a");

    AstTypePackGeneric* retAnnot = fnTy->returnTypes->as<AstTypePackGeneric>();
    REQUIRE(retAnnot != nullptr);
    CHECK(retAnnot->genericName == "b");
}

TEST_CASE_FIXTURE(Fixture, "generic_function_declaration_parsing")
{
    ParseResult result = parseEx(R"(
        declare function f<a, b, c...>()
    )");

    AstStatBlock* stat = result.root;
    REQUIRE(stat != nullptr);

    AstStatDeclareFunction* decl = stat->body.data[0]->as<AstStatDeclareFunction>();
    REQUIRE(decl != nullptr);
    REQUIRE_EQ(decl->generics.size, 2);
    REQUIRE_EQ(decl->genericPacks.size, 1);
}

TEST_CASE_FIXTURE(Fixture, "function_type_named_arguments")
{
    {
        ParseResult result = parseEx("type MyFunc = (a: number, b: string, c: number) -> string");

        AstStatBlock* stat = result.root;
        REQUIRE(stat != nullptr);

        AstStatTypeAlias* decl = stat->body.data[0]->as<AstStatTypeAlias>();
        REQUIRE(decl != nullptr);
        AstTypeFunction* func = decl->type->as<AstTypeFunction>();
        REQUIRE(func != nullptr);
        REQUIRE_EQ(func->argTypes.types.size, 3);
        REQUIRE_EQ(func->argNames.size, 3);
        REQUIRE(func->argNames.data[2]);
        CHECK_EQ(func->argNames.data[2]->first, "c");
    }

    {
        ParseResult result = parseEx("type MyFunc = (a: number, string, c: number) -> string");

        AstStatBlock* stat = result.root;
        REQUIRE(stat != nullptr);

        AstStatTypeAlias* decl = stat->body.data[0]->as<AstStatTypeAlias>();
        REQUIRE(decl != nullptr);
        AstTypeFunction* func = decl->type->as<AstTypeFunction>();
        REQUIRE(func != nullptr);
        REQUIRE_EQ(func->argTypes.types.size, 3);
        REQUIRE_EQ(func->argNames.size, 3);
        REQUIRE(!func->argNames.data[1]);
        REQUIRE(func->argNames.data[2]);
        CHECK_EQ(func->argNames.data[2]->first, "c");
    }

    {
        ParseResult result = parseEx("type MyFunc = (a: number, string, number) -> string");

        AstStatBlock* stat = result.root;
        REQUIRE(stat != nullptr);

        AstStatTypeAlias* decl = stat->body.data[0]->as<AstStatTypeAlias>();
        REQUIRE(decl != nullptr);
        AstTypeFunction* func = decl->type->as<AstTypeFunction>();
        REQUIRE(func != nullptr);
        REQUIRE_EQ(func->argTypes.types.size, 3);
        REQUIRE_EQ(func->argNames.size, 3);
        REQUIRE(!func->argNames.data[1]);
        REQUIRE(!func->argNames.data[2]);
    }

    {
        ParseResult result = parseEx("type MyFunc = (a: number, b: string, c: number) -> (d: number, e: string, f: number) -> string");

        AstStatBlock* stat = result.root;
        REQUIRE(stat != nullptr);

        AstStatTypeAlias* decl = stat->body.data[0]->as<AstStatTypeAlias>();
        REQUIRE(decl != nullptr);
        AstTypeFunction* func = decl->type->as<AstTypeFunction>();
        REQUIRE(func != nullptr);
        REQUIRE_EQ(func->argTypes.types.size, 3);
        REQUIRE_EQ(func->argNames.size, 3);
        REQUIRE(func->argNames.data[2]);
        CHECK_EQ(func->argNames.data[2]->first, "c");
        AstTypeFunction* funcRet = func->returnTypes->as<AstTypePackExplicit>()->typeList.types.data[0]->as<AstTypeFunction>();
        REQUIRE(funcRet != nullptr);
        REQUIRE_EQ(funcRet->argTypes.types.size, 3);
        REQUIRE_EQ(funcRet->argNames.size, 3);
        REQUIRE(func->argNames.data[2]);
        CHECK_EQ(funcRet->argNames.data[2]->first, "f");
    }

    matchParseError(
        "type MyFunc = (a: number, b: string, c: number) -> (d: number, e: string, f: number)", "Expected '->' when parsing function type, got <eof>"
    );

    matchParseError("type MyFunc = (number) -> (d: number) <a, b, c> -> number", "Expected '->' when parsing function type, got '<'");
}

TEST_CASE_FIXTURE(Fixture, "function_type_matching_parenthesis")
{
    matchParseError("local a: <T>(number -> string", "Expected ')' (to close '(' at column 13), got '->'");
}

TEST_CASE_FIXTURE(Fixture, "parse_type_alias_default_type")
{
    AstStat* stat = parse(R"(
type A<T = string> = {}
type B<T... = ...number> = {}
type C<T..., U... = T...> = {}
type D<T..., U... = ()> = {}
type E<T... = (), U... = ()> = {}
type F<T... = (string), U... = ()> = (T...) -> U...
type G<T... = ...number, U... = (string, number, boolean)> = (U...) -> T...
    )");

    REQUIRE(stat != nullptr);
}

TEST_CASE_FIXTURE(Fixture, "parse_type_alias_default_type_errors")
{
    matchParseError("type Y<T = number, U> = {}", "Expected default type after type name", Location{{0, 20}, {0, 21}});
    matchParseError("type Y<T... = ...number, U...> = {}", "Expected default type pack after type pack name", Location{{0, 29}, {0, 30}});
    matchParseError("type Y<T... = (string) -> number> = {}", "Expected type pack after '=', got type", Location{{0, 14}, {0, 32}});
}

TEST_CASE_FIXTURE(Fixture, "parse_type_pack_errors")
{
    matchParseError(
        "type Y<T...> = {a: T..., b: number}",
        "Unexpected '...' after type name; type pack is not allowed in this context",
        Location{{0, 20}, {0, 23}}
    );
    matchParseError("type Y<T...> = {a: (number | string)...", "Unexpected '...' after type annotation", Location{{0, 36}, {0, 39}});
}

TEST_CASE_FIXTURE(Fixture, "parse_if_else_expression")
{
    {
        AstStat* stat = parse("return if true then 1 else 2");

        REQUIRE(stat != nullptr);
        AstStatReturn* str = stat->as<AstStatBlock>()->body.data[0]->as<AstStatReturn>();
        REQUIRE(str != nullptr);
        CHECK(str->list.size == 1);
        auto* ifElseExpr = str->list.data[0]->as<AstExprIfElse>();
        REQUIRE(ifElseExpr != nullptr);
    }

    {
        AstStat* stat = parse("return if true then 1 elseif true then 2 else 3");

        REQUIRE(stat != nullptr);
        AstStatReturn* str = stat->as<AstStatBlock>()->body.data[0]->as<AstStatReturn>();
        REQUIRE(str != nullptr);
        CHECK(str->list.size == 1);
        auto* ifElseExpr1 = str->list.data[0]->as<AstExprIfElse>();
        REQUIRE(ifElseExpr1 != nullptr);
        auto* ifElseExpr2 = ifElseExpr1->falseExpr->as<AstExprIfElse>();
        REQUIRE(ifElseExpr2 != nullptr);
    }

    // Use "else if" as opposed to elseif
    {
        AstStat* stat = parse("return if true then 1 else if true then 2 else 3");

        REQUIRE(stat != nullptr);
        AstStatReturn* str = stat->as<AstStatBlock>()->body.data[0]->as<AstStatReturn>();
        REQUIRE(str != nullptr);
        CHECK(str->list.size == 1);
        auto* ifElseExpr1 = str->list.data[0]->as<AstExprIfElse>();
        REQUIRE(ifElseExpr1 != nullptr);
        auto* ifElseExpr2 = ifElseExpr1->falseExpr->as<AstExprIfElse>();
        REQUIRE(ifElseExpr2 != nullptr);
    }

    // Use an if-else expression as the conditional expression of an if-else expression
    {
        AstStat* stat = parse("return if if true then false else true then 1 else 2");

        REQUIRE(stat != nullptr);
        AstStatReturn* str = stat->as<AstStatBlock>()->body.data[0]->as<AstStatReturn>();
        REQUIRE(str != nullptr);
        CHECK(str->list.size == 1);
        auto* ifElseExpr = str->list.data[0]->as<AstExprIfElse>();
        REQUIRE(ifElseExpr != nullptr);
        auto* nestedIfElseExpr = ifElseExpr->condition->as<AstExprIfElse>();
        REQUIRE(nestedIfElseExpr != nullptr);
    }
}

TEST_CASE_FIXTURE(Fixture, "parse_type_pack_type_parameters")
{
    AstStat* stat = parse(R"(
type Packed<T...> = () -> T...

type A<X...> = Packed<X...>
type B<X...> = Packed<...number>
type C<X...> = Packed<(number, X...)>
    )");
    REQUIRE(stat != nullptr);
}

TEST_CASE_FIXTURE(Fixture, "invalid_type_forms")
{
    matchParseError("type A = (b: number)", "Expected '->' when parsing function type, got <eof>");
    matchParseError("type P<T...> = () -> T... type B = P<(x: number, y: string)>", "Expected '->' when parsing function type, got '>'");
    matchParseError("type F<T... = (a: string)> = (T...) -> ()", "Expected '->' when parsing function type, got '>'");
}

TEST_CASE_FIXTURE(Fixture, "parse_user_defined_type_functions")
{
    AstStat* stat = parse(R"(
        type function foo()
            return types.number
        end

        export type function bar()
            return types.string
        end
    )");

    REQUIRE(stat != nullptr);
    AstStatTypeFunction* f = stat->as<AstStatBlock>()->body.data[0]->as<AstStatTypeFunction>();
    REQUIRE(f != nullptr);
    REQUIRE(f->name == "foo");
}

TEST_CASE_FIXTURE(Fixture, "parse_nested_type_function")
{
    AstStat* stat = parse(R"(
        local v1 = 1
        type function foo()
            local v2 = 2
            local function bar()
                v2 += 1
                type function inner() end
                v2 += 2
            end
            local function bar2()
                v2 += 3
            end
        end
        local function bar() v1 += 1 end
    )");

    REQUIRE(stat != nullptr);
}

TEST_CASE_FIXTURE(Fixture, "invalid_user_defined_type_functions")
{
    matchParseError("local foo = 1; type function bar() print(foo) end", "Type function cannot reference outer local 'foo'");
    matchParseError("type function foo() local v1 = 1; type function bar() print(v1) end end", "Type function cannot reference outer local 'v1'");
}

TEST_CASE_FIXTURE(Fixture, "leading_union_intersection_with_single_type_preserves_the_union_intersection_ast_node")
{
    AstStatBlock* block = parse(R"(
        type Foo = | string
        type Bar = & number
    )");

    REQUIRE_EQ(2, block->body.size);

    const auto alias1 = block->body.data[0]->as<AstStatTypeAlias>();
    REQUIRE(alias1);

    const auto unionType = alias1->type->as<AstTypeUnion>();
    REQUIRE(unionType);
    CHECK_EQ(1, unionType->types.size);

    const auto alias2 = block->body.data[1]->as<AstStatTypeAlias>();
    REQUIRE(alias2);

    const auto intersectionType = alias2->type->as<AstTypeIntersection>();
    REQUIRE(intersectionType);
    CHECK_EQ(1, intersectionType->types.size);
}

TEST_CASE_FIXTURE(Fixture, "parse_simple_ast_type_group")
{
    AstStatBlock* stat = parse(R"(
        type Foo = (string)
    )");
    REQUIRE(stat);
    REQUIRE_EQ(1, stat->body.size);

    auto alias1 = stat->body.data[0]->as<AstStatTypeAlias>();
    REQUIRE(alias1);

    auto group1 = alias1->type->as<AstTypeGroup>();
    REQUIRE(group1);
    CHECK(group1->type->is<AstTypeReference>());
}

TEST_CASE_FIXTURE(Fixture, "parse_nested_ast_type_group")
{
    AstStatBlock* stat = parse(R"(
        type Foo = ((string))
    )");
    REQUIRE(stat);
    REQUIRE_EQ(1, stat->body.size);

    auto alias1 = stat->body.data[0]->as<AstStatTypeAlias>();
    REQUIRE(alias1);

    auto group1 = alias1->type->as<AstTypeGroup>();
    REQUIRE(group1);

    auto group2 = group1->type->as<AstTypeGroup>();
    REQUIRE(group2);
    CHECK(group2->type->is<AstTypeReference>());
}

TEST_CASE_FIXTURE(Fixture, "parse_return_type_ast_type_group")
{
    AstStatBlock* stat = parse(R"(
        type Foo = () -> (string)
    )");
    REQUIRE(stat);
    REQUIRE_EQ(1, stat->body.size);

    auto alias1 = stat->body.data[0]->as<AstStatTypeAlias>();
    REQUIRE(alias1);

    auto funcType = alias1->type->as<AstTypeFunction>();
    REQUIRE(funcType);

    auto returnTypePack = funcType->returnTypes->as<AstTypePackExplicit>();
    REQUIRE(returnTypePack);
    REQUIRE_EQ(1, returnTypePack->typeList.types.size);
    REQUIRE(!returnTypePack->typeList.tailType);
    CHECK(returnTypePack->typeList.types.data[0]->is<AstTypeGroup>());
}

TEST_CASE_FIXTURE(Fixture, "inner_and_outer_scope_of_functions_have_correct_end_position")
{

    AstStatBlock* stat = parse(R"(
        local function foo()
            local x = 1
        end
    )");
    REQUIRE(stat);
    REQUIRE_EQ(1, stat->body.size);

    auto func = stat->body.data[0]->as<AstStatLocalFunction>();
    REQUIRE(func);
    CHECK_EQ(func->func->body->location, Location{{1, 28}, {3, 8}});
    CHECK_EQ(func->location, Location{{1, 8}, {3, 11}});
}

TEST_CASE_FIXTURE(Fixture, "do_block_end_location_is_after_end_token")
{
    AstStatBlock* stat = parse(R"(
        do
            local x = 1
        end
    )");
    REQUIRE(stat);
    REQUIRE_EQ(1, stat->body.size);

    auto block = stat->body.data[0]->as<AstStatBlock>();
    REQUIRE(block);
    CHECK_EQ(block->location, Location{{1, 8}, {3, 11}});
}

TEST_CASE_FIXTURE(Fixture, "function_start_locations_are_before_attributes")
{
    AstStatBlock* stat = parse(R"(
        @native
        function globalFunction()
        end

        @native
        local function localFunction()
        end

        local _ = @native function()
        end
    )");
    REQUIRE(stat);
    REQUIRE_EQ(3, stat->body.size);

    auto globalFunction = stat->body.data[0]->as<AstStatFunction>();
    REQUIRE(globalFunction);
    CHECK_EQ(globalFunction->location, Location({1, 8}, {3, 11}));

    auto localFunction = stat->body.data[1]->as<AstStatLocalFunction>();
    REQUIRE(localFunction);
    CHECK_EQ(localFunction->location, Location({5, 8}, {7, 11}));

    auto localVariable = stat->body.data[2]->as<AstStatLocal>();
    REQUIRE(localVariable);
    REQUIRE_EQ(localVariable->values.size, 1);
    auto anonymousFunction = localVariable->values.data[0]->as<AstExprFunction>();
    CHECK_EQ(anonymousFunction->location, Location({9, 18}, {10, 11}));
}

TEST_CASE_FIXTURE(Fixture, "for_loop_with_single_var_has_comma_positions_of_size_zero")
{
    ParseOptions parseOptions;
    parseOptions.storeCstData = true;

    ParseResult result = parseEx(
        R"(
        for value in tbl do
        end
    )",
        parseOptions
    );
    REQUIRE(result.root);
    REQUIRE_EQ(1, result.root->body.size);

    auto forLoop = result.root->body.data[0]->as<AstStatForIn>();
    auto baseCstNode = result.cstNodeMap.find(forLoop);
    REQUIRE(baseCstNode);

    auto cstNode = (*baseCstNode)->as<CstStatForIn>();
    CHECK_EQ(cstNode->varsCommaPositions.size, 0);
}

TEST_CASE_FIXTURE(Fixture, "explicit_type_instantiation_expression_call")
{
    std::string source = "local x = f<<T, U>>()";

    ParseResult result = parseEx(source);
    REQUIRE(result.root);

    AstStatLocal* local = result.root->body.data[0]->as<AstStatLocal>();
    REQUIRE(local != nullptr);

    REQUIRE_EQ(1, local->vars.size);

    AstExpr* expr = local->values.data[0];
    REQUIRE(expr != nullptr);

    AstExprCall* call = expr->as<AstExprCall>();
    REQUIRE(call != nullptr);

    AstExprInstantiate* explicitTypeInstantiation = call->func->as<AstExprInstantiate>();
    REQUIRE(explicitTypeInstantiation != nullptr);

    REQUIRE_EQ(stringAtLocation(source, explicitTypeInstantiation->location), "f<<T, U>>");
}

TEST_CASE_FIXTURE(Fixture, "explicit_type_instantiation_expression")
{
    AstStat* stat = parse("local x = f<<T, U>>");
    REQUIRE(stat != nullptr);
}

TEST_CASE_FIXTURE(Fixture, "explicit_type_instantiation_statement")
{
    AstStat* stat = parse("f<<T, U>>()");
    REQUIRE(stat != nullptr);
}

TEST_CASE_FIXTURE(Fixture, "explicit_type_instantiation_indexing")
{
    AstStat* stat = parse(R"(
        t.f<<T, U>>()
        t:f<<T, U>>()
        t["f"]<<T, U>>()
    )");
    REQUIRE(stat != nullptr);
}

TEST_CASE_FIXTURE(Fixture, "explicit_type_instantiation_empty_list")
{
    AstStat* stat = parse(R"(
        f<<>>()
    )");
    REQUIRE(stat != nullptr);
}

TEST_CASE_FIXTURE(Fixture, "two_left_and_right_arrows_but_no_explicit_type_instantiation")
{
    AstStat* stat = parse(R"(
        type A = C<B<<T>() -> T>>
    )");
    REQUIRE(stat != nullptr);
}

TEST_CASE_FIXTURE(Fixture, "basic_less_than_check_no_explicit_type_instantiaton")
{
    AstStat* stat = parse(R"(
        local a = b.c < d
    )");
    REQUIRE(stat != nullptr);
}

TEST_CASE_FIXTURE(Fixture, "do_end_block_with_cst")
{
    ParseOptions parseOptions;
    parseOptions.storeCstData = true;

    ParseResult result = parseEx(
        R"(
        do
            local hello = "world"
        end
    )",
        parseOptions
    );
    REQUIRE(result.root);

    const auto moduleCstNode = result.cstNodeMap.find(result.root);
    // We only create CST nodes for do ... end blocks
    REQUIRE(!moduleCstNode);

    REQUIRE_EQ(result.root->body.size, 1);
    auto doBlock = result.root->body.data[0]->as<AstStatBlock>();
    REQUIRE(doBlock);
    const auto doBlockCstNode = result.cstNodeMap.find(doBlock);
    REQUIRE(doBlockCstNode);
    const auto doBlockCst = (*doBlockCstNode)->as<CstStatDo>();
    REQUIRE(doBlockCst);
    CHECK_EQ(doBlockCst->statsStartPosition, Position{2, 12});
    CHECK_EQ(doBlockCst->endPosition, Position{3, 8});
}

TEST_CASE_FIXTURE(Fixture, "parse_const")
{
    AstStatBlock* stat = parse(R"(
        const f = 42
    )");

    REQUIRE(stat != nullptr);
    REQUIRE_EQ(stat->body.size, 1);
    REQUIRE(stat->body.data[0]->is<AstStatLocal>());
    AstStatLocal* statLocal = stat->body.data[0]->as<AstStatLocal>();
    REQUIRE_EQ(statLocal->vars.size, 1);
    REQUIRE_EQ(statLocal->values.size, 1);
    AstLocal* local = statLocal->vars.data[0];
    REQUIRE_EQ(std::string(local->name.value), "f");
    REQUIRE(local->isConst);
    REQUIRE(statLocal->values.data[0]->is<AstExprConstantNumber>());
    REQUIRE_EQ(statLocal->values.data[0]->as<AstExprConstantNumber>()->value, 42);
}

TEST_CASE_FIXTURE(Fixture, "parse_const_multi_initialize")
{
    AstStatBlock* stat = parse(R"(
        const a, b = 42, 32

        const a, b, c = 42, f()

        const a, b, c = 42, ...
    )");

    REQUIRE(stat != nullptr);
}

TEST_CASE_FIXTURE(Fixture, "parse_const_function")
{
    AstStatBlock* stat = parse(R"(
        const function f() return 42 end
    )");

    REQUIRE(stat != nullptr);
}

TEST_CASE_FIXTURE(Fixture, "parse_const_function_with_attr")
{
    AstStatBlock* stat = parse(R"(
        @deprecated
        const function f() return 42 end
    )");

    REQUIRE(stat != nullptr);
}

TEST_CASE_FIXTURE(Fixture, "parse_local_const")
{
    AstStatBlock* stat = parse(R"(
        local const
    )");

    REQUIRE(stat != nullptr);
}

TEST_CASE_FIXTURE(Fixture, "parse_const_call")
{
    AstStatBlock* stat = parse(R"(
        local const = function(t) return t end
        const { a = "a" }
    )");

    REQUIRE(stat != nullptr);
}

TEST_CASE_FIXTURE(Fixture, "error_const_not_initialized")
{
    matchParseError("const c", "Missing initializer in const declaration");

    matchParseError("const a, b = nil", "Missing initializer in const declaration");

    matchParseError("const a, b, c = f(), 42", "Missing initializer in const declaration");

    matchParseError("const a, b, c = ..., 42", "Missing initializer in const declaration");
}

TEST_CASE_FIXTURE(Fixture, "error_const_reassignment")
{
    // Luwu names the const variable whatever LuauExportValueSyntax is; upstream does only with it on.
    for (bool exportValueSyntax : {false, true})
    {
        ScopedFastFlag sff{FFlag::LuauExportValueSyntax, exportValueSyntax};

        matchParseError("const a = 42; a = 43", "Variable 'a' is constant and may not be reassigned");

        matchParseError("local b; const a = 42; a, b = 43", "Variable 'a' is constant and may not be reassigned");

        matchParseError("local b; const a = 42; b, a = 43", "Variable 'a' is constant and may not be reassigned");

        matchParseError("local b; const a = 42; b, a = ...", "Variable 'a' is constant and may not be reassigned");

        matchParseError("const a = 42; function a() end", "Variable 'a' is constant and may not be reassigned");
    }
}

TEST_CASE_FIXTURE(Fixture, "error_const_function_reassignment")
{
    for (bool exportValueSyntax : {false, true})
    {
        ScopedFastFlag sff{FFlag::LuauExportValueSyntax, exportValueSyntax};

        matchParseError("const function a() return 42 end; a = 43", "Variable 'a' is constant and may not be reassigned");
    }
}

TEST_CASE_FIXTURE(Fixture, "const_shadow")
{
    AstStatBlock* stat = parse(R"(
        const a = 42
        const a = 43

        do
            const a = 44
            do
                local a = 44.1
                do
                    const a = 44.2
                end
                a = 44.3
            end
        end

        function f()
            const a = 45
            local a = 46
            return function(x) a = x end
        end
    )");

    REQUIRE(stat != nullptr);
}

TEST_CASE_FIXTURE(Fixture, "class_declaration")
{
    ScopedFastFlag _{FFlag::LuwuClasses, true};

    ParseResult res = tryParse(R"(
        class Point2
            public x: number
            public y: number
        end
        print(Point2)
    )");

    REQUIRE(res.errors.empty());

    REQUIRE(2 == res.root->body.size);
    const AstStatClass* first = res.root->body.data[0]->as<AstStatClass>();
    REQUIRE(first);
    CHECK(first->name->name == "Point2");


    REQUIRE(first->members.size == 2);

    auto m1 = first->members.data[0].get_if<AstClassProperty>();
    REQUIRE(m1);
    CHECK(m1->name == "x");

    auto m2 = first->members.data[1].get_if<AstClassProperty>();
    REQUIRE(m2);
    CHECK(m2->name == "y");

    const AstStatExpr* second = res.root->body.data[1]->as<AstStatExpr>();
    REQUIRE(second);

    const AstExprCall* call = second->expr->as<AstExprCall>();
    REQUIRE(call);

    REQUIRE(call->args.size == 1);

    const AstExprGlobal* global = call->args.data[0]->as<AstExprGlobal>();
    REQUIRE(global);

    CHECK(global->name == first->name->name);
}

TEST_CASE_FIXTURE(Fixture, "class_generics_support_defaults")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
    };

    ParseResult result = tryParse(R"(
        class Pair<A, B = A, Rest... = ...number>
            first: A
            second: B
        end
    )");

    REQUIRE(result.errors.empty());

    const AstStatClass* cls = result.root->body.data[0]->as<AstStatClass>();
    REQUIRE(cls);
    REQUIRE_EQ(2, cls->generics.size);
    CHECK_EQ(cls->generics.data[0]->name, "A");
    CHECK(cls->generics.data[0]->defaultValue == nullptr);
    CHECK_EQ(cls->generics.data[1]->name, "B");
    REQUIRE(cls->generics.data[1]->defaultValue != nullptr);
    REQUIRE_EQ(1, cls->genericPacks.size);
    CHECK_EQ(cls->genericPacks.data[0]->name, "Rest");
    CHECK(cls->genericPacks.data[0]->defaultValue != nullptr);
}

TEST_CASE_FIXTURE(Fixture, "class_generic_default_must_come_last")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
    };

    matchParseError(
        R"(
        class Pair<A = string, B>
            first: A
        end
        )",
        "Expected default type after type name"
    );
}

TEST_CASE_FIXTURE(Fixture, "class_all_public_members_can_omit_public_keyword")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    ParseResult result = tryParse(R"(
        class Vector3
            x: number
            y: number
            z: number
        end
    )");

    REQUIRE(result.errors.empty());

    const AstStatClass* cls = result.root->body.data[0]->as<AstStatClass>();
    REQUIRE(cls);
    REQUIRE(cls->members.size == 3);

    for (const auto& member : cls->members)
    {
        auto prop = member.get_if<AstClassProperty>();
        REQUIRE(prop);
        CHECK(!prop->qualifierLocation.has_value());
        CHECK(prop->visibility == AstClassMemberVisibility::Public);
    }
}

TEST_CASE_FIXTURE(Fixture, "class_private_member_requires_qualifiers_on_all_members")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    ParseResult result = tryParse(R"(
        class Vector4
            x: number
            y: number
            z: number
            private w: number
        end
    )");

    CHECK(!result.errors.empty());
}

TEST_CASE_FIXTURE(Fixture, "class_private_member_with_all_qualifiers_present_parses_cleanly")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    ParseResult result = tryParse(R"(
        class User
            public first_name: string
            public last_name: string
            private ssn: string?

            public function name(self): string
                return self.first_name
            end

            private function get_ssn(self): string
                return self.ssn
            end
        end
    )");

    REQUIRE(result.errors.empty());

    const AstStatClass* cls = result.root->body.data[0]->as<AstStatClass>();
    REQUIRE(cls);
    REQUIRE(cls->members.size == 5);

    auto ssn = cls->members.data[2].get_if<AstClassProperty>();
    REQUIRE(ssn);
    CHECK(ssn->name == "ssn");
    CHECK(ssn->visibility == AstClassMemberVisibility::Private);

    auto getSsn = cls->members.data[4].get_if<AstClassMethod>();
    REQUIRE(getSsn);
    CHECK(getSsn->functionName == "get_ssn");
    CHECK(getSsn->visibility == AstClassMemberVisibility::Private);
}

TEST_CASE_FIXTURE(Fixture, "class_const_property_after_qualifier")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    ParseResult result = tryParse(R"(
        class Point2
            public const x: number
            private const y: number
        end
    )");

    REQUIRE(result.errors.empty());

    const AstStatClass* cls = result.root->body.data[0]->as<AstStatClass>();
    REQUIRE(cls);
    REQUIRE(cls->members.size == 2);

    auto x = cls->members.data[0].get_if<AstClassProperty>();
    REQUIRE(x);
    CHECK(x->name == "x");
    CHECK(x->visibility == AstClassMemberVisibility::Public);
    CHECK(x->isConst);
    REQUIRE(x->constLocation.has_value());

    auto y = cls->members.data[1].get_if<AstClassProperty>();
    REQUIRE(y);
    CHECK(y->name == "y");
    CHECK(y->visibility == AstClassMemberVisibility::Private);
    CHECK(y->isConst);
    REQUIRE(y->constLocation.has_value());
}

TEST_CASE_FIXTURE(Fixture, "class_const_property_implicit_public")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    ParseResult result = tryParse(R"(
        class Vector3
            const x: number
        end
    )");

    REQUIRE(result.errors.empty());

    const AstStatClass* cls = result.root->body.data[0]->as<AstStatClass>();
    REQUIRE(cls);
    REQUIRE(cls->members.size == 1);

    auto x = cls->members.data[0].get_if<AstClassProperty>();
    REQUIRE(x);
    CHECK(x->name == "x");
    CHECK(!x->qualifierLocation.has_value());
    CHECK(x->visibility == AstClassMemberVisibility::Public);
    CHECK(x->isConst);
    REQUIRE(x->constLocation.has_value());
}

TEST_CASE_FIXTURE(Fixture, "class_const_property_without_qualifier_or_type")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    ParseResult result = tryParse(R"(
        class Vector3
            const x
        end
    )");

    REQUIRE(result.errors.empty());

    const AstStatClass* cls = result.root->body.data[0]->as<AstStatClass>();
    REQUIRE(cls);
    REQUIRE(cls->members.size == 1);

    auto x = cls->members.data[0].get_if<AstClassProperty>();
    REQUIRE(x);
    CHECK(x->name == "x");
    CHECK(x->isConst);
    CHECK(x->ty == nullptr);
}

TEST_CASE_FIXTURE(Fixture, "class_property_default_value")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    ParseResult result = tryParse(R"(
        class Cat
            public const cat: string = "idk"
            public age = 3
        end
    )");

    REQUIRE(result.errors.empty());

    const AstStatClass* cls = result.root->body.data[0]->as<AstStatClass>();
    REQUIRE(cls);
    REQUIRE(cls->members.size == 2);

    auto cat = cls->members.data[0].get_if<AstClassProperty>();
    REQUIRE(cat);
    CHECK(cat->name == "cat");
    CHECK(cat->visibility == AstClassMemberVisibility::Public);
    CHECK(cat->isConst);
    REQUIRE(cat->equalsLocation.has_value());
    REQUIRE(cat->defaultValue);
    auto catValue = cat->defaultValue->as<AstExprConstantString>();
    REQUIRE(catValue);
    CHECK(std::string(catValue->value.data, catValue->value.size) == "idk");

    auto age = cls->members.data[1].get_if<AstClassProperty>();
    REQUIRE(age);
    CHECK(age->name == "age");
    CHECK(age->qualifierLocation.has_value());
    CHECK(age->ty == nullptr);
    REQUIRE(age->equalsLocation.has_value());
    REQUIRE(age->defaultValue);
    auto ageValue = age->defaultValue->as<AstExprConstantNumber>();
    REQUIRE(ageValue);
    CHECK(ageValue->value == 3.0);
}

TEST_CASE_FIXTURE(Fixture, "class_property_default_value_without_type_annotation")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    ParseResult result = tryParse(R"(
        class Point
            x = 0
            y = 0
        end
    )");

    REQUIRE(result.errors.empty());

    const AstStatClass* cls = result.root->body.data[0]->as<AstStatClass>();
    REQUIRE(cls);
    REQUIRE(cls->members.size == 2);

    auto x = cls->members.data[0].get_if<AstClassProperty>();
    REQUIRE(x);
    CHECK(x->ty == nullptr);
    REQUIRE(x->defaultValue);
    CHECK(x->defaultValue->as<AstExprConstantNumber>());
}

TEST_CASE_FIXTURE(Fixture, "class_const_before_qualifier_is_a_syntax_error")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // `const` goes after the `public`/`private` qualifier (or in front of a bare, implicitly-public name).
    // Writing it the other way around is a syntax error naming the order, rather than silently
    // reinterpreting `public`/`private` as an ordinary property name.
    ParseResult result = tryParse(R"(
        class Vector3
            const public x: number
        end
    )");

    REQUIRE(result.errors.size() == 1);
    CHECK(result.errors[0].getMessage().find("Write 'public const' instead: modifiers go in the order") == 0);

    const AstStatClass* cls = result.root->body.data[0]->as<AstStatClass>();
    REQUIRE(cls);
    REQUIRE(cls->members.size == 1);

    // Recovery: the member keeps both modifiers, as if they were written in order
    auto x = cls->members.data[0].get_if<AstClassProperty>();
    REQUIRE(x);
    CHECK(x->name == "x");
    CHECK(x->isConst);
    CHECK(x->qualifierLocation.has_value());
    CHECK(x->visibility == AstClassMemberVisibility::Public);
}

TEST_CASE_FIXTURE(Fixture, "class_const_before_private_qualifier_is_a_syntax_error")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    ParseResult result = tryParse(R"(
        class Vector3
            const private x: number
        end
    )");

    REQUIRE(result.errors.size() == 1);
    CHECK(result.errors[0].getMessage().find("Write 'private const' instead: modifiers go in the order") == 0);
}

TEST_CASE_FIXTURE(Fixture, "class_const_does_not_apply_to_methods")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    ParseResult result = tryParse(R"(
        class Vector3
            const function foo(self) end
        end
    )");

    CHECK(!result.errors.empty());
}

TEST_CASE_FIXTURE(Fixture, "class_const_and_private_member_qualifier_ambiguity_check_still_applies")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    ParseResult result = tryParse(R"(
        class Vector4
            const x: number
            private const y: number
        end
    )");

    CHECK(!result.errors.empty());
}

TEST_CASE_FIXTURE(Fixture, "class_parse_errors")
{
    tryParse(R"( class Hello )");
    tryParse(R"( class Hello public )");
    tryParse(R"( class Hello public x )");
    tryParse(R"( class Hello public x: )");
    tryParse(R"( class Hello public x: number )");
    tryParse(R"( class Hello end )");
    tryParse(R"( class Hello public end )");
    tryParse(R"( class Hello private end )");
    tryParse(R"( class Hello public x end )");
    tryParse(R"( class Hello public x: end )");
    tryParse(R"( class Hello public x: number end )");
    tryParse(R"( class Hello public x: number public x: string end )");
    tryParse(R"( class Hello public x: number function x() end end )");
}

TEST_CASE_FIXTURE(Fixture, "class_recovery_error_in_property_type")
{
    ScopedFastFlag _{FFlag::LuwuClasses, true};

    ParseResult result = tryParse(R"(
class Foo
    public x: { a: number
    public y: number
    function bar() end
end
    )");

    REQUIRE(!result.errors.empty());

    REQUIRE_EQ(result.root->body.size, 1);
    const AstStatClass* cls = result.root->body.data[0]->as<AstStatClass>();
    REQUIRE(cls);
    REQUIRE(cls->members.size == 3);

    auto m1 = cls->members.data[0].get_if<AstClassProperty>();
    REQUIRE(m1);
    CHECK(m1->name == "x");

    auto m2 = cls->members.data[1].get_if<AstClassProperty>();
    REQUIRE(m2);
    CHECK(m2->name == "y");

    auto m3 = cls->members.data[2].get_if<AstClassMethod>();
    REQUIRE(m3);
    CHECK(m3->functionName == "bar");
}

TEST_CASE_FIXTURE(Fixture, "class_public_function")
{
    ScopedFastFlag _{FFlag::LuwuClasses, true};

    ParseResult result = tryParse(R"(
        class Foo
            public function bar() end
        end
    )");

    REQUIRE(result.errors.empty());
}

TEST_CASE_FIXTURE(Fixture, "class_method_attributes")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    ParseResult result = tryParse(R"(
        class Foo
            @native
            public function before() end

            private @native function after() end

            @native public function both_orders() end
        end
    )");

    REQUIRE(result.errors.empty());

    REQUIRE_EQ(result.root->body.size, 1);
    const AstStatClass* cls = result.root->body.data[0]->as<AstStatClass>();
    REQUIRE(cls);
    REQUIRE(cls->members.size == 3);

    for (size_t i = 0; i < cls->members.size; ++i)
    {
        const AstClassMethod* method = cls->members.data[i].get_if<AstClassMethod>();
        REQUIRE(method);
        CHECK(method->function->hasNativeAttribute());
    }

    // The access specifier is read the same way whichever side the attributes sit on.
    CHECK(cls->members.data[0].get_if<AstClassMethod>()->visibility == AstClassMemberVisibility::Public);
    CHECK(cls->members.data[1].get_if<AstClassMethod>()->visibility == AstClassMemberVisibility::Private);
}

TEST_CASE_FIXTURE(Fixture, "class_field_attributes")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuAttributesEverywhere, true},
    };

    AstStatBlock* stat = parse(R"(
        class Foo
            @deprecated
            public x: number

            private @deprecated y: string
        end
    )");

    REQUIRE_EQ(stat->body.size, 1);
    const AstStatClass* cls = stat->body.data[0]->as<AstStatClass>();
    REQUIRE(cls);
    REQUIRE_EQ(cls->members.size, 2);

    // Written above the access specifier, and after it: both reach the field.
    const AstClassProperty* x = cls->members.data[0].get_if<AstClassProperty>();
    REQUIRE(x);
    CHECK(x->name == "x");
    REQUIRE_EQ(x->attributes.size, 1);
    CHECK(x->attributes.data[0]->type == AstAttr::Type::Deprecated);

    const AstClassProperty* y = cls->members.data[1].get_if<AstClassProperty>();
    REQUIRE(y);
    CHECK(y->name == "y");
    REQUIRE_EQ(y->attributes.size, 1);
    CHECK(y->attributes.data[0]->type == AstAttr::Type::Deprecated);
    CHECK(y->visibility == AstClassMemberVisibility::Private);
}

TEST_CASE_FIXTURE(Fixture, "class_field_cannot_have_a_function_only_attribute")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuAttributesEverywhere, true},
    };

    ParseResult result = tryParse(R"(
        class Foo
            @native
            public x: number
        end
    )");

    // `@native` describes how a function is compiled, so the attribute registry refuses it here.
    REQUIRE(!result.errors.empty());
    CHECK_EQ(result.errors[0].getMessage(), "Attribute '@native' can only be applied to functions");

    // The field itself still parses, so the rest of the class is not reported against.
    REQUIRE_EQ(result.root->body.size, 1);
    const AstStatClass* cls = result.root->body.data[0]->as<AstStatClass>();
    REQUIRE(cls);
    REQUIRE(cls->members.size == 1);
    const AstClassProperty* prop = cls->members.data[0].get_if<AstClassProperty>();
    REQUIRE(prop);
    CHECK(prop->name == "x");
}

TEST_CASE_FIXTURE(Fixture, "class_attribute_with_no_member_does_not_swallow_end")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    ParseResult result = tryParse(R"(
        class Foo
            @native
        end

        local x = 1
    )");

    // One error, and the class still closes at its own `end`: the statement after it parses.
    REQUIRE_EQ(result.errors.size(), 1);
    const char* expected = FFlag::LuwuAttributesEverywhere ? "Expected 'function' or a field name after attribute, but got 'end' instead"
                                                            : "Expected 'function' after attribute, but got 'end' instead";
    CHECK_EQ(result.errors[0].getMessage(), expected);

    REQUIRE_EQ(result.root->body.size, 2);
    CHECK(result.root->body.data[0]->is<AstStatClass>());
    CHECK(result.root->body.data[1]->is<AstStatLocal>());
}

TEST_CASE_FIXTURE(Fixture, "class_method_attributes_cannot_straddle_access_specifier")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    ParseResult result = tryParse(R"(
        class Foo
            @native public @deprecated function bar() end
        end
    )");

    REQUIRE(!result.errors.empty());
    CHECK_EQ(result.errors[0].getMessage(), "Attributes on a class member must all be written on the same side of the access specifier");

    // Both attributes are still kept on the method, so it behaves as written.
    REQUIRE_EQ(result.root->body.size, 1);
    const AstStatClass* cls = result.root->body.data[0]->as<AstStatClass>();
    REQUIRE(cls);
    REQUIRE(cls->members.size == 1);
    const AstClassMethod* method = cls->members.data[0].get_if<AstClassMethod>();
    REQUIRE(method);
    CHECK(method->function->attributes.size == 2);
}

TEST_CASE_FIXTURE(Fixture, "class_field_attributes_go_before_const")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuAttributesEverywhere, true}};

    ParseResult result = tryParse(R"(
        class Foo
            private const @deprecated x: string = "a"
            private const @[deprecated { use = "x" }] y: string = "b"
        end
    )");

    REQUIRE_EQ(result.errors.size(), 2);
    CHECK_EQ(result.errors[0].getMessage(), "Attributes on a class field must be written before 'const'");
    CHECK_EQ(result.errors[0].getLocation().begin, Position(2, 26));

    REQUIRE_EQ(result.root->body.size, 1);
    const AstStatClass* cls = result.root->body.data[0]->as<AstStatClass>();
    REQUIRE(cls);
    REQUIRE_EQ(cls->members.size, 2);
    const AstClassProperty* field = cls->members.data[0].get_if<AstClassProperty>();
    REQUIRE(field);
    CHECK_EQ(field->name, "x");
    CHECK_EQ(field->attributes.size, 1);
}

TEST_CASE_FIXTURE(Fixture, "class_recovery_invalid_body_token")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    ParseResult result = tryParse(R"(
class Foo
    public x: number
    123
    public function bar() end
end
    )");

    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.errors[0].getMessage(), "Expected identifier when parsing class field name, got '123'");

    REQUIRE_EQ(result.root->body.size, 1);
    const AstStatClass* cls = result.root->body.data[0]->as<AstStatClass>();
    REQUIRE(cls);
    REQUIRE(cls->members.size == 2);
    auto m1 = cls->members.data[0].get_if<AstClassProperty>();
    REQUIRE(m1);
    CHECK(m1->name == "x");
    auto m2 = cls->members.data[1].get_if<AstClassMethod>();
    REQUIRE(m2);
    CHECK(m2->functionName == "bar");
}

TEST_CASE_FIXTURE(Fixture, "class_recovery_public_no_name_and_invalid_body_token")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    ParseResult result = tryParse(R"(
class Foo
    public propone
    function methodone()
    end

    function methodtwo()
        blah

    public proptwo

    function methodthree()
    end
end
    )");

    REQUIRE(!result.errors.empty());

    REQUIRE_EQ(result.root->body.size, 1);
    const AstStatClass* cls = result.root->body.data[0]->as<AstStatClass>();
    REQUIRE(cls);
    CHECK(cls->name->name == "Foo");

    REQUIRE(cls->members.size == 3);

    auto m1 = cls->members.data[0].get_if<AstClassProperty>();
    REQUIRE(m1);
    CHECK(m1->name == "propone");

    auto m2 = cls->members.data[1].get_if<AstClassMethod>();
    REQUIRE(m2);
    CHECK(m2->functionName == "methodone");

    auto m3 = cls->members.data[2].get_if<AstClassMethod>();
    REQUIRE(m3);
    CHECK(m3->functionName == "methodtwo");
}

TEST_CASE_FIXTURE(Fixture, "duplicate_class_methods")
{
    ScopedFastFlag _{FFlag::LuwuClasses, true};

    matchParseError(
        R"(
class Hello
    function hi() end
    function hi() end
end
        )",
        "Duplicate class member 'hi'"
    );
}

TEST_CASE_FIXTURE(Fixture, "duplicate_unnamed_class_methods")
{
    ScopedFastFlag _{FFlag::LuwuClasses, true};

    ParseResult result = tryParse(
        R"(
class Hello
    function () end
    function () end
end
        )"
    );

    REQUIRE_EQ(result.errors.size(), 3);
    CHECK_EQ(result.errors[0].getMessage(), "Expected identifier when parsing method name, got '('");
    CHECK_EQ(result.errors[1].getMessage(), "Expected identifier when parsing method name, got '('");
    CHECK_EQ(result.errors[2].getMessage(), R"(Duplicate class member '%error-id%')");
}

TEST_CASE_FIXTURE(Fixture, "class_primary_constructor")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        // a parameter default is a function parameter default (see parseClassPrimaryConstructor)
        {FFlag::LuwuDefaultArguments, true},
    };

    ParseResult result = tryParse(R"(
        class Cat(name: string, age = 3)
        end
    )");

    REQUIRE(result.errors.empty());

    const AstStatClass* cls = result.root->body.data[0]->as<AstStatClass>();
    REQUIRE(cls);
    REQUIRE(cls->primaryConstructor);
    CHECK(cls->primaryConstructor->visibility == AstClassMemberVisibility::Public);
    CHECK(!cls->primaryConstructor->qualifierLocation.has_value());

    REQUIRE(cls->primaryConstructor->args.size == 2);
    REQUIRE(cls->primaryConstructor->argsDefaults.size == 2);

    CHECK(cls->primaryConstructor->args.data[0]->name == "name");
    REQUIRE(cls->primaryConstructor->args.data[0]->annotation);
    CHECK(cls->primaryConstructor->argsDefaults.data[0] == nullptr);

    CHECK(cls->primaryConstructor->args.data[1]->name == "age");
    CHECK(cls->primaryConstructor->args.data[1]->annotation == nullptr);
    REQUIRE(cls->primaryConstructor->argsDefaults.data[1]);
    CHECK(cls->primaryConstructor->argsDefaults.data[1]->as<AstExprConstantNumber>());
}

TEST_CASE_FIXTURE(Fixture, "class_primary_constructor_with_no_parameters")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // `class Counter()` is not the same as `class Counter`: the empty parameter list is what takes
    // away the default table constructor (rfcs/classes), so it has to survive parsing.
    ParseResult result = tryParse(R"(
        class Counter()
        end
        class Tally
        end
    )");

    REQUIRE(result.errors.empty());

    const AstStatClass* counter = result.root->body.data[0]->as<AstStatClass>();
    REQUIRE(counter);
    REQUIRE(counter->primaryConstructor);
    CHECK(counter->primaryConstructor->args.size == 0);

    const AstStatClass* tally = result.root->body.data[1]->as<AstStatClass>();
    REQUIRE(tally);
    CHECK(tally->primaryConstructor == nullptr);
}

TEST_CASE_FIXTURE(Fixture, "class_primary_constructor_private")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    ParseResult result = tryParse(R"(
        class Account private (holder: string)
        end
        class Seal public (name: string)
        end
    )");

    REQUIRE(result.errors.empty());

    const AstStatClass* account = result.root->body.data[0]->as<AstStatClass>();
    REQUIRE(account);
    REQUIRE(account->primaryConstructor);
    CHECK(account->primaryConstructor->visibility == AstClassMemberVisibility::Private);
    CHECK(account->primaryConstructor->qualifierLocation.has_value());

    const AstStatClass* seal = result.root->body.data[1]->as<AstStatClass>();
    REQUIRE(seal);
    REQUIRE(seal->primaryConstructor);
    CHECK(seal->primaryConstructor->visibility == AstClassMemberVisibility::Public);
    CHECK(seal->primaryConstructor->qualifierLocation.has_value());
}

TEST_CASE_FIXTURE(Fixture, "class_primary_constructor_parameters_are_visible_to_field_initializers")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    ParseResult result = tryParse(R"(
        class Card(public userid: number, hash: string)
            private const hash = hash
        end
    )");

    REQUIRE(result.errors.empty());

    const AstStatClass* cls = result.root->body.data[0]->as<AstStatClass>();
    REQUIRE(cls);
    REQUIRE(cls->members.size == 1);

    auto hash = cls->members.data[0].get_if<AstClassProperty>();
    REQUIRE(hash);
    REQUIRE(hash->defaultValue);

    // the initializer's `hash` is the *parameter*, not a global and not the field
    auto local = hash->defaultValue->as<AstExprLocal>();
    REQUIRE(local);
    CHECK(local->local == cls->primaryConstructor->args.data[1]);
    // the parameter belongs to the synthesized `__init`, one function scope deeper than the class,
    // so a field initializer referring to it is a local access rather than an upvalue capture
    CHECK(!local->upvalue);
}

TEST_CASE_FIXTURE(Fixture, "class_primary_constructor_parameters_are_not_visible_to_methods")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    ParseResult result = tryParse(R"(
        class Symbol(name: string)
            function describe(self)
                return name
            end
        end
    )");

    REQUIRE(result.errors.empty());

    const AstStatClass* cls = result.root->body.data[0]->as<AstStatClass>();
    REQUIRE(cls);

    auto describe = cls->members.data[0].get_if<AstClassMethod>();
    REQUIRE(describe);
    REQUIRE(describe->function->body->body.size == 1);

    auto ret = describe->function->body->body.data[0]->as<AstStatReturn>();
    REQUIRE(ret);
    REQUIRE(ret->list.size == 1);
    // parameters are only in scope for field initializers, so this is the global `name`
    CHECK(ret->list.data[0]->as<AstExprGlobal>());
}

TEST_CASE_FIXTURE(Fixture, "class_primary_constructor_rejects_explicit_init")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    matchParseError(
        R"(
class Cat(name: string, age: number)
    function __init(self, name, age) end
end
        )",
        "Cannot define an '__init' constructor because this class defines a primary constructor on line 2; remove the primary constructor to "
        "define '__init' explicitly"
    );
}

TEST_CASE_FIXTURE(Fixture, "class_primary_constructor_parses_qualifiers_on_parameters")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    // Kotlin-style: a parameter may carry the access specifier and `const` modifier of the field it
    // declares, instead of restating the field in the class body (rfcs/classes).
    AstStatBlock* block = parse(R"(
class SshKey private (
    public const public_key: string,
    private const private_key: string
)
end
class Frame(const name: string, size = 1)
end
    )");

    REQUIRE(block);
    REQUIRE(block->body.size == 2);

    AstStatClass* sshKey = block->body.data[0]->as<AstStatClass>();
    REQUIRE(sshKey);
    REQUIRE(sshKey->primaryConstructor);
    CHECK(sshKey->primaryConstructor->visibility == AstClassMemberVisibility::Private);
    REQUIRE(sshKey->primaryConstructor->argsQualifiers.size == 2);

    CHECK(sshKey->primaryConstructor->argsQualifiers.data[0].visibility == AstClassMemberVisibility::Public);
    CHECK(sshKey->primaryConstructor->argsQualifiers.data[0].qualifierLocation.has_value());
    CHECK(sshKey->primaryConstructor->argsQualifiers.data[0].isConst);

    CHECK(sshKey->primaryConstructor->argsQualifiers.data[1].visibility == AstClassMemberVisibility::Private);
    CHECK(sshKey->primaryConstructor->argsQualifiers.data[1].qualifierLocation.has_value());
    CHECK(sshKey->primaryConstructor->argsQualifiers.data[1].isConst);

    AstStatClass* frame = block->body.data[1]->as<AstStatClass>();
    REQUIRE(frame);
    REQUIRE(frame->primaryConstructor);
    REQUIRE(frame->primaryConstructor->argsQualifiers.size == 2);

    // `const` with no access specifier leaves the field public, and does not make the class one that
    // requires access specifiers everywhere
    CHECK(!frame->primaryConstructor->argsQualifiers.data[0].qualifierLocation.has_value());
    CHECK(frame->primaryConstructor->argsQualifiers.data[0].isConst);
    CHECK(!frame->primaryConstructor->argsQualifiers.data[1].isConst);
}

TEST_CASE_FIXTURE(Fixture, "class_primary_constructor_qualified_parameters_require_qualifiers_everywhere")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    matchParseError(
        R"(
class Box(
    public size: vector,
    cat
) end
        )",
        "Qualify this class field parameter as 'public' or 'private' to prevent ambiguity"
    );

    // a qualified parameter makes the *body* require qualifiers too
    matchParseError(
        R"(
class Box(public size: vector)
    cat
end
        )",
        "This class mixes explicit and implicit 'public'; put the 'public' or 'private' keyword in front of this field to prevent ambiguity"
    );

    // ... and a property in the body can qualify a parameter (here `id` and `size`). `position` is
    // qualified in neither place, so the error names it by its position in the parameter list
    matchParseError(
        R"(
class Rectangle(position: vector, size: vector, id: number?)
    private id
    public size
end
        )",
        "Field 'position' at position 1 of class field parameters must be explicitly marked as 'public' or 'private' in the class parameter list "
        "or the class body"
    );
}

TEST_CASE_FIXTURE(Fixture, "class_body_may_not_contradict_qualified_parameters")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    matchParseError(
        R"(
class TextBox(
    public name: string,
    public text: string
)
    private text
    private name
end
        )",
        "Field 'text' was explicitly marked as public on line 4, cannot reassign it as private"
    );

    matchParseError(
        R"(
class TextBox(
    public name: string,
    private frame: Frame
)
    public frame
    public name
end
        )",
        "Field 'frame' was explicitly marked as private on line 4, cannot reassign it as public"
    );

    matchParseError(
        R"(
class NonNegative(const inner: number)
    inner = math.max(0, inner)
end
        )",
        "Field 'inner' was explicitly marked as const on line 2, cannot reassign it as mutable"
    );
}

TEST_CASE_FIXTURE(Fixture, "class_may_not_mix_explicit_and_implicit_public")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    matchParseError(
        R"(
class Coord
    public x: number
    y: number
end
        )",
        "This class mixes explicit and implicit 'public'; remove 'public' or add 'public' or 'private' to all other members to prevent ambiguity"
    );

    matchParseError(
        R"(
class Vector4
    x: number
    y: number
    private w: number
end
        )",
        "This class contains non-public members; put the 'public' or 'private' keyword in front of this field to prevent ambiguity"
    );

    // a `private` primary constructor is not a member qualifier: it does not force the rest of the
    // class to qualify itself (rfcs/classes)
    AstStatBlock* block = parse(R"(
class PositiveNumber private (const inner: number)
    function new(n: number) return PositiveNumber(n) end
end
    )");
    REQUIRE(block);
}

TEST_CASE_FIXTURE(Fixture, "class_primary_constructor_rejects_duplicate_parameters")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    matchParseError(
        R"(
class Point(x: number, x: number)
end
        )",
        "Duplicate primary constructor parameter 'x'"
    );
}

TEST_CASE_FIXTURE(Fixture, "class_primary_constructor_parameter_collides_with_method")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // a parameter declares a field of the same name, so a method may not reuse it -- but a *property*
    // of the same name may, since that is how access specifiers get applied to a parameter's field
    matchParseError(
        R"(
class Symbol(name: string)
    function name(self) end
end
        )",
        "Duplicate class member 'name'"
    );
}

TEST_CASE_FIXTURE(Fixture, "class_primary_constructor_rejects_trailing_comma")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    matchParseError(
        R"(
class Cat(name: string, age: number,)
end
        )",
        "A class's primary constructor cannot have a trailing comma"
    );
}

TEST_CASE_FIXTURE(Fixture, "class_missing_end_is_reported_as_such")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // A class body and a statement list overlap (`const t0 = os.clock()` is valid as either), so a
    // class missing its `end` used to swallow everything after it and then report a pile of nonsense
    // at whatever token finally failed to parse as a member.
    ParseResult result = tryParse(R"(
class Pod

const t0 = os.clock()
print(t0)
    )");

    REQUIRE(result.errors.size() == 1);
    CHECK_EQ(result.errors[0].getMessage(), "Expected 'end' (to close 'class' at line 2), got 'print'");
    // the statement the class was never going to contain is handed back to the enclosing block
    CHECK_EQ(result.errors[0].getLocation().begin.line, 4);
}

TEST_CASE_FIXTURE(Fixture, "unterminated_class_location_ends_before_the_next_statement")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    ParseResult result = tryParse(R"(
class Pod
    x = 1
print(Pod)
    )");

    REQUIRE(result.errors.size() == 1);
    REQUIRE(result.root->body.size == 2);

    AstStatClass* cls = result.root->body.data[0]->as<AstStatClass>();
    REQUIRE(cls);
    CHECK(!cls->hasEnd);
    // `x = 1` is the last thing the class contains; `print` belongs to the next statement
    CHECK_EQ(cls->location.end, Position{2, 9});
    CHECK_EQ(result.root->body.data[1]->location.begin, Position{3, 0});
}

TEST_CASE_FIXTURE(Fixture, "local_function_expr_location_starts_at_function")
{
    // Upstream starts the AstExprFunction of `local function` at `local`.
    AstStatBlock* block = parse("local function f() end");
    REQUIRE(block);
    REQUIRE(block->body.size == 1);
    AstStatLocalFunction* fn = block->body.data[0]->as<AstStatLocalFunction>();
    REQUIRE(fn);
    CHECK_EQ(fn->func->location.begin, Position{0, 6});
    CHECK_EQ(fn->location.begin, Position{0, 0});
}

TEST_CASE_FIXTURE(Fixture, "class_method_self_is_const")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    const char* writes[] = {
        "self = nil",
        "local a; self, a = nil, nil",
        "local a; a, self = nil, nil",
        "self ..= 'x'",
        "function self() end",
        "local f = function() self = nil end",
    };

    // named whatever LuauExportValueSyntax is
    for (bool exportValueSyntax : {false, true})
    {
        ScopedFastFlag sff{FFlag::LuauExportValueSyntax, exportValueSyntax};

        for (const char* write : writes)
        {
            for (const char* method : {"function m(self)", "function __init(self)"})
            {
                std::string code = std::string("class C\n    ") + method + "\n        " + write + "\n    end\nend\n";
                ParseResult result = tryParse(code);
                REQUIRE_MESSAGE(result.errors.size() == 1, code);
                CHECK_MESSAGE(result.errors[0].getMessage() == "Variable 'self' is constant and may not be reassigned", code);
            }
        }
    }

    const char* allowed[] = {
        "local self = 1; self = 2",
        "self.x = 1",
        "self.x += 1",
        "function self.x() end",
        "local f = function(self) self = nil end",
    };

    for (const char* ok : allowed)
    {
        std::string code = std::string("class C\n    x = 0\n    function m(self)\n        ") + ok + "\n    end\nend\n";
        ParseResult result = tryParse(code);
        CHECK_MESSAGE(result.errors.empty(), code << ": " << (result.errors.empty() ? "" : result.errors[0].getMessage()));
    }

    // a static function's first parameter is only `self` by name when it is a method; any other name is an
    // ordinary parameter
    ParseResult staticParam = tryParse(R"(
class C
    function s(other)
        other = nil
    end
end
    )");
    CHECK(staticParam.errors.empty());

    // outside a class, `self` is an ordinary parameter
    ParseResult freeFunction = tryParse("local function f(self) self = nil end");
    CHECK(freeFunction.errors.empty());
}

// Luwu Traits (rfcs/classes/traits.md): `Self` is const like `self`, in a class and in a trait, nested closures included
TEST_CASE_FIXTURE(Fixture, "self_class_value_is_const")
{
    ScopedFastFlag flags[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    const char* writes[] = {
        "Self = nil",
        "local a; Self, a = nil, nil",
        "Self ..= 'x'",
        "function Self() end",
        "local f = function() Self = nil end",
    };

    for (const char* write : writes)
    {
        for (const char* declaration : {"class C\n    function m(self)", "trait T\n    function m(self)"})
        {
            std::string code = std::string(declaration) + "\n        " + write + "\n    end\nend\n";
            ParseResult result = tryParse(code);
            REQUIRE_MESSAGE(result.errors.size() == 1, code);
            CHECK_EQ(result.errors[0].getMessage(), "'Self' is constant and may not be reassigned");
        }
    }
}

// Luwu Traits (rfcs/classes/traits.md): `Self` is the class's name in a class and `class.of(self)` in a trait method. A
// trait function without `self` can't use it. A local the body declares shadows it, and outside a body it's a name.
TEST_CASE_FIXTURE(Fixture, "self_class_value_shapes")
{
    ScopedFastFlag flags[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    AstStatBlock* block = parse(R"(
        trait Cloner
            function clone(self)
                return Self
            end
            function shadowed(self)
                local Self = 1
                return Self
            end
        end
        class Point
            function copy(self)
                return function() return Self end
            end
        end
        return Self
    )");
    REQUIRE(block);
    REQUIRE(block->body.size == 3);

    AstStatClass* cloner = block->body.data[0]->as<AstStatClass>();
    AstStatClass* point = block->body.data[1]->as<AstStatClass>();
    REQUIRE(cloner);
    REQUIRE(point);
    REQUIRE(cloner->members.size == 2);
    REQUIRE(point->members.size == 1);

    auto returned = [](const AstClassMember& member) -> AstExpr*
    {
        const AstClassMethod* method = member.get_if<AstClassMethod>();
        REQUIRE(method);
        AstStatBlock* body = method->function->body;
        REQUIRE(body->body.size > 0);
        AstStatReturn* ret = body->body.data[body->body.size - 1]->as<AstStatReturn>();
        REQUIRE(ret);
        REQUIRE(ret->list.size == 1);
        return ret->list.data[0];
    };

    AstExprSelfClass* inMethod = returned(cloner->members.data[0])->as<AstExprSelfClass>();
    REQUIRE(inMethod);
    REQUIRE(inMethod->classOf->args.size == 1);
    AstExprLocal* self = inMethod->classOf->args.data[0]->as<AstExprLocal>();
    REQUIRE(self);
    CHECK_EQ(self->local, cloner->members.data[0].get_if<AstClassMethod>()->function->args.data[0]);

    CHECK(returned(cloner->members.data[1])->is<AstExprLocal>());

    AstExprFunction* closure = returned(point->members.data[0])->as<AstExprFunction>();
    REQUIRE(closure);
    REQUIRE(closure->body->body.size == 1);
    AstStatReturn* closureReturn = closure->body->body.data[0]->as<AstStatReturn>();
    REQUIRE(closureReturn);
    AstExprGlobal* inClass = closureReturn->list.data[0]->as<AstExprGlobal>();
    REQUIRE(inClass);
    CHECK(inClass->writtenAsSelf);
    CHECK_EQ(inClass->name, "Point");

    AstStatReturn* outside = block->body.data[2]->as<AstStatReturn>();
    REQUIRE(outside);
    AstExprGlobal* global = outside->list.data[0]->as<AstExprGlobal>();
    REQUIRE(global);
    CHECK(!global->writtenAsSelf);
    CHECK_EQ(global->name, "Self");

    ParseResult inStatic = tryParse("trait Cloner\n    function make()\n        return Self\n    end\nend\n");
    REQUIRE(inStatic.errors.size() == 1);
    CHECK_EQ(
        inStatic.errors[0].getMessage(), "Write 'Cloner' here: 'Self' is the class of 'self', and this trait function doesn't take 'self'"
    );
}

// Luwu Traits (rfcs/classes/traits.md): `Self` in a trait's field defaults is the class of the object they initialize, the
// trait's initSelf, which every `Self` there shares. A trait's parameters can't use it.
TEST_CASE_FIXTURE(Fixture, "self_class_value_in_trait_defaults")
{
    ScopedFastFlag flags[3]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::LuwuDefaultArguments, true}};

    AstStatBlock* block = parse(R"(
        trait T
            x = Self
            y = function() return Self end
        end
    )");
    REQUIRE(block);
    REQUIRE(block->body.size == 1);
    AstStatClass* trait = block->body.data[0]->as<AstStatClass>();
    REQUIRE(trait);
    REQUIRE(trait->initSelf);
    REQUIRE(trait->members.size == 2);

    const AstClassProperty* field = trait->members.data[0].get_if<AstClassProperty>();
    const AstClassProperty* closureField = trait->members.data[1].get_if<AstClassProperty>();
    REQUIRE(field);
    REQUIRE(closureField);
    AstExprFunction* closure = closureField->defaultValue->as<AstExprFunction>();
    REQUIRE(closure);
    REQUIRE(closure->body->body.size == 1);
    AstStatReturn* closureReturn = closure->body->body.data[0]->as<AstStatReturn>();
    REQUIRE(closureReturn);

    for (AstExpr* value : {field->defaultValue, closureReturn->list.data[0]})
    {
        REQUIRE(value);
        AstExprSelfClass* selfClass = value->as<AstExprSelfClass>();
        REQUIRE(selfClass);
        REQUIRE(selfClass->classOf->args.size == 1);
        AstExprLocal* object = selfClass->classOf->args.data[0]->as<AstExprLocal>();
        REQUIRE(object);
        CHECK_EQ(object->local, trait->initSelf);
    }

    AstStatBlock* noSelf = parse("trait U\n    x = 1\nend");
    REQUIRE(noSelf);
    AstStatClass* plain = noSelf->body.data[0]->as<AstStatClass>();
    REQUIRE(plain);
    CHECK(!plain->initSelf);

    ParseResult inParameters = tryParse("trait V(a = Self)\nend");
    REQUIRE(inParameters.errors.size() == 1);
    CHECK_EQ(inParameters.errors[0].getMessage(), "'Self' can't be used in a trait's parameters");
}

// Luwu Traits (rfcs/classes/traits.md): a function in a trait's field default can be the first code to name `Self`, and the
// trait still gets the initSelf that `Self` reads
TEST_CASE_FIXTURE(Fixture, "self_class_value_first_named_in_a_function")
{
    ScopedFastFlag flags[3]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::LuwuDefaultArguments, true}};

    for (const char* field : {"y = function() return Self end", "scoped y = function() return Self end", "y = function() return function() return Self end end"})
    {
        CAPTURE(field);
        AstStatBlock* block = parse(std::string("trait T\n    ") + field + "\nend");
        REQUIRE(block);
        REQUIRE(block->body.size == 1);
        AstStatClass* trait = block->body.data[0]->as<AstStatClass>();
        REQUIRE(trait);
        CHECK(trait->initSelf);
    }
}

// Luwu Traits (rfcs/classes/traits.md): a trait function's parameter defaults and a trait's class-level fields have no
// concrete class for `Self`. A class's do: the class.
TEST_CASE_FIXTURE(Fixture, "self_class_value_without_a_concrete_class")
{
    ScopedFastFlag flags[3]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::LuwuDefaultArguments, true}};

    const std::string inDefault = "parameter defaults";
    const std::string inField = "'sound' is set when trait 'T' is declared";

    const std::pair<const char*, std::string> cases[] = {
        {"shared function f(y = Self) end", inDefault},
        {"function f(self, y = Self) end", inDefault},
        {"function f(Self, y = Self) end", inDefault},
        {"function f(self, y = function() return Self end) end", inDefault},
        {"static sound = tostring(Self)", inField},
        {"shared sound = tostring(Self)", inField},
        {"own sound = tostring(Self)", inField},
        {"scoped shared sound = tostring(Self)", inField},
        {"shared sound = function() return Self end", inField},
        {"x = Self\n    shared sound = Self", inField},
    };

    for (const auto& testCase : cases)
    {
        const char* member = testCase.first;
        CAPTURE(member);
        ParseResult result = tryParse(std::string("trait T\n    ") + member + "\nend");
        REQUIRE(result.errors.size() == 1);
        CHECK(result.errors[0].getMessage().find(testCase.second) != std::string::npos);
    }

    for (const char* allowed : {
             "class C\n    function f(self, y = Self) end\n    static sound = tostring(Self)\nend",
             "trait T\n    function f(self, y = 1)\n        return function(z = Self) return Self end\n    end\nend",
             "trait T\n    function f(self, y: typeof(Self)) end\n    shared g = function(y: typeof(Self)) end\nend",
             "trait T\n    shared a = 1\n    b = Self\nend",
         })
    {
        CAPTURE(allowed);
        CHECK(tryParse(allowed).errors.empty());
    }

}

// Luwu Traits (rfcs/classes/traits.md): a trait can't take a class or trait keyword as its name
TEST_CASE_FIXTURE(Fixture, "trait_names_are_not_class_keywords")
{
    ScopedFastFlag flags[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    for (const char* name : {"class", "trait", "public", "private", "const", "extends", "implements", "needs", "expect", "final", "shared", "static", "own", "scoped"})
    {
        std::string code = std::string("trait ") + name + "\nend";
        ParseResult result = tryParse(code);
        REQUIRE_MESSAGE(result.errors.size() == 1, code);
        CHECK_EQ(result.errors[0].getMessage(), std::string("A trait can't be named '") + name + "': it's a keyword in classes and traits");
    }

    CHECK(tryParse("trait Needs\nend").errors.empty());
}
TEST_CASE_FIXTURE(Fixture, "a_mistake_in_a_class_parameter_is_one_error")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag luwuTraits{FFlag::LuwuTraits, true};
    ScopedFastFlag defaultArguments{FFlag::LuwuDefaultArguments, true};

    // the parameters each list still has after its mistake
    const std::pair<const char*, size_t> lists[] = {
        {"trait T(\n    status = 1,\n    nameOption<Name, Other> = None\n)\n    id = 2\nend", 2},
        {"trait T(\n    nameOption<Name> = None,\n    status = 1\n)\n    id = 2\nend", 2},
        {"class C(x number, y: string)\n    id = 2\nend", 2},
        {"class C(x: number y: string)\n    id = 2\nend", 1},
        {"class C(x {number, string}, y: string)\n    id = 2\nend", 2},
        {"class C(x(number, string), y: string)\n    id = 2\nend", 2},
        {"class C(x.y, z)\n    id = 2\nend", 2},
        {"class C(x: number = 1 2, y: string)\n    id = 2\nend", 2},
    };

    for (const auto& [code, parameters] : lists)
    {
        CAPTURE(code);
        ParseResult result = tryParse(std::string(code) + "\nlocal after = 1\n");
        CHECK_EQ(result.errors.size(), 1);

        REQUIRE_EQ(result.root->body.size, 2);
        AstStatClass* cls = result.root->body.data[0]->as<AstStatClass>();
        REQUIRE(cls);
        REQUIRE(cls->primaryConstructor);
        CHECK_EQ(cls->primaryConstructor->args.size, parameters);
        CHECK_EQ(cls->members.size, 1);
        CHECK(result.root->body.data[1]->is<AstStatLocal>());
    }
}

TEST_CASE_FIXTURE(Fixture, "class_primary_constructor_rejects_variadic")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    matchParseError(
        R"(
class Args(first: string, ...)
end
        )",
        "A class's primary constructor cannot be variadic"
    );
}

TEST_CASE_FIXTURE(Fixture, "overlapping_property_and_method_names")
{
    ScopedFastFlag _{FFlag::LuwuClasses, true};

    matchParseError(
        R"(
class Hello
    public helloagain
    function helloagain(self) end
end
        )",
        "Duplicate class member 'helloagain': only a 'static' member can share a name with an object field"
    );
}

TEST_CASE_FIXTURE(Fixture, "reassigned_class")
{
    ScopedFastFlag _{FFlag::LuwuClasses, true};
    ScopedFastFlag exportFlag{FFlag::LuauExportValueSyntax, true};

    matchParseError(
        R"(
class Animal end
Animal = nil
        )",
        "'Animal' is final and can't be reassigned (declared on line 2)" // const reassignment msg
    );
}

TEST_CASE_FIXTURE(Fixture, "class_method_missing_end_error")
{
    ScopedFastFlag _{FFlag::LuwuClasses, true};

    matchParseError(
        R"(
        class Foo
            function bar()
                local x = 1
    )",
        "Expected 'end' (to close 'function' at line 3), got <eof>"
    );
}

TEST_CASE_FIXTURE(Fixture, "class_declaration_is_luwu_only")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    ParseResult result = tryParse(R"(
        class Cat
            name: string
            function meow(self) end
        end
        local x = 1
    )");

    REQUIRE(result.errors.empty());
    REQUIRE_EQ(result.root->body.size, 2);

    const AstStatClass* cls = result.root->body.data[0]->as<AstStatClass>();
    REQUIRE(cls);
    CHECK(cls->luwuOnly);

    // a class method is an ordinary function
    REQUIRE_EQ(cls->members.size, 2);
    const AstClassMethod* method = cls->members.data[1].get_if<AstClassMethod>();
    REQUIRE(method);
    CHECK(!method->function->luwuOnly);

    CHECK(!result.root->body.data[1]->luwuOnly);
    CHECK(!result.root->luwuOnly);
}

TEST_CASE_FIXTURE(Fixture, "class_extends_is_rejected")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // no inheritance: `extends` gets one error rather than parsing as bare fields, and the base stays in the AST
    ParseResult result = tryParse(R"(
        local m = {}
        class Derived extends Base end
        class WithCtor(x: number) extends m.Base
            public y: number
        end
        class Indexed extends m["Base"] end
        class Literal extends "Base" end
    )");

    REQUIRE_EQ(result.errors.size(), 4);
    CHECK_EQ(
        result.errors[0].getMessage(),
        "Luwu classes can't extend 'Base': give 'Derived' a field holding a 'Base', or put what they share in a trait and write 'implements' "
        "instead of 'extends'"
    );
    CHECK_EQ(result.errors[0].getLocation(), Location{{2, 22}, {2, 34}});
    CHECK_EQ(result.errors[1].getLocation(), Location{{3, 34}, {3, 48}});
    CHECK_NE(result.errors[1].getMessage().find("'m.Base'"), std::string::npos);
    CHECK_EQ(result.errors[2].getLocation(), Location{{6, 22}, {6, 39}});
    CHECK_EQ(result.errors[3].getLocation(), Location{{7, 22}, {7, 36}});

    // a base that's still being typed isn't quoted
    ParseResult unfinished = tryParse("local m = {}\nclass Derived extends m.\nend");
    REQUIRE(!unfinished.errors.empty());
    for (const ParseError& error : unfinished.errors)
        CHECK_EQ(error.getMessage().find(kParseNameError), std::string::npos);

    REQUIRE_EQ(result.root->body.size, 5);
    AstStatClass* derived = result.root->body.data[1]->as<AstStatClass>();
    REQUIRE(derived);
    REQUIRE(derived->extendsLocation);
    CHECK_EQ(*derived->extendsLocation, Location{{2, 22}, {2, 29}});
    REQUIRE(derived->extendsBase);
    CHECK(derived->extendsBase->is<AstExprGlobal>());

    AstStatClass* withCtor = result.root->body.data[2]->as<AstStatClass>();
    REQUIRE(withCtor);
    CHECK(withCtor->primaryConstructor);
    CHECK_EQ(withCtor->members.size, 1);
    REQUIRE(withCtor->extendsBase);
    AstExprIndexName* qualified = withCtor->extendsBase->as<AstExprIndexName>();
    REQUIRE(qualified);
    CHECK(qualified->expr->is<AstExprLocal>());

    AstStatClass* indexed = result.root->body.data[3]->as<AstStatClass>();
    REQUIRE(indexed);
    REQUIRE(indexed->extendsBase);
    CHECK(indexed->extendsBase->is<AstExprIndexExpr>());

    AstStatClass* literal = result.root->body.data[4]->as<AstStatClass>();
    REQUIRE(literal);
    REQUIRE(literal->extendsBase);
    CHECK(literal->extendsBase->is<AstExprConstantString>());

    // A visitor sees the base, so `m` counts as used
    struct FindsLocals : AstVisitor
    {
        size_t found = 0;
        bool visit(AstExprLocal*) override
        {
            found++;
            return true;
        }
    } findsLocals;
    withCtor->visit(&findsLocals);
    CHECK_EQ(findsLocals.found, 1);

    // and a field named `extends` is rejected as a keyword member name, not accepted as a field
    ParseResult field = tryParse(R"(
        class Options
            extends = 1
        end
    )");
    CHECK_EQ(field.errors.size(), 1);
}

TEST_CASE_FIXTURE(Fixture, "class_open_is_rejected")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // upstream Luau's `open class` is one error, and the class still parses
    ParseResult result = tryParse(R"(
        open class Animal
            public name: string
        end
        export open class Pet
            public owner: string
        end
        local open = 1
        print(open)
    )");

    REQUIRE_EQ(result.errors.size(), 2);
    CHECK_EQ(result.errors[0].getMessage(), "Remove 'open' here: 'open class' is an upstream Luau feature for inheritance, not a Luwu feature");
    CHECK_EQ(result.errors[0].getLocation(), Location{{1, 8}, {1, 12}});
    CHECK_EQ(result.errors[1].getLocation(), Location{{4, 15}, {4, 19}});

    REQUIRE_EQ(result.root->body.size, 4);
    AstStatClass* animal = result.root->body.data[0]->as<AstStatClass>();
    REQUIRE(animal);
    CHECK_EQ(animal->name->name, "Animal");
    CHECK_EQ(animal->members.size, 1);
    REQUIRE(animal->openLocation);
    CHECK_EQ(*animal->openLocation, Location{{1, 8}, {1, 12}});
    CHECK_EQ(animal->location.begin, Position{1, 8});

    AstStatClass* pet = result.root->body.data[1]->as<AstStatClass>();
    REQUIRE(pet);
    CHECK(pet->exported);
    CHECK(pet->name->isExported);
    REQUIRE(pet->openLocation);
    CHECK_EQ(*pet->openLocation, Location{{4, 15}, {4, 19}});
}

TEST_CASE_FIXTURE(Fixture, "class_implements_is_rejected")
{
    // Without traits, `implements` is reserved; trait_declarations_parse covers it with them.
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, false}};

    // `implements` is reserved for traits; one error for the whole interface list
    ParseResult result = tryParse(R"(
        class A implements Show end
        class B(x: number) implements Show, Eq end
    )");

    REQUIRE_EQ(result.errors.size(), 2);
    CHECK_EQ(result.errors[0].getLocation().begin.line, 1);
    CHECK_EQ(result.errors[1].getLocation().begin.line, 2);
}

TEST_CASE_FIXTURE(Fixture, "class_members_may_not_be_named_after_keywords")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // rfcs/classes: `class`, `public`, `private`, `const`, `extends` and `implements` are not
    // allowed as member names, in any of the positions a member can be declared in.
    for (const char* keyword : {"class", "public", "private", "const", "extends", "implements"})
    {
        std::string field = "class C\n    " + std::string(keyword) + ": number\nend";
        CHECK_MESSAGE(tryParse(field).errors.size() == 1, "field named '" << std::string(keyword) << "': " << field);

        std::string defaulted = "class C\n    " + std::string(keyword) + " = 1\nend";
        CHECK_MESSAGE(tryParse(defaulted).errors.size() == 1, "field with default named '" << std::string(keyword) << "': " << defaulted);

        std::string qualified = "class C\n    public " + std::string(keyword) + ": number\nend";
        CHECK_MESSAGE(tryParse(qualified).errors.size() == 1, "public field named '" << std::string(keyword) << "': " << qualified);

        std::string constField = "class C\n    public const " + std::string(keyword) + " = 1\nend";
        CHECK_MESSAGE(tryParse(constField).errors.size() == 1, "const field named '" << std::string(keyword) << "': " << constField);

        std::string method = "class C\n    function " + std::string(keyword) + "(self) end\nend";
        CHECK_MESSAGE(tryParse(method).errors.size() == 1, "method named '" << std::string(keyword) << "': " << method);

        std::string param = "class C(" + std::string(keyword) + ": number) end";
        CHECK_MESSAGE(tryParse(param).errors.size() == 1, "primary constructor parameter named '" << std::string(keyword) << "': " << param);

        std::string qualifiedParam = "class C(public " + std::string(keyword) + ": number) end";
        CHECK_MESSAGE(tryParse(qualifiedParam).errors.size() == 1, "qualified parameter named '" << std::string(keyword) << "': " << qualifiedParam);
    }

    // the keywords themselves still work in the positions they belong in
    ParseResult ok = tryParse(R"(
        class C(private const x: number)
            public y: number = 2
            private function f(self) end
        end
    )");
    CHECK(ok.errors.empty());
}

TEST_CASE_FIXTURE(Fixture, "class_without_feature_flag_says_classes_are_disabled")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, false},
        {FFlag::LuauExportValueSyntax, true},
    };

    // Upstream reports "Incomplete statement: expected assignment or a function call" here.
    ParseResult result = tryParse(R"(
        class Point
            x: number
        end
    )");

    REQUIRE(!result.errors.empty());
    CHECK_MESSAGE(
        result.errors[0].getMessage().find("LuwuClasses") != std::string::npos,
        "expected the flag name, got: " << result.errors[0].getMessage()
    );

    ParseResult exported = tryParse(R"(
        export class Point
            x: number
        end
    )");

    REQUIRE(!exported.errors.empty());
    CHECK_MESSAGE(
        exported.errors[0].getMessage().find("LuwuClasses") != std::string::npos,
        "expected the flag name, got: " << exported.errors[0].getMessage()
    );

    // `class` is still an ordinary identifier without the feature
    ParseResult identifier = tryParse(R"(
        local class = {}
        class.x = 1
        class = nil
    )");
    CHECK(identifier.errors.empty());
}

TEST_CASE_FIXTURE(Fixture, "class_const_function_is_rejected")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    ParseResult result = tryParse(R"(
        class A
            const function f() end
        end
        class B
            public const function g(self) end
            private const x = 1
        end
    )");

    REQUIRE_EQ(result.errors.size(), 2);
    CHECK_EQ(result.errors[0].getMessage(), "Functions in a class are always const; remove 'const' here");
    CHECK_EQ(result.errors[0].getLocation().begin.line, 2);
    CHECK_EQ(result.errors[1].getLocation().begin.line, 5);

    // the function itself still parses as a member
    AstStatClass* b = result.root->body.data[1]->as<AstStatClass>();
    REQUIRE(b);
    REQUIRE_EQ(b->members.size, 2);
    CHECK(b->members.data[0].get_if<AstClassMethod>());
}

TEST_CASE("parse_error_fixes_classes")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    checkParseFix("Replace 'const public' with 'public const'", "class A(const public x: number)\nend", "class A(public const x: number)\nend");
    checkParseFix("Remove 'local'", "class A\n    local x: number\nend", "class A\n    x: number\nend");
    checkParseFix(
        "Remove 'const'",
        R"(
        class A
            const function f() end
        end
    )",
        R"(
        class A
            function f() end
        end
    )"
    );
}

TEST_CASE_FIXTURE(Fixture, "class_member_with_a_stray_local")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    ParseResult result = tryParse(R"(
        class A
            local x: number? = nil
            private local y = 1
            local const z = 2
            local function f(self) end
            static function g() end
        end
        print(A)
    )");

    // one error for each `local`, and every member is still there
    REQUIRE_EQ(result.errors.size(), 4);
    for (size_t i = 0; i < result.errors.size(); ++i)
        CHECK_EQ(result.errors[i].getLocation().begin.line, i + 2);

    REQUIRE_EQ(result.root->body.size, 2);
    AstStatClass* a = result.root->body.data[0]->as<AstStatClass>();
    REQUIRE(a);
    CHECK_EQ(a->members.size, 5);
}

TEST_CASE_FIXTURE(Fixture, "local_at_the_class_indentation_means_a_missing_end")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    ParseResult result = tryParse(R"(
class A
    x: number

local y = 1
print(y)
    )");

    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.errors[0].getLocation().begin.line, 4);
    CHECK_EQ(result.root->body.size, 3);
}

TEST_CASE_FIXTURE(Fixture, "local_after_an_unfinished_modifier_has_no_remove_fix")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    ParseResult result = tryParse(R"(
trait A
    expect class to implement
local y = 1
print(y)
    )");

    // `local y = 1` is the statement after the trait, so nothing asks to delete its `local`
    REQUIRE(!result.errors.empty());
    for (const ParseError& error : result.errors)
        CHECK_EQ(error.getMessage().find("Remove 'local'"), std::string::npos);
}

TEST_CASE_FIXTURE(Fixture, "all_disallowed_metamethods")
{
    ScopedFastFlag _{FFlag::LuwuClasses, true};

    ParseResult result = tryParse(R"(
        class Foo
            function __index() end
            function __newindex() end
            function __mode() end
            function __metatable() end
            function __type() end
            function __doesnotexist() end
        end
    )");

    REQUIRE_EQ(result.errors.size(), 6);
    CHECK_EQ(result.errors[0].getMessage(), "Classes cannot define '__index' as a metamethod");
    CHECK_EQ(result.errors[1].getMessage(), "Classes cannot define '__newindex' as a metamethod");
    CHECK_EQ(result.errors[2].getMessage(), "Classes cannot define '__mode' as a metamethod");
    CHECK_EQ(result.errors[3].getMessage(), "Classes cannot define '__metatable' as a metamethod");
    CHECK_EQ(result.errors[4].getMessage(), "Classes cannot define '__type' as a metamethod");
    CHECK_EQ(result.errors[5].getMessage(), "Cannot use '__doesnotexist' as a method name: names starting with '__' are reserved");
}

TEST_CASE_FIXTURE(Fixture, "disallow_double_underscore_properties")
{
    ScopedFastFlag _{FFlag::LuwuClasses, true};

    matchParseError(
        R"(
        class Foo
            public __add: any
        end
    )",
        "Class fields cannot start with '__'"
    );
}

TEST_CASE_FIXTURE(Fixture, "allowed_metamethods_still_work")
{
    ScopedFastFlag _{FFlag::LuwuClasses, true};

    ParseResult result = tryParse(R"(
        class Foo
            function __tostring(self) end
            function __add(self, other) end
            function __eq(self, other) end
            -- Silly, but allowed.
            function _(self) end
        end
    )");

    REQUIRE_EQ(result.errors.size(), 0);
}

TEST_CASE_FIXTURE(Fixture, "classes_can_interleave_methods_and_properties")
{
    ScopedFastFlag _{FFlag::LuwuClasses, true};

    ParseResult res = tryParse(R"(
        class Student
            name: string

            function getname(self): string
                return self.name:upper()
            end

            year: number

            function getyear(self): number
                assert(self.year >= 1900 and self.year < 2100)
                return self.year
            end
        end
    )");

    REQUIRE(res.errors.empty());

    REQUIRE(1 == res.root->body.size);
    const AstStatClass* cls = res.root->body.data[0]->as<AstStatClass>();
    REQUIRE(cls);
    CHECK(cls->name->name == "Student");

    REQUIRE(cls->members.size == 4);

    auto m1 = cls->members.data[0].get_if<AstClassProperty>();
    REQUIRE(m1);
    CHECK(m1->name == "name");

    auto m2 = cls->members.data[1].get_if<AstClassMethod>();
    REQUIRE(m2);
    CHECK(m2->functionName == "getname");

    auto m3 = cls->members.data[2].get_if<AstClassProperty>();
    REQUIRE(m3);
    CHECK(m3->name == "year");

    auto m4 = cls->members.data[3].get_if<AstClassMethod>();
    REQUIRE(m4);
    CHECK(m4->functionName == "getyear");
}

TEST_CASE_FIXTURE(Fixture, "large_classes_example")
{
    ScopedFastFlag _{FFlag::LuwuClasses, true};

    ParseResult result = tryParse(R"(
        class PlayerStats
            name: string
            health: number
            level: number

            -- Static 'Constructor'
            function new(name: string)
                return PlayerStats {
                    name = name,
                    health = 100,
                    level = 1
                }
            end

            -- Method
            function heal(self, amount: number)
                self.health = math.min(100, self.health + amount)
                print(self.name .. " healed to " .. self.health)
            end

            -- Metamethod for printing
            function __tostring(self)
                return self.name .. " (Level " .. self.level .. ") - Health: " .. self.health
            end
        end

        local player = PlayerStats.new("John Doe")
        print(player.name)
        player:heal(20)
        print(player.name)
    )");

    REQUIRE_EQ(result.errors.size(), 0);
}

TEST_CASE_FIXTURE(Fixture, "a_class_in_a_function_or_loop_is_new_each_run")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::DebugLuwuClassesInFunctions, true}};

    ParseResult result = tryParse(R"(
        do
            class Once
            end
        end
        for _ = 1, 2 do
            class EachIteration
            end
        end
        function make()
            class EachCall
            end
        end
    )");
    REQUIRE(result.errors.empty());

    auto isNewEachRun = [](AstStatBlock* block)
    {
        AstStatClass* cls = block->body.data[0]->as<AstStatClass>();
        REQUIRE(cls);
        CHECK(cls->isBlockScoped());
        return cls->isNewEachRun();
    };
    AstArray<AstStat*>& body = result.root->body;
    CHECK(!isNewEachRun(body.data[0]->as<AstStatBlock>()));
    CHECK(isNewEachRun(body.data[1]->as<AstStatFor>()->body));
    CHECK(isNewEachRun(body.data[2]->as<AstStatFunction>()->func->body));
}

TEST_CASE_FIXTURE(Fixture, "classes_work_after_other_statements")
{
    ScopedFastFlag _{FFlag::LuwuClasses, true};

    ParseResult res = tryParse(R"(
        if math.random() > 0.5 then
            print("I am a test case!")
        end

        class Player
            public health: number
        end
    )");

    REQUIRE_EQ(res.errors.size(), 0);

    REQUIRE(2 == res.root->body.size);
    const AstStatClass* cls = res.root->body.data[1]->as<AstStatClass>();
    REQUIRE(cls);
    CHECK(cls->name->name == "Player");
}

TEST_CASE_FIXTURE(Fixture, "class_is_still_contextual")
{
    ScopedFastFlag _{FFlag::LuwuClasses, true};

    ParseResult res = tryParse(R"(
        local class = 42
        print(class)
    )");
    REQUIRE(res.errors.empty());
    REQUIRE(res.root->body.size == 2);
    const AstStatLocal* locals = res.root->body.data[0]->as<AstStatLocal>();
    REQUIRE(locals);
    REQUIRE(locals->vars.size == 1);
    CHECK(locals->vars.data[0]->name == "class");
}

TEST_CASE_FIXTURE(Fixture, "class_self_cannot_be_annotated")
{
    ScopedFastFlag _{FFlag::LuwuClasses, true};

    matchParseError(
        R"(
        class Foobar
            function baz(self: number, foobar)
        end
    )",
        "The 'self' parameter cannot have a type annotation"
    );
}

// Luwu Traits (rfcs/classes/traits.md): `scoped function name` in a trait, `function Trait.name` in a class, and the
// qualified reads `obj:Trait:name()` and `Class:Trait.name`
TEST_CASE_FIXTURE(Fixture, "trait_scoped_functions_and_qualified_reads_parse")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    AstStatBlock* block = parse(R"(
        trait Json
            scoped function encode(value) end
            expect scoped function tag?(self)
        end

        class Cat() implements Json, mod.Toml
            function Json.tag(self) end
            function mod.Toml.tag(self) end
            function tag(self) end
        end

        local a = Cat():Json:tag()
        local b = Cat:Json.encode
    )");
    REQUIRE(block);
    REQUIRE(block->body.size == 4);

    AstStatClass* json = block->body.data[0]->as<AstStatClass>();
    REQUIRE(json);
    REQUIRE(json->members.size == 2);
    for (const AstClassMember& member : json->members)
    {
        const AstClassMethod* method = member.get_if<AstClassMethod>();
        REQUIRE(method);
        CHECK(method->scopedLocation);
        CHECK(!method->placementLocation);
        CHECK(!method->qualifiedTrait);
    }

    AstStatClass* cat = block->body.data[1]->as<AstStatClass>();
    REQUIRE(cat);
    REQUIRE(cat->members.size == 3);
    const AstClassMethod* forJson = cat->members.data[0].get_if<AstClassMethod>();
    const AstClassMethod* forToml = cat->members.data[1].get_if<AstClassMethod>();
    const AstClassMethod* own = cat->members.data[2].get_if<AstClassMethod>();
    REQUIRE(forJson);
    REQUIRE(forToml);
    REQUIRE(own);
    REQUIRE(forJson->qualifiedTrait);
    CHECK(forJson->qualifiedTrait->is<AstExprGlobal>());
    REQUIRE(forToml->qualifiedTrait);
    CHECK(forToml->qualifiedTrait->is<AstExprIndexName>());
    CHECK_EQ(std::string(forToml->functionName.value), "tag");
    CHECK(!own->qualifiedTrait);

    AstStatLocal* call = block->body.data[2]->as<AstStatLocal>();
    REQUIRE(call);
    AstExprCall* callExpr = call->values.data[0]->as<AstExprCall>();
    REQUIRE(callExpr);
    CHECK(callExpr->self);
    AstExprIndexName* method = callExpr->func->as<AstExprIndexName>();
    REQUIRE(method);
    CHECK(method->qualifiedTrait);
    CHECK_EQ(method->op, ':');

    AstStatLocal* read = block->body.data[3]->as<AstStatLocal>();
    REQUIRE(read);
    AstExprIndexName* value = read->values.data[0]->as<AstExprIndexName>();
    REQUIRE(value);
    CHECK(value->qualifiedTrait);
    CHECK_EQ(value->op, '.');
}

TEST_CASE_FIXTURE(Fixture, "trait_scoped_functions_and_qualified_reads_parse_errors")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    matchParseError("trait T scoped function __tostring(self) end end", "'__tostring' can't be scoped to a trait: Luwu always reads it from the class");
    matchParseError("class C() function T.f(self) end end", "Class 'C' implements no traits, so it can't implement 'T.f'");
    matchParseError("class C() implements T function T.f(self) end function T.f(self) end end", "Duplicate class member 'T.f'");
    matchParseError("trait T scoped function f(self) end scoped x = 1 scoped function x(self) end end", "Duplicate trait member 'x'");

}

// Luwu Traits (rfcs/classes/traits.md): a scoped member may share its name with an unscoped one, since it's only read
// qualified
TEST_CASE_FIXTURE(Fixture, "scoped_members_share_names_with_unscoped_ones")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    ParseResult result = tryParse(R"(
        trait Json
            static function encode(value) end
            scoped function encode(self) end
            tag = 1
            scoped tag = 2
        end
    )");
    CHECK(result.errors.empty());
}

// Luwu Traits (rfcs/classes/traits.md): a trait qualifies a member with a trait it needs, to give that trait's scoped member
// its version for the classes implementing it
TEST_CASE_FIXTURE(Fixture, "traits_qualify_members_with_traits_they_need")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    ParseResult result = tryParse(R"(
        trait Pet needs Format
            shared Format.tag = "pet"
            function Format.detect(value) end
        end
    )");
    CHECK(result.errors.empty());

    matchParseError("trait T function F.f() end end", "Trait 'T' needs no traits, so it can't implement 'F.f'");
    matchParseError(
        "trait T needs F F.tag = 1 end",
        "A trait can only give 'F.tag' a value on its classes: write 'shared F.tag = value' or 'static F.tag = value'"
    );
}

// Luwu Traits (rfcs/classes/traits.md): `Trait:Self.name` reads the trait's own version, and `Self` can't name a class or trait
TEST_CASE_FIXTURE(Fixture, "self_qualified_reads_parse")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    AstStatBlock* block = parse(R"(
        local a = Move:Self.up
        Move:Self:up()
        local b = x:Self.path:up()
    )");
    REQUIRE(block);
    REQUIRE(block->body.size == 3);

    AstStatLocal* read = block->body.data[0]->as<AstStatLocal>();
    REQUIRE(read);
    AstExprIndexName* up = read->values.data[0]->as<AstExprIndexName>();
    REQUIRE(up);
    CHECK(up->selfQualified);
    CHECK_EQ(up->traitExpr(), up->expr);

    AstStatExpr* call = block->body.data[1]->as<AstStatExpr>();
    REQUIRE(call);
    AstExprIndexName* method = call->expr->as<AstExprCall>()->func->as<AstExprIndexName>();
    REQUIRE(method);
    CHECK(method->selfQualified);

    // a path through `Self` names a trait
    AstStatLocal* path = block->body.data[2]->as<AstStatLocal>();
    REQUIRE(path);
    AstExprIndexName* pathMethod = path->values.data[0]->as<AstExprCall>()->func->as<AstExprIndexName>();
    REQUIRE(pathMethod);
    CHECK(!pathMethod->selfQualified);

    matchParseError("trait Self end", "A trait can't be named 'Self': 'Self' names the class or trait whose body it's in");
    matchParseError("class Self end", "A class can't be named 'Self': 'Self' names the class or trait whose body it's in");
}

// Luwu Traits (rfcs/classes/traits.md): a class can fill a scoped field of a trait it has through `needs`. The parser can't look
// that trait up, and an unlisted `Name.field =` is still where a missing `end` is reported.
TEST_CASE_FIXTURE(Fixture, "a_qualified_field_of_an_unlisted_trait_parses")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    AstStatBlock* block = parse("class C implements Q\nP.c = 1\nP.d: {number} = {}\nmods.P.e = 2\nend");
    REQUIRE(block);
    REQUIRE_EQ(block->body.size, 1);
    AstStatClass* cls = block->body.data[0]->as<AstStatClass>();
    REQUIRE(cls);
    CHECK_EQ(cls->members.size, 3);

    const char* missingAtConfig = "Expected 'end' (to close 'class' at line 1), got 'config'";
    matchParseError("class C implements Q\n    x = 1\nconfig.x = 1\nprint(config)", missingAtConfig);
    matchParseError("class C implements Q\nconfig.x = 1", missingAtConfig);
    matchParseError("class C implements Q\nconfig.x:run()", missingAtConfig);
    matchParseError("class C implements Q\nconfig.x += 1", missingAtConfig);
    matchParseError("class C\nconfig.x = 1", missingAtConfig);
    matchParseError("class C implements Q\n    self.x = 1", "Expected 'end' (to close 'class' at line 1), got 'self'");
}

// Luwu Traits (rfcs/classes/traits.md): `obj:Trait.name` is assignable, and `obj:[expr]` names the trait with any expression
TEST_CASE_FIXTURE(Fixture, "qualified_writes_and_dynamic_traits_parse")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    AstStatBlock* block = parse(R"(
        cat:Animal.species = "x"
        cat:Animal.count += 1
        local a = cat:[traits.animal].species
        cat:[traits[1]]:describe()
        Cat:[t].total = 2
    )");
    REQUIRE(block);
    REQUIRE(block->body.size == 5);

    AstStatAssign* assign = block->body.data[0]->as<AstStatAssign>();
    REQUIRE(assign);
    AstExprIndexName* written = assign->vars.data[0]->as<AstExprIndexName>();
    REQUIRE(written);
    CHECK(written->qualifiedTrait);
    CHECK(!written->dynamicTrait);

    AstStatCompoundAssign* compound = block->body.data[1]->as<AstStatCompoundAssign>();
    REQUIRE(compound);
    AstExprIndexName* compounded = compound->var->as<AstExprIndexName>();
    REQUIRE(compounded);
    CHECK(compounded->qualifiedTrait);

    AstStatLocal* local = block->body.data[2]->as<AstStatLocal>();
    REQUIRE(local);
    AstExprIndexName* read = local->values.data[0]->as<AstExprIndexName>();
    REQUIRE(read);
    CHECK(read->dynamicTrait);
    CHECK(read->qualifiedTrait->is<AstExprIndexName>());
    CHECK_EQ(read->op, '.');

    AstStatExpr* call = block->body.data[3]->as<AstStatExpr>();
    REQUIRE(call);
    AstExprCall* callExpr = call->expr->as<AstExprCall>();
    REQUIRE(callExpr);
    AstExprIndexName* method = callExpr->func->as<AstExprIndexName>();
    REQUIRE(method);
    CHECK(method->dynamicTrait);
    CHECK(method->qualifiedTrait->is<AstExprIndexExpr>());
    CHECK_EQ(method->op, ':');

    matchParseError("local x = cat:[t]", "Expected '.' or ':' after the trait in brackets, got <eof>");
}

// Luwu Traits (rfcs/classes/traits.md): a dotted path names the trait before a `:`, and otherwise the first name is the
// trait and the next its static
TEST_CASE_FIXTURE(Fixture, "dotted_trait_qualifiers_parse")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    AstStatBlock* block = parse(R"(
        local a = cat:mod.formats.Json:encode()
        local b = Cat:Json.species.size
    )");
    REQUIRE(block);
    REQUIRE(block->body.size == 2);

    AstStatLocal* call = block->body.data[0]->as<AstStatLocal>();
    REQUIRE(call);
    AstExprCall* callExpr = call->values.data[0]->as<AstExprCall>();
    REQUIRE(callExpr);
    AstExprIndexName* method = callExpr->func->as<AstExprIndexName>();
    REQUIRE(method);
    CHECK_EQ(method->op, ':');
    CHECK_EQ(std::string(method->index.value), "encode");
    AstExprIndexName* path = method->qualifiedTrait ? method->qualifiedTrait->as<AstExprIndexName>() : nullptr;
    REQUIRE(path);
    CHECK_EQ(std::string(path->index.value), "Json");
    AstExprIndexName* formats = path->expr->as<AstExprIndexName>();
    REQUIRE(formats);
    CHECK_EQ(std::string(formats->index.value), "formats");
    CHECK(formats->expr->is<AstExprGlobal>());

    AstStatLocal* local = block->body.data[1]->as<AstStatLocal>();
    REQUIRE(local);
    AstExprIndexName* size = local->values.data[0]->as<AstExprIndexName>();
    REQUIRE(size);
    CHECK(!size->qualifiedTrait);
    CHECK_EQ(std::string(size->index.value), "size");
    AstExprIndexName* species = size->expr->as<AstExprIndexName>();
    REQUIRE(species);
    CHECK_EQ(std::string(species->index.value), "species");
    REQUIRE(species->qualifiedTrait);
    CHECK(species->qualifiedTrait->is<AstExprGlobal>());
}

// Luwu Traits (rfcs/classes/traits.md): a first parameter named `Self` makes a class method, and is const like `self`
// Luwu Traits (rfcs/classes/traits.md): a class value's own `__tostring` takes `Self`, a trait value's own is `own`, and
// either can sit next to the objects' one
TEST_CASE_FIXTURE(Fixture, "value_metamethods_parse")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    AstStatBlock* block = parse(R"(
        class Cat
            function __tostring(Self) return "Cat" end
            function __tostring(self) return "cat" end
        end
        class Dog
            static function __tostring(Self) return "Dog" end
        end
        trait Json
            own function __tostring(Self) return "Json" end
            function __tostring(self) return "json" end
        end
    )");
    REQUIRE(block);
    REQUIRE(block->body.size == 3);

    AstStatClass* cat = block->body.data[0]->as<AstStatClass>();
    REQUIRE(cat);
    REQUIRE(cat->members.size == 2);
    const AstClassMethod* classValue = cat->members.data[0].get_if<AstClassMethod>();
    const AstClassMethod* objects = cat->members.data[1].get_if<AstClassMethod>();
    REQUIRE(classValue);
    REQUIRE(objects);
    CHECK(isValueMetamethod(*classValue, /* inTrait */ false));
    CHECK(!isValueMetamethod(*objects, /* inTrait */ false));

    AstStatClass* json = block->body.data[2]->as<AstStatClass>();
    REQUIRE(json);
    const AstClassMethod* traitValue = json->members.data[0].get_if<AstClassMethod>();
    REQUIRE(traitValue);
    CHECK(isValueMetamethod(*traitValue, /* inTrait */ true));

    // every metamethod but `__call` can be the class value's (value_metamethods_and_call)
    matchParseError(
        "class C function __call(Self) end end", "'__call' can't take 'Self': calling a class value constructs an object; write '__init' instead"
    );
    matchParseError("trait T own function __lt(self, other) end end", "A trait value's '__lt' takes the trait as 'Self': name its first parameter 'Self'");
    // objects pass themselves as `self`, and class and trait values as `Self`
    matchParseError("class C function __lt(cls) end end", "'__lt' takes the object first: name its first parameter 'self'");
    matchParseError("trait T inherit(objects) function __concat(a, b) end end", "'__concat' takes the object first: name its first parameter 'self'");
    matchParseError("class C function __len() end end", "'__len' takes the object first: name its first parameter 'self'");
    CHECK_EQ(parse("trait T inherit(classes) function __len(Self) return 0 end end")->body.size, 1);
    CHECK_EQ(parse("trait T own function __lt(Self, other) end end")->body.size, 1);
    matchParseError(
        "trait T inherit(classes) function __len(cls) end end", "A class value's '__len' takes the class as 'Self': name its first parameter 'Self'"
    );
    matchParseError("trait T static function __lt(a, b) end end", "A class value's '__lt' takes the class as 'Self': name its first parameter 'Self'");
    matchParseError("trait T own function __len() end end", "A trait value's '__len' takes the trait as 'Self': name its first parameter 'Self'");
    matchParseError(
        "class C function __tostring(Self) end static function __tostring(Self) end end", "Duplicate class member 'Self.__tostring'"
    );
}

// Luwu Traits (rfcs/classes/traits.md): an `own` function with a `self` parameter is an error because objects can't call it
TEST_CASE_FIXTURE(Fixture, "own_function_cannot_take_self")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    matchParseError(
        "class C own function f(self) end end", "Write 'own function f(Self)' to take the class, or remove 'self': objects can't call an own function"
    );
    matchParseError(
        "trait T own function f(self) end end", "Write 'own function f(Self)' to take the trait, or remove 'self': objects can't call an own function"
    );
    matchParseError(
        "trait T inherit(own) function f(self) end end",
        "'inherit(own)' can't take 'self': objects can't call it. Write 'function f(Self)' for a class method, or add 'objects'"
    );
    CHECK_EQ(parse("trait T own function f(Self) end own function g() end end")->body.size, 1);
}

// Luwu Traits (rfcs/classes/traits.md): a trait can give class values and objects each a metamethod of one name. Only objects
// read theirs by name then.
TEST_CASE_FIXTURE(Fixture, "trait_value_and_object_metamethods_share_a_name")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    for (const char* placement : {"static", "inherit(classes)"})
    {
        std::string valueForm = std::string(placement) + " function __lt(Self, other) end ";
        std::string objectForm = "function __lt(self, other) end ";
        for (const std::string& body : {valueForm + objectForm, objectForm + valueForm})
        {
            AstStatBlock* block = parse("trait T " + body + "end");
            REQUIRE(block);
            AstStatClass* trait = block->body.data[0]->as<AstStatClass>();
            REQUIRE(trait);
            REQUIRE(trait->members.size == 2);
            for (const AstClassMember& member : trait->members)
            {
                const AstClassMethod* method = member.get_if<AstClassMethod>();
                REQUIRE(method);
                CHECK_EQ(method->placement.isObjectsOnly(), hasSelfParameter(*method->function));
            }
        }
    }

    matchParseError(
        "trait T static function __lt(Self, b) end shared function __lt(self, b) end end",
        "Duplicate trait member '__lt': 'T.__lt' would read both members. Write 'inherit(objects)' in place of 'shared' to put the shared one on "
        "objects only"
    );
}

// Luwu Traits (rfcs/classes/traits.md): a shared metamethod clashes with one that takes `Self`, in either order, because
// both belong to the value that declares them
TEST_CASE_FIXTURE(Fixture, "shared_metamethod_clashes_with_the_declaring_values")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    auto checkClash = [&](const std::string& kind, const std::string& valueForm, const std::string& sharedForm)
    {
        for (const std::string& members : {valueForm + sharedForm, sharedForm + valueForm})
        {
            CAPTURE(members);
            ParseResult result = tryParse(kind + " K " + members + "end");
            REQUIRE_EQ(result.errors.size(), 1);
            CHECK(result.errors[0].getMessage().find("Duplicate " + kind + " member '__unm'") == 0);
        }
    };

    for (const char* shared : {"shared", "inherit(own & objects)"})
    {
        std::string sharedForm = std::string(shared) + " function __unm(self) end ";
        for (const char* placement : {"", "static ", "own ", "inherit(classes) "})
            checkClash("class", std::string(placement) + "function __unm(Self) end ", sharedForm);
        for (const char* placement : {"static ", "own "})
            checkClash("trait", std::string(placement) + "function __unm(Self) end ", sharedForm);
    }
    checkClash("class", "function __unm(Self) end ", "inherit(classes & objects) function __unm(self) end ");

    // the trait value has one of these, and implementing classes have the other
    parse("trait K own function __unm(Self) end inherit(classes & objects) function __unm(self) end end");
    // the value has one and objects have the other
    parse("class K function __unm(Self) end function __unm(self) end end");
    parse("class K inherit(objects) function __unm(self) end static function __unm(Self) end end");

    checkTypewriting(
        *this,
        "class K\n    function __unm(Self) return 1 end\n",
        "    inherit(objects) function __unm(self) return 2 end\n",
        "end\nlocal _negated = -K\n"
    );
}

// Luwu Traits (rfcs/classes/traits.md): an expected metamethod of the trait's value clashes with the metamethod the trait gives
// classes, like two functions with an ordinary name do
TEST_CASE_FIXTURE(Fixture, "expected_own_metamethod_clashes_with_the_one_for_classes")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    matchParseError(
        "trait T expect own function __unm(Self): any inherit(classes) function __unm(Self) return 1 end end", "Duplicate trait member '__unm'"
    );
    matchParseError(
        "trait T inherit(classes) function __unm(Self) return 1 end expect own function __unm(Self): any end", "Duplicate trait member '__unm'"
    );

    // the metamethod of objects is a different one
    parse("trait T expect own function __unm(Self): any function __unm(self) return 1 end end");
    parse("trait T own function __unm(Self) return 1 end inherit(classes) function __unm(Self) return 2 end end");
}

// Luwu Traits (rfcs/classes/traits.md): a placement gives a trait's metamethod to every value it names. Without one, objects
// get it.
TEST_CASE_FIXTURE(Fixture, "trait_metamethods_follow_their_placement")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    AstStatBlock* block = parse(R"(
        trait Ord
            function __lt(self, other) return true end
            static function __le(Self, b) return true end
            own function __tostring(Self) return "Ord" end
            inherit(classes) function __len(Self) return 0 end
            shared function __unm(self) return self end
            inherit(objects) function __concat(self, other) return "" end
            function __add(Self, other) return Self end
        end
    )");
    REQUIRE(block);
    REQUIRE(block->body.size == 1);

    AstStatClass* ord = block->body.data[0]->as<AstStatClass>();
    REQUIRE(ord);
    REQUIRE(ord->members.size == 7);

    const Placement none;
    const Placement classes = PlacementWord::Classes;
    const Placement expected[] = {none, kStaticPlacement, kOwnPlacement, classes, kStaticPlacement, none, kStaticPlacement};
    for (size_t i = 0; i < ord->members.size; ++i)
    {
        const AstClassMethod* method = ord->members.data[i].get_if<AstClassMethod>();
        REQUIRE(method);
        CHECK(valueMetamethodPlacement(*method) == expected[i]);
        // only `own` keeps it off implementing classes, so only it needs no member slot
        CHECK_EQ(isValueMetamethod(*method, /* inTrait */ true), i == 2);
    }
}

TEST_CASE("tag_field_error_fixes")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag luwuTraits{FFlag::LuwuTraits, true};

    checkParseFix(
        "Insert 'static'",
        R"(
        class A
            __tag = "x"
            x: number
        end
    )",
        R"(
        class A
            static __tag = "x"
            x: number
        end
    )"
    );
    checkParseFix(
        "Replace 'shared' with 'static'",
        R"(
        class A
            shared const __tag = "x"
            x: number
        end
    )",
        R"(
        class A
            static const __tag = "x"
            x: number
        end
    )"
    );
}

TEST_CASE_FIXTURE(Fixture, "class_method_Self_parameter_rules")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    CHECK_EQ(parse("class C function f(Self, n) return Self end end")->body.size, 1);
    matchParseError("class C function f(n, Self) end end", "'Self' must be the first parameter: it's the class a class method is called on");
    matchParseError("class C function f(Self: number) end end", "The 'Self' parameter cannot have a type annotation");
    matchParseError("class C function f(Self) Self = nil end end", "Variable 'Self' is constant and may not be reassigned");
}

// Luwu Traits (rfcs/classes/traits.md): a modifier may restate the placement a function's first parameter gives it, but not
// contradict it
TEST_CASE_FIXTURE(Fixture, "function_placements_follow_the_first_parameter")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    CHECK_EQ(
        parse(R"(
            trait T
                static function a(x) end
                shared function b(self) end
                shared function c(x) end
                scoped static function d(x) end
                scoped shared function e(self) end
                scoped shared function f(x) end
            end
        )")
            ->body.size,
        1
    );

    matchParseError(
        "class C static function make(self) end end",
        "A static function can't take 'self': write 'function make(Self)' for a class method, or remove 'self' for a static function"
    );
    matchParseError(
        "trait T scoped static function make(self) end end",
        "A static function can't take 'self': write 'function make(Self)' for a class method, or remove 'self' for a static function"
    );
    matchParseError(
        "class C shared function make(Self) end end",
        "Remove 'shared': an object calling a class method would be passed as 'Self' in place of the class"
    );
}

// Luwu Traits (rfcs/classes/traits.md)
TEST_CASE_FIXTURE(Fixture, "trait_declarations_parse")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    AstStatBlock* block = parse(R"(
        trait Item(public category: string)
            expect public name: string
            expect private function fire?(self)
            public final function f(self) end
        end

        trait Tool needs Item, mod.Other<number>
        end

        class Rifle(level: number) implements Tool, Item(`h{level}`)
            name = "x"
        end
    )");
    REQUIRE(block);
    REQUIRE(block->body.size == 3);

    AstStatClass* item = block->body.data[0]->as<AstStatClass>();
    REQUIRE(item);
    CHECK(item->isTrait);
    REQUIRE(item->primaryConstructor);
    REQUIRE(item->members.size == 3);

    const AstClassProperty* name = item->members.data[0].get_if<AstClassProperty>();
    REQUIRE(name);
    CHECK(name->expectLocation);

    const AstClassMethod* fire = item->members.data[1].get_if<AstClassMethod>();
    REQUIRE(fire);
    CHECK(fire->expectLocation);
    CHECK(fire->isOptional);
    CHECK(fire->visibility == AstClassMemberVisibility::Private);

    const AstClassMethod* f = item->members.data[2].get_if<AstClassMethod>();
    REQUIRE(f);
    CHECK(f->finalLocation);

    AstStatClass* tool = block->body.data[1]->as<AstStatClass>();
    REQUIRE(tool);
    REQUIRE(tool->needs.size == 2);
    CHECK(tool->needsLocation);
    CHECK(!tool->implementsLocation);
    CHECK(tool->needs.data[1].trait->is<AstExprIndexName>());
    CHECK_EQ(tool->needs.data[1].typeArguments.size, 1);

    AstStatClass* rifle = block->body.data[2]->as<AstStatClass>();
    REQUIRE(rifle);
    CHECK(!rifle->isTrait);
    REQUIRE(rifle->implements.size == 2);
    REQUIRE(rifle->implementsLocation);
    CHECK_EQ(rifle->implementsLocation->begin.line, 10);
    CHECK(!rifle->implements.data[0].hasArgs);
    CHECK(rifle->implements.data[1].hasArgs);
    CHECK_EQ(rifle->implements.data[1].args.size, 1);
}

// A trait list whose last name isn't typed yet leaves the member below it alone
TEST_CASE_FIXTURE(Fixture, "unfinished_trait_lists_keep_the_next_member")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    for (const char* list : {"A.", "A, "})
    {
        for (const char* member : {"public name: string", "name: string", "const name = 1", "function f(self) end", "shared function f(self) end"})
        {
            std::string code = std::string("trait A end\nclass C implements ") + list + "\n    " + member + "\nend\n";
            CAPTURE(code);
            ParseResult result = tryParse(code);
            CHECK_EQ(result.errors.size(), 1);
            REQUIRE_EQ(result.root->body.size, 2);
            const AstStatClass* cls = result.root->body.data[1]->as<AstStatClass>();
            REQUIRE(cls);
            CHECK_EQ(cls->members.size, 1);
        }

        std::string code = std::string("trait A end\nenum E needs ") + list + "\n    associated class Manager end\n    associated trait T end\nend\n";
        CAPTURE(code);
        ParseResult result = tryParse(code);
        CHECK_EQ(result.errors.size(), 1);
        const AstStatClass* outer = result.root->body.data[1]->as<AstStatClass>();
        REQUIRE(outer);
        CHECK_EQ(outer->nestedDeclarations.size, 2);
    }

    // a list goes on after a line break
    CHECK(tryParse("trait A end\ntrait B end\nclass C implements A,\n    B\n    public x: number\nend").errors.empty());
}

TEST_CASE_FIXTURE(Fixture, "trait_lists_may_be_parenthesized")
{
    ScopedFastFlag _[3]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::LuwuGenericNominals, true}};

    AstStatBlock* block = parse(R"(
        trait A<T> end
        trait B(n: number) end
        trait C needs (
            A<string>
        )
        end
        class Flag<T = boolean>(
            public name: string
        ) implements (
            A<T>,
            B(1),
            C
        )
        end
    )");
    REQUIRE(block);
    REQUIRE(block->body.size == 4);

    AstStatClass* c = block->body.data[2]->as<AstStatClass>();
    REQUIRE(c);
    REQUIRE(c->needs.size == 1);
    CHECK_EQ(c->needs.data[0].typeArguments.size, 1);

    AstStatClass* flag = block->body.data[3]->as<AstStatClass>();
    REQUIRE(flag);
    REQUIRE(flag->implements.size == 3);
    CHECK_EQ(flag->implements.data[0].typeArguments.size, 1);
    CHECK(flag->implements.data[1].hasArgs);
    CHECK(flag->implements.data[2].trait->is<AstExprGlobal>());
    CHECK(flag->members.size == 0);

    matchParseError("trait A end class C implements (A, ) end", "Expected identifier when parsing trait name, got ')'");
}

TEST_CASE_FIXTURE(Fixture, "trait_syntax_errors")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    matchParseError("class C expect x: number end", "Only traits can 'expect' members");
    matchParseError("class C final function f(self) end end", "Only trait members can be 'final'");
    matchParseError("trait T function f?(self) end end", "Only expected functions can be optional: 'expect function f?()'");
    matchParseError(
        "trait T function __init(self) end end", "Traits can't define '__init'; give fields default values or trait parameters instead"
    );
    matchParseError("trait T expect x = 1 end", "Expected fields can't have default values");
    matchParseError("trait T path: string end", "Trait field 'path' needs a default value; did you mean 'expect path'?");
    matchParseError("trait T final x: number end", "Final field 'x' needs a default value");
    matchParseError("trait T final const x = 1 end", "'final' fields are already const");
    matchParseError("trait T(x: number) final x = 1 end", "Final field 'x' can't be a trait parameter");
    matchParseError("class C final x = 1 end", "Only trait members can be 'final'");
    matchParseError("trait A end trait T needs A(1) end", "Remove these arguments: only a class's 'implements' list can pass arguments to a trait");
    matchParseError("class A end trait A end", "A class or trait named 'A' has already been declared in this module");
    matchParseError("class C function __create() end end", "Only traits can define '__create'; did you mean '__init'?");
    // A class implements its traits as its statement runs, so they come first, and so do the traits they need. The error
    // spans the class's header and a note the trait's.
    ParseResult later = matchParseError(
        "class C implements Later end\ntrait Later end",
        "Move this class below trait 'Later' (line 2): 'C' relies on 'Later' being fully initialized before its declaration",
        Location{{0, 0}, {0, 7}}
    );
    REQUIRE(!later.errors.empty());
    REQUIRE(later.errors[0].getNote());
    CHECK_EQ(later.errors[0].getNote()->location, Location{{1, 0}, {1, 11}});
    CHECK_EQ(later.errors[0].getNote()->message, "Move 'C' below this trait");

    matchParseError(
        "trait A needs B end\nclass C implements A end\ntrait B end",
        "Move this class below trait 'B' (line 3): 'C' relies on 'B' (needed by trait 'A') being fully initialized before its "
        "declaration"
    );
    matchParseError(
        "trait A needs B end\ntrait B needs Z end\nclass C implements A end\ntrait Z end",
        "Move this class below trait 'Z' (line 4): 'C' relies on 'Z' (needed by trait 'B') being fully initialized before its "
        "declaration"
    );
    CHECK_EQ(parse("trait A needs B end trait B needs A end trait D end class C implements A, D end")->body.size, 4);
    matchParseError("trait T expect function __create() end", "'__create' can't be expected");
    matchParseError("trait T(x) function __create() end end", "Traits with parameters can't define '__create'");
    matchParseError("trait T function __create(self) end end", "'__create' can't take 'self'");
    matchParseError("class C final function __implemented(cls) end end", "Only trait members can be 'final'");
    matchParseError("trait T function __implemented(cls) end end", "'__implemented' must be final: write 'final function __implemented'");
    matchParseError("trait T expect function __implemented(cls) end", "'__implemented' can't be expected");
    matchParseError("trait T final function __implemented(self) end end", "'__implemented' can't take 'self'; it's given the implementing class");
    matchParseError(
        "trait T final function __init(self) end end", "Traits can't define '__init'; give fields default values or trait parameters instead"
    );
    matchParseError("trait T expect function __init?(self) end", "An expected '__init' can't be optional");
    // a trait may expect a constructor, to construct its implementing classes
    CHECK_EQ(parse("trait T expect function __init(self, x: number) end")->body.size, 1);
}

// Luwu Traits (rfcs/classes/traits.md): the placement modifiers and the expectation targets
TEST_CASE_FIXTURE(Fixture, "member_placement_modifiers_parse")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    AstStatBlock* block = parse(R"(
        trait Animal
            expect class to implement shared species: string
            expect trait to implement scoped function encode(self)
            expect function make(): Animal
            shared sound = "..."
            static registry = {}
            own hooks = 0
            own function count() end
            shared final function describe(self) end
        end

        class Cat implements Animal
            shared species = "Felis catus"
            static const MAX = 10
            static function make() return Cat() end
            function helper(Self) end
            shared function both() end
            shared: number = 1
            static = 2
        end
    )");
    REQUIRE(block);
    REQUIRE(block->body.size == 2);

    AstStatClass* animal = block->body.data[0]->as<AstStatClass>();
    REQUIRE(animal);
    REQUIRE(animal->members.size == 8);

    const AstClassProperty* species = animal->members.data[0].get_if<AstClassProperty>();
    REQUIRE(species);
    CHECK(species->expectLocation);
    CHECK(species->expectTarget == AstClassExpectTarget::Class);
    CHECK(species->expectTargetLocation);
    CHECK(species->placement == kSharedPlacement);

    const AstClassMethod* encode = animal->members.data[1].get_if<AstClassMethod>();
    REQUIRE(encode);
    CHECK(encode->expectTarget == AstClassExpectTarget::Trait);
    CHECK(encode->scopedLocation);

    const AstClassProperty* hooks = animal->members.data[5].get_if<AstClassProperty>();
    REQUIRE(hooks);
    CHECK(hooks->placement == kOwnPlacement);

    const AstClassMethod* describe = animal->members.data[7].get_if<AstClassMethod>();
    REQUIRE(describe);
    CHECK(describe->placement == kSharedPlacement);
    CHECK(describe->finalLocation);

    AstStatClass* cat = block->body.data[1]->as<AstStatClass>();
    REQUIRE(cat);
    REQUIRE(cat->members.size == 7);

    const AstClassProperty* max = cat->members.data[1].get_if<AstClassProperty>();
    REQUIRE(max);
    CHECK(max->placement == kStaticPlacement);
    CHECK(max->isConst);

    // a modifier word is a member's name where no member follows it
    const AstClassProperty* namedShared = cat->members.data[5].get_if<AstClassProperty>();
    REQUIRE(namedShared);
    CHECK_EQ(std::string(namedShared->name.value), "shared");
    CHECK(namedShared->placement == PlacementWord::Objects);
    CHECK(!namedShared->placementLocation);

    const AstClassProperty* namedStatic = cat->members.data[6].get_if<AstClassProperty>();
    REQUIRE(namedStatic);
    CHECK_EQ(std::string(namedStatic->name.value), "static");
}

// Luwu Traits (rfcs/classes/traits.md): a class or trait value can have every metamethod but `__call`, since calling a
// class value constructs and calling a trait value runs `__create`
TEST_CASE_FIXTURE(Fixture, "value_metamethods_and_call")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    ParseResult ok = tryParse(R"(
class Registry
    static function __iter(Self) return next, {} end
    static function __add(Self, other) return other end
    function __eq(Self, other) return true end
end
trait Things
    own function __len(Self) return 1 end
end
    )");
    CHECK(ok.errors.empty());

    matchParseError(
        "class C static function __call(Self) end end",
        "'__call' can't be 'static': calling a class value constructs an object; write '__init' instead"
    );
    matchParseError(
        "class C function __call(Self) end end", "'__call' can't take 'Self': calling a class value constructs an object; write '__init' instead"
    );
    matchParseError(
        "trait T own function __call(trait) end end", "'__call' can't be 'own': calling a trait value runs '__create'; write '__create' instead"
    );

}

TEST_CASE_FIXTURE(Fixture, "member_modifiers_go_in_one_order")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    const std::string order =
        "modifiers go in the order expect, 'class to implement' or 'trait to implement', public or private, variant or associated, scoped, shared, "
        "static or own, final, const, position(n)";

    matchParseError("trait T public expect x: number end", "Write 'expect public' instead: " + order);
    matchParseError("trait T shared expect x: number end", "Write 'expect shared' instead: " + order);
    matchParseError("trait T final private function f(self) end end", "Write 'private final' instead: " + order);
    matchParseError("trait T private expect class to implement x: number end", "Write 'expect class to implement private' instead: " + order);
    matchParseError("class C const static x = 1 end", "Write 'static const' instead: " + order);
    matchParseError("trait T final shared x = 1 end", "Write 'shared final' instead: " + order);
    matchParseError("class C shared shared x = 1 end", "Remove the second 'shared'");
    matchParseError("class C shared static x = 1 end", "Remove 'static': this member is already 'shared'");
    matchParseError("class C public private x = 1 end", "Remove 'private': this member is already 'public'");
    matchParseError("trait T shared scoped x = 1 end", "Write 'scoped shared' instead: " + order);
    matchParseError("trait T scoped scoped x = 1 end", "Remove the second 'scoped'");
    CHECK_EQ(parse("trait T private scoped static const x = 1 end")->body.size, 1);
}

TEST_CASE_FIXTURE(Fixture, "member_modifier_exclusions")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    matchParseError("trait T own final function f() end end", "Remove 'final': nothing can override an 'own' member");
    matchParseError("trait T traitonly x = 1 end", "Write 'own' here: 'traitonly' isn't a modifier");
    matchParseError("trait T expect final function f(self) end", "Expected members can't be 'final'");
    matchParseError("trait T shared final const x = 1 end", "'final' fields are already const");
    CHECK_EQ(parse("trait T expect own x: number expect trait to implement own y: number expect class to implement own z: number end")->body.size, 1);
    matchParseError("trait T class to implement x: number end", "Write 'expect' before 'class to implement': it says who provides an expected member");
    matchParseError("trait T expect class to x: number end", "Expected 'implement' after 'class to', got 'x'");
    matchParseError("trait T expect class to override x: number end", "Write 'implement' here: 'class to implement'");

    // in a class, `own` means `static`
    CHECK_EQ(parse("class C own x = 1 own function f() end end")->body.size, 1);
    CHECK_EQ(parse("trait T expect scoped static x: number end class C implements T own T.x = 1 end")->body.size, 2);

    // `expect`, the override targets and `scoped` are only for traits
    matchParseError("class C expect class to implement x: number end", "Only traits can 'expect' members");
    matchParseError("class C scoped function f(self) end end", "Only traits can have 'scoped' members");
    // a class implementing traits that writes `scoped` is told how to fill a trait's scoped member
    matchParseError(
        "class C implements Animal scoped const species = 1 end",
        "Write 'Animal.species = value' to give a trait's scoped field its value: a class names the trait and leaves out 'scoped' and 'const'"
    );
    matchParseError(
        "class C implements Animal scoped function speak(self) end end",
        "Write 'function Animal.speak(...)' to implement a trait's scoped function: a class names the trait and leaves out 'scoped'"
    );
    matchParseError("class C implements A, B scoped x = 1 end", "Write 'Trait.x = value' to give a trait's scoped field its value: a class names the trait and leaves out 'scoped'");
    matchParseError("trait T scoped own x = 1 end", "Remove 'own': a scoped member is on each implementing class");

    // a parameter is a field of each object
    matchParseError("class C(n: number) shared n = 1 end", "'n' is a parameter, so it's a field of each object and can't be 'shared'");

    // the VM finds metamethods and constructors where they always are
    matchParseError("class C static function __tostring(self) end end", "A class value's '__tostring' takes the class as 'Self': name its first parameter 'Self'");
    matchParseError("class C shared function __init(self) end end", "'__init' can't be 'shared': Luwu always looks it up in the same place");
    CHECK_EQ(parse("trait T own function __create() end end")->body.size, 1);
}

// Luwu Traits (rfcs/classes/traits.md): `inherit(...)` spells a placement as the readers it has. A pattern a keyword spells
// gets that keyword's placement, and `inherit` alone still names a member.
TEST_CASE_FIXTURE(Fixture, "inherit_patterns_parse")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    AstStatBlock* block = parse(R"(
        trait Counter
            inherit(own & classes) count = 0
            inherit(own & classes & objects) kind = "counter"
            inherit(own) function registry() end
            inherit(objects) total = 0
            inherit = 1
        end

        class Cat
            inherit(classes) count = 0
            inherit(own & objects) label = "cat"
            function inherit(self) end
        end
    )");
    REQUIRE(block);
    REQUIRE(block->body.size == 2);

    AstStatClass* counter = block->body.data[0]->as<AstStatClass>();
    REQUIRE(counter);
    REQUIRE(counter->members.size == 5);

    const AstClassProperty* count = counter->members.data[0].get_if<AstClassProperty>();
    REQUIRE(count);
    REQUIRE(count->inheritPattern);
    CHECK(count->inheritPattern->placement == kStaticPlacement);
    REQUIRE(count->inheritPattern->words.size == 2);
    CHECK(count->inheritPattern->words.data[1].ampersandLocation);
    CHECK(count->placement == kStaticPlacement);
    CHECK(count->placementLocation == count->inheritPattern->location);

    const AstClassProperty* kind = counter->members.data[1].get_if<AstClassProperty>();
    REQUIRE(kind);
    CHECK(kind->placement == kSharedPlacement);

    const AstClassMethod* registry = counter->members.data[2].get_if<AstClassMethod>();
    REQUIRE(registry);
    CHECK(registry->placement == kOwnPlacement);

    // `inherit(objects)` is a field's default placement
    const AstClassProperty* total = counter->members.data[3].get_if<AstClassProperty>();
    REQUIRE(total);
    REQUIRE(total->inheritPattern);
    CHECK(total->placement == PlacementWord::Objects);
    CHECK(total->placementKeyword == PlacementKeyword::None);
    CHECK(total->placementLocation == total->inheritPattern->location);

    const AstClassProperty* namedInherit = counter->members.data[4].get_if<AstClassProperty>();
    REQUIRE(namedInherit);
    CHECK_EQ(std::string(namedInherit->name.value), "inherit");
    CHECK(!namedInherit->inheritPattern);


    // in a class, `own` and `classes` both mean the class value
    AstStatClass* cat = block->body.data[1]->as<AstStatClass>();
    REQUIRE(cat);
    REQUIRE(cat->members.size == 3);

    const AstClassProperty* catCount = cat->members.data[0].get_if<AstClassProperty>();
    REQUIRE(catCount);
    CHECK(catCount->placement == kStaticPlacement);

    const AstClassProperty* label = cat->members.data[1].get_if<AstClassProperty>();
    REQUIRE(label);
    CHECK(label->placement == kSharedPlacement);

    const AstClassMethod* inheritMethod = cat->members.data[2].get_if<AstClassMethod>();
    REQUIRE(inheritMethod);
    CHECK_EQ(std::string(inheritMethod->functionName.value), "inherit");
}

TEST_CASE_FIXTURE(Fixture, "inherit_pattern_errors")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    matchParseError("trait T inherit() x = 1 end", "Write at least one of 'own', 'classes', 'objects' or 'traits' in 'inherit()'");
    matchParseError("trait T inherit(own & own) x = 1 end", "Remove the second 'own'");
    matchParseError("trait T inherit(own own) x = 1 end", "Remove the second 'own'");
    matchParseError("trait T inherit(own classes) x = 1 end", "Write '&' between the words: 'own & classes'");
    matchParseError("trait T inherit(own & bogus) x = 1 end", "Expected 'own', 'classes', 'objects' or 'traits' in 'inherit(...)', got 'bogus'");
    matchParseError("trait T inherit(own &) x = 1 end", "Expected 'own', 'classes', 'objects' or 'traits' after '&', got ')'");
    matchParseError("class C static inherit(own) x = 1 end", "Remove 'inherit': this member is already 'static'");
    matchParseError("trait inherit end", "A trait can't be named 'inherit': it's a keyword in classes and traits");

    // a pattern's readers pass the first parameter: objects `self`, and the class value `Self`
    matchParseError(
        "trait T inherit(traits & classes) function f(self) end end",
        "'inherit(traits & classes)' can't take 'self': objects can't call it. Write 'function f(Self)' for a class method, or add 'objects'"
    );
    matchParseError(
        "class C inherit(own) function f(self) end end",
        "'inherit(own)' can't take 'self': objects can't call it. Write 'function f(Self)' for a class method, or add 'objects'"
    );
    matchParseError(
        "trait T inherit(objects) function f(Self) end end",
        "Remove 'objects': an object calling a class method would be passed as 'Self' in place of the class"
    );

    // `inherit(...)` mistaken for inheritance or a parameter list, joined wrongly, or written without its parentheses
    const std::string placementWords = " one or more placement words 'own', 'classes', 'objects' or 'traits' separated by '&'";
    matchParseError("trait T inherit(Animal) x = 1 end", "Did you mean 'T needs Animal'? The 'inherit' modifier only accepts" + placementWords);
    const std::string inClass = "Did you mean 'Cat implements Animal'? The 'inherit' modifier is mostly for traits and enums and accepts" + placementWords;
    matchParseError("class Cat inherit(Animal)\n x = 1\n end", inClass);
    matchParseError("class Cat\n inherit Animal\n x = 1\n end", inClass);

    // static analysis adds help on what the placement words mean
    ParseOptions analysis;
    analysis.analysisErrors = true;
    ParseResult helped = tryParse("class Cat inherit(Animal)\n x = 1\n end", analysis);
    REQUIRE(!helped.errors.empty());
    const std::string& helpedMessage = helped.errors[0].getMessage();
    CHECK(helpedMessage.rfind(inClass + "\n\nHelp (Placement words):\n", 0) == 0);
    CHECK(helpedMessage.find("after 'implements' in its header") != std::string::npos);

    // the fix moves the trait into the header when only whitespace separates the header and the pattern
    checkParseFix(
        "Write 'implements Animal' after the name",
        "trait Animal end\nclass Cat\n    inherit(Animal)\n    x = 1\nend",
        "trait Animal end\nclass Cat implements Animal\n    x = 1\nend"
    );
    checkParseFix("Write 'needs Animal' after the name", "trait Animal end\ntrait Pet inherit Animal end", "trait Animal end\ntrait Pet needs Animal end");
    checkParseFix(
        "Write 'implements Animal' after the name",
        "trait Animal end\nclass Cat(name: string)\n    inherit(Animal)\nend",
        "trait Animal end\nclass Cat(name: string) implements Animal\nend"
    );
    // a header listing traits, or a member before the pattern, would lose code to a one-edit fix
    CHECK_FALSE(applyParseFix("trait Animal end\ntrait Pet end\nclass Cat implements Pet\n    inherit(Animal)\nend", "Write 'implements Animal' after the name"));
    CHECK_FALSE(applyParseFix("trait Animal end\nclass Cat\n    x = 1\n    inherit(Animal)\nend", "Write 'implements Animal' after the name"));
    const std::string notParams = "'inherit(...)' takes placement patterns, not parameters: write 'own', 'classes', 'objects' or 'traits'";
    matchParseError("trait T inherit(name: string) x = 1 end", notParams);
    matchParseError("trait T inherit(name, age) x = 1 end", notParams);
    matchParseError("trait T inherit(own, classes) x = 1 end", "Write '&' instead of ',' between the words of 'inherit(...)'");
    matchParseError("trait T inherit(own and classes) x = 1 end", "Write '&' instead of 'and' between the words of 'inherit(...)'");
    const std::string noPatterns = "This 'inherit' modifier is missing its placement patterns";
    matchParseError("trait T inherit function f() end end", noPatterns + "; did you mean 'inherit(traits)'");
    matchParseError("trait T inherit own & classes x = 1 end", noPatterns + "; did you mean 'inherit(own & classes)'");
    matchParseError("class C inherit function f() end end", noPatterns);
    matchParseError("trait T inherits(own) x = 1 end", "Write 'inherit' here: 'inherits' isn't a modifier");

    // a parameter is a field of each object
    matchParseError("class C(inherit(own) name: string) end", "'name' is a parameter, so it's a field of each object and can't be 'inherit(own)'");
    matchParseError("class C(static name: string) end", "'name' is a parameter, so it's a field of each object and can't be 'static'");
    CHECK_EQ(parse("class C(inherit: number) function inherit_of(inherit) return inherit end end")->body.size, 1);

    // each mistake is reported once, and the member after it still parses
    for (const char* source : {
             "trait T inherit(name: string) x = 1\n y = 2\n end",
             "trait T inherit(own, classes) x = 1\n y = 2\n end",
             "trait T inherit function f() end\n y = 2\n end",
             "class C(inherit(own) name: string)\n y = 2\n end",
         })
    {
        ParseResult result = tryParse(source);
        CHECK_MESSAGE(result.errors.size() == 1, source);
    }

    // the patterns no keyword spells
    CHECK_EQ(parse("trait T inherit(classes) x = 1 inherit(own & objects) y = 2 inherit(objects) function f(self) end end")->body.size, 1);
    CHECK_EQ(parse("trait T inherit(traits) x = 1 inherit(own & traits) function f(Self) end end")->body.size, 1);
    matchParseError("class C inherit(own & traits) x = 1 end", "Remove 'traits': a class has no traits that need it, only a trait does");
    CHECK_EQ(parse("trait T expect inherit(traits) x: number expect trait to implement inherit(traits) function f(Self) end")->body.size, 1);
}

// Luwu Traits (rfcs/classes/traits.md): objects never read a static member, so it may share a name with an object field
TEST_CASE_FIXTURE(Fixture, "static_members_may_share_an_object_fields_name")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    AstStatBlock* block = parse(R"(
        class Counter
            static count = 0
            count = 5
            size = 2
            static function size() return 1 end
        end
        trait Tally
            tally = 0
            static tally = 0
        end
    )");
    REQUIRE(block);
    REQUIRE(block->body.size == 2);
    AstStatClass* counter = block->body.data[0]->as<AstStatClass>();
    REQUIRE(counter);
    CHECK_EQ(counter->members.size, 4);

    // `own` is a class-only placement, like `static` and `inherit(own)`
    CHECK_EQ(parse("class C own count = 0 count = 5 end")->body.size, 1);
    CHECK_EQ(parse("class C count = 5 inherit(own) count = 0 end")->body.size, 1);

    // objects would read both of these
    const std::string sharesWithField = "Duplicate class member 'count': only a 'static' member can share a name with an object field";
    matchParseError("class C count = 5 shared count = 0 end", sharesWithField);
    matchParseError("class C shared count = 0 count = 5 end", sharesWithField);
    matchParseError("class C count = 5 function count(self) end end", sharesWithField);

    // and the class value would read both of these
    matchParseError("class C static count = 0 static count = 1 end", "Duplicate class member 'count'");
    matchParseError(
        "class C static count = 0 function count(self) end end",
        "Duplicate class member 'count': 'C.count' would read both members. A method is shared with the class value unless it's written "
        "'inherit(objects) function count(self)'"
    );
    matchParseError(
        "class C static count = 0 shared count = 1 end",
        "Duplicate class member 'count': 'C.count' would read both members. Write 'inherit(objects)' in place of 'shared' to put the "
        "shared one on objects only"
    );
    matchParseError("class C count = 0 count = 1 end", "Duplicate class member 'count'");
    matchParseError("class C function count(Self) end function count() end end", "Duplicate class member 'count'");
}

// Luwu Traits (rfcs/classes/traits.md): members may share a name when no reader reads both: one only the class value reads
// and one only objects read
TEST_CASE_FIXTURE(Fixture, "members_only_objects_read_share_names_with_class_only_members")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    AstStatBlock* block = parse(R"(
        class Cat
            inherit(objects) function meow(self) end
            function meow(Self) end
            count = 5
            function count(Self) end
            size = 2
            function size() end
        end
        trait Speaker
            inherit(objects) function speak(self) end
            function speak(Self) end
        end
    )");
    REQUIRE(block);
    REQUIRE(block->body.size == 2);
    AstStatClass* cat = block->body.data[0]->as<AstStatClass>();
    REQUIRE(cat);
    CHECK_EQ(cat->members.size, 6);

    // a method is shared, so the class value reads it too
    matchParseError(
        "class Cat function meow(self) end function meow(Self) end end",
        "Duplicate class member 'meow': 'Cat.meow' would read both members. A method is shared with the class value unless it's "
        "written 'inherit(objects) function meow(self)'"
    );
    matchParseError(
        "trait Speaker function speak(Self) end function speak(self) end end",
        "Duplicate trait member 'speak': 'Speaker.speak' would read both members. A method is shared with the trait value unless "
        "it's written 'inherit(objects) function speak(self)'"
    );

    // objects read both of these
    matchParseError("class Cat inherit(objects) function meow(self) end meow = 1 end", "Duplicate class member 'meow'");
    matchParseError("class Cat(meow) inherit(objects) function meow(self) end end", "Duplicate class member 'meow'");
    CHECK_EQ(parse("class Cat(meow) function meow(Self) end end")->body.size, 1);
}

// Luwu Traits (rfcs/classes/traits.md): a trait scopes a field with `scoped`, and a class gives it a value qualified with the
// trait's name
TEST_CASE_FIXTURE(Fixture, "scoped_fields_parse")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    AstStatBlock* block = parse(R"(
        trait Animal
            expect scoped species: string
            scoped legs = 4
        end

        class Cat implements Animal, m.Plant
            Animal.species = "Felis Catus"
            m.Plant.kingdom: string = "Plantae"
        end
    )");
    REQUIRE(block);
    REQUIRE(block->body.size == 2);

    AstStatClass* animal = block->body.data[0]->as<AstStatClass>();
    REQUIRE(animal);
    const AstClassProperty* species = animal->members.data[0].get_if<AstClassProperty>();
    REQUIRE(species);
    CHECK(species->scopedLocation);
    CHECK(species->expectLocation);

    AstStatClass* cat = block->body.data[1]->as<AstStatClass>();
    REQUIRE(cat);
    REQUIRE(cat->members.size == 2);

    const AstClassProperty* catSpecies = cat->members.data[0].get_if<AstClassProperty>();
    REQUIRE(catSpecies);
    CHECK_EQ(std::string(catSpecies->name.value), "species");
    REQUIRE(catSpecies->qualifiedTrait);
    CHECK(catSpecies->qualifiedTrait->is<AstExprGlobal>());
    CHECK(!catSpecies->scopedLocation);
    CHECK(catSpecies->defaultValue);

    const AstClassProperty* kingdom = cat->members.data[1].get_if<AstClassProperty>();
    REQUIRE(kingdom);
    CHECK_EQ(std::string(kingdom->name.value), "kingdom");
    REQUIRE(kingdom->qualifiedTrait);
    CHECK(kingdom->qualifiedTrait->is<AstExprIndexName>());
    CHECK(kingdom->ty);
    CHECK(catSpecies->placement == PlacementWord::Objects);

    // the class spells the placement of a value on the class
    AstStatBlock* placed = parse(R"(
        class Cat implements Animal
            shared Animal.kind = "cat"
            static Animal.registry = {}
        end
    )");
    REQUIRE(placed);
    AstStatClass* placedCat = placed->body.data[0]->as<AstStatClass>();
    REQUIRE(placedCat);
    REQUIRE(placedCat->members.size == 2);
    const AstClassProperty* kind = placedCat->members.data[0].get_if<AstClassProperty>();
    const AstClassProperty* registry = placedCat->members.data[1].get_if<AstClassProperty>();
    REQUIRE(kind);
    REQUIRE(registry);
    CHECK(kind->placement == kSharedPlacement);
    CHECK(kind->placementLocation);
    CHECK(kind->qualifiedTrait);
    CHECK(registry->placement == kStaticPlacement);

    matchParseError("trait T end class C implements T T.x end", "'T.x' needs a value: write 'T.x = value'");
    matchParseError("trait T end class C implements T T.x = 1 T.x = 2 end", "Duplicate class member 'T.x'");
    matchParseError("trait T end class C implements T const T.x = 1 end", "Remove 'const': the trait declares 'T.x', and a class only gives it a value");
    matchParseError("class C T.x = 1 end", "Expected 'end' (to close 'class' at line 1), got 'T'");
}

// Luwu Traits (rfcs/classes/traits.md): `__ok` is the one field whose name starts with `__`, in any placement
TEST_CASE_FIXTURE(Fixture, "ok_is_the_only_field_starting_with_underscores")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    AstStatBlock* block = parse(R"(
        class Request
            private __ok = false
            private static __ok = true
        end
        class Failure
            private shared const __ok = false
        end
        trait Fallible
            private __ok = true
        end
    )");
    REQUIRE(block);
    CHECK_EQ(block->body.size, 3);

    matchParseError("class C __okay = 1 end", "Class fields cannot start with '__'");
    matchParseError("class C static __ok_ = 1 end", "Class fields cannot start with '__'");
    matchParseError("trait T __oks = 1 end", "Trait fields cannot start with '__'");
    matchParseError(
        "class C private shared __ok = 1 private static __ok = 2 end",
        "Duplicate class member '__ok': 'C.__ok' would read both members. Write 'inherit(objects)' in place of 'shared' to put the "
        "shared one on objects only"
    );
}

// Luwu Classes (rfcs/classes): a name the language gives a meaning takes only the access specifier its registry entry allows.
// Operators work wherever their object goes, so they're public, and `__ok` is private so only its class decides it.
// Luwu opaque values: a class is opaque by implementing `class.Opaque`, never by declaring its mark
TEST_CASE_FIXTURE(Fixture, "opaque_marks_come_from_the_builtin_trait")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    AstStatBlock* block = parse(R"(
        class Vault implements class.Opaque
            private secret = "hidden"
        end
    )");
    REQUIRE(block);

    const char* message = "Implement the builtin trait 'class.Opaque' to mark this class as non-reflectable";
    matchParseError("class C private const __opaque = true end", message);
    matchParseError("trait T private final __opaque = true end", message);
    matchParseError("class C __opaque = true end", message);
}

TEST_CASE_FIXTURE(Fixture, "special_names_take_only_the_access_they_allow")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    AstStatBlock* block = parse(R"(
        class Money
            public cents: number
            private function __tostring(self): string
                return "Money"
            end
            private function __tostring(Self): string
                return "class Money"
            end
            public function __add(self, other: Money): Money
                return Money { cents = self.cents + other.cents }
            end
            private function __init(self, cents: number)
                self.cents = cents
            end
        end
        trait Shown
            private function __tostring(self): string
                return "Shown"
            end
            public function __eq(self, other): boolean
                return true
            end
        end
    )");
    REQUIRE(block);
    CHECK_EQ(block->body.size, 2);

    matchParseError(
        "class C private function __add(self, other) end end",
        "Operator overload '__add' may not be 'private'; use 'public' explicitly or by omitting an access specifier. If you need "
        "to enforce private access, write a 'private function add(self, other)' instead"
    );
    matchParseError(
        "class C private function __call(self, ...) end end",
        "Operator overload '__call' may not be 'private'; use 'public' explicitly or by omitting an access specifier. If you need "
        "to enforce private access, write a 'private function call(self, ...)' instead"
    );
    matchParseError(
        "trait T private function __eq(self, other) end end",
        "Operator overload '__eq' may not be 'private'; use 'public' explicitly or by omitting an access specifier. If you need "
        "to enforce private access, write a 'private function eq(self, other)' instead"
    );
    matchParseError(
        "class C __ok = true end",
        "The '__ok' field or function must be 'private'; consider 'private const __ok = false' unless objects of your class change "
        "ok-status over time"
    );
    matchParseError(
        "class C public static __ok = true end",
        "The '__ok' field or function must be 'private'; consider 'private static const __ok = false' unless your class changes "
        "ok-status over time"
    );
    matchParseError(
        "trait T shared __ok = true end",
        "The '__ok' field or function must be 'private'; consider 'private shared const __ok = false' unless your class changes "
        "ok-status over time"
    );
}

TEST_CASE_FIXTURE(Fixture, "const_is_never_a_function_modifier")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    matchParseError("class C shared const function f() end end", "Functions in a class are always const; remove 'const' here");
    matchParseError("trait T own const function f() end end", "Functions in a trait are always const; remove 'const' here");
    matchParseError("trait T shared const function f() end end", "Functions in a trait are always const; remove 'const' here");

    // written first, `const` is out of order too, and still not a function's modifier
    ParseResult result = tryParse("class C const shared function f() end end");
    REQUIRE(result.errors.size() == 2);
    CHECK(result.errors[0].getMessage().find("Write 'shared const' instead") == 0);
    CHECK_EQ(result.errors[1].getMessage(), "Functions in a class are always const; remove 'const' here");
}

// Luwu Traits (rfcs/classes/traits.md): a trait scopes a function with `scoped`, and nothing else declares a member through
// `Self`
TEST_CASE_FIXTURE(Fixture, "self_qualified_members_are_plain_parse_errors")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    CHECK(!tryParse("trait T function Self.f(self) end end").errors.empty());
    CHECK(!tryParse("trait T Self.x = 1 end").errors.empty());
    CHECK(!tryParse("class C Self.x = 1 end").errors.empty());
}

TEST_CASE_FIXTURE(Fixture, "an_unterminated_trait_ends_at_the_next_declaration")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    ParseResult result = tryParse(R"(
trait Started
trait Next
    function f(self) end
end
export class C implements Next
end
)");

    // only the missing `end`: `Next` and `C` parse as declarations of their own, not as members of `Started`
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.errors[0].getMessage(), "Expected 'end' (to close 'trait' at line 2), got 'trait'");
    REQUIRE_EQ(result.root->body.size, 3);
    AstStatClass* next = result.root->body.data[1]->as<AstStatClass>();
    REQUIRE(next);
    CHECK_EQ(next->members.size, 1);
}

// Luwu Tags (rfcs/tags.md): a trait may have a member for objects and one for tags with the same name, but not two for tags
TEST_CASE_FIXTURE(Fixture, "trait_members_of_one_name_for_tags_and_objects")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuTags, true}};

    AstStatBlock* block = parse("trait T inherit(objects) function f(self) end inherit(tags) function f(self) end static function f() end end");
    REQUIRE(block);

    matchParseError("trait T inherit(tags) function f(self) end inherit(tags) function f(self) end end", "Duplicate trait member 'f'");
    matchParseError("trait T inherit(objects & tags) function f(self) end inherit(tags) function f(self) end end", "Duplicate trait member 'f'");
    matchParseError("tag T(x: number) with inherit(classes & tags) function f(self) end inherit(tags) function f(self) end end", "Duplicate tag member 'f'");
}

TEST_CASE_FIXTURE(Fixture, "trait_parse_errors_say_trait")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    matchParseError("trait T(...) end", "A trait's parameter list cannot be variadic");
    matchParseError("trait T x = 1 x = 2 end", "Duplicate trait member 'x'");
    matchParseError("trait T __x = 1 end", "Trait fields cannot start with '__'");
    matchParseError("trait T const function f(self) end end", "Functions in a trait are always const; remove 'const' here");
}

// `trait` stays an ordinary name outside a declaration
TEST_CASE_FIXTURE(Fixture, "trait_is_a_contextual_keyword")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    AstStatBlock* block = parse(R"(
        local trait = 1
        trait = trait + 1
        local t = { trait = trait }
        print(trait)
    )");
    REQUIRE(block);
    CHECK_EQ(block->body.size, 4);
}

TEST_CASE_FIXTURE(Fixture, "classes_cannot_be_shadowed_by_classes")
{
    ScopedFastFlag _{FFlag::LuwuClasses, true};

    matchParseError(
        R"(
        class Foobar
        end

        class Foobar
        end
    )",
        "A class named 'Foobar' has already been declared in this module"
    );
}

TEST_CASE_FIXTURE(Fixture, "classes_cannot_be_shadowed_by_classes_with_local_between")
{
    ScopedFastFlag _{FFlag::LuwuClasses, true};
    // a local with a class's name is a syntax error with this flag
    ScopedFastFlag finalBindings{FFlag::DebugLuwuFinalBindings, false};

    matchParseError(
        R"(
        class Foobar
        end

        local Foobar

        class Foobar
        end
    )",
        "A class named 'Foobar' has already been declared in this module"
    );
}

TEST_CASE_FIXTURE(Fixture, "classes_can_be_shadowed_by_locals")
{
    ScopedFastFlag _{FFlag::LuwuClasses, true};
    // a local with a class's name is a syntax error with this flag
    ScopedFastFlag finalBindings{FFlag::DebugLuwuFinalBindings, false};

    ParseResult result = tryParse(R"(
        class Foobar
        end

        -- This is legal: the rule is that there is exactly one class with a
        -- given name, but we can shadow it with a local.
        local Foobar
    )");

    CHECK(result.errors.empty());
}

TEST_CASE_FIXTURE(Fixture, "classes_cannot_have_members_named_public")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // rfcs/classes: a member named after an access specifier is rejected, both where it reads as a
    // member name outright and where a qualifier precedes it.
    ParseResult result = tryParse(R"(
        class Foobar
            function public() end
        end

        class Barbaz
            public public
        end
    )");

    CHECK_EQ(result.errors.size(), 2);
}

TEST_CASE_FIXTURE(Fixture, "classes_nested_and_repeated")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::DebugLuwuClassesInFunctions, true}};

    ParseResult result = tryParse(R"(
        class Foo
        end
        if true then
            class Foo
            end
        end
    )");

    // a class in a block is a local of the block, which shadows the top-level one
    CHECK_EQ(result.errors.size(), 0);
}

// The declaration still parses. The code after it gets no errors.
TEST_CASE_FIXTURE(Fixture, "a_class_in_a_block_needs_its_flag")
{
    ScopedFastFlag flags[] = {
        {FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuTags, true}, {FFlag::DebugLuwuClassesInFunctions, false}
    };

    for (const char* source : {
             "do\n    class Foo\n    end\n    print(Foo())\nend",
             "do\n    trait Foo\n    end\n    print(Foo)\nend",
             "local function f()\n    tag Foo with\n    end\n    return Foo\nend",
         })
    {
        CAPTURE(source);
        ParseResult result = tryParse(source);
        REQUIRE_EQ(result.errors.size(), 1);
        CHECK_EQ(result.errors[0].getLocation().begin.line, 1);
        CHECK(result.errors[0].getMessage().find("DebugLuwuClassesInFunctions") != std::string::npos);
    }

    CHECK(tryParse("local function f()\n    tag Foo\n    return Foo\nend").errors.empty());
}

TEST_CASE_FIXTURE(Fixture, "a_block_declares_a_class_name_once")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::DebugLuwuClassesInFunctions, true}};

    ParseResult result = tryParse(R"(
        do
            class Foo
            end
            class Foo
            end
        end
    )");

    REQUIRE(result.errors.size() == 1);
    CHECK_EQ(4, result.errors[0].getLocation().begin.line);
}

TEST_CASE_FIXTURE(Fixture, "a_class_in_a_block_is_read_through_its_local")
{
    ScopedFastFlag finalBindings{FFlag::DebugLuwuFinalBindings, false};
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::DebugLuwuClassesInFunctions, true}};

    ParseResult result = tryParse(R"(
        do
            local before = Foo
            class Foo
            end
            local after = Foo
        end
    )");

    REQUIRE(result.errors.empty());
    AstStatBlock* block = result.root->body.data[0]->as<AstStatBlock>();
    REQUIRE(block);
    AstStatClass* cls = block->body.data[1]->as<AstStatClass>();
    REQUIRE(cls);
    CHECK(cls->isBlockScoped());

    for (size_t i : {0, 2})
    {
        AstStatLocal* stat = block->body.data[i]->as<AstStatLocal>();
        REQUIRE(stat);
        AstExprLocal* read = stat->values.data[0]->as<AstExprLocal>();
        REQUIRE(read);
        CHECK(read->local == cls->name);
    }
}

/// Every pair of declarations with one name in one block is refused. An inner block may reuse the name.
TEST_CASE_FIXTURE(Fixture, "a_block_declares_a_name_once_whatever_its_kind")
{
    ScopedFastFlag finalBindings{FFlag::DebugLuwuFinalBindings, false};
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuTags, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::DebugLuwuClassesInFunctions, true},
    };

    const std::vector<std::string> declarations = {
        "class Pip end",
        "trait Pip end",
        "enum Pip tag Only end",
        "tag Pip",
        "tag Pip(value: number)",
        "tag Pip with end",
        "tag First, Pip",
        "tag Pip, Last",
    };

    for (const std::string& first : declarations)
    {
        for (const std::string& second : declarations)
        {
            CAPTURE(first);
            CAPTURE(second);
            // "First" and "Last" would be declared twice too
            bool sameList = first == second && first.find(',') != std::string::npos;

            for (const char* opener : {"do", "local function f()", "for _ = 1, 2 do", "if f() then"})
            {
                ParseResult result = tryParse(std::string(opener) + "\n" + first + "\n" + second + "\nend");
                REQUIRE_EQ(result.errors.size(), sameList ? 2 : 1);
                for (const ParseError& error : result.errors)
                {
                    CHECK_EQ(error.getLocation().begin.line, 2);
                    CHECK(error.getMessage().find("is also declared on line 2") != std::string::npos);
                }
            }

            CHECK(tryParse("do\n" + first + "\ndo\n" + second + "\nend\nend").errors.empty());
            CHECK(tryParse("do\n" + first + "\nend\ndo\n" + second + "\nend").errors.empty());
        }
    }

    ParseResult list = tryParse("do\ntag Pip, Other, Pip\nend");
    REQUIRE_EQ(list.errors.size(), 1);
    CHECK(list.errors[0].getMessage().find("('Pip' is also declared on line 2)") != std::string::npos);

    // variables may share the name
    CHECK(tryParse("do\nlocal Pip = 1\ntag Pip\nend").errors.empty());
    CHECK(tryParse("do\ntag Pip\nlocal Pip = 1\nend").errors.empty());
}

/// Code above a tag reads the tag's local, and the parser records whether any does.
TEST_CASE_FIXTURE(Fixture, "a_tag_in_a_block_is_read_through_its_local")
{
    ScopedFastFlag finalBindings{FFlag::DebugLuwuFinalBindings, false};
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::DebugLuwuTags, true}};

    ParseResult result = tryParse(R"(
        do
            local before = Foo
            tag Foo, Bar
            local after = Bar
        end
    )");

    REQUIRE(result.errors.empty());
    AstStatBlock* block = result.root->body.data[0]->as<AstStatBlock>();
    REQUIRE(block);
    REQUIRE_EQ(block->body.size, 4);
    AstStatClass* foo = block->body.data[1]->as<AstStatClass>();
    AstStatClass* bar = block->body.data[2]->as<AstStatClass>();
    REQUIRE(foo);
    REQUIRE(bar);
    AstExprLocal* read = block->body.data[0]->as<AstStatLocal>()->values.data[0]->as<AstExprLocal>();
    REQUIRE(read);
    CHECK(read->local == foo->name);
    CHECK(foo->name->hoistedUntil);
    CHECK(!bar->name->hoistedUntil);
}

/// Typing a second declaration reports nothing in the code around it.
TEST_CASE_FIXTURE(Fixture, "typing_a_tag_below_the_code_that_reads_it")
{
    ScopedFastFlag finalBindings{FFlag::DebugLuwuFinalBindings, false};
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::DebugLuwuTags, true}};

    checkTypewriting(*this, "do\n    local _ = Stop\n    tag Stop\n", "    tag Stopped, Go", "\nend\nreturn 1\n");
}

// Luwu: `obj:` with no method name yet reports only the missing name, not the missing arguments too. Found by the
// typewriter tests.
TEST_CASE_FIXTURE(Fixture, "method_call_missing_its_name_reports_one_error")
{
    ParseResult result = tryParse(R"(
local n = obj:
local unrelated = 1
)");
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.errors[0].getMessage(), "Expected identifier when parsing method name, got 'local'");
}

// Luwu: a block missing its `then` or `do` names its own keyword in the "Expected 'end'" error, not the token that stood
// where the `then` or `do` should have been. Found by the typewriter tests.
TEST_CASE_FIXTURE(Fixture, "block_missing_then_or_do_names_its_keyword_in_the_end_error")
{
    for (const char* source : {"if x\nlocal y = 1\n", "while x\nlocal y = 1\n", "for i = 1, 2\nlocal y = 1\n", "for k in t\nlocal y = 1\n"})
    {
        INFO(source);
        ParseResult result = tryParse(source);
        REQUIRE_EQ(result.errors.size(), 2);
        CHECK(result.errors[1].getMessage().find("to close 'local'") == std::string::npos);
    }

    ParseResult result = tryParse("if x\nlocal y = 1\n");
    REQUIRE_EQ(result.errors.size(), 2);
    CHECK_EQ(result.errors[1].getMessage(), "Expected 'end' (to close 'if' at line 1), got <eof>");
}

// Luwu Classes (rfcs/classes): a class with a syntax error reports only that, not its members' access specifiers.
// Found by the typewriter tests: `private` with no name after it yet also reported every other parameter as needing one.
TEST_CASE_FIXTURE(Fixture, "half_typed_class_reports_only_its_syntax_error")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    ParseResult result = tryParse(R"(
class Cat(public name: string, private)
end
)");
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.errors[0].getMessage(), "Fields are not allowed to be named 'private'");
}

TEST_CASE_FIXTURE(Fixture, "non_exported_class")
{
    ScopedFastFlag _{FFlag::LuwuClasses, true};

    ParseResult result = tryParse(R"(
        class Foo
        end
    )");

    CHECK(result.errors.size() == 0);

    AstStatBlock* block = result.root;
    REQUIRE(block->body.size == 1);

    AstStatClass* classDecl = block->body.data[0]->as<AstStatClass>();
    REQUIRE(classDecl != nullptr);
    CHECK(!classDecl->exported);
}

TEST_CASE_FIXTURE(Fixture, "export_class")
{
    ScopedFastFlag _{FFlag::LuwuClasses, true};

    ParseResult result = tryParse(R"(
        export class Foo
        end
    )");

    CHECK(result.errors.size() == 0);

    AstStatBlock* block = result.root;
    REQUIRE(block->body.size == 1);

    AstStatClass* classDecl = block->body.data[0]->as<AstStatClass>();
    REQUIRE(classDecl != nullptr);
    CHECK(classDecl->exported);
}

TEST_CASE_FIXTURE(Fixture, "expr_group_with_cst")
{
    ParseOptions parseOptions;
    parseOptions.storeCstData = true;

    ParseResult result = parseEx(
        R"(
        local a = (1 + 2)
    )",
        parseOptions
    );
    REQUIRE(result.root);

    REQUIRE_EQ(result.root->body.size, 1);
    auto local = result.root->body.data[0]->as<AstStatLocal>();
    REQUIRE(local);
    REQUIRE_EQ(local->values.size, 1);
    auto group = local->values.data[0]->as<AstExprGroup>();
    REQUIRE(group);

    const auto baseCstNode = result.cstNodeMap.find(group);
    REQUIRE(baseCstNode);
    const auto cstNode = (*baseCstNode)->as<CstExprGroup>();
    REQUIRE(cstNode);
    CHECK_EQ(cstNode->closePosition, Position{1, 24});
}

TEST_CASE_FIXTURE(Fixture, "type_group_with_cst")
{
    ParseOptions parseOptions;
    parseOptions.storeCstData = true;

    ParseResult result = parseEx(
        R"(
        type t = (number)
    )",
        parseOptions
    );
    REQUIRE(result.root);

    REQUIRE_EQ(result.root->body.size, 1);
    auto typeAlias = result.root->body.data[0]->as<AstStatTypeAlias>();
    REQUIRE(typeAlias);
    auto group = typeAlias->type->as<AstTypeGroup>();
    REQUIRE(group);

    const auto baseCstNode = result.cstNodeMap.find(group);
    REQUIRE(baseCstNode);
    const auto cstNode = (*baseCstNode)->as<CstTypeGroup>();
    REQUIRE(cstNode);
    CHECK_EQ(cstNode->closePosition, Position{1, 24});
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a visitor sees a pattern as it's written. Every read of a
// local is written where it's read, and every name a pattern or a `case` binds is declared where it's written, so tools
// that look things up by position (references, rename, hover) find what's there.
// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `is <pattern>` in a position tests the value there and
// binds nothing, like `_ is <pattern>`. A name in a position always binds.
TEST_CASE_FIXTURE(Fixture, "is_patterns_in_positions_bind_nothing")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuMatchExpressions, true},
    };

    ParseResult result = tryParse(R"(
local Box, Foo, r = ...
if r is Box(is Box(inner is string)) then print(inner) end
if r is Box(_ is string) then end
if r is Box(is not nil) then end
if r is Box(const Foo) then print(Foo) end
)");
    REQUIRE(result.errors.empty());

    struct Patterns : AstVisitor
    {
        std::vector<AstExprMatchPattern*> found;

        bool visit(AstExprMatchPattern* node) override
        {
            if (node->value)
                found.push_back(node);
            return true;
        }
    };
    Patterns patterns;
    result.root->visit(&patterns);
    REQUIRE_EQ(patterns.found.size(), 4);

    auto element = [&](size_t i) -> const AstDestructurePattern&
    {
        const AstDestructurePattern* fields = patterns.found[i]->alternatives.data[0].fields;
        REQUIRE(fields);
        REQUIRE_EQ(fields->fields.size, 1);
        return fields->fields.data[0].target;
    };

    const AstDestructurePattern& tested = element(0);
    CHECK_EQ(tested.local->name, kDestructuredLocalName);
    REQUIRE(tested.test);
    CHECK_FALSE(tested.placeholder);

    const AstDestructurePattern& placeholder = element(1);
    CHECK_EQ(placeholder.local->name, kDestructuredLocalName);
    CHECK(placeholder.test);
    REQUIRE(placeholder.placeholder);
    CHECK_EQ(*placeholder.placeholder, Location(Position(3, 12), Position(3, 13)));

    CHECK(element(2).test);
    CHECK_EQ(element(3).local->name, "Foo");
    CHECK_FALSE(element(3).test);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a pattern in a position can leave out its `is` when it
// can't be read as a name to bind
TEST_CASE_FIXTURE(Fixture, "patterns_in_positions_without_is")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuMatchExpressions, true},
    };

    for (const char* pattern :
         {"Ok(c)",
          "Some(Cat(name))",
          "Some(Cat {name, age as Some(years)})",
          "Some(is string)",
          "Some(function)",
          "Some(is none, nil, true, -1, 'text')",
          "Some(is 1 | 2 | string)",
          "Some(Error.NotFound)",
          "Some(Error.NotFound(path) | Error.Denied(path))",
          "Box {cause as Error.NotFound}",
          "Box {cause as is Some(inner)}",
          "Some(const name, local age is number)",
          "Box {const name, local age is number, cause as local why, key as const kept is string}",
          "Box {const as field}",
          "Some(inner.{x}, other.(y))"})
    {
        CAPTURE(pattern);
        ParseResult result = tryParse(std::string("local v = ...\nif v is ") + pattern + " then end");
        CHECK(result.errors.empty());
    }

    matchParseError("local x = ...\nlocal ok = x is .(give)", "'give' is a keyword and can't name a variable in a pattern");
    matchParseError(
        "local r, Box = ...\nlocal ok = r is Box(is)",
        "Did you forget the type or value to test against? Binding a variable named 'is' within a pattern is likely a mistake"
    );
    matchParseError(
        "local v = ...\nif v is Box {local age as years} then end",
        "Write 'local' after 'as', before the name it binds: 'age as local name'",
        Location{{1, 13}, {1, 18}}
    );

    // outside a pattern, these are ordinary names
    CHECK(tryParse("local t = ...\nlocal .(string, none) = t").errors.empty());
    matchParseError("local t = ...\nlocal .(1) = t", "Expected a name or a pattern in the positional pattern, got '1'");
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a name in a position that's already something else is an
// error. Each thing it can mean has a fix.
TEST_CASE_FIXTURE(Fixture, "a_taken_name_in_a_position_is_an_error")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuMatchExpressions, true},
    };

    auto errorsOf = [&](const std::string& pattern)
    {
        return tryParse("const limit = 5\nlocal v = ...\nif v is " + pattern + " then end\nclass Cat end\ntrait Named end").errors;
    };

    std::vector<ParseError> bare = errorsOf("Some(limit)");
    REQUIRE_EQ(bare.size(), 1);
    CHECK_EQ(bare[0].getMessage(), "Did you mean 'is limit'? 'limit' is already a const declared at line 1. Write 'const limit' to bind a new 'limit' anyway");
    CHECK_EQ(bare[0].getLocation(), Location{{2, 13}, {2, 18}});
    REQUIRE_EQ(bare[0].getFixes().size(), 2);
    CHECK_EQ(bare[0].getFixes()[0].replacement, "is ");
    CHECK_EQ(bare[0].getFixes()[1].replacement, "const ");

    std::vector<ParseError> tested = errorsOf("Some(limit is number)");
    REQUIRE_EQ(tested.size(), 1);
    REQUIRE_EQ(tested[0].getFixes().size(), 1);
    CHECK_EQ(tested[0].getFixes()[0].replacement, "const ");

    std::vector<ParseError> trait = errorsOf("Some(Named)");
    REQUIRE_EQ(trait.size(), 1);
    CHECK_EQ(trait[0].getFixes()[0].replacement, "implements ");

    // a name that binds has no alternatives
    std::vector<ParseError> alternatives = errorsOf("Some(Cat | limit)");
    REQUIRE_EQ(alternatives.size(), 1);
    REQUIRE_EQ(alternatives[0].getFixes().size(), 1);
    CHECK_EQ(alternatives[0].getFixes()[0].replacement, "is ");
    CHECK(errorsOf("Some(is Cat | limit)").empty());

    // classes declared later, reserved names, a bundle's rest, and a renamed field
    for (const char* pattern : {"Some(Cat)", "Some(None)", "Some(string is number)", ".(a, .. as limit)", "Box {value as limit}"})
    {
        CAPTURE(pattern);
        CHECK_EQ(errorsOf(pattern).size(), 1);
    }

    // a field is named after what it reads
    for (const char* pattern :
         {"Box {limit}", "Box {limit is number}", "Some(const limit)", "Some(local limit is number)", ".(a, .. as const limit)", "Some(_, _)"})
    {
        CAPTURE(pattern);
        CHECK(errorsOf(pattern).empty());
    }
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a builtin type's name in a position needs `is`. The name is
// declared, so using it is no second error.
TEST_CASE_FIXTURE(Fixture, "a_builtin_type_in_a_position_needs_is")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuMatchExpressions, true},
    };

    auto errorsOf = [&](const std::string& pattern)
    {
        return tryParse("local v, string = ...\nif v is " + pattern + " then\n    print(number)\nend\n").errors;
    };

    std::vector<ParseError> single = errorsOf("Some(number)");
    REQUIRE_EQ(single.size(), 1);
    CHECK_EQ(single[0].getLocation(), Location{{1, 13}, {1, 19}});
    CHECK_NE(single[0].getMessage().find("'is number'"), std::string::npos);
    CHECK_NE(single[0].getMessage().find("'const number'"), std::string::npos);
    REQUIRE_EQ(single[0].getFixes().size(), 2);
    CHECK_EQ(single[0].getFixes()[0].replacement, "is ");
    CHECK_EQ(single[0].getFixes()[1].replacement, "const ");

    // alternatives take one `is` before the first
    for (const char* pattern : {"Some(nil | number)", "Some(number | 'text')", "Box {value as nil | number}"})
    {
        CAPTURE(pattern);
        std::vector<ParseError> alternatives = errorsOf(pattern);
        REQUIRE_EQ(alternatives.size(), 1);
        REQUIRE_EQ(alternatives[0].getFixes().size(), 1);
        CHECK_EQ(alternatives[0].getFixes()[0].replacement, "is ");
    }

    for (const char* pattern : {"Box {value as number}", "Some(Some(none))", ".(table, 1)", "Some(a, boolean)", "Some(_, buffer)"})
    {
        CAPTURE(pattern);
        CHECK_EQ(errorsOf(pattern).size(), 1);
    }

    // a field is named after what it reads, and the rest can't be a name
    for (const char* pattern :
         {"Box {number}", "Box {number is 1}", "Some(const number)", "Some(local number)", "Some(is number | nil)", "Some(function)"})
    {
        CAPTURE(pattern);
        CHECK(errorsOf(pattern).empty());
    }
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): typing a positional pattern with `is` in each position
// never passes through a state that reports these errors
TEST_CASE_FIXTURE(BuiltinsFixture, "patterns_in_positions_typewriting")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuMatchExpressions, true},
    };

    checkTypewriting(*this, "local pair = ...\n", "local ok = pair is .(is \"a\", is 1)", "\nreturn pair\n");
    checkTypewriting(*this, "local pair = ...\n", "local ok = pair is .(\"a\", 1)", "\nreturn pair\n");
}

TEST_CASE_FIXTURE(Fixture, "patterns_hold_only_what_was_written")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuMatchExpressions, true},
    };

    const std::string source = R"(
class Cat(public name: unknown, public age: unknown)
end
local function f(outcome: unknown, node: unknown)
    if outcome is Cat(name is string, age) then
        print(name, age)
    end
    if node is Cat {name} | Cat(name, age is number) then
        print(name, age)
    end
    if f(outcome, node) is Cat {name} then
        print(name)
    end
    return match outcome
        case found is Cat(n) when n ~= nil then found
        case err implements Named then err
        case is 1 | "two" | nil then outcome
        else node
end
)";

    ParseResult result = tryParse(source);
    REQUIRE(result.errors.empty());

    struct Reads : AstVisitor
    {
        std::vector<AstExprLocal*> reads;
        std::vector<AstLocal*> declared;

        // what a tool sees, which is the code as written, not the clauses a pattern makes
        bool visitsPatternClauses() const override
        {
            return false;
        }

        bool visit(AstExprLocal* node) override
        {
            reads.push_back(node);
            return true;
        }

        bool visit(AstExprMatchPattern* node) override
        {
            for (const AstPatternAlternative& alternative : node->alternatives)
            {
                if (alternative.fields)
                    collect(*alternative.fields);
            }
            return true;
        }

        bool visit(AstExprMatch* node) override
        {
            for (const AstMatchArm& arm : node->arms)
            {
                if (arm.binding)
                    declared.push_back(arm.binding);
            }
            return true;
        }

        void collect(const AstDestructurePattern& pattern)
        {
            for (const AstDestructureField& field : pattern.fields)
            {
                if (field.target.local->name != kDestructuredLocalName)
                    declared.push_back(field.target.local);
                collect(field.target);
            }
        }
    };

    Reads reads;
    result.root->visit(&reads);

    std::vector<std::string_view> lines = Luau::split(source, '\n');
    auto writtenAt = [&](const Location& location)
    {
        REQUIRE(location.begin.line == location.end.line);
        std::string_view line = lines.at(location.begin.line);
        return std::string(line.substr(location.begin.column, location.end.column - location.begin.column));
    };

    CHECK(reads.reads.size() > 0);
    for (AstExprLocal* read : reads.reads)
        CHECK_EQ(writtenAt(read->location), std::string(read->local->name.value));

    // found and err, then name, age, name, name, age, name and n
    CHECK_EQ(reads.declared.size(), 9);
    for (AstLocal* local : reads.declared)
        CHECK_EQ(writtenAt(local->location), std::string(local->name.value));
}
TEST_SUITE_END();

TEST_SUITE_BEGIN("ParseErrorRecovery");

TEST_CASE_FIXTURE(Fixture, "multiple_parse_errors")
{
    try
    {
        parse(R"(
local a = 3 * (
return a +
)");
        FAIL("Expected ParseErrors to be thrown");
    }
    catch (const Luau::ParseErrors& e)
    {
        CHECK_EQ(2, e.getErrors().size());
    }
}

// Luwu: a `type Name` with nothing after it doesn't take the next line's statement as its type
TEST_CASE_FIXTURE(Fixture, "unfinished_type_alias_leaves_the_next_statement_alone")
{
    try
    {
        parse(R"(
type Validator
local function f(x: number): number
    return x
end
type Same number
return f
)");
        FAIL("Expected ParseErrors to be thrown");
    }
    catch (const Luau::ParseErrors& e)
    {
        // the unfinished alias, and `number` on the same line as `type Same`, which stays its type
        REQUIRE_EQ(2, e.getErrors().size());
        CHECK_EQ("Expected '=' when parsing type alias, got 'local'", e.getErrors()[0].getMessage());
        CHECK_EQ(Location{{2, 0}, {2, 5}}, e.getErrors()[0].getLocation());
        CHECK_EQ("Expected '=' when parsing type alias, got 'number'", e.getErrors()[1].getMessage());
    }
}

// check that we are not skipping tokens that weren't processed at all
TEST_CASE_FIXTURE(Fixture, "statement_error_recovery_expected")
{
    try
    {
        parse(R"(
function a(a, b) return a + b end
some
a(2, 5)
)");
        FAIL("Expected ParseErrors to be thrown");
    }
    catch (const Luau::ParseErrors& e)
    {
        CHECK_EQ(1, e.getErrors().size());
    }
}

TEST_CASE_FIXTURE(Fixture, "statement_error_recovery_unexpected")
{
    try
    {
        parse(R"(+)");
        FAIL("Expected ParseErrors to be thrown");
    }
    catch (const Luau::ParseErrors& e)
    {
        CHECK_EQ(1, e.getErrors().size());
    }
}

TEST_CASE_FIXTURE(Fixture, "extra_token_in_consume")
{
    try
    {
        parse(R"(
function test + (a, f) return a + f end
return test(2, 3)
)");
        FAIL("Expected ParseErrors to be thrown");
    }
    catch (const Luau::ParseErrors& e)
    {
        CHECK_EQ(1, e.getErrors().size());
        CHECK_EQ("Expected '(' when parsing function, got '+'", e.getErrors().front().getMessage());
    }
}

TEST_CASE_FIXTURE(Fixture, "extra_token_in_consume_match")
{
    try
    {
        parse(R"(
function test(a, f+) return a + f end
return test(2, 3)
)");
        FAIL("Expected ParseErrors to be thrown");
    }
    catch (const Luau::ParseErrors& e)
    {
        CHECK_EQ(1, e.getErrors().size());
        CHECK_EQ("Expected ')' (to close '(' at column 14), got '+'", e.getErrors().front().getMessage());
    }
}

TEST_CASE_FIXTURE(Fixture, "extra_token_in_consume_match_end")
{
    try
    {
        parse(R"(
if true then
    return 12
then
end
)");
        FAIL("Expected ParseErrors to be thrown");
    }
    catch (const Luau::ParseErrors& e)
    {
        CHECK_EQ(1, e.getErrors().size());
        CHECK_EQ("Expected 'end' (to close 'then' at line 2), got 'then'", e.getErrors().front().getMessage());
    }
}

// Luwu: an extra `end` is reported on its own instead of closing the block around it early and failing the rest of the
// file
TEST_CASE_FIXTURE(Fixture, "an_extra_end_is_one_error")
{
    ParseResult result = tryParse(R"(
local function a()
    if x then
        f()
    end
    end
    g()
end
local function b()
    h()
end
)");
    REQUIRE(result.root);
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.errors[0].getLocation(), Location(Position(5, 4), Position(5, 7)));
    CHECK(result.errors[0].getMessage().find("This extra 'end' doesn't close a function or statement") != std::string::npos);
    CHECK_EQ(result.root->body.size, 2);
}

// Luwu: an extra `end` in a class body, which the class would otherwise end at
TEST_CASE_FIXTURE(Fixture, "an_extra_end_in_a_class_is_one_error")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    ParseResult result = tryParse(R"(
class Size
    public function bytes(n: number)
        return n
    end
    end
    public function kilobytes(n: number)
        return n * 1024
    end
end
)");
    REQUIRE(result.root);
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.errors[0].getLocation().begin, Position(5, 4));
    REQUIRE_EQ(result.root->body.size, 1);
    AstStatClass* cls = result.root->body.data[0]->as<AstStatClass>();
    REQUIRE(cls);
}

// Luwu: code without errors keeps its parse however it's indented, so an `end` indented like the code after it still
// closes the function
TEST_CASE_FIXTURE(Fixture, "a_misindented_end_in_valid_code_keeps_its_parse")
{
    ParseResult result = tryParse(R"(
local function a()
    f()
    end
    g()
)");
    REQUIRE(result.root);
    CHECK(result.errors.empty());
    CHECK_EQ(result.root->body.size, 2);
}

// Luwu: typing an extra `end` reports that one error while it's typed
TEST_CASE_FIXTURE(Fixture, "typing_an_extra_end")
{
    for (bool autocompleteEnd : {true, false})
    {
        INFO("autocompleteEnd " << autocompleteEnd);
        CHECK_EQ(
            "",
            typewrite(
                *this,
                "local function a(): number\n    local x = 1\n",
                "    end",
                "\n    return x\nend\nlocal unrelated = a()\nreturn unrelated + 1\n",
                autocompleteEnd,
                {"This extra 'end'"}
            )
        );
    }
}

TEST_CASE_FIXTURE(Fixture, "extra_table_indexer_recovery")
{
    try
    {
        parse(R"(
local a : { [string] : number, [number] : string, count: number }
)");
        FAIL("Expected ParseErrors to be thrown");
    }
    catch (const Luau::ParseErrors& e)
    {
        CHECK_EQ(1, e.getErrors().size());
    }
}

TEST_CASE_FIXTURE(Fixture, "recovery_error_limit_1")
{
    ScopedFastInt luauParseErrorLimit(FInt::LuauParseErrorLimit, 1);

    try
    {
        parse("local a = ");
        FAIL("Expected ParseErrors to be thrown");
    }
    catch (const Luau::ParseErrors& e)
    {
        CHECK_EQ(1, e.getErrors().size());
        CHECK_EQ(e.getErrors().front().getMessage(), e.what());
    }
}

TEST_CASE_FIXTURE(Fixture, "recovery_error_limit_2")
{
    ScopedFastInt luauParseErrorLimit(FInt::LuauParseErrorLimit, 2);

    try
    {
        // Luwu: one line reports one incomplete statement, so each is on its own line. Upstream has all three on one.
        parse("escape\nescape\nescape");
        FAIL("Expected ParseErrors to be thrown");
    }
    catch (const Luau::ParseErrors& e)
    {
        CHECK_EQ(3, e.getErrors().size());
        CHECK_EQ("3 parse errors", std::string(e.what()));
        CHECK_EQ("Reached error limit (2)", e.getErrors().back().getMessage());
    }
}

// Luwu: a word still being typed (`n o` on the way to `n or`) is several statements, and one error
TEST_CASE_FIXTURE(Fixture, "one_incomplete_statement_error_per_line")
{
    ParseResult result = tryParse("local n = 1\nn o\nn\n");
    REQUIRE_EQ(2, result.errors.size());
    CHECK_EQ(Location({1, 0}, {1, 1}), result.errors[0].getLocation());
    CHECK_EQ(Location({2, 0}, {2, 1}), result.errors[1].getLocation());
}

// Luwu: `t.` with no name yet reports only the missing name, not an incomplete statement too
TEST_CASE_FIXTURE(Fixture, "an_index_with_no_name_is_one_error")
{
    ParseResult result = tryParse("local t = {}\nt.\n");
    REQUIRE_EQ(1, result.errors.size());
    CHECK_EQ("Expected identifier, got <eof>", result.errors[0].getMessage());
}

TEST_CASE_FIXTURE(Fixture, "a_missing_value_above_a_const_declaration_is_one_error")
{
    ParseResult result = tryParse("local x =\nconst y = 1\n");
    REQUIRE_EQ(1, result.errors.size());
    CHECK_EQ("Expected identifier when parsing expression, got 'const'", result.errors[0].getMessage());
    REQUIRE_EQ(2, result.root->body.size);
    AstStatLocal* declaration = result.root->body.data[1]->as<AstStatLocal>();
    REQUIRE(declaration);
    CHECK(declaration->isConst);
}

TEST_CASE_FIXTURE(Fixture, "a_missing_name_above_a_const_declaration_is_one_error")
{
    ParseResult index = tryParse("local t = {}\nlocal n = t.\nconst y = 1\n");
    REQUIRE_EQ(1, index.errors.size());
    CHECK_EQ("Expected identifier, got 'const'", index.errors[0].getMessage());
    CHECK_EQ(3, index.root->body.size);

    ParseResult binding = tryParse("local\nconst y = 1\n");
    REQUIRE_EQ(1, binding.errors.size());
    CHECK_EQ("Expected identifier when parsing variable name, got 'const'", binding.errors[0].getMessage());
    CHECK_EQ(2, binding.root->body.size);
}

// An unfinished `local`, `const` or `x =` above a line that can't continue it is one error on the unfinished line, and
// the next line parses on its own
TEST_CASE_FIXTURE(Fixture, "an_unfinished_statement_stops_before_a_next_line_that_cannot_continue_it")
{
    const std::string missingName = "Expected a variable name; the next line starts a new statement";
    const std::string missingValue = "Expected a value; the next line starts a new statement";

    for (const auto& testCase : std::vector<std::pair<const char*, std::string>>{
             {"local total = 0\nlocal\ntotal += 1\n", missingName},
             {"local total = 0\nconst\nprint(total)\n", missingName},
             {"local total = 0\nlocal\ntotal.x = 1\n", missingName},
             {"local total = 0\nlocal a =\ntotal += 1\n", missingValue},
             {"local total = 0\ntotal =\ntotal = 2\n", missingValue},
         })
    {
        const char* source = testCase.first;
        const std::string& message = testCase.second;
        INFO(source);
        ParseResult result = tryParse(source);
        REQUIRE_EQ(result.errors.size(), 1);
        CHECK_EQ(result.errors[0].getMessage(), message);
        CHECK_EQ(result.errors[0].getLocation().begin.line, 1);
        CHECK_EQ(result.root->body.size, 3);
    }
}

// Valid code parses the same however it's indented
TEST_CASE_FIXTURE(Fixture, "an_unindented_continuation_that_parses_is_left_alone")
{
    for (const char* source : {
             "local a =\nprint(1)\n",
             "local\nx = 1\n",
             "local\nx: number = 1\n",
             "local a =\nfoo.bar\n",
             "if true then\n    local\n        total += 1\nend\n",
         })
    {
        INFO(source);
        ParseResult result = tryParse(source);
        // the last one stays an error (an indented `total` still reads as the name), just not this rule's
        if (std::string(source).find("total") == std::string::npos)
            CHECK_EQ(result.errors.size(), 0);
        for (const ParseError& error : result.errors)
            CHECK_NE(error.getMessage().find("the next line starts a new statement"), 0);
    }
}

// Inside a table, call or parentheses, a function missing its `end`, or its parameters and body, stops at the closing
// bracket. The code after the bracket parses on its own.
TEST_CASE_FIXTURE(Fixture, "a_function_missing_its_end_stops_at_the_enclosing_bracket")
{
    for (const char* source : {
             "local t = setmetatable({\n    join = function(s)\n        if s then\n    end\n}, {})\nlocal after = 1\n",
             "local t = {\n    function\n}\nlocal after = 1\n",
             "local t = setmetatable({\n    function\n}, {})\nlocal after = 1\n",
             "print(function()\n    if x then\n)\nlocal after = 1\n",
             "local t = (function()\n    if x then\n)\nlocal after = 1\n",
         })
    {
        INFO(source);
        ParseResult result = tryParse(source);
        CHECK_EQ(result.errors.size(), 1);
        REQUIRE_EQ(result.root->body.size, 2);
        CHECK(result.root->body.data[1]->is<AstStatLocal>());
    }
}

// Outside any table, call or parentheses, a closing bracket is still a stray token: it doesn't end the chunk
TEST_CASE_FIXTURE(Fixture, "a_stray_closing_bracket_at_the_top_level_does_not_end_the_chunk")
{
    ParseResult result = tryParse("local x = 1\n}\nlocal after = 1\n");
    CHECK_EQ(result.errors.size(), 1);
    CHECK_EQ(result.root->body.data[result.root->body.size - 1]->location.begin.line, 2);
}

// The next line's type alias is a declaration of its own, not a global `type` then a statement. The one error is the
// missing value or name, reported at the declaration as for `const`.
TEST_CASE_FIXTURE(Fixture, "a_missing_value_above_a_type_alias_is_one_error")
{
    for (const char* source : {
             "local x =\ntype Line = {\n    ln: number,\n}\nlocal l: Line = { ln = 1 }\n",
             "local x =\n-- a comment\nexport type Line<T> = { ln: T }\nlocal l: Line<number> = { ln = 1 }\n",
             "local t = {}\nlocal n = t.\ntype function f()\n    return types.number\nend\nlocal l = 1\n",
         })
    {
        INFO(source);
        ParseResult result = tryParse(source);
        REQUIRE_EQ(1, result.errors.size());
        AstStat* declaration = result.root->body.data[result.root->body.size - 2];
        bool declaresType = declaration->is<AstStatTypeAlias>() || declaration->is<AstStatTypeFunction>();
        CHECK(declaresType);
    }
}

// A declaration on the line after an unclosed table's last element ends the table, and the one error is the missing `}`.
// Read as the table's next element, it would be an error that consumes nothing, repeated until the parser runs out of
// memory.
TEST_CASE_FIXTURE(Fixture, "a_declaration_below_an_unclosed_table_ends_it")
{
    for (const char* source : {
             "local t = {\n    1\nconst x = 1\n",
             "local t = {\n    a = 1\nconst x = 1\n",
             "local t = {\n    [1] = 1\ntype X = number\n",
             "local t = f({\n    g(1)\nexport type X = number\n",
         })
    {
        INFO(source);
        ParseResult result = tryParse(source);
        REQUIRE_EQ(1, result.errors.size());
        CHECK(result.errors[0].getMessage().find("Expected '}'") == 0);
        REQUIRE_EQ(2, result.root->body.size);
        AstStat* declaration = result.root->body.data[1];
        bool declares = declaration->is<AstStatLocal>() || declaration->is<AstStatTypeAlias>();
        CHECK(declares);
    }
}

// A compound assignment on the line after an unclosed table's `{` or element ends the table too. Parsed without an error
// limit, as `ast.parse` does, an element that consumes nothing would repeat until the parser ran out of memory.
TEST_CASE_FIXTURE(Fixture, "a_compound_assignment_below_an_unclosed_table_ends_it")
{
    ParseOptions options;
    options.noErrorLimit = true;

    for (const char* source : {
             "local t = {\ncount += 1\n",
             "local t = {\n    1,\ncount ..= 'a'\n",
             "local t = {\n    a =\ncount -= 1\n",
             "local t = {\n    [1] = 1\ncount += 1\n",
         })
    {
        INFO(source);
        ParseResult result = tryParse(source, options);
        CHECK(result.errors.size() <= 3);
        REQUIRE_EQ(2, result.root->body.size);
        CHECK(result.root->body.data[1]->is<AstStatCompoundAssign>());
    }
}

TEST_CASE_FIXTURE(Fixture, "a_global_named_const_is_still_a_value")
{
    // Valid Luau <= 0.730: `const` read as a global wherever a name doesn't follow it on its own line
    ParseResult result = tryParse("local x = const y = 1\nlocal z =\nconst\ny = 2\n");
    CHECK_EQ(0, result.errors.size());
}

class CountAstNodes : public AstVisitor
{
public:
    bool visit(AstNode* node) override
    {
        count++;

        return true;
    }

    unsigned count = 0;
};

TEST_CASE_FIXTURE(Fixture, "recovery_of_parenthesized_expressions")
{
    auto checkAstEquivalence = [this](const char* codeWithErrors, const char* code)
    {
        try
        {
            parse(codeWithErrors);
        }
        catch (const Luau::ParseErrors&)
        {
        }

        CountAstNodes counterWithErrors;
        sourceModule->root->visit(&counterWithErrors);

        parse(code);

        CountAstNodes counter;
        sourceModule->root->visit(&counter);

        CHECK_EQ(counterWithErrors.count, counter.count);
    };

    auto checkRecovery = [this, checkAstEquivalence](const char* codeWithErrors, const char* code, unsigned expectedErrorCount)
    {
        try
        {
            parse(codeWithErrors);
            FAIL("Expected ParseErrors to be thrown");
        }
        catch (const Luau::ParseErrors& e)
        {
            CHECK_EQ(expectedErrorCount, e.getErrors().size());
            checkAstEquivalence(codeWithErrors, code);
        }
    };

    checkRecovery("function foo(a, b. c) return a + b end", "function foo(a, b) return a + b end", 1);
    checkRecovery(
        "function foo(a, b: { a: number, b: number. c:number }) return a + b end", "function foo(a, b: { a: number, b: number }) return a + b end", 1
    );

    checkRecovery("function foo(a, b): (number -> number return a + b end", "function foo(a, b): (number) -> number return a + b end", 1);
    checkRecovery("function foo(a, b): (number, number -> number return a + b end", "function foo(a, b): (number) -> number return a + b end", 1);
    checkRecovery("function foo(a, b): (number; number) -> number return a + b end", "function foo(a, b): (number) -> number return a + b end", 1);

    checkRecovery("function foo(a, b): (number, number return a + b end", "function foo(a, b): (number, number) end", 1);
    checkRecovery("local function foo(a, b): (number, number return a + b end", "local function foo(a, b): (number, number) end", 1);

    // These tests correctly recovered before the changes and we test that new recovery didn't make them worse
    // (by skipping more tokens necessary)
    checkRecovery("type F = (number, number -> number", "type F = (number, number) -> number", 1);
    checkRecovery("function foo(a, b: { a: number, b: number) return a + b end", "function foo(a, b: { a: number, b: number }) return a + b end", 1);
    checkRecovery("function foo(a, b: { [number: number}) return a + b end", "function foo(a, b: { [number]: number}) return a + b end", 1);
    checkRecovery("local n: (string | number = 2", "local n: (string | number) = 2", 1);

    // Check that we correctly stop at the end of a line
    checkRecovery(
        R"(
function foo(a, b
    return a + b
end
)",
        "function foo(a, b) return a + b end",
        1
    );
}

TEST_CASE_FIXTURE(Fixture, "incomplete_method_call")
{
    const std::string_view source = R"(
        function howdy()
            return game:
        end
    )";

    SourceModule sourceModule;
    ParseResult result = Parser::parse(source.data(), source.size(), *sourceModule.names, *sourceModule.allocator, {});

    REQUIRE_EQ(1, result.root->body.size);

    AstStatFunction* howdyFunction = result.root->body.data[0]->as<AstStatFunction>();
    REQUIRE(howdyFunction != nullptr);

    AstStatBlock* body = howdyFunction->func->body;
    REQUIRE_EQ(1, body->body.size);

    AstStatReturn* ret = body->body.data[0]->as<AstStatReturn>();
    REQUIRE(ret != nullptr);

    REQUIRE_GT(howdyFunction->location.end, body->location.end);
}

TEST_CASE_FIXTURE(Fixture, "incomplete_method_call_2")
{
    const std::string_view source = R"(
        local game = { GetService=function(s) return 'hello' end }

        function a()
            game:a
        end
    )";

    SourceModule sourceModule;
    ParseResult result = Parser::parse(source.data(), source.size(), *sourceModule.names, *sourceModule.allocator, {});

    REQUIRE_EQ(2, result.root->body.size);

    AstStatFunction* howdyFunction = result.root->body.data[1]->as<AstStatFunction>();
    REQUIRE(howdyFunction != nullptr);

    AstStatBlock* body = howdyFunction->func->body;
    REQUIRE_EQ(1, body->body.size);

    AstStatError* ret = body->body.data[0]->as<AstStatError>();
    REQUIRE(ret != nullptr);

    REQUIRE_GT(howdyFunction->location.end, body->location.end);
}

TEST_CASE_FIXTURE(Fixture, "incomplete_method_call_still_yields_an_AstExprIndexName")
{
    ParseResult result = tryParse(R"(
        game:
    )");

    REQUIRE_EQ(1, result.root->body.size);

    AstStatError* stat = result.root->body.data[0]->as<AstStatError>();
    REQUIRE(stat);

    AstExprError* expr = stat->expressions.data[0]->as<AstExprError>();
    REQUIRE(expr);

    AstExprIndexName* indexName = expr->expressions.data[0]->as<AstExprIndexName>();
    REQUIRE(indexName);
}

TEST_CASE_FIXTURE(Fixture, "recover_confusables")
{
    // Binary
    matchParseError("local a = 4 != 10", "Unexpected '!='; did you mean '~='?");
    matchParseError("local a = true && false", "Unexpected '&&'; did you mean 'and'?");
    matchParseError("local a = false || true", "Unexpected '||'; did you mean 'or'?");

    // Unary
    matchParseError("local a = !false", "Unexpected '!'; did you mean 'not'?");

    // Check that separate tokens are not considered as a single one
    matchParseError("local a = 4 ! = 10", "Expected identifier when parsing expression, got '!'");
    matchParseError("local a = true & & false", "Expected identifier when parsing expression, got '&'");
    matchParseError("local a = false | | true", "Expected identifier when parsing expression, got '|'");
}

TEST_CASE_FIXTURE(Fixture, "capture_comments")
{
    ParseOptions options;
    options.captureComments = true;

    ParseResult result = parseEx(
        R"(
        --!strict

        local a = 5 -- comment one
        local b = 8 -- comment two
        --[[
            Multi line comment
        ]]
        local c = 'see'
    )",
        options
    );

    CHECK(result.errors.empty());

    CHECK_EQ(4, result.commentLocations.size());
    CHECK_EQ((Location{{1, 8}, {1, 17}}), result.commentLocations[0].location);
    CHECK_EQ((Location{{3, 20}, {3, 34}}), result.commentLocations[1].location);
    CHECK_EQ((Location{{4, 20}, {4, 34}}), result.commentLocations[2].location);
    CHECK_EQ((Location{{5, 8}, {7, 10}}), result.commentLocations[3].location);
}

TEST_CASE_FIXTURE(Fixture, "capture_broken_comment_at_the_start_of_the_file")
{
    ParseOptions options;
    options.captureComments = true;

    ParseResult result = tryParse(
        R"(
        --[[
    )",
        options
    );

    CHECK_EQ(1, result.commentLocations.size());
    CHECK_EQ((Location{{1, 8}, {2, 4}}), result.commentLocations[0].location);
}

TEST_CASE_FIXTURE(Fixture, "capture_broken_comment")
{
    ParseOptions options;
    options.captureComments = true;

    ParseResult result = tryParse(
        R"(
        local a = "test"

        --[[broken!
    )",
        options
    );

    CHECK_EQ(1, result.commentLocations.size());
    CHECK_EQ((Location{{3, 8}, {4, 4}}), result.commentLocations[0].location);
}

TEST_CASE_FIXTURE(Fixture, "empty_function_type_error_recovery")
{
    try
    {
        parse(R"(
type Fn = (
    any,
    string | number | ()
) -> any
)");
        FAIL("Expected ParseErrors to be thrown");
    }
    catch (const Luau::ParseErrors& e)
    {
        CHECK_EQ("Expected '->' after '()' when parsing function type; did you mean 'nil'?", e.getErrors().front().getMessage());
    }

    // If we have arguments or generics, don't use special case
    try
    {
        parse(R"(type Fn = (any, string | number | (number, number)) -> any)");
        FAIL("Expected ParseErrors to be thrown");
    }
    catch (const Luau::ParseErrors& e)
    {
        CHECK_EQ("Expected '->' when parsing function type, got ')'", e.getErrors().front().getMessage());
    }

    try
    {
        parse(R"(type Fn = (any, string | number | <a>()) -> any)");
        FAIL("Expected ParseErrors to be thrown");
    }
    catch (const Luau::ParseErrors& e)
    {
        CHECK_EQ("Expected '->' when parsing function type, got ')'", e.getErrors().front().getMessage());
    }

    try
    {
        parse(R"(type Fn = (any, string | number | <a...>()) -> any)");
        FAIL("Expected ParseErrors to be thrown");
    }
    catch (const Luau::ParseErrors& e)
    {
        CHECK_EQ("Expected '->' when parsing function type, got ')'", e.getErrors().front().getMessage());
    }
}

TEST_CASE("parse_error_fixes")
{
    ScopedFastFlag luauExportValueSyntax{FFlag::LuauExportValueSyntax, true};

    checkParseFix("Replace '->' with ':'", "local function f() -> number return 1 end", "local function f(): number return 1 end");
    checkParseFix("Replace ':' with '->'", "type F = (number): string", "type F = (number) -> string");
    checkParseFix("Replace '()' with 'nil'", "type F = (())", "type F = (nil)");
    checkParseFix("Replace 'function' with '((...any) -> ...any)'", "local x: function = nil", "local x: ((...any) -> ...any) = nil");
    checkParseFix("Replace '!' with 'not'", "local x = !y", "local x = not y");
    checkParseFix("Replace '&&' with 'and'", "local x = a && b", "local x = a and b");
    checkParseFix("Replace '||' with 'or'", "local x = a || b", "local x = a or b");
    checkParseFix("Replace '!=' with '~='", "local x = a != b", "local x = a ~= b");
    checkParseFix("Replace '{{' with '\\{'", "local x = `{{a}}`", "local x = `\\{a}}`");
    checkParseFix(
        "Insert ';'",
        R"(
        local f = print
        f()
        (f or print)()
    )",
        R"(
        local f = print
        f()
        ;(f or print)()
    )"
    );
    checkParseFix("Replace '–' with '-'", "local x = a – b", "local x = a - b");
    checkParseFix("Replace '“hello”' with '\"hello\"'", "local x = “hello”", "local x = \"hello\"");
    checkParseFix("Remove 'local'", "export local function f() end", "export function f() end");
    checkParseFix(
        "Remove 'end'",
        R"(
        local function a()
            if x then
                f()
            end
            end
            g()
        end
        local function b()
            h()
        end
    )",
        R"(
        local function a()
            if x then
                f()
            end
            g()
        end
        local function b()
            h()
        end
    )"
    );
    checkParseFix("Replace '‘hello’' with ''hello''", "local x = ‘hello’ .. y", "local x = 'hello' .. y");
}

TEST_CASE_FIXTURE(Fixture, "AstName_comparison")
{
    CHECK(!(AstName() < AstName()));

    AstName one{"one"};
    AstName two{"two"};

    CHECK_NE((one < two), (two < one));
}

TEST_CASE_FIXTURE(Fixture, "generic_type_list_recovery")
{
    try
    {
        parse(R"(
local function foo<T..., U>(a: U, ...: T...): (U, ...T) return a, ... end
return foo(1, 2 -- to check for a second error after recovery
)");
        FAIL("Expected ParseErrors to be thrown");
    }
    catch (const Luau::ParseErrors& e)
    {
        CHECK_EQ(2, e.getErrors().size());
        CHECK_EQ("Generic types come before generic type packs", e.getErrors().front().getMessage());
    }
}

TEST_CASE_FIXTURE(Fixture, "recover_index_name_keyword")
{
    ParseResult result = tryParse(R"(
local b
local a = b.do
    )");
    CHECK_EQ(1, result.errors.size());

    result = tryParse(R"(
local b
local a = b.
do end
    )");
    CHECK_EQ(1, result.errors.size());
}

TEST_CASE_FIXTURE(Fixture, "recover_self_call_keyword")
{
    ParseResult result = tryParse(R"(
local b
local a = b:do
    )");
    CHECK_EQ(2, result.errors.size());

    // Luwu: only the missing method name; upstream also reports the missing arguments at the same `do`
    result = tryParse(R"(
local b
local a = b:
do end
    )");
    REQUIRE_EQ(1, result.errors.size());
    CHECK_EQ(result.errors[0].getMessage(), "Expected identifier when parsing method name, got 'do'");
}

TEST_CASE_FIXTURE(Fixture, "recover_type_index_name_keyword")
{
    ParseResult result = tryParse(R"(
local A
local b : A.do
    )");
    CHECK_EQ(1, result.errors.size());

    result = tryParse(R"(
local A
local b : A.do
do end
    )");
    CHECK_EQ(1, result.errors.size());
}

TEST_CASE_FIXTURE(Fixture, "recover_expected_type_pack")
{
    ParseResult result = tryParse(R"(
type Y<T..., U = T...> = (T...) -> U...
    )");
    CHECK_EQ(1, result.errors.size());
}

TEST_CASE_FIXTURE(Fixture, "recover_unexpected_type_pack")
{
    ParseResult result = tryParse(R"(
type X<T...> = { a: T..., b: number }
type Y<T> = { a: T..., b: number }
type Z<T> = { a: string | T..., b: number }
    )");
    REQUIRE_EQ(3, result.errors.size());
}

TEST_CASE_FIXTURE(Fixture, "recover_function_return_type_annotations")
{
    ParseResult result = tryParse(R"(
type Custom<A, B, C> = { x: A, y: B, z: C }
type Packed<A...> = { x: (A...) -> () }
type F = (number): Custom<boolean, number, string>
type G = Packed<(number): (string, number, boolean)>
local function f(x: number) -> Custom<string, boolean, number>
end
    )");
    REQUIRE_EQ(3, result.errors.size());
    CHECK_EQ(result.errors[0].getMessage(), "Return types in function type annotations are written after '->' instead of ':'");
    CHECK_EQ(result.errors[1].getMessage(), "Return types in function type annotations are written after '->' instead of ':'");
    CHECK_EQ(result.errors[2].getMessage(), "Function return type annotations are written after ':' instead of '->'");
}

TEST_CASE_FIXTURE(Fixture, "error_message_for_using_function_as_type_annotation")
{
    ParseResult result = tryParse(R"(
        type Foo = function
    )");
    REQUIRE_EQ(1, result.errors.size());
    CHECK_EQ(
        "Using 'function' as a type annotation is not supported, consider replacing with a function type annotation e.g. '(...any) -> ...any'",
        result.errors[0].getMessage()
    );
}

TEST_CASE_FIXTURE(Fixture, "get_a_nice_error_when_there_is_an_extra_comma_at_the_end_of_a_function_argument_list")
{
    ParseResult result = tryParse(R"(
        foo(a, b, c,)
    )");

    REQUIRE(1 == result.errors.size());

    CHECK(Location({1, 20}, {1, 21}) == result.errors[0].getLocation());
    CHECK("Expected expression after ',' but got ')' instead" == result.errors[0].getMessage());
}

TEST_CASE_FIXTURE(Fixture, "get_a_nice_error_when_there_is_an_extra_comma_at_the_end_of_a_function_parameter_list")
{
    ParseResult result = tryParse(R"(
        export type VisitFn = (
            any,
            Array<TAnyNode | Array<TAnyNode>>, -- extra comma here
        ) -> any
    )");

    REQUIRE(1 == result.errors.size());

    CHECK(Location({4, 8}, {4, 9}) == result.errors[0].getLocation());
    CHECK("Expected type after ',' but got ')' instead" == result.errors[0].getMessage());
}

TEST_CASE_FIXTURE(Fixture, "get_a_nice_error_when_there_is_an_extra_comma_at_the_end_of_a_generic_parameter_list")
{
    ParseResult result = tryParse(R"(
        export type VisitFn = <A, B,>(a: A, b: B) -> ()
    )");

    REQUIRE(1 == result.errors.size());

    CHECK(Location({1, 36}, {1, 37}) == result.errors[0].getLocation());
    CHECK("Expected type after ',' but got '>' instead" == result.errors[0].getMessage());

    REQUIRE(1 == result.root->body.size);

    AstStatTypeAlias* t = result.root->body.data[0]->as<AstStatTypeAlias>();
    REQUIRE(t != nullptr);

    AstTypeFunction* f = t->type->as<AstTypeFunction>();
    REQUIRE(f != nullptr);

    CHECK(2 == f->generics.size);
}

TEST_CASE_FIXTURE(Fixture, "get_a_nice_error_when_there_is_no_comma_between_table_members")
{
    ParseResult result = tryParse(R"(
        local t = {
            first = 1
            second = 2,
            third = 3,
            fouth = 4,
        }
    )");

    REQUIRE(1 == result.errors.size());

    CHECK(Location({3, 12}, {3, 18}) == result.errors[0].getLocation());
    CHECK("Expected ',' after table constructor element" == result.errors[0].getMessage());

    REQUIRE(1 == result.root->body.size);

    AstExprTable* table = Luau::query<AstExprTable>(result.root);
    REQUIRE(table);
    CHECK(table->items.size == 4);
}

TEST_CASE_FIXTURE(Fixture, "get_a_nice_error_when_there_is_no_comma_after_last_table_member")
{
    ParseResult result = tryParse(R"(
        local t = {
            first = 1

        local ok = true
        local good = ok == true
    )");

    REQUIRE(1 == result.errors.size());

    CHECK(Location({4, 8}, {4, 13}) == result.errors[0].getLocation());
    CHECK("Expected '}' (to close '{' at line 2), got 'local'" == result.errors[0].getMessage());

    REQUIRE(3 == result.root->body.size);

    AstExprTable* table = Luau::query<AstExprTable>(result.root);
    REQUIRE(table);
    CHECK(table->items.size == 1);
}

TEST_CASE_FIXTURE(Fixture, "missing_default_type_pack_argument_after_variadic_type_parameter")
{
    ParseResult result = tryParse(R"(
        type Foo<T... = > = nil
    )");

    REQUIRE_EQ(2, result.errors.size());

    CHECK_EQ(Location{{1, 23}, {1, 25}}, result.errors[0].getLocation());
    CHECK_EQ("Expected type, got '>'", result.errors[0].getMessage());

    CHECK_EQ(Location{{1, 23}, {1, 24}}, result.errors[1].getLocation());
    CHECK_EQ("Expected type pack after '=', got type", result.errors[1].getMessage());
}

TEST_CASE_FIXTURE(Fixture, "table_type_keys_cant_contain_nul")
{
    ParseResult result = tryParse(R"(
        type Foo = { ["\0"]: number }
    )");

    REQUIRE_EQ(1, result.errors.size());

    CHECK_EQ(Location{{1, 21}, {1, 22}}, result.errors[0].getLocation());
    CHECK_EQ("String literal contains malformed escape sequence or \\0", result.errors[0].getMessage());
}

TEST_CASE_FIXTURE(Fixture, "invalid_escape_literals_get_reported_but_parsing_continues")
{
    ParseResult result = tryParse(R"(
        local foo = "\xQQ"
        print(foo)
    )");

    REQUIRE_EQ(1, result.errors.size());

    CHECK_EQ(Location{{1, 20}, {1, 26}}, result.errors[0].getLocation());
    CHECK_EQ("String literal contains malformed escape sequence", result.errors[0].getMessage());

    REQUIRE(result.root);
    CHECK_EQ(result.root->body.size, 2);
}

TEST_CASE_FIXTURE(Fixture, "unfinished_string_literals_get_reported_but_parsing_continues")
{
    ParseResult result = tryParse(R"(
        local foo = "hi
        print(foo)
    )");

    REQUIRE_EQ(1, result.errors.size());

    CHECK_EQ(Location{{1, 20}, {1, 23}}, result.errors[0].getLocation());
    CHECK_EQ("Malformed string; did you forget to finish it?", result.errors[0].getMessage());

    REQUIRE(result.root);
    CHECK_EQ(result.root->body.size, 2);
}

TEST_CASE_FIXTURE(Fixture, "unfinished_string_literal_types_get_reported_but_parsing_continues")
{
    ParseResult result = tryParse(R"(
        type Foo = "hi
        print(foo)
    )");

    REQUIRE_EQ(1, result.errors.size());

    CHECK_EQ(Location{{1, 19}, {1, 22}}, result.errors[0].getLocation());
    CHECK_EQ("Malformed string; did you forget to finish it?", result.errors[0].getMessage());

    REQUIRE(result.root);
    CHECK_EQ(result.root->body.size, 2);
}

TEST_CASE_FIXTURE(Fixture, "do_block_with_no_end")
{
    ParseResult result = tryParse(R"(
        do
    )");

    REQUIRE_EQ(1, result.errors.size());

    AstStatBlock* stat0 = result.root->body.data[0]->as<AstStatBlock>();
    REQUIRE(stat0);

    CHECK(!stat0->hasEnd);
}

TEST_CASE_FIXTURE(Fixture, "parse_interpolated_string_with_lookahead_involved")
{
    ParseResult result = tryParse(R"(
        local x = `{ {y} }`
    )");

    REQUIRE_MESSAGE(result.errors.empty(), result.errors[0].getMessage());
}

TEST_CASE_FIXTURE(Fixture, "parse_interpolated_string_with_lookahead_involved2")
{
    ParseResult result = tryParse(R"(
        local x = `{ { y{} } }`
    )");

    REQUIRE_MESSAGE(result.errors.empty(), result.errors[0].getMessage());
}

TEST_CASE_FIXTURE(Fixture, "parse_top_level_checked_fn")
{
    ParseOptions opts;
    opts.allowDeclarationSyntax = true;

    std::string src = R"BUILTIN_SRC(
@checked declare function abs(n: number): number
)BUILTIN_SRC";

    ParseResult pr = tryParse(src, opts);
    LUAU_ASSERT(pr.errors.size() == 0);

    LUAU_ASSERT(pr.root->body.size == 1);
    AstStat* root = *(pr.root->body.data);
    auto func = root->as<AstStatDeclareFunction>();
    LUAU_ASSERT(func);
    LUAU_ASSERT(func->isCheckedFunction());
}

TEST_CASE_FIXTURE(Fixture, "parse_declared_table_checked_member")
{
    ParseOptions opts;
    opts.allowDeclarationSyntax = true;

    const std::string src = R"BUILTIN_SRC(
    declare math : {
        abs : @checked (number) -> number
}
)BUILTIN_SRC";

    ParseResult pr = tryParse(src, opts);
    LUAU_ASSERT(pr.errors.size() == 0);

    LUAU_ASSERT(pr.root->body.size == 1);
    AstStat* root = *(pr.root->body.data);
    auto glob = root->as<AstStatDeclareGlobal>();
    LUAU_ASSERT(glob);
    auto tbl = glob->type->as<AstTypeTable>();
    LUAU_ASSERT(tbl);
    LUAU_ASSERT(tbl->props.size == 1);
    auto prop = *tbl->props.data;
    auto func = prop.type->as<AstTypeFunction>();
    LUAU_ASSERT(func);
    LUAU_ASSERT(func->isCheckedFunction());
}

TEST_CASE_FIXTURE(Fixture, "parse_checked_outside_decl_fails")
{
    ParseOptions opts;
    opts.allowDeclarationSyntax = true;

    ParseResult pr = tryParse(
        R"(
    local @checked = 3
)",
        opts
    );
    LUAU_ASSERT(pr.errors.size() > 0);
    auto ts = pr.errors[1].getMessage();
}

TEST_CASE_FIXTURE(Fixture, "parse_checked_in_and_out_of_decl_fails")
{
    ParseOptions opts;
    opts.allowDeclarationSyntax = true;

    auto pr = tryParse(
        R"(
    local @checked = 3
    @checked declare function abs(n: number): number
)",
        opts
    );
    LUAU_ASSERT(pr.errors.size() == 2);
    LUAU_ASSERT(pr.errors[0].getLocation().begin.line == 1);
    LUAU_ASSERT(pr.errors[1].getLocation().begin.line == 1);
}

TEST_CASE_FIXTURE(Fixture, "parse_checked_as_function_name_fails")
{
    ParseOptions opts;
    opts.allowDeclarationSyntax = true;

    auto pr = tryParse(
        R"(
    @checked function(x: number) : number
    end
)",
        opts
    );
    LUAU_ASSERT(pr.errors.size() > 0);
}

TEST_CASE_FIXTURE(Fixture, "cannot_use_@_as_variable_name")
{
    ParseOptions opts;
    opts.allowDeclarationSyntax = true;

    auto pr = tryParse(
        R"(
    local @blah = 3
)",
        opts
    );

    LUAU_ASSERT(pr.errors.size() > 0);
}

TEST_CASE_FIXTURE(Fixture, "read_write_table_properties")
{
    auto pr = tryParse(R"(
        type A = {read x: number}
        type B = {write x: number}
        type C = {read x: number, write x: number}
        type D = {read: () -> string}
        type E = {write: (string) -> ()}
        type F = {read read: () -> string}
        type G = {read write: (string) -> ()}

        type H = {read ["A"]: number}
        type I = {write ["A"]: string}

        type J = {read [number]: number}
        type K = {write [number]: string}
    )");

    LUAU_ASSERT(pr.errors.size() == 0);
}

void checkAttribute(const AstAttr* attr, const AstAttr::Type type, const Location& location)
{
    CHECK_EQ(attr->type, type);
    CHECK_EQ(attr->location, location);
}

void checkFirstErrorForAttributes(const std::vector<ParseError>& errors, const size_t minSize, const Location& location, const std::string& message)
{
    LUAU_ASSERT(minSize >= 1);

    REQUIRE_GE(errors.size(), minSize);
    CHECK_EQ(errors[0].getLocation(), location);
    CHECK_EQ(errors[0].getMessage(), message);
}

TEST_CASE_FIXTURE(Fixture, "parse_attribute_on_function_stat")
{

    AstStatBlock* stat = parse(R"(
@checked
function hello(x, y)
    return x + y
end)");

    LUAU_ASSERT(stat != nullptr);

    AstStatFunction* statFun = stat->body.data[0]->as<AstStatFunction>();
    LUAU_ASSERT(statFun != nullptr);

    AstArray<AstAttr*> attributes = statFun->func->attributes;

    CHECK_EQ(attributes.size, 1);

    checkAttribute(attributes.data[0], AstAttr::Type::Checked, Location(Position(1, 0), Position(1, 8)));
}

TEST_CASE_FIXTURE(Fixture, "parse_parametrized_attribute_on_function_stat")
{
    AstStatBlock* stat = parse(R"(
@[deprecated{ use = "greetng", reason = "Using <hello> is too causal"}]
function hello(x, y)
    return x + y
end)");

    LUAU_ASSERT(stat != nullptr);

    AstStatFunction* statFun = stat->body.data[0]->as<AstStatFunction>();
    LUAU_ASSERT(statFun != nullptr);

    AstArray<AstAttr*> attributes = statFun->func->attributes;

    CHECK_EQ(attributes.size, 1);

    checkAttribute(attributes.data[0], AstAttr::Type::Deprecated, Location(Position(1, 2), Position(1, 70)));
}

TEST_CASE_FIXTURE(Fixture, "non_literal_attribute_arguments_is_not_allowed")
{
    ParseResult result = tryParse(R"(
@[deprecated{ reason = reasonString }]
function hello(x, y)
    return x + y
end)");

    checkFirstErrorForAttributes(
        result.errors, 1, Location(Position(1, 13), Position(1, 37)), "Only literals can be passed as arguments for attributes"
    );
}

TEST_CASE_FIXTURE(Fixture, "unknown_arguments_for_depricated_is_not_allowed")
{
    ParseResult result = tryParse(R"(
@[deprecated({}, "Very deprecated")]
function hello(x, y)
    return x + y
end)");

    checkFirstErrorForAttributes(result.errors, 1, Location(Position(1, 2), Position(1, 12)), "@deprecated can be parametrized only by 1 argument");

    result = tryParse(R"(
@[deprecated "Very deprecated"]
function hello(x, y)
    return x + y
end)");

    checkFirstErrorForAttributes(result.errors, 1, Location(Position(1, 13), Position(1, 30)), "Unknown argument type for @deprecated");

    result = tryParse(R"(
@[deprecated{ foo = "bar" }]
function hello(x, y)
    return x + y
end)");

    checkFirstErrorForAttributes(
        result.errors,
        1,
        Location(Position(1, 14), Position(1, 17)),
        "Unknown argument 'foo' for @deprecated. Only string constants for 'use' and 'reason' are allowed"
    );

    result = tryParse(R"(
@[deprecated{ use = 5 }]
function hello(x, y)
    return x + y
end)");

    checkFirstErrorForAttributes(result.errors, 1, Location(Position(1, 20), Position(1, 21)), "Only constant string allowed as value for 'use'");
}

TEST_CASE_FIXTURE(Fixture, "do_not_hang_on_incomplete_attribute_list")
{
    ParseResult result = tryParse(R"(
@[]
function hello(x, y)
    return x + y
end)");
    checkFirstErrorForAttributes(result.errors, 1, Location(Position(1, 0), Position(1, 3)), "Attribute list cannot be empty");

    result = tryParse(R"(@[)");

    checkFirstErrorForAttributes(
        result.errors, 1, Location(Position(0, 2), Position(0, 2)), "Expected identifier when parsing attribute name, got <eof>"
    );

    result = tryParse(R"(@[
        function foo() end
    )");

    checkFirstErrorForAttributes(
        result.errors, 1, Location(Position(1, 8), Position(1, 16)), "Expected identifier when parsing attribute name, got 'function'"
    );

    result = tryParse(R"(@[deprecated
        local function foo() end
    )");

    checkFirstErrorForAttributes(result.errors, 1, Location(Position(1, 8), Position(1, 13)), "Expected ']' (to close '@[' at line 1), got 'local'");
}

TEST_CASE_FIXTURE(Fixture, "parse_attribute_for_function_expression")
{
    AstStatBlock* stat1 = parse(R"(
local function invoker(f)
    return f(1)
end

invoker(@checked function(x) return (x + 2) end)
)");

    LUAU_ASSERT(stat1 != nullptr);

    AstExprFunction* func1 = stat1->body.data[1]->as<AstStatExpr>()->expr->as<AstExprCall>()->args.data[0]->as<AstExprFunction>();
    LUAU_ASSERT(func1 != nullptr);

    AstArray<AstAttr*> attributes1 = func1->attributes;

    CHECK_EQ(attributes1.size, 1);

    checkAttribute(attributes1.data[0], AstAttr::Type::Checked, Location(Position(5, 8), Position(5, 16)));

    AstStatBlock* stat2 = parse(R"(
local f = @checked function(x) return (x + 2) end
)");

    LUAU_ASSERT(stat2 != nullptr);

    AstExprFunction* func2 = stat2->body.data[0]->as<AstStatLocal>()->values.data[0]->as<AstExprFunction>();
    LUAU_ASSERT(func2 != nullptr);

    AstArray<AstAttr*> attributes2 = func2->attributes;

    CHECK_EQ(attributes2.size, 1);

    checkAttribute(attributes2.data[0], AstAttr::Type::Checked, Location(Position(1, 10), Position(1, 18)));
}

TEST_CASE_FIXTURE(Fixture, "parse_attribute_on_local_function_stat")
{
    AstStatBlock* stat = parse(R"(
    @checked
local function hello(x, y)
    return x + y
end)");

    LUAU_ASSERT(stat != nullptr);

    AstStatLocalFunction* statFun = stat->body.data[0]->as<AstStatLocalFunction>();
    LUAU_ASSERT(statFun != nullptr);

    AstArray<AstAttr*> attributes = statFun->func->attributes;

    CHECK_EQ(attributes.size, 1);

    checkAttribute(attributes.data[0], AstAttr::Type::Checked, Location(Position(1, 4), Position(1, 12)));
}

TEST_CASE_FIXTURE(Fixture, "parse_attribute_on_export_function_stat")
{
    ScopedFastFlag sffs[] = {{FFlag::LuauExportValueSyntax, true}};

    AstStatBlock* stat = parse(R"(
@checked
export function hello(x, y)
    return x + y
end)");

    LUAU_ASSERT(stat != nullptr);

    AstStatLocalFunction* statFun = stat->body.data[0]->as<AstStatLocalFunction>();
    LUAU_ASSERT(statFun != nullptr);

    CHECK_EQ(statFun->location.begin, Position(1, 0));
    CHECK(statFun->name->isExported);
    CHECK(statFun->name->isConst);

    AstArray<AstAttr*> attributes = statFun->func->attributes;

    CHECK_EQ(attributes.size, 1);

    checkAttribute(attributes.data[0], AstAttr::Type::Checked, Location(Position(1, 0), Position(1, 8)));
}

TEST_CASE_FIXTURE(Fixture, "parse_noinline_on_local_function")
{
    ScopedFastFlag noInline{FFlag::LuwuNoinlineAttribute, true};
    AstStatBlock* stat = parse(R"(
    @noinline
local function hello(x, y)
    return x + y
end)");

    LUAU_ASSERT(stat != nullptr);

    AstStatLocalFunction* statFun = stat->body.data[0]->as<AstStatLocalFunction>();
    LUAU_ASSERT(statFun != nullptr);

    AstArray<AstAttr*> attributes = statFun->func->attributes;

    CHECK_EQ(attributes.size, 1);

    checkAttribute(attributes.data[0], AstAttr::Type::Noinline, Location(Position(1, 4), Position(1, 13)));
}

TEST_CASE_FIXTURE(Fixture, "noinline_not_allowed_without_flag")
{
    // Pinned off explicitly: LuwuNoinlineAttribute is not Debug-prefixed, so it is on in the
    // all-flags test configuration.
    ScopedFastFlag noInline{FFlag::LuwuNoinlineAttribute, false};

    ParseResult result = tryParse(R"(
@noinline
local function hello(x, y)
    return x + y
end)");

    checkFirstErrorForAttributes(result.errors, 1, Location(Position(1, 0), Position(1, 9)), "Invalid attribute '@noinline'");
}

TEST_CASE_FIXTURE(Fixture, "noinline_is_only_allowed_where_inlining_can_happen")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuNoinlineAttribute, true},
        {FFlag::LuwuClasses, true},
    };

    // A local function, a const function, a function expression and a class method are all resolved
    // at their call sites, so all four are places the compiler can inline and `@noinline` means
    // something.
    {
        ParseResult result = tryParse(R"(
@noinline
local function a() end

@noinline
const function b() end

local c = @noinline function() end

class D
    @noinline
    public function e(self) end
end
)");

        CHECK(result.errors.empty());
    }

    // A global function is never resolved statically, so it is never inlined and the attribute would
    // silently do nothing.
    {
        ParseResult result = tryParse(R"(
@noinline
function f() end
)");

        REQUIRE(!result.errors.empty());
        CHECK_EQ(
            result.errors[0].getMessage(),
            "Attribute '@noinline' can only be applied to a local function, a const function, a class method or a function expression"
        );
    }

    // `function t.m()` and `function t:m()` are the same case: the target is a table field, so the
    // call is never resolved statically. The `:` form additionally binds `self`, which the
    // compiler refuses to inline regardless.
    {
        ParseResult result = tryParse(R"(
local cat = {}
@noinline
function cat.meow() end
)");

        REQUIRE(!result.errors.empty());
        CHECK_EQ(
            result.errors[0].getMessage(),
            "Attribute '@noinline' can only be applied to a local function, a const function, a class method or a function expression"
        );
    }

    {
        ParseResult result = tryParse(R"(
local cat = {}
@noinline
function cat:meow() end
)");

        REQUIRE(!result.errors.empty());
        CHECK_EQ(
            result.errors[0].getMessage(),
            "Attribute '@noinline' can only be applied to a local function, a const function, a class method or a function expression"
        );
    }

    // Neither a declared function nor a function type has a body to inline.
    {
        ParseOptions opts;
        opts.allowDeclarationSyntax = true;

        ParseResult result = tryParse("@noinline declare function g(): number", opts);
        REQUIRE(!result.errors.empty());
        CHECK_EQ(
            result.errors[0].getMessage(),
            "Attribute '@noinline' can only be applied to a local function, a const function, a class method or a function expression"
        );
    }
}

// Luwu: `@[inline(reason)]` takes one string constant, and needs DebugLuwuEncourageInline
TEST_CASE_FIXTURE(Fixture, "inline_attribute_takes_a_reason")
{
    {
        ScopedFastFlag encourageInline{FFlag::DebugLuwuEncourageInline, true};

        ParseResult result = tryParse(R"(
@[inline("a hot helper")]
local function a() end
@[inline]
local function b() end
@[inline(1)]
local function c() end
)");
        REQUIRE_EQ(result.errors.size(), 2);
        CHECK_EQ(result.errors[0].getLocation().begin, Position(3, 2));
        CHECK(result.errors[0].getMessage().find("@inline needs one reason") != std::string::npos);
        CHECK_EQ(result.errors[1].getLocation().begin, Position(5, 9));
        CHECK(result.errors[1].getMessage().find("must be a string constant") != std::string::npos);
    }

    ParseResult withoutFlag = tryParse(R"(
@[inline("a hot helper")]
local function a() end
)");
    REQUIRE(!withoutFlag.errors.empty());
    CHECK(withoutFlag.errors[0].getMessage().find("inline") != std::string::npos);
}

TEST_CASE_FIXTURE(Fixture, "empty_attribute_name_is_not_allowed")
{
    ParseResult result = tryParse(R"(
@
function hello(x, y)
    return x + y
end)");

    checkFirstErrorForAttributes(result.errors, 1, Location(Position(1, 0), Position(1, 1)), "Attribute name is missing");
}

TEST_CASE_FIXTURE(Fixture, "dont_parse_attributes_on_non_function_stat")
{
    // Luwu: with LuwuAttributesEverywhere, attributes are also allowed before `type`, `class` and assignments,
    // and the error lists them.
    const std::string expectedAfterAttribute = FFlag::LuwuAttributesEverywhere
        ? "Expected 'function', 'local function', 'const function', 'declare function', 'type', 'class', 'if', 'match', 'return', an "
          "assignment or a function type declaration after attribute, but got "
        : "Expected 'function', 'local function', 'const function', 'declare function' or a function type declaration after attribute, but got ";

    ParseResult pr1 = tryParse(R"(
@checked
if a<0 then a = 0 end)");
    // `@native` only goes on functions
    if (FFlag::LuwuAttributesEverywhere)
        checkFirstErrorForAttributes(pr1.errors, 1, Location(Position(1, 0), Position(1, 8)), "Attribute '@checked' can only be applied to functions");
    else
        checkFirstErrorForAttributes(pr1.errors, 1, Location(Position(2, 0), Position(2, 2)), expectedAfterAttribute + "'if' instead");

    ParseResult pr2 = tryParse(R"(
local i = 1
@checked
while a[i] do
    print(a[i])
    i = i + 1
end)");
    checkFirstErrorForAttributes(
        pr2.errors,
        1,
        Location(Position(3, 0), Position(3, 5)),
        expectedAfterAttribute + "'while' instead"
    );

    ParseResult pr3 = tryParse(R"(
@checked
do
    local a2 = 2*a
    local d = sqrt(b^2 - 4*a*c)
    x1 = (-b + d)/a2
    x2 = (-b - d)/a2
end)");
    checkFirstErrorForAttributes(
        pr3.errors,
        1,
        Location(Position(2, 0), Position(2, 2)),
        expectedAfterAttribute + "'do' instead"
    );

    ParseResult pr4 = tryParse(R"(
@checked
for i=1,10 do print(i) end
)");
    checkFirstErrorForAttributes(
        pr4.errors,
        1,
        Location(Position(2, 0), Position(2, 3)),
        expectedAfterAttribute + "'for' instead"
    );

    ParseResult pr5 = tryParse(R"(
@checked
repeat
    line = io.read()
until line ~= ""
)");
    checkFirstErrorForAttributes(
        pr5.errors,
        1,
        Location(Position(2, 0), Position(2, 6)),
        expectedAfterAttribute + "'repeat' instead"
    );


    ParseResult pr6 = tryParse(R"(
@checked
local x = 10
)");
    // Luwu: with LuwuAttributesEverywhere, a local can take attributes, so the error is that `@checked`
    // doesn't allow that position, reported on the attribute.
    if (FFlag::LuwuAttributesEverywhere)
        checkFirstErrorForAttributes(
            pr6.errors, 1, Location(Position(1, 0), Position(1, 8)), "Attribute '@checked' can only be applied to functions"
        );
    else
        checkFirstErrorForAttributes(
            pr6.errors, 1, Location(Position(2, 6), Position(2, 7)), "Expected 'function' after local declaration with attribute, but got 'x' instead"
        );

    ScopedFastFlag sffs[] = {{FFlag::LuauExportValueSyntax, true}};

    ParseResult pr7 = tryParse(R"(
@checked
export local x = 10
)");
    if (FFlag::LuwuAttributesEverywhere)
        checkFirstErrorForAttributes(
            pr7.errors, 1, Location(Position(1, 0), Position(1, 8)), "Attribute '@checked' can only be applied to functions"
        );
    else
        checkFirstErrorForAttributes(
            pr7.errors,
            1,
            Location(Position(2, 7), Position(2, 12)),
            "Expected 'function' after export declaration with attribute, but got 'local' instead"
        );

    ParseResult pr8 = tryParse(R"(
local i = 1
while a[i] do
    if a[i] == v then @checked break end
    i = i + 1
end
)");
    checkFirstErrorForAttributes(
        pr8.errors,
        1,
        Location(Position(3, 31), Position(3, 36)),
        expectedAfterAttribute + "'break' instead"
    );


    ParseResult pr9 = tryParse(R"(
function foo1 () @checked return 'a' end
)");
    // Luwu: `return` takes attributes too, but `@checked` only goes on functions
    if (FFlag::LuwuAttributesEverywhere)
        checkFirstErrorForAttributes(
            pr9.errors, 1, Location(Position(1, 17), Position(1, 25)), "Attribute '@checked' can only be applied to functions"
        );
    else
        checkFirstErrorForAttributes(
            pr9.errors, 1, Location(Position(1, 26), Position(1, 32)), expectedAfterAttribute + "'return' instead"
        );
}

TEST_CASE_FIXTURE(Fixture, "dont_parse_attribute_on_argument_non_function")
{
    ParseResult pr = tryParse(R"(
local function invoker(f, y)
    return f(y)
end

invoker(function(x) return (x + 2) end, @checked 1)
)");

    checkFirstErrorForAttributes(
        pr.errors,
        1,
        Location(Position(5, 40), Position(5, 48)),
        FFlag::LuwuAttributesEverywhere ? "Expected 'function', 'if', or 'match' after attribute, but got '1' instead"
                                        : "Expected 'function' declaration after attribute, but got '1' instead"
    );
}

TEST_CASE_FIXTURE(Fixture, "parse_attributes_on_if_match_and_return")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuAttributesEverywhere, true},
        {FFlag::DebugLuwuMatchExpressions, true},
    };

    // only analysis reads attributes written as comments
    ParseOptions options;
    options.analysisErrors = true;

    AstStatBlock* block = parse(
        R"(
@nonexhaustive
if x then end
@nonexhaustive
match x
case is 1 then
end
--@[nonexhaustive]
if x then end
local a = @nonexhaustive if x then 1 else 2
local b = @nonexhaustive match x case is 1 then 1 else 2
@nonexhaustive
return a, b
)",
        options
    );
    REQUIRE_EQ(block->body.size, 6);

    AstStatIf* first = block->body.data[0]->as<AstStatIf>();
    REQUIRE(first);
    CHECK_EQ(first->attributes.size, 1);
    CHECK_EQ(first->location.begin, Position(1, 0));
    CHECK_EQ(first->ifLocation.begin, Position(2, 0));

    AstStatMatch* match = block->body.data[1]->as<AstStatMatch>();
    REQUIRE(match);
    CHECK_EQ(match->attributes.size, 1);
    CHECK_EQ(match->location.begin, Position(3, 0));
    CHECK_EQ(match->matchLocation, Location(Position(4, 0), Position(4, 5)));

    // a comment is outside the statement
    AstStatIf* commented = block->body.data[2]->as<AstStatIf>();
    REQUIRE(commented);
    CHECK_EQ(commented->attributes.size, 1);
    CHECK_EQ(commented->location.begin, Position(8, 0));

    AstExprIfElse* ifElse = block->body.data[3]->as<AstStatLocal>()->values.data[0]->as<AstExprIfElse>();
    REQUIRE(ifElse);
    CHECK_EQ(ifElse->attributes.size, 1);
    AstExprMatch* matchExpr = block->body.data[4]->as<AstStatLocal>()->values.data[0]->as<AstExprMatch>();
    REQUIRE(matchExpr);
    CHECK_EQ(matchExpr->attributes.size, 1);

    AstStatReturn* ret = block->body.data[5]->as<AstStatReturn>();
    REQUIRE(ret);
    CHECK_EQ(ret->attributes.size, 1);
}

TEST_CASE_FIXTURE(Fixture, "nonexhaustive_attribute_errors")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuAttributesEverywhere, true}};

    ParseResult onFunction = tryParse("@nonexhaustive\nlocal function f() end");
    REQUIRE_EQ(onFunction.errors.size(), 1);
    CHECK(onFunction.errors[0].getMessage().find("@nonexhaustive") != std::string::npos);

    ParseResult withArguments = tryParse("@[nonexhaustive(1)]\nif x then end");
    REQUIRE_EQ(withArguments.errors.size(), 1);
    CHECK(withArguments.errors[0].getMessage().find("no arguments") != std::string::npos);

    ParseResult otherOnIf = tryParse("@native\nif x then end");
    REQUIRE_EQ(otherOnIf.errors.size(), 1);
}

TEST_CASE_FIXTURE(Fixture, "parse_attribute_on_function_type_declaration")
{
    ParseOptions opts;
    opts.allowDeclarationSyntax = true;

    std::string src = R"(
@checked declare function abs(n: number): number
)";

    ParseResult pr = tryParse(src, opts);
    CHECK_EQ(pr.errors.size(), 0);

    LUAU_ASSERT(pr.root->body.size == 1);

    AstStat* root = *(pr.root->body.data);

    auto func = root->as<AstStatDeclareFunction>();
    LUAU_ASSERT(func != nullptr);

    CHECK(func->isCheckedFunction());

    AstArray<AstAttr*> attributes = func->attributes;

    checkAttribute(attributes.data[0], AstAttr::Type::Checked, Location(Position(1, 0), Position(1, 8)));
}

TEST_CASE_FIXTURE(Fixture, "parse_attributes_on_function_type_declaration_in_table")
{
    ParseOptions opts;
    opts.allowDeclarationSyntax = true;

    std::string src = R"(
declare bit32: {
    band: @checked (...number) -> number
})";

    ParseResult pr = tryParse(src, opts);
    CHECK_EQ(pr.errors.size(), 0);

    LUAU_ASSERT(pr.root->body.size == 1);

    AstStat* root = *(pr.root->body.data);

    AstStatDeclareGlobal* glob = root->as<AstStatDeclareGlobal>();
    LUAU_ASSERT(glob);

    auto tbl = glob->type->as<AstTypeTable>();
    LUAU_ASSERT(tbl);

    LUAU_ASSERT(tbl->props.size == 1);
    AstTableProp prop = tbl->props.data[0];

    AstTypeFunction* func = prop.type->as<AstTypeFunction>();
    LUAU_ASSERT(func);

    AstArray<AstAttr*> attributes = func->attributes;

    CHECK_EQ(attributes.size, 1);
    checkAttribute(attributes.data[0], AstAttr::Type::Checked, Location(Position(2, 10), Position(2, 18)));
}

TEST_CASE_FIXTURE(Fixture, "dont_parse_attributes_on_non_function_type_declarations")
{
    ParseOptions opts;
    opts.allowDeclarationSyntax = true;

    ParseResult pr1 = tryParse(
        R"(
@checked declare foo: number
    )",
        opts
    );

    checkFirstErrorForAttributes(
        pr1.errors, 1, Location(Position(1, 17), Position(1, 20)), "Expected a function type declaration after attribute, but got 'foo' instead"
    );

    ParseResult pr2 = tryParse(
        R"(
@checked declare extern type Foo with
    prop: number
    function method(self, foo: number): string
end)",
        opts
    );

    checkFirstErrorForAttributes(
        pr2.errors, 1, Location(Position(1, 17), Position(1, 23)), "Expected a function type declaration after attribute, but got 'extern' instead"
    );

    ParseResult pr3 = tryParse(
        R"(
declare bit32: {
    band: @checked number
})",
        opts
    );

    checkFirstErrorForAttributes(
        pr3.errors, 1, Location(Position(2, 19), Position(2, 25)), "Expected '(' when parsing function parameters, got 'number'"
    );
}

TEST_CASE_FIXTURE(Fixture, "attributes_cannot_be_duplicated")
{
    ParseResult result = tryParse(R"(
@checked
    @checked
function hello(x, y)
    return x + y
end)");

    checkFirstErrorForAttributes(result.errors, 1, Location(Position(2, 4), Position(2, 12)), "Cannot duplicate attribute '@checked'");
}

TEST_CASE_FIXTURE(Fixture, "unsupported_attributes_are_not_allowed")
{
    ParseResult result = tryParse(R"(
@checked
    @cool_attribute
function hello(x, y)
    return x + y
end)");

    checkFirstErrorForAttributes(result.errors, 1, Location(Position(2, 4), Position(2, 19)), "Invalid attribute '@cool_attribute'");
}

TEST_CASE_FIXTURE(Fixture, "parse_attributes_beyond_functions")
{
    ScopedFastFlag betterAttributes{FFlag::LuwuAttributesEverywhere, true};

    AstStatBlock* stat = parse(R"(
@deprecated
type Puppy = string

@deprecated
local puppy = "whimper"

local pet_sounds = {
    @deprecated cat = "meow",
    dog = "woof",
}

type PetSounds = {
    @deprecated puppy: string,
    dog: string,
    @deprecated [string]: number,
}

local function speak(@deprecated old: string, new: string)
    return old .. new
end

local m = {}
@deprecated m.dog = "woof"
)");

    REQUIRE_EQ(stat->body.size, 7);

    const AstStatTypeAlias* alias = stat->body.data[0]->as<AstStatTypeAlias>();
    REQUIRE(alias);
    REQUIRE_EQ(alias->attributes.size, 1);
    checkAttribute(alias->attributes.data[0], AstAttr::Type::Deprecated, Location{{1, 0}, {1, 11}});

    const AstStatLocal* local = stat->body.data[1]->as<AstStatLocal>();
    REQUIRE(local);
    REQUIRE_EQ(local->attributes.size, 1);
    checkAttribute(local->attributes.data[0], AstAttr::Type::Deprecated, Location{{4, 0}, {4, 11}});

    // A table constructor entry carries its own attributes; the entries without any stay empty.
    const AstStatLocal* soundsLocal = stat->body.data[2]->as<AstStatLocal>();
    REQUIRE(soundsLocal);
    REQUIRE_EQ(soundsLocal->values.size, 1);
    const AstExprTable* sounds = soundsLocal->values.data[0]->as<AstExprTable>();
    REQUIRE(sounds);
    REQUIRE_EQ(sounds->items.size, 2);
    REQUIRE_EQ(sounds->items.data[0].attributes.size, 1);
    CHECK(sounds->items.data[0].attributes.data[0]->type == AstAttr::Type::Deprecated);
    CHECK_EQ(sounds->items.data[1].attributes.size, 0);

    // A table type's fields and its indexer each carry theirs.
    const AstStatTypeAlias* petSounds = stat->body.data[3]->as<AstStatTypeAlias>();
    REQUIRE(petSounds);
    const AstTypeTable* petSoundsTy = petSounds->type->as<AstTypeTable>();
    REQUIRE(petSoundsTy);
    REQUIRE_EQ(petSoundsTy->props.size, 2);
    REQUIRE_EQ(petSoundsTy->props.data[0].attributes.size, 1);
    CHECK(petSoundsTy->props.data[0].attributes.data[0]->type == AstAttr::Type::Deprecated);
    CHECK_EQ(petSoundsTy->props.data[1].attributes.size, 0);
    REQUIRE(petSoundsTy->indexer);
    REQUIRE_EQ(petSoundsTy->indexer->attributes.size, 1);
    CHECK(petSoundsTy->indexer->attributes.data[0]->type == AstAttr::Type::Deprecated);

    // A parameter's attributes ride on its AstLocal.
    const AstStatLocalFunction* speak = stat->body.data[4]->as<AstStatLocalFunction>();
    REQUIRE(speak);
    REQUIRE_EQ(speak->func->args.size, 2);
    REQUIRE_EQ(speak->func->args.data[0]->attributes.size, 1);
    CHECK(speak->func->args.data[0]->attributes.data[0]->type == AstAttr::Type::Deprecated);
    CHECK_EQ(speak->func->args.data[1]->attributes.size, 0);

    const AstStatAssign* assign = stat->body.data[6]->as<AstStatAssign>();
    REQUIRE(assign);
    REQUIRE_EQ(assign->attributes.size, 1);
    CHECK(assign->attributes.data[0]->type == AstAttr::Type::Deprecated);
}

TEST_CASE_FIXTURE(Fixture, "bare_attribute_arguments_are_diagnosed_precisely")
{
    ScopedFastFlag betterAttributes{FFlag::LuwuAttributesEverywhere, true};

    // Writing the arguments bare is the likeliest mistake, since that is how other languages spell
    // it, so it gets a diagnostic that talks about attributes rather than about the next token.
    {
        ParseResult result = tryParse(R"(
@deprecated { use = "dog" }
local puppy = "whimper"
)");

        REQUIRE(!result.errors.empty());
        CHECK_EQ(
            result.errors[0].getMessage(),
            "Attribute arguments must be written as '@[deprecated ...]'; a bare '@deprecated' cannot take arguments"
        );

        // Recovered: the arguments are still attached, so this is the only error and the attribute
        // means what was intended.
        REQUIRE_EQ(result.root->body.size, 1);
        const AstStatLocal* local = result.root->body.data[0]->as<AstStatLocal>();
        REQUIRE(local);
        REQUIRE_EQ(local->attributes.size, 1);
        AstAttr::DeprecatedInfo info = local->attributes.data[0]->deprecatedInfo();
        REQUIRE(info.use.has_value());
        CHECK_EQ(*info.use, "dog");
        CHECK_EQ(result.errors.size(), 1);
    }

    // A string argument written bare is the same mistake.
    {
        ParseResult result = tryParse(R"(
@deprecated "some reason"
local q = 1
)");

        REQUIRE(!result.errors.empty());
        CHECK_EQ(
            result.errors[0].getMessage(),
            "Attribute arguments must be written as '@[deprecated ...]'; a bare '@deprecated' cannot take arguments"
        );
    }

    // But inside a table -- value or type -- an entry may legitimately *be* a table or a string, so
    // these are attributed entries and not arguments written the wrong way.
    {
        ParseResult result = tryParse("local t = { @deprecated {1, 2} }");
        CHECK(result.errors.empty());
    }

    {
        ParseResult result = tryParse("type T = { @deprecated {string} }");
        CHECK(result.errors.empty());
    }

    // `(` is never treated as arguments: an attributed function type is existing syntax and the two
    // would be ambiguous, which is the whole reason arguments are bracketed.
    {
        ParseOptions opts;
        opts.allowDeclarationSyntax = true;

        ParseResult result = tryParse(
            R"(
declare bit32: {
    band: @checked (...number) -> number
})",
            opts
        );
        CHECK_EQ(result.errors.size(), 0);
    }
}

TEST_CASE_FIXTURE(Fixture, "bare_attribute_arguments_are_upstream_errors_without_the_flag")
{
    ScopedFastFlag betterAttributes{FFlag::LuwuAttributesEverywhere, false};

    // Without the feature, `{` after a bare attribute is just the token after the attribute.
    ParseResult result = tryParse(R"(
@checked { use = "dog" }
local function f() end
)");

    REQUIRE(!result.errors.empty());
    CHECK_EQ(
        result.errors[0].getMessage(),
        "Expected 'function', 'local function', 'const function', 'declare function' or a function type declaration after attribute, but got "
        "'{' instead"
    );
}

TEST_CASE_FIXTURE(Fixture, "attributes_before_function_in_a_table_list_entry_belong_to_the_function")
{
    ScopedFastFlag betterAttributes{FFlag::LuwuAttributesEverywhere, true};

    ParseResult result = tryParse(R"(
local t = {
    @native function() return 1 end,
    @deprecated function() end,
    @deprecated key = function() end,
}
)");
    REQUIRE_EQ(result.errors.size(), 0);

    REQUIRE_EQ(result.root->body.size, 1);
    const AstStatLocal* local = result.root->body.data[0]->as<AstStatLocal>();
    REQUIRE(local);
    REQUIRE_EQ(local->values.size, 1);
    const AstExprTable* table = local->values.data[0]->as<AstExprTable>();
    REQUIRE(table);
    REQUIRE_EQ(table->items.size, 3);

    for (size_t i = 0; i < 2; ++i)
    {
        const AstExprTable::Item& item = table->items.data[i];
        CHECK_EQ(item.attributes.size, 0);
        const AstExprFunction* function = item.value->as<AstExprFunction>();
        REQUIRE(function);
        REQUIRE_EQ(function->attributes.size, 1);
    }

    CHECK(table->items.data[0].value->as<AstExprFunction>()->hasNativeAttribute());
    CHECK(table->items.data[1].value->as<AstExprFunction>()->hasAttribute(AstAttr::Type::Deprecated));

    // A keyed entry's attributes stay on the entry.
    const AstExprTable::Item& keyed = table->items.data[2];
    REQUIRE_EQ(keyed.attributes.size, 1);
    CHECK(keyed.attributes.data[0]->type == AstAttr::Type::Deprecated);
    const AstExprFunction* keyedFunction = keyed.value->as<AstExprFunction>();
    REQUIRE(keyedFunction);
    CHECK_EQ(keyedFunction->attributes.size, 0);
}

TEST_CASE_FIXTURE(Fixture, "attributes_on_exported_types_and_classes")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuAttributesEverywhere, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuauExportValueSyntax, true},
    };

    ParseOptions options;
    options.analysisErrors = true;

    AstStatBlock* root = parse(
        R"(
@[deprecated { use = "Dog" }]
export type Puppy = string

@deprecated export class Kitten end

--@[deprecated]
export type Chick = string

--@[deprecated]
export class Duckling end
)",
        options
    );
    REQUIRE_EQ(root->body.size, 4);

    AstStatTypeAlias* puppy = root->body.data[0]->as<AstStatTypeAlias>();
    REQUIRE(puppy);
    CHECK(puppy->exported);
    CHECK(findDeprecatedInfo(puppy->attributes));
    CHECK_EQ(puppy->location.begin.line, 1);
    REQUIRE(puppy->exportLocation);
    CHECK_EQ(puppy->exportLocation->begin, Position(2, 0));

    AstStatClass* kitten = root->body.data[1]->as<AstStatClass>();
    REQUIRE(kitten);
    CHECK(kitten->exported);
    CHECK(kitten->name->isExported);
    CHECK(findDeprecatedInfo(kitten->attributes));
    REQUIRE(kitten->exportLocation);
    CHECK_EQ(kitten->exportLocation->begin, Position(4, 12));

    AstStatTypeAlias* chick = root->body.data[2]->as<AstStatTypeAlias>();
    REQUIRE(chick);
    CHECK(findDeprecatedInfo(chick->attributes));

    AstStatClass* duckling = root->body.data[3]->as<AstStatClass>();
    REQUIRE(duckling);
    CHECK(findDeprecatedInfo(duckling->attributes));
}

TEST_CASE_FIXTURE(Fixture, "attributes_an_exported_type_or_class_cannot_take")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuAttributesEverywhere, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuauExportValueSyntax, true},
    };

    ParseResult result = tryParse(R"(
@native export type Puppy = string
@native export class Kitten end
@native export type function f(t) return t end
)");

    REQUIRE_EQ(result.errors.size(), 3);
    CHECK_EQ(result.errors[0].getLocation(), Location(Position(1, 0), Position(1, 7)));
    CHECK_EQ(result.errors[1].getLocation(), Location(Position(2, 0), Position(2, 7)));
    CHECK_EQ(result.errors[2].getLocation().begin, Position(3, 0));

    ParseOptions luau;
    luau.language = Language::Luau;
    result = tryParse("@deprecated export type Puppy = string", luau);
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK(result.errors[0].getMessage().find("--@[deprecated]") != std::string::npos);

    result = tryParse("--@[deprecated]\nexport type Puppy = string", luau);
    CHECK(result.errors.empty());

    ParseOptions analysis;
    analysis.analysisErrors = true;
    result = tryParse("--@[deprecated]\nexport type function f(t) return t end", analysis);
    CHECK(result.errors.empty());
}

TEST_CASE_FIXTURE(BuiltinsFixture, "typing_attributes_on_exports_has_no_cascades")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuAttributesEverywhere, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuauExportValueSyntax, true},
    };

    checkTypewriting(*this, "", "@deprecated export type Puppy = string", "\nlocal _x = 1\n");
    checkTypewriting(*this, "", "@deprecated ", "export type Puppy = string\nlocal _x = 1\n");
    checkTypewriting(*this, "", "@deprecated export puppy = 1", "\nlocal _x = 1\n");
    checkTypewriting(*this, "", "@deprecated", "\nexport puppy = 1\nlocal _x = 1\n");
}

TEST_CASE_FIXTURE(Fixture, "attributes_on_a_type_function")
{
    ScopedFastFlag betterAttributes{FFlag::LuwuAttributesEverywhere, true};

    AstStatBlock* block = parse(R"(
@deprecated
type function f(t)
    return t
end
)");

    REQUIRE_EQ(block->body.size, 1);
    AstStatTypeFunction* function = block->body.data[0]->as<AstStatTypeFunction>();
    REQUIRE(function);
    CHECK_EQ(function->location.begin, Position(1, 0));
    REQUIRE_EQ(function->attributes.size, 1);
    CHECK_EQ(function->attributes.data[0]->type, AstAttr::Type::Deprecated);
}

TEST_CASE_FIXTURE(Fixture, "attributes_on_function_type_parameters")
{
    ScopedFastFlag betterAttributes{FFlag::LuwuAttributesEverywhere, true};

    AstStatBlock* block = parse("type Speak = (string, @deprecated volume: number, pitch: number) -> ()");
    AstStatTypeAlias* alias = block->body.data[0]->as<AstStatTypeAlias>();
    REQUIRE(alias);
    AstTypeFunction* function = alias->type->as<AstTypeFunction>();
    REQUIRE(function);
    REQUIRE_EQ(function->argNames.size, 3);
    REQUIRE_EQ(function->argAttributes.size, 2);
    CHECK_EQ(function->argAttributes.data[0].size, 0);
    REQUIRE_EQ(function->argAttributes.data[1].size, 1);
    CHECK_EQ(function->argAttributes.data[1].data[0]->type, AstAttr::Type::Deprecated);

    // a function type inside the return type of a function
    ParseResult nested = tryParse("local function f(): (@deprecated volume: number) -> () return print end");
    CHECK(nested.errors.empty());

    for (const char* unnamed : {
             "type Speak = (@deprecated number) -> ()",
             "type Speak = (@deprecated ...number) -> ()",
             "type Speak = (@deprecated (volume: number) -> ()) -> ()",
             "local function f(): (@deprecated number, string) return 1, 'woof' end",
         })
    {
        CAPTURE(unnamed);
        ParseResult result = tryParse(unnamed);
        REQUIRE_EQ(result.errors.size(), 1);
        CHECK(result.errors[0].getMessage().find("a parameter with a name") != std::string::npos);
    }

    ParseResult wrongAttribute = tryParse("type Speak = (@native number) -> ()");
    REQUIRE_EQ(wrongAttribute.errors.size(), 1);
    CHECK_EQ(wrongAttribute.errors[0].getMessage(), "Attribute '@native' can only be applied to functions");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "attributes_on_function_type_parameters_typewriting")
{
    ScopedFastFlag sffs[] = {{FFlag::DebugLuauForceOldSolver, false}, {FFlag::LuwuAttributesEverywhere, true}};

    checkTypewriting(*this, "type Speak = (", "@deprecated volume: number", ") -> ()\n");
    checkTypewriting(*this, "type Speak = (pitch: number", ", @deprecated volume: number", ") -> ()\n");
}

TEST_CASE_FIXTURE(Fixture, "attributes_are_rejected_in_positions_they_do_not_allow")
{
    ScopedFastFlag betterAttributes{FFlag::LuwuAttributesEverywhere, true};

    // `@native` registers itself as function-only, so every other position refuses it -- and says
    // which position it was written on. Nothing here is a hand-written check per position; they all
    // come from the one registry entry.
    auto checkRejected = [](const ParseResult& result, const char* message)
    {
        REQUIRE(!result.errors.empty());
        CHECK_EQ(result.errors[0].getMessage(), message);
    };

    checkRejected(tryParse("@native type X = number"), "Attribute '@native' can only be applied to functions");
    checkRejected(tryParse("@native local x = 1"), "Attribute '@native' can only be applied to functions");
    checkRejected(tryParse("local t = { @native a = 1 }"), "Attribute '@native' can only be applied to functions");
    checkRejected(tryParse("type T = { @native a: number }"), "Attribute '@native' can only be applied to functions");
    checkRejected(tryParse("type T = { @native [string]: number }"), "Attribute '@native' can only be applied to functions");
    checkRejected(tryParse("local function f(@native a) return a end"), "Attribute '@native' can only be applied to functions");
    checkRejected(tryParse("local m = {} @native m.x = 1"), "Attribute '@native' can only be applied to functions");

    // An array-like table type desugars to an indexer, so that is what it is reported as.
    checkRejected(tryParse("type T = { @native number }"), "Attribute '@native' can only be applied to functions");

    // Exactly one error, not one from the parse and another from pinning the position down.
    ParseResult result = tryParse("@native type X = number");
    CHECK_EQ(result.errors.size(), 1);
}

TEST_CASE_FIXTURE(Fixture, "table_type_field_attributes_are_distinct_from_its_type_s_attributes")
{
    ScopedFastFlag betterAttributes{FFlag::LuwuAttributesEverywhere, true};

    ParseOptions opts;
    opts.allowDeclarationSyntax = true;

    // Before the name the attribute belongs to the field; after the colon it belongs to the
    // function type. `@checked (...number) -> number` is also why parametrized attributes are
    // bracketed: if a bare attribute took arguments, `(...number)` would be ambiguous between the
    // attribute's arguments and the function type's parameter list.
    ParseResult pr = tryParse(
        R"(
declare bit32: {
    @deprecated band: @checked (...number) -> number
})",
        opts
    );
    CHECK_EQ(pr.errors.size(), 0);

    REQUIRE_EQ(pr.root->body.size, 1);
    AstStatDeclareGlobal* glob = pr.root->body.data[0]->as<AstStatDeclareGlobal>();
    REQUIRE(glob);

    AstTypeTable* tbl = glob->type->as<AstTypeTable>();
    REQUIRE(tbl);
    REQUIRE_EQ(tbl->props.size, 1);

    const AstTableProp& prop = tbl->props.data[0];
    REQUIRE_EQ(prop.attributes.size, 1);
    CHECK(prop.attributes.data[0]->type == AstAttr::Type::Deprecated);

    AstTypeFunction* func = prop.type->as<AstTypeFunction>();
    REQUIRE(func);
    REQUIRE_EQ(func->attributes.size, 1);
    CHECK(func->attributes.data[0]->type == AstAttr::Type::Checked);
}

TEST_CASE_FIXTURE(Fixture, "can_parse_leading_bar_unions_successfully")
{
    parse(R"(type A = | "Hello" | "World")");
}

TEST_CASE_FIXTURE(Fixture, "can_parse_leading_ampersand_intersections_successfully")
{
    parse(R"(type A = & { string } & { number })");
}

TEST_CASE_FIXTURE(Fixture, "mixed_leading_intersection_and_union_not_allowed")
{
    matchParseError("type A = & number | string | boolean", "Mixing union and intersection types is not allowed; consider wrapping in parentheses.");
    matchParseError("type A = | number & string & boolean", "Mixing union and intersection types is not allowed; consider wrapping in parentheses.");
}

TEST_CASE_FIXTURE(Fixture, "grouped_function_type")
{
    const auto root = parse(R"(
        type X<T> = T
        local x: X<(() -> ())?>
    )");
    LUAU_ASSERT(root);
    CHECK_EQ(root->body.size, 2);
    auto assignment = root->body.data[1]->as<AstStatLocal>();
    LUAU_ASSERT(assignment);
    CHECK_EQ(assignment->vars.size, 1);
    CHECK_EQ(assignment->values.size, 0);
    auto binding = assignment->vars.data[0];
    CHECK_EQ(binding->name, "x");
    auto genericTy = binding->annotation->as<AstTypeReference>();
    LUAU_ASSERT(genericTy);
    CHECK_EQ(genericTy->parameters.size, 1);
    auto paramTy = genericTy->parameters.data[0];
    LUAU_ASSERT(paramTy.type);
    auto unionTy = paramTy.type->as<AstTypeUnion>();
    LUAU_ASSERT(unionTy);
    CHECK_EQ(unionTy->types.size, 2);
    auto groupTy = unionTy->types.data[0]->as<AstTypeGroup>(); // (() -> ())
    REQUIRE(groupTy);
    CHECK(groupTy->type->is<AstTypeFunction>());          // () -> ()
    CHECK(unionTy->types.data[1]->is<AstTypeOptional>()); // ?
}

TEST_CASE_FIXTURE(Fixture, "complex_union_in_generic_ty")
{
    const auto root = parse(R"(
        type X<T> = T
        local x: X<
            | number
            | boolean
            | string
        >
    )");
    LUAU_ASSERT(root);
    CHECK_EQ(root->body.size, 2);
    auto assignment = root->body.data[1]->as<AstStatLocal>();
    LUAU_ASSERT(assignment);
    CHECK_EQ(assignment->vars.size, 1);
    CHECK_EQ(assignment->values.size, 0);
    auto binding = assignment->vars.data[0];
    CHECK_EQ(binding->name, "x");
    auto genericTy = binding->annotation->as<AstTypeReference>();
    LUAU_ASSERT(genericTy);
    CHECK_EQ(genericTy->parameters.size, 1);
    auto paramTy = genericTy->parameters.data[0];
    LUAU_ASSERT(paramTy.type);
    auto unionTy = paramTy.type->as<AstTypeUnion>();
    LUAU_ASSERT(unionTy);
    CHECK_EQ(unionTy->types.size, 3);
    // NOTE: These are `const char*` so we can compare them to `AstName`s later.
    std::vector<const char*> expectedTypes{"number", "boolean", "string"};
    for (size_t i = 0; i < expectedTypes.size(); i++)
    {
        auto ty = unionTy->types.data[i]->as<AstTypeReference>();
        LUAU_ASSERT(ty);
        CHECK_EQ(ty->name, expectedTypes[i]);
    }
}

TEST_CASE_FIXTURE(Fixture, "recover_from_bad_table_type")
{
    ParseOptions opts;
    opts.allowDeclarationSyntax = true;
    const auto result = tryParse(
        R"(
        declare extern type Widget with
            state: {string: function(string, Widget)}
        end
    )",
        opts
    );
    CHECK_EQ(result.errors.size(), 2);
}

TEST_CASE_FIXTURE(Fixture, "function_name_has_correct_start_location")
{
    AstStatBlock* block = parse(R"(
        function simple()
        end

        function T:complex()
        end
    )");

    REQUIRE_EQ(2, block->body.size);

    const auto function1 = block->body.data[0]->as<AstStatFunction>();
    LUAU_ASSERT(function1);
    CHECK_EQ(Position{1, 17}, function1->name->location.begin);

    const auto function2 = block->body.data[1]->as<AstStatFunction>();
    LUAU_ASSERT(function2);
    CHECK_EQ(Position{4, 17}, function2->name->location.begin);
}

TEST_CASE_FIXTURE(Fixture, "stat_end_includes_semicolon_position")
{
    AstStatBlock* block = parse(R"(
        local x = 1
        local y = 2;
        local z = 3  ;
    )");

    REQUIRE_EQ(3, block->body.size);

    const auto stat1 = block->body.data[0];
    LUAU_ASSERT(stat1);
    CHECK_FALSE(stat1->hasSemicolon);
    CHECK_EQ(Position{1, 19}, stat1->location.end);

    const auto stat2 = block->body.data[1];
    LUAU_ASSERT(stat2);
    CHECK(stat2->hasSemicolon);
    CHECK_EQ(Position{2, 20}, stat2->location.end);

    const auto stat3 = block->body.data[2];
    LUAU_ASSERT(stat3);
    CHECK(stat3->hasSemicolon);
    CHECK_EQ(Position{3, 22}, stat3->location.end);
}

TEST_CASE_FIXTURE(Fixture, "parsing_type_suffix_for_return_type_with_variadic")
{
    ScopedFastFlag sff{DFFlag::DebugLuauReportReturnTypeVariadicWithTypeSuffix, true};

    ParseResult result = tryParse(R"(
        function foo(): (string, ...number) | boolean
        end
    )");

    // TODO(CLI-140667): this should produce a ParseError in future when we fix the invalid syntax
    CHECK(result.errors.size() == 0);
    CHECK_EQ(luau_telemetry_parsed_return_type_variadic_with_type_suffix, true);
}

TEST_CASE_FIXTURE(Fixture, "parsing_string_union_indexers")
{
    parse(R"(type foo = { ["bar" | "baz"]: number })");
}

TEST_CASE_FIXTURE(Fixture, "parsing_incomplete_string_interpolation_missing_curly_at_eof")
{
    auto parseResult = tryParse(R"(print(`{e.x} {e.a)");
    const auto first = parseResult.root->body.data[0];
    auto expr = first->as<AstStatExpr>();
    CHECK(expr != nullptr);
    auto call = expr->expr->as<AstExprCall>();
    CHECK(call != nullptr);
    auto interpString = call->args.data[0]->as<AstExprInterpString>();
    CHECK(interpString != nullptr);
    CHECK(interpString->expressions.size == 2);
    CHECK(interpString->location.begin == Position(0, 6));
    CHECK(interpString->location.end == Position(0, 17));
    CHECK_EQ(parseResult.errors.size(), 2);

    auto err = parseResult.errors[0];
    CHECK_EQ(err.getMessage(), "Malformed interpolated string; did you forget to add a '}'?");
    CHECK_EQ(err.getLocation(), Location({0, 16}, {0, 17}));
}

TEST_CASE_FIXTURE(Fixture, "parsing_incomplete_string_interpolation_missing_backtick_at_eof")
{
    auto parseResult = tryParse(R"(print(`{e.x} {e.a})");
    const auto first = parseResult.root->body.data[0];
    auto expr = first->as<AstStatExpr>();
    CHECK(expr != nullptr);
    auto call = expr->expr->as<AstExprCall>();
    CHECK(call != nullptr);
    auto interpString = call->args.data[0]->as<AstExprInterpString>();
    CHECK(interpString != nullptr);
    CHECK(interpString->expressions.size == 2);
    CHECK(interpString->location.begin == Position(0, 6));
    CHECK(interpString->location.end == Position(0, 18));
    CHECK_EQ(parseResult.errors.size(), 2);

    auto err = parseResult.errors[0];
    CHECK_EQ(err.getMessage(), "Malformed interpolated string; did you forget to add a '`'?");
    CHECK_EQ(err.getLocation(), Location({0, 17}, {0, 18}));
}

TEST_CASE_FIXTURE(Fixture, "parsing_incomplete_string_interpolation_missing_curly_with_backtick_at_eof")
{
    auto parseResult = tryParse(R"(print(`{e.x} {e.a`)");
    const auto first = parseResult.root->body.data[0];
    auto expr = first->as<AstStatExpr>();
    CHECK(expr != nullptr);
    auto call = expr->expr->as<AstExprCall>();
    CHECK(call != nullptr);
    auto interpString = call->args.data[0]->as<AstExprInterpString>();
    CHECK(interpString != nullptr);
    CHECK(interpString->expressions.size == 2);
    CHECK(interpString->location.begin == Position(0, 6));
    CHECK(interpString->location.end == Position(0, 18));
    CHECK_EQ(parseResult.errors.size(), 2);

    auto err = parseResult.errors[0];
    CHECK_EQ(err.getMessage(), "Malformed interpolated string; did you forget to add a '}'?");
    CHECK_EQ(err.getLocation(), Location({0, 17}, {0, 18}));
}

TEST_CASE_FIXTURE(Fixture, "parsing_incomplete_string_interpolation_missing_curly_broken_string")
{
    auto parseResult = tryParse(R"(print(`{e.x} {e.a
)");
    const auto first = parseResult.root->body.data[0];
    auto expr = first->as<AstStatExpr>();
    CHECK(expr != nullptr);
    auto call = expr->expr->as<AstExprCall>();
    CHECK(call != nullptr);
    auto interpString = call->args.data[0]->as<AstExprInterpString>();
    CHECK(interpString != nullptr);
    CHECK(interpString->expressions.size == 2);
    CHECK(interpString->location.begin == Position(0, 6));
    CHECK(interpString->location.end == Position(0, 17));
    CHECK_EQ(parseResult.errors.size(), 2);

    auto err = parseResult.errors[0];
    CHECK_EQ(err.getMessage(), "Malformed interpolated string; did you forget to add a '}'?");
    CHECK_EQ(err.getLocation(), Location({0, 16}, {0, 17}));
}

TEST_CASE_FIXTURE(Fixture, "parsing_incomplete_string_interpolation_missing_backtick_broken_string")
{
    auto parseResult = tryParse(R"(print(`{e.x} {e.a}
)");
    const auto first = parseResult.root->body.data[0];
    auto expr = first->as<AstStatExpr>();
    CHECK(expr != nullptr);
    auto call = expr->expr->as<AstExprCall>();
    CHECK(call != nullptr);
    auto interpString = call->args.data[0]->as<AstExprInterpString>();
    CHECK(interpString != nullptr);
    CHECK(interpString->expressions.size == 2);
    CHECK(interpString->location.begin == Position(0, 6));
    CHECK(interpString->location.end == Position(0, 18));
    CHECK_EQ(parseResult.errors.size(), 2);

    auto err = parseResult.errors[0];
    CHECK_EQ(err.getMessage(), "Malformed interpolated string; did you forget to add a '`'?");
    CHECK_EQ(err.getLocation(), Location({0, 17}, {0, 18}));
}

TEST_CASE_FIXTURE(Fixture, "parsing_incomplete_string_interpolation_missing_curly_with_backtick_broken_string")
{
    auto parseResult = tryParse(R"(print(`{e.x} {e.a`
)");
    const auto first = parseResult.root->body.data[0];
    auto expr = first->as<AstStatExpr>();
    CHECK(expr != nullptr);
    auto call = expr->expr->as<AstExprCall>();
    CHECK(call != nullptr);
    auto interpString = call->args.data[0]->as<AstExprInterpString>();
    CHECK(interpString != nullptr);
    CHECK(interpString->expressions.size == 2);
    CHECK(interpString->location.begin == Position(0, 6));
    CHECK(interpString->location.end == Position(0, 18));
    CHECK_EQ(parseResult.errors.size(), 2);

    auto err = parseResult.errors[0];
    CHECK_EQ(err.getMessage(), "Malformed interpolated string; did you forget to add a '}'?");
    CHECK_EQ(err.getLocation(), Location({0, 17}, {0, 18}));
}

TEST_CASE_FIXTURE(Fixture, "parse_type_name")
{
    std::string code = "<A>(A, string, boolean?) -> number";
    Allocator allocator;
    AstNameTable names{allocator};

    ParseNodeResult<AstType> result = Parser::parseType(code.data(), code.size(), names, allocator);

    REQUIRE(result.errors.empty());
    REQUIRE(result.root);

    auto fun = result.root->as<AstTypeFunction>();
    REQUIRE(fun);
    REQUIRE(1 == fun->generics.size);
    REQUIRE(3 == fun->argTypes.types.size);

    auto returnPack = fun->returnTypes->as<AstTypePackExplicit>();
    REQUIRE(returnPack);
    REQUIRE(1 == returnPack->typeList.types.size);
}

TEST_CASE_FIXTURE(Fixture, "explicit_type_instantiation_errors")
{
    matchParseError("local a = x:a<<T>>", "Expected '(', '{' or <string> when parsing function call, got <eof>");
}

// Luwu: every export is const, so upstream's `export local` declarations are plain exports here, and its forward
// declarations (`export local f, g`) are locals exported once they're assigned
TEST_CASE_FIXTURE(Fixture, "export_value_rfc")
{
    // Final bindings make some of these lines errors
    ScopedFastFlag noFinalBindings{FFlag::DebugLuwuFinalBindings, false};
    ScopedFastFlag sffs[] = {{FFlag::LuauExportValueSyntax, true}};

    AstStatBlock* block = parse(R"(
export version = "1.0.0"
export TAU = math.pi * 2
export settings: Settings = getSettings()
export a, b, c = 1, 2, 3

export function add(a: number, b: number): number
    return a + b
end

local f, g
function f()
    return g()
end

function g()
    return 42
end
export f, g = f, g

local function ret(): (string, number, boolean)
    return "heh", 42, false
end
export x, y, z = ret()
    )");

    REQUIRE(block != nullptr);
    REQUIRE_EQ(11, block->body.size);

    // The exported declarations, which are all const
    for (size_t index : {0, 1, 2, 3, 8, 10})
    {
        INFO(index);
        AstStatLocal* exported = block->body.data[index]->as<AstStatLocal>();
        REQUIRE(exported != nullptr);
        CHECK(exported->isExported);
        CHECK(exported->isConst);
        for (AstLocal* local : exported->vars)
        {
            CHECK(local->isExported);
            CHECK(local->isConst);
        }
    }

    AstStatLocal* settings = block->body.data[2]->as<AstStatLocal>();
    REQUIRE_EQ(1, settings->vars.size);
    REQUIRE(settings->vars.data[0]->annotation != nullptr);

    REQUIRE_EQ(3, block->body.data[3]->as<AstStatLocal>()->vars.size);

    AstStatLocalFunction* add = block->body.data[4]->as<AstStatLocalFunction>();
    REQUIRE(add != nullptr);
    CHECK(add->name->isExported);
    CHECK(add->name->isConst);

    AstStatLocal* forwardDecls = block->body.data[5]->as<AstStatLocal>();
    REQUIRE(forwardDecls != nullptr);
    CHECK(!forwardDecls->isExported);
    REQUIRE_EQ(2, forwardDecls->vars.size);
    CHECK_EQ(0, forwardDecls->values.size);

    REQUIRE(block->body.data[6]->is<AstStatFunction>());
    REQUIRE(block->body.data[7]->is<AstStatFunction>());

    REQUIRE_EQ(3, block->body.data[10]->as<AstStatLocal>()->vars.size);

    parse(R"(
export type Config = {
    debug: boolean,
    timeout: number,
}

return {
    debug = false,
    timeout = 5,
}
    )");
}

TEST_CASE_FIXTURE(Fixture, "export_value_parse_failures")
{
    ScopedFastFlag sffs[] = {{FFlag::LuauExportValueSyntax, true}, {FFlag::LuwuClasses, true}};

    auto expectParseError = [&](const std::string& source)
    {
        INFO(source);
        ParseResult result = tryParse(source);
        CHECK_FALSE(result.errors.empty());
        return result;
    };

    // Luwu: `export foo = 5` is `export const foo = 5`, so only the forms without a value fail
    for (const std::string source : {
             R"(
export foo
    )",
             R"(
function foo()
end
export foo
    )",
             R"(
export local function foo()
end
    )",
         })
    {
        expectParseError(source);
    }

    ParseResult duplicateExport = expectParseError(R"(
export foo = 1
export foo = 2
    )");
    CHECK_NE(duplicateExport.errors.front().getMessage().find("foo"), std::string::npos);

    matchParseError(
        R"(
export answer = 42
return {answer = answer}
    )",
        "Exporting values is not compatible with top-level return (export/return conflict)"
    );

    matchParseError(
        R"(
if skip then
    return
end

export answer = 42
    )",
        "Exporting values is not compatible with top-level return (export/return conflict)"
    );

    matchParseError(
        R"(
export class Player
    health: number

    function setHealth(self, health: number)
        self.health = health
        return self
    end

    function getHealth(self): number
        return self.health
    end
end

return Player {health = 100}
    )",
        "Exporting values is not compatible with top-level return (export/return conflict)"
    );

    for (const std::string source : {
             R"(
if true then
    export insideIf = 1
end
    )",
             R"(
do
    export insideDo = 1
end
    )",
             R"(
while true do
    export insideWhile = 1
end
    )",
             R"(
repeat
    export insideRepeat = 1
until true
    )",
             R"(
for i = 1, 1 do
    export insideFor = i
end
    )",
             R"(
local function test()
    export insideFunction = 1
end
    )",
         })
    {
        matchParseError(source, "'export' may only be applied to top-level statements");
    }
}

TEST_CASE_FIXTURE(Fixture, "export_value_parse_edge_cases")
{
    ScopedFastFlag sffs[] = {{FFlag::LuauExportValueSyntax, true}};

    AstStatBlock* contextualKeywordUses = parse(R"(
export = 5
export += 1
export()
    )");
    REQUIRE(contextualKeywordUses != nullptr);
    REQUIRE_EQ(3, contextualKeywordUses->body.size);
    CHECK(contextualKeywordUses->body.data[0]->is<AstStatAssign>());
    CHECK(contextualKeywordUses->body.data[1]->is<AstStatCompoundAssign>());
    CHECK(contextualKeywordUses->body.data[2]->is<AstStatExpr>());

    parse("export x = 5");
    parse(R"(
export function foo()
end
    )");

    // Luwu Export Values (rfcs/export-values.md): `export name = value` declares a const export
    AstStatBlock* luwuForms = parse(R"(
export function bar()
end
export answer = 42
export a, b: number = 1, 2
    )");
    REQUIRE(luwuForms != nullptr);
    REQUIRE_EQ(3, luwuForms->body.size);

    AstStatLocalFunction* bar = luwuForms->body.data[0]->as<AstStatLocalFunction>();
    REQUIRE(bar != nullptr);
    CHECK(bar->name->isExported);
    CHECK(bar->name->isConst);

    for (size_t i = 1; i < 3; ++i)
    {
        AstStatLocal* implied = luwuForms->body.data[i]->as<AstStatLocal>();
        REQUIRE(implied != nullptr);
        CHECK(implied->isExported);
        CHECK(implied->isConst);
        CHECK(!implied->keywordLocation);
        for (AstLocal* local : implied->vars)
        {
            CHECK(local->isExported);
            CHECK(local->isConst);
        }
    }

    matchParseError("export answer", "Exported values are const and must be initialized");
    matchParseError("export 42", "Incomplete statement: expected assignment or a function call");
    matchParseError("export if true then end", "Incomplete statement: expected assignment or a function call");
    matchParseError("export", "Incomplete statement: expected assignment or a function call");
}

// Luwu Export Values (rfcs/export-values.md): exports are always const, so `local` or `const` after `export` is an error,
// and only a Luwu module can export values
TEST_CASE_FIXTURE(Fixture, "export_local_and_const_are_errors")
{
    // Final bindings make some of these lines errors
    ScopedFastFlag noFinalBindings{FFlag::DebugLuwuFinalBindings, false};
    ScopedFastFlag sffs[] = {{FFlag::LuauExportValueSyntax, true}};

    const std::string exportLocal =
        "Luwu does not support 'export local' syntax (exported values are always const), use a local binding and export it later";
    const std::string exportConst = "Remove this 'const' keyword, exported values are always const";
    matchParseError("export local x = 5", exportLocal);
    matchParseError("export const x = 5", exportConst);
    matchParseError("export const function f() end", exportConst);
    const std::string hoistHint =
        "Forward declare a local binding to export a hoisted function: local f; ... export function f() ... end";
    matchParseError("export x", "Exported values are const and must be initialized");
    matchParseError("export a, b = 1", "Exported values are const and must be initialized");
    matchParseError("export local is_odd: (number) -> boolean", hoistHint);
    // assigned later, so it was meant as a forward declaration (the assignment also reports reassigning a const)
    ParseResult assignedLater = tryParse("export x\nx = 1");
    bool hinted = std::any_of(
        assignedLater.errors.begin(),
        assignedLater.errors.end(),
        [&](const ParseError& error)
        {
            return error.getMessage() == hoistHint;
        }
    );
    CHECK(hinted);

    // `export function f` assigns a local `f` that's already declared, like `function f()` does
    AstStatBlock* filled = parse(R"(
local is_odd
export function is_even(n: number): boolean
    return if n == 0 then true else is_odd(n - 1)
end
export function is_odd(n: number): boolean
    return if n == 0 then false else is_even(n - 1)
end
    )");
    REQUIRE(filled != nullptr);
    REQUIRE_EQ(3, filled->body.size);
    AstStatFunction* isOdd = filled->body.data[2]->as<AstStatFunction>();
    REQUIRE(isOdd != nullptr);
    AstExprLocal* isOddLocal = isOdd->name->as<AstExprLocal>();
    REQUIRE(isOddLocal != nullptr);
    CHECK_EQ(isOddLocal->local, filled->body.data[0]->as<AstStatLocal>()->vars.data[0]);
    CHECK(isOddLocal->local->isExported);
    CHECK(isOddLocal->local->isConst);

    matchParseError("const c = 1\nexport function c() end", "Variable 'c' is constant and may not be reassigned");

    ScopedFastFlag classes{FFlag::LuwuClasses, true};

    // an exported local is const in the whole module, including above its `export function`
    for (const char* source : {
             "local f\nlocal function set() f = 9 end\nexport function f() end",
             "local f\nlocal function set() f += 9 end\nexport function f() end",
             "local f\nlocal function set() local a; a, f = 1, 2 end\nexport function f() end",
             "local f\nlocal function set() function f() end end\nexport function f() end",
             "local f\nf = 9\nexport function f() end",
             "local f\nexport function f() f = 9 end",
         })
    {
        CAPTURE(std::string(source));
        ParseResult reassigned = tryParse(source);
        REQUIRE_EQ(1, reassigned.errors.size());
        CHECK_EQ("Variable 'f' is constant and may not be reassigned", reassigned.errors[0].getMessage());
    }

    // neither a shadowing local nor a local that isn't exported becomes const
    ParseResult shadowed = tryParse("local f\ndo local f; f = 1 end\nlocal g\ng = 2\nexport function f() end");
    CHECK_EQ(0, shadowed.errors.size());

    // a class's name can't be exported as a function, in either order
    for (const auto& [source, line] : {
             std::pair{"class K\nend\nexport function K() end", 1},
             std::pair{"export function K() end\nclass K\nend", 2},
         })
    {
        ParseResult replaced = tryParse(source);
        REQUIRE_EQ(1, replaced.errors.size());
        CHECK_EQ(
            format("'K' is final and can't be reassigned (declared on line %d)", line), replaced.errors[0].getMessage()
        );
    }

    // typing a longer name passes through `export function f` and `export function K`. Both report a clash.
    checkTypewriting(
        *this,
        "local f\nlocal function set() f = nil end\nclass K\nend\n",
        "export function fib() end\nexport function Kind() end\n",
        "",
        {"is constant and may not be reassigned", "is final and can't be reassigned"}
    );

    // One error each, and the code after still parses
    ParseResult result = tryParse(R"(
export local x = 5
export const y = 6
export z = x + y
    )");
    REQUIRE_EQ(2, result.errors.size());
    CHECK_EQ(result.errors[0].getLocation(), Location{{1, 7}, {1, 12}});
    CHECK_EQ(result.errors[1].getLocation(), Location{{2, 7}, {2, 12}});
    REQUIRE(result.root != nullptr);
    REQUIRE_EQ(3, result.root->body.size);

    // Both declare a const export, and the AST keeps the keyword that was written
    for (size_t i = 0; i < 2; ++i)
    {
        AstStatLocal* declared = result.root->body.data[i]->as<AstStatLocal>();
        REQUIRE(declared != nullptr);
        CHECK(declared->isConst);
        CHECK(declared->isExported);
        CHECK_EQ(declared->exportWrittenAsLocal, i == 0);
        REQUIRE(declared->keywordLocation);
        CHECK_EQ(*declared->keywordLocation, result.errors[i].getLocation());
        REQUIRE_EQ(1, declared->vars.size);
        CHECK(declared->vars.data[0]->isConst);
        CHECK(declared->vars.data[0]->isExported);
    }

    // Assigning an `export local` reports it like assigning any const
    ParseResult reassigned = tryParse("export local x = 5\nx = 6");
    REQUIRE_EQ(2, reassigned.errors.size());
    CHECK_EQ(reassigned.errors[1].getMessage(), "Variable 'x' is constant and may not be reassigned");

    // `export local function f()` is exported like `export function f()`, with one error
    ParseResult localFunction = tryParse("export local function f() end\nprint(f)");
    REQUIRE_EQ(1, localFunction.errors.size());
    CHECK_EQ(localFunction.errors[0].getMessage(), "'export' must be followed by an identifier or 'function'; try removing 'local'");
    REQUIRE(localFunction.root != nullptr);
    REQUIRE_EQ(2, localFunction.root->body.size);
    AstStatLocalFunction* exportedFunction = localFunction.root->body.data[0]->as<AstStatLocalFunction>();
    REQUIRE(exportedFunction != nullptr);
    CHECK(exportedFunction->name->isExported);
    CHECK(exportedFunction->name->isConst);

    ParseOptions luau;
    luau.language = Language::Luau;
    for (const char* source : {"export x = 5", "export function f() end", "export local x = 5", "export local x", "export const x"})
    {
        INFO(source);
        ParseResult inLuau = tryParse(source, luau);
        REQUIRE_EQ(1, inLuau.errors.size());
        CHECK(inLuau.errors.front().getMessage().find("Luwu-only feature") != std::string::npos);
    }

    ParseResult typeInLuau = tryParse("export type T = number", luau);
    CHECK(typeInLuau.errors.empty());
}

TEST_CASE("export_const_fix_removes_the_const")
{
    ScopedFastFlag luauExportValueSyntax{FFlag::LuauExportValueSyntax, true};

    checkParseFix("Remove 'const'", "export const x = 1", "export x = 1");
    checkParseFix("Remove 'local'", "export local function f() end", "export function f() end");

    ScopedFastFlag luwuAttributesEverywhere{FFlag::LuwuAttributesEverywhere, true};
    checkParseFix("Remove 'const'", "@deprecated export const x = 1", "@deprecated export x = 1");
}

TEST_CASE_FIXTURE(Fixture, "attributes_on_exported_values")
{
    ScopedFastFlag sffs[] = {{FFlag::LuauExportValueSyntax, true}, {FFlag::LuwuAttributesEverywhere, true}};

    // only static analysis reads an attribute written as a comment
    ParseOptions analysis;
    analysis.analysisErrors = true;
    ParseResult result = tryParse(R"(
@deprecated export x = 1

--@[deprecated]
export y, z = 2, 3
)", analysis);
    CHECK(result.errors.empty());
    REQUIRE_EQ(result.root->body.size, 2);

    for (AstStat* stat : result.root->body)
    {
        AstStatLocal* exported = stat->as<AstStatLocal>();
        REQUIRE(exported);
        CHECK(exported->isExported);
        CHECK(findDeprecatedInfo(exported->attributes));
        CHECK_FALSE(exported->keywordLocation);
    }

    AstStatLocal* x = result.root->body.data[0]->as<AstStatLocal>();
    REQUIRE(x->exportLocation);
    CHECK_EQ(x->exportLocation->begin, Position(1, 12));

    // the redundant `const` is the only error, and the declaration keeps the attribute
    result = tryParse("@deprecated export const x = 1");
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.errors[0].getLocation(), Location(Position(0, 19), Position(0, 24)));
    REQUIRE_EQ(result.root->body.size, 1);
    AstStatLocal* redundant = result.root->body.data[0]->as<AstStatLocal>();
    REQUIRE(redundant);
    CHECK(findDeprecatedInfo(redundant->attributes));

    result = tryParse("@native export x = 1");
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.errors[0].getLocation(), Location(Position(0, 0), Position(0, 7)));
}

TEST_CASE_FIXTURE(Fixture, "extern_read_write_attributes")
{
    ScopedFastFlag _[] = {{FFlag::DebugLuauForceOldSolver, false}};

    ParseResult result = tryParse(R"(
        declare extern type Foo with
            read ReadOnlyMember: string
            write WriteOnlyMember: number
            ReadWriteMember: vector
            wRITE BadAttributeMember: buffer
        end
    )");

    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.errors[0].getLocation().begin.line, 5);
    CHECK_EQ(result.errors[0].getMessage(), "Expected blank or 'read' or 'write' attribute, got 'wRITE'");

    AstStatBlock* stat = result.root;

    REQUIRE_EQ(stat->body.size, 1);

    AstStatDeclareExternType* declaredExternType = stat->body.data[0]->as<AstStatDeclareExternType>();
    CHECK_EQ(declaredExternType->props.size, 4);

    CHECK_EQ(declaredExternType->props.data[0].access, AstTableAccess::Read);
    CHECK_EQ(declaredExternType->props.data[1].access, AstTableAccess::Write);
    CHECK_EQ(declaredExternType->props.data[2].access, AstTableAccess::ReadWrite);
    CHECK_EQ(declaredExternType->props.data[3].access, AstTableAccess::ReadWrite);
}

static void matchOnlyIfLocalError(Fixture& fixture, const std::string& source, const std::string& message)
{
    ParseResult result = fixture.tryParse(source);
    INFO(source);
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.errors[0].getMessage(), message);
}

static AstExprLocal* calledWithLocal(AstStat* stat)
{
    AstStatExpr* expr = stat->as<AstStatExpr>();
    REQUIRE(expr);
    AstExprCall* call = expr->expr->as<AstExprCall>();
    REQUIRE(call);
    REQUIRE_EQ(call->args.size, 1);
    AstExprLocal* local = call->args.data[0]->as<AstExprLocal>();
    REQUIRE(local);
    return local;
}

// `and` before a binding was meant as `when`: one error on the `and`, and the binding is a `when` clause
TEST_CASE_FIXTURE(Fixture, "and_before_a_condition_binding_is_read_as_when")
{
    ScopedFastFlag luwuIfLocal{FFlag::LuwuIfLocal, true};

    ParseResult result = tryParse("if a == 1 and const alias = f() then\n    print(alias)\nend\n");
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.errors[0].getMessage(), "Use 'when' instead of 'and' to bind 'alias' in a condition");
    CHECK_EQ(result.errors[0].getLocation(), Location(Position(0, 10), Position(0, 13)));

    REQUIRE_EQ(result.root->body.size, 1);
    AstStatIf* stat = result.root->body.data[0]->as<AstStatIf>();
    REQUIRE(stat);
    REQUIRE_EQ(stat->clauses.size, 2);
    CHECK(stat->clauses.data[0].expr->is<AstExprBinary>());
    REQUIRE(stat->clauses.data[1].declaration);
    CHECK_EQ(stat->clauses.data[1].whenLocation, Location(Position(0, 10), Position(0, 13)));

    // `local` and `while` too, and an `and` without a binding after it is still `and`
    result = tryParse("while a and local n = f() do\n    print(n)\nend\n");
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.errors[0].getMessage(), "Use 'when' instead of 'and' to bind 'n' in a condition");
    CHECK_EQ(tryParse("if a and const then end\nlocal x = a and const\n").errors.size(), 0);
}

TEST_CASE_FIXTURE(Fixture, "if_local_parses_a_when_chain")
{
    ScopedFastFlag luwuIfLocal{FFlag::LuwuIfLocal, true};

    AstStatBlock* block = parse(R"(
        if local a = f() when a > 1 when const b = g(a) then
        end
    )");

    REQUIRE_EQ(block->body.size, 1);
    AstStatIf* stat = block->body.data[0]->as<AstStatIf>();
    REQUIRE(stat);
    REQUIRE_EQ(stat->clauses.size, 3);
    CHECK(stat->luwuOnly);

    const AstIfClause& a = stat->clauses.data[0];
    REQUIRE(a.declaration);
    CHECK_EQ(std::string(a.local->name.value), "a");
    CHECK(!a.local->isConst);
    CHECK(a.expr->is<AstExprCall>());
    CHECK(!a.whenLocation);
    CHECK_EQ(stat->condition, a.expr);
    CHECK_EQ(a.declaration->vars.data[0], a.local);
    CHECK_EQ(a.declaration->values.data[0], a.expr);

    const AstIfClause& test = stat->clauses.data[1];
    CHECK(!test.declaration);
    CHECK(!test.local);
    CHECK(test.expr->is<AstExprBinary>());
    CHECK(test.whenLocation);

    const AstIfClause& b = stat->clauses.data[2];
    REQUIRE(b.declaration);
    CHECK(b.local->isConst);
    CHECK(b.declaration->isConst);

    // `g(a)` reads the first clause's binding
    AstExprCall* call = b.expr->as<AstExprCall>();
    REQUIRE(call);
    AstExprLocal* arg = call->args.data[0]->as<AstExprLocal>();
    REQUIRE(arg);
    CHECK_EQ(arg->local, a.local);

    CHECK_EQ(stat->conditionLocation().begin, a.declaration->location.begin);
    CHECK_EQ(stat->conditionLocation().end, b.expr->location.end);
}

TEST_CASE_FIXTURE(Fixture, "if_local_bindings_are_visible_only_in_their_chain_and_branch")
{
    ScopedFastFlag luwuIfLocal{FFlag::LuwuIfLocal, true};

    AstStatBlock* block = parse(R"(
        local a = 1
        if local a = a then
            print(a)
        elseif local b = a then
            print(a)
        else
            print(a)
        end
        print(a)
    )");

    REQUIRE_EQ(block->body.size, 3);
    AstLocal* outer = block->body.data[0]->as<AstStatLocal>()->vars.data[0];
    AstStatIf* stat = block->body.data[1]->as<AstStatIf>();
    REQUIRE(stat);
    REQUIRE_EQ(stat->clauses.size, 1);
    AstLocal* inner = stat->clauses.data[0].local;

    // The initializer can't see its own binding
    CHECK_EQ(stat->clauses.data[0].expr->as<AstExprLocal>()->local, outer);
    CHECK_EQ(calledWithLocal(stat->thenbody->body.data[0])->local, inner);

    AstStatIf* elseif = stat->elsebody->as<AstStatIf>();
    REQUIRE(elseif);
    CHECK_EQ(elseif->clauses.data[0].expr->as<AstExprLocal>()->local, outer);
    CHECK_EQ(calledWithLocal(elseif->thenbody->body.data[0])->local, outer);

    AstStatBlock* elseBlock = elseif->elsebody->as<AstStatBlock>();
    REQUIRE(elseBlock);
    CHECK_EQ(calledWithLocal(elseBlock->body.data[0])->local, outer);
    CHECK_EQ(calledWithLocal(block->body.data[2])->local, outer);
}

TEST_CASE_FIXTURE(Fixture, "if_local_expression")
{
    ScopedFastFlag luwuIfLocal{FFlag::LuwuIfLocal, true};

    AstStatBlock* block = parse(R"(
        local a = 0
        local x = if const a = f() when a then a else a
    )");

    REQUIRE_EQ(block->body.size, 2);
    AstLocal* outer = block->body.data[0]->as<AstStatLocal>()->vars.data[0];
    AstExprIfElse* expr = block->body.data[1]->as<AstStatLocal>()->values.data[0]->as<AstExprIfElse>();
    REQUIRE(expr);
    REQUIRE_EQ(expr->clauses.size, 2);
    CHECK(expr->luwuOnly);

    AstLocal* inner = expr->clauses.data[0].local;
    REQUIRE(inner);
    CHECK(inner->isConst);
    CHECK_EQ(expr->clauses.data[1].expr->as<AstExprLocal>()->local, inner);
    CHECK_EQ(expr->trueExpr->as<AstExprLocal>()->local, inner);
    CHECK_EQ(expr->falseExpr->as<AstExprLocal>()->local, outer);
}

TEST_CASE_FIXTURE(Fixture, "if_const_still_reads_a_variable_named_const")
{
    ScopedFastFlag luwuIfLocal{FFlag::LuwuIfLocal, true};

    for (const char* source : {"if const then end", "if const.x then end", "if const {1} then end", "if const == 1 then end", "if const 'x' then end"})
    {
        INFO(source);
        ParseResult result = tryParse(source);
        CHECK(result.errors.empty());
        REQUIRE_EQ(result.root->body.size, 1);
        AstStatIf* stat = result.root->body.data[0]->as<AstStatIf>();
        REQUIRE(stat);
        CHECK_EQ(stat->clauses.size, 0);
    }
}

TEST_CASE_FIXTURE(Fixture, "if_local_mistakes_get_one_error")
{
    ScopedFastFlag luwuIfLocal{FFlag::LuwuIfLocal, true};

    matchOnlyIfLocalError(
        *this,
        "if local a, b = x(), y() then end",
        "'if local' binds one name; bind the next one in a 'when' clause: 'if local a = x() when local b = y() then'"
    );
    matchOnlyIfLocalError(
        *this,
        "if const a, b = x() then end",
        "'if const' binds one name; bind the next one in a 'when' clause: 'if const a = x() when const b = y() then'"
    );
    matchOnlyIfLocalError(*this, "if local a then end", "Expected '=' and a value after 'local a'");
    matchOnlyIfLocalError(*this, "if local a = x(), y() then end", "'if local' takes exactly one value");
}

TEST_CASE_FIXTURE(Fixture, "if_local_without_the_flag_says_how_to_enable_it")
{
    ScopedFastFlag luwuIfLocal{FFlag::LuwuIfLocal, false};

    const char* message = "attempt to use disabled Luwu feature 'if local' and 'when'; enable via FFlag 'LuwuIfLocal'";
    matchParseError("if local a = f() then end", message);
    matchParseError("if a when b then end", message);
    matchParseError("local x = if const a = f() then a else nil", message);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a `case` after the match's `end` was meant to come
// before it. It's one error, and the arm belongs to the match, so the blocks around the match aren't closed early.
TEST_CASE_FIXTURE(Fixture, "a_case_after_the_match_end_is_one_error")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    ParseResult result = tryParse(R"(
local function f(v)
    match v
        case is 1 then
            print(1)
        end
        case is 2 then
            print(2)
        end
    end
end
local function g(v)
    match v
    case is 1 then
        print(1)
    end
    case is 2 then
        print(2)
    end
end
)");
    REQUIRE(result.root);
    REQUIRE_EQ(result.errors.size(), 2);
    CHECK_EQ(result.errors[0].getLocation().begin, Position(6, 8));
    CHECK(result.errors[0].getMessage().find("Put this 'case' before the preceding 'end'") != std::string::npos);
    CHECK_EQ(result.errors[1].getLocation().begin, Position(16, 4));
    REQUIRE_EQ(result.root->body.size, 2);

    for (size_t i = 0; i < 2; i++)
    {
        AstStatLocalFunction* fn = result.root->body.data[i]->as<AstStatLocalFunction>();
        REQUIRE(fn);
        REQUIRE_EQ(fn->func->body->body.size, 1);
        AstStatMatch* match = fn->func->body->body.data[0]->as<AstStatMatch>();
        REQUIRE(match);
        CHECK_EQ(match->arms.size, 2);
    }
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the arm after a nested match's `end` is the outer match's
TEST_CASE_FIXTURE(Fixture, "a_case_after_a_nested_match_is_the_outer_match_s")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    AstStatBlock* block = parse(R"(
local v, w = ...
match v
case is 1 then
    match w
    case is 2 then
        print(2)
    else
        print(3)
    end
case is 4 then
    match w
    when w then
        print(5)
    end
when v then
    print(6)
end
)");
    REQUIRE(block);
    REQUIRE_EQ(block->body.size, 2);
    AstStatMatch* outer = block->body.data[1]->as<AstStatMatch>();
    REQUIRE(outer);
    REQUIRE_EQ(outer->arms.size, 3);
    AstStatMatch* inner = outer->arms.data[0].body->body.data[0]->as<AstStatMatch>();
    REQUIRE(inner);
    CHECK_EQ(inner->arms.size, 2);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the outer match can't take the arm when a block is between
// the two matches or when the nested one is in the outer `else`
TEST_CASE_FIXTURE(Fixture, "a_case_after_the_end_of_a_match_no_outer_arm_follows")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    ParseResult result = tryParse(R"(
local v, w = ...
match v
case is 1 then
    if w then
        match w
        case is 2 then
            print(2)
        end
        case is 3 then
            print(3)
        end
    end
else
    match w
    case is 4 then
        print(4)
    end
    case is 5 then
        print(5)
    end
end
)");
    REQUIRE(result.root);
    REQUIRE_EQ(result.errors.size(), 2);
    CHECK_EQ(result.errors[0].getLocation().begin, Position(9, 8));
    CHECK_EQ(result.errors[1].getLocation().begin, Position(18, 4));
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a statement after a match expression can start with a
// variable named `c` or `w`. A name alone there can be a `case` or `when` being typed.
TEST_CASE_FIXTURE(Fixture, "a_name_after_a_match_expression_starts_the_next_statement")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuDoExpr, true},
    };

    for (const char* statement : {"c(x)", "c = 1", "e.x = 1", "w:m()", "ca[1] = 2", "c 'x'"})
    {
        CAPTURE(statement);
        ParseResult complete = tryParse(std::string("local a = match x case 1 then 2 case other then other\n") + statement);
        CHECK(complete.errors.empty());
        CHECK_EQ(complete.root->body.size, 2);

        ParseResult unfinished = tryParse(std::string("local a = match x case 1 then 2\n") + statement);
        CHECK_EQ(unfinished.errors.size(), 1);
        CHECK_EQ(unfinished.root->body.size, 2);
    }

    CHECK_EQ(tryParse("local a = match x case 1 then 2\nca\nlocal b = 1").errors.size(), 1);
    // after complete arms, the name is an incomplete statement
    CHECK_EQ(tryParse("local a = match x case other then other\nca\nlocal b = 1").errors.size(), 1);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a `match` with no arms has no last arm to take a `case`
// written after its `end`
TEST_CASE_FIXTURE(Fixture, "a_case_after_the_end_of_a_match_with_no_arms")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    ParseResult result = tryParse(R"(
match x
end
case is 1 then
end
)");
    REQUIRE(result.root);
    REQUIRE_EQ(result.errors.size(), 2);
    CHECK(result.errors[1].getMessage().find("Put this 'case' before the preceding 'end'") != std::string::npos);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a first arm with no `case` can sit on the subject's line
TEST_CASE_FIXTURE(Fixture, "a_when_arm_on_the_subjects_line")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    ParseResult result = tryParse(R"(
local three = 3
local a = match three when const x = 4 then x else 0
local b = match 4 when three == 3 then 1 else 0
match three when three == 3 then print(a, b) else print(0) end
)");
    CHECK_EQ(result.errors.size(), 0);

    // A call to a function named `match` still starts a `when` chain
    ParseResult call = tryParse(R"(
local function match(s: string) return s end
if const found = match("a") when found ~= "" then
    print(found)
end
)");
    CHECK_EQ(call.errors.size(), 0);
}

TEST_CASE_FIXTURE(Fixture, "match_without_the_flag_says_how_to_enable_it")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, false},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    // One error at the keyword, not a cascade through the arms
    ParseResult result = matchParseError(
        R"(
local function which(arg: string)
    return match const a = arg
        case is "p" | "patch" then "patch"
        else `other:{a}`
end
local is_string = x is string
)",
        "attempt to use disabled Luwu feature 'match' expressions; enable via FFlag 'DebugLuwuMatchExpressions'",
        Location{{2, 11}, {2, 16}}
    );
    REQUIRE_EQ(result.errors.size(), 2);
    CHECK_EQ(
        result.errors[1].getMessage(),
        "attempt to use disabled Luwu feature 'is' and 'implements' patterns; enable via FFlag 'DebugLuwuMatchExpressions'"
    );
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `x inherits Animal` is reported as the pattern it means,
// once, and the rest of the expression still parses. A variable named `inherit` is still one.
TEST_CASE_FIXTURE(Fixture, "inherits_suggests_a_pattern")
{
    ScopedFastFlag sff{FFlag::DebugLuwuMatchExpressions, true};

    matchParseError("local pet = 1 if pet inherits Animal then end", "Did you mean 'pet is/implements Animal'?");
    matchParseError("local ok = pet inherit Animal and true", "Did you mean 'pet is/implements Animal'?");
    matchParseError("local ok = f() inherits Animal", "Did you mean 'x is/implements Animal'?");

    ParseResult result = tryParse("local pet = 1\nlocal ok = pet inherits Animal and pet == 1\nlocal after = 2");
    CHECK_EQ(result.errors.size(), 1);

    CHECK_EQ(parse("local inherit = 2\nprint(inherit + 1)")->body.size, 2);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a pattern where a value goes, like `Ok(is true)`, is
// reported once as missing its value. A variable named `is` still calls and does arithmetic.
TEST_CASE_FIXTURE(Fixture, "pattern_without_a_value_is_reported")
{
    ScopedFastFlag sff{FFlag::DebugLuwuMatchExpressions, true};

    matchParseError(
        "local expr = Ok(is true)",
        "Did you mean 'foo is true'? The first 'is' operator in a pattern matching chain needs a left operand"
    );
    matchParseError(
        "local ok = (is Animal)",
        "Did you mean 'foo is Animal'? The first 'is' operator in a pattern matching chain needs a left operand"
    );
    matchParseError(
        "local ok = implements Walker",
        "Did you mean 'foo implements Walker'? The first 'implements' operator in a pattern matching chain needs a left operand"
    );

    ParseResult result = tryParse("local expr = Ok(is true)\nlocal after = 2");
    REQUIRE_EQ(result.errors.size(), 1);
    // the quick fix inserts the operand the message names
    REQUIRE_EQ(result.errors[0].getFixes().size(), 1);
    CHECK_EQ(result.errors[0].getFixes()[0].replacement, "foo ");
    CHECK_EQ(result.errors[0].getFixes()[0].range, Location{{0, 16}, {0, 16}});

    CHECK_EQ(parse("local is = function(s) return s end\nprint(is \"s\", is - 1)")->body.size, 2);

    // typing a test of a wrapped value never passes through a state that reports the missing value
    checkTypewriting(*this, "local result = true\n", "local ok = result is true", "\nreturn result\n");
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `x is None` compares with the global `None` like `x is
// none`, but a local named `None` (a user's class) is tested against like any other class
TEST_CASE_FIXTURE(Fixture, "is_None_compares_unless_a_local_shadows_it")
{
    ScopedFastFlag sff{FFlag::DebugLuwuMatchExpressions, true};

    AstStatBlock* block = parse(R"(
local a = x is None
local None = {}
local b = x is None
)");
    REQUIRE(block);
    REQUIRE_EQ(block->body.size, 3);

    AstStatLocal* global = block->body.data[0]->as<AstStatLocal>();
    REQUIRE(global);
    AstExprMatchPattern* compared = global->values.data[0]->as<AstExprMatchPattern>();
    REQUIRE(compared);
    REQUIRE_EQ(compared->alternatives.size, 1);
    CHECK(compared->alternatives.data[0].kind == AstPatternAlternative::Value);
    AstExprGlobal* none = compared->alternatives.data[0].operand->as<AstExprGlobal>();
    REQUIRE(none);
    CHECK_EQ(std::string(none->name.value), "None");

    AstStatLocal* shadowed = block->body.data[2]->as<AstStatLocal>();
    REQUIRE(shadowed);
    AstExprMatchPattern* tested = shadowed->values.data[0]->as<AstExprMatchPattern>();
    REQUIRE(tested);
    REQUIRE_EQ(tested->alternatives.size, 1);
    CHECK(tested->alternatives.data[0].kind == AstPatternAlternative::Class);
    CHECK(tested->alternatives.data[0].operand->is<AstExprLocal>());
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `is not` is one keyword, so editors report it as one
TEST_CASE_FIXTURE(Fixture, "is_not_is_one_keyword")
{
    ScopedFastFlag sff{FFlag::DebugLuwuMatchExpressions, true};

    AstStatBlock* block = parse(R"(
local a = x is not string
local b = x is string
)");
    REQUIRE(block);
    REQUIRE_EQ(block->body.size, 2);

    AstExprMatchPattern* negated = block->body.data[0]->as<AstStatLocal>()->values.data[0]->as<AstExprMatchPattern>();
    REQUIRE(negated);
    CHECK(negated->negated);
    CHECK_EQ(negated->keywordLocation, Location({1, 12}, {1, 18}));

    AstExprMatchPattern* plain = block->body.data[1]->as<AstStatLocal>()->values.data[0]->as<AstExprMatchPattern>();
    REQUIRE(plain);
    CHECK_EQ(plain->keywordLocation, Location({2, 12}, {2, 14}));
}

TEST_CASE_FIXTURE(Fixture, "for_when_is_stored_as_a_guard_around_the_body")
{
    ScopedFastFlag luwuIfLocal{FFlag::LuwuIfLocal, true};

    AstStatBlock* block = parse(R"(
        for i = 1, 10 when i > 2 do
            print(i)
        end
        for _, v in xs when local w = v.inner when w > 1 do
            print(w)
        end
    )");

    REQUIRE_EQ(block->body.size, 2);

    AstStatFor* range = block->body.data[0]->as<AstStatFor>();
    REQUIRE(range);
    REQUIRE(range->whenGuard);
    CHECK(range->luwuOnly);
    CHECK(range->whenGuard->isWhenGuard);
    REQUIRE_EQ(range->body->body.size, 1);
    CHECK_EQ(range->body->body.data[0], range->whenGuard);
    // a single plain `when` is the guard's own condition
    CHECK_EQ(range->whenGuard->clauses.size, 0);
    CHECK(range->whenGuard->condition->is<AstExprBinary>());
    CHECK_EQ(calledWithLocal(range->whenGuard->thenbody->body.data[0])->local, range->var);

    AstStatForIn* generic = block->body.data[1]->as<AstStatForIn>();
    REQUIRE(generic);
    REQUIRE(generic->whenGuard);
    REQUIRE_EQ(generic->whenGuard->clauses.size, 2);
    const AstIfClause& w = generic->whenGuard->clauses.data[0];
    REQUIRE(w.declaration);
    // the binding reads the loop variable, and the body reads the binding
    CHECK_EQ(w.expr->as<AstExprIndexName>()->expr->as<AstExprLocal>()->local, generic->vars.data[1]);
    CHECK_EQ(calledWithLocal(generic->whenGuard->thenbody->body.data[0])->local, w.local);
}

TEST_CASE_FIXTURE(Fixture, "while_local_parses_a_when_chain")
{
    ScopedFastFlag luwuIfLocal{FFlag::LuwuIfLocal, true};

    AstStatBlock* block = parse(R"(
        local line = 1
        while local line = read() when line ~= "" do
            print(line)
        end
        print(line)
        while ready when const job = pop() do end
        while running do end
    )");

    REQUIRE_EQ(block->body.size, 5);
    AstLocal* outer = block->body.data[0]->as<AstStatLocal>()->vars.data[0];

    AstStatWhile* first = block->body.data[1]->as<AstStatWhile>();
    REQUIRE(first);
    CHECK(first->luwuOnly);
    REQUIRE_EQ(first->clauses.size, 2);
    AstLocal* inner = first->clauses.data[0].local;
    REQUIRE(inner);
    CHECK_EQ(first->condition, first->clauses.data[0].expr);
    CHECK_EQ(calledWithLocal(first->body->body.data[0])->local, inner);
    // the binding ends with the loop
    CHECK_EQ(calledWithLocal(block->body.data[2])->local, outer);

    AstStatWhile* second = block->body.data[3]->as<AstStatWhile>();
    REQUIRE(second);
    REQUIRE_EQ(second->clauses.size, 2);
    CHECK(!second->clauses.data[0].declaration);
    CHECK(second->clauses.data[1].declaration);

    AstStatWhile* plain = block->body.data[4]->as<AstStatWhile>();
    REQUIRE(plain);
    CHECK_EQ(plain->clauses.size, 0);
    CHECK(!plain->luwuOnly);
}

TEST_CASE_FIXTURE(Fixture, "loop_when_without_the_flag_says_how_to_enable_it")
{
    ScopedFastFlag luwuIfLocal{FFlag::LuwuIfLocal, false};

    matchParseError("for i = 1, 2 when i > 1 do end", "attempt to use disabled Luwu feature 'when' on a loop; enable via FFlag 'LuwuIfLocal'");
    matchParseError("while local x = f() do end", "attempt to use disabled Luwu feature 'while local' and 'when'; enable via FFlag 'LuwuIfLocal'");
}

// Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md)
TEST_CASE_FIXTURE(Fixture, "table_comprehension_is_stored_as_its_loop")
{
    ScopedFastFlag comprehensions{FFlag::LuwuTableComprehensions, true};

    AstStatBlock* block = parse(R"(
        local a = { for _, v in xs when v > 1 when local w = v * 2 for i = 1, w give [i] = w }
    )");

    REQUIRE_EQ(block->body.size, 1);
    AstStatLocal* local = block->body.data[0]->as<AstStatLocal>();
    REQUIRE(local);
    AstExprTableComprehension* expr = local->values.data[0]->as<AstExprTableComprehension>();
    REQUIRE(expr);
    CHECK(expr->luwuOnly);
    CHECK_EQ(expr->clauseCount, 2);

    // for ... in, its `when` chain as an if, then the numeric for, then the item
    AstStatForIn* outer = expr->loop->as<AstStatForIn>();
    REQUIRE(outer);
    REQUIRE_EQ(outer->body->body.size, 1);
    AstStatIf* guard = outer->body->body.data[0]->as<AstStatIf>();
    REQUIRE(guard);
    REQUIRE_EQ(guard->clauses.size, 2);
    REQUIRE(guard->clauses.data[1].local);
    CHECK(!guard->elsebody);
    REQUIRE_EQ(guard->thenbody->body.size, 1);
    AstStatFor* inner = guard->thenbody->body.data[0]->as<AstStatFor>();
    REQUIRE(inner);
    REQUIRE_EQ(inner->body->body.size, 1);
    CHECK_EQ(inner->body->body.data[0], expr->item);

    // the item sees every binding
    REQUIRE(expr->item->key);
    CHECK_EQ(expr->item->key->as<AstExprLocal>()->local, inner->var);
    CHECK_EQ(expr->item->value->as<AstExprLocal>()->local, guard->clauses.data[1].local);
}

TEST_CASE_FIXTURE(Fixture, "table_comprehension_do_item_is_a_do_expression")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuTableComprehensions, true},
        {FFlag::LuwuDoExpr, true},
    };

    AstStatBlock* block = parse(R"(
        local a = { for _, v in xs do print(v); give v }
        local b = { for _, v in xs give do print(v); give v }
        local c = { for _, v in xs do v > 1 or continue; give v }
    )");

    REQUIRE_EQ(block->body.size, 3);

    auto itemOf = [](AstStat* stat)
    {
        AstStatLocal* local = stat->as<AstStatLocal>();
        REQUIRE(local);
        AstExprTableComprehension* expr = local->values.data[0]->as<AstExprTableComprehension>();
        REQUIRE(expr);
        return expr->item;
    };

    // `do` is short for `give do`: the same item, with `hasGive` telling them apart
    AstStatComprehensionItem* a = itemOf(block->body.data[0]);
    AstExprDo* aBody = a->value->as<AstExprDo>();
    REQUIRE(aBody);
    CHECK(!a->hasGive);
    CHECK_EQ(aBody->body->body.size, 2);
    // the item starts at the `do`, as it starts at `give`
    CHECK_EQ(a->location.begin, aBody->location.begin);

    AstStatComprehensionItem* b = itemOf(block->body.data[1]);
    CHECK(b->hasGive);
    CHECK(b->value->is<AstExprDo>());

    // `continue` in the block skips the element
    AstStatComprehensionItem* c = itemOf(block->body.data[2]);
    AstExprDo* cBody = c->value->as<AstExprDo>();
    REQUIRE(cBody);
    REQUIRE_EQ(cBody->body->body.size, 2);
    CHECK(!cBody->body->body.data[0]->is<AstStatError>());
}

// Luwu Guards (rfcs/control-flow/guards.md)
TEST_CASE_FIXTURE(Fixture, "leave_guards")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    // a guard is the `if` it means, with the leave as its one statement, and the block goes on after it
    AstStatBlock* block = parse("for i = 1, 3 do\n    continue if i == 2\n    print(i)\nend");
    AstStatFor* loop = block->body.data[0]->as<AstStatFor>();
    REQUIRE(loop);
    REQUIRE_EQ(loop->body->body.size, 2);
    AstStatIf* guard = loop->body->body.data[0]->as<AstStatIf>();
    REQUIRE(guard);
    CHECK(guard->isLeaveGuard);
    CHECK(!guard->elsebody);
    REQUIRE_EQ(guard->thenbody->body.size, 1);
    CHECK(guard->thenbody->body.data[0]->is<AstStatContinue>());
    CHECK(guard->condition->is<AstExprBinary>());

    // `return if c` returns nothing when `c` holds, and with `then` after the condition it returns an if-else expression
    AstStatBlock* bare = parse("local x = ...\nreturn if x\nprint(x)");
    REQUIRE_EQ(bare->body.size, 3);
    AstStatIf* bareGuard = bare->body.data[1]->as<AstStatIf>();
    REQUIRE(bareGuard);
    CHECK(bareGuard->isLeaveGuard);
    REQUIRE(bareGuard->thenbody->body.data[0]->is<AstStatReturn>());
    CHECK_EQ(bareGuard->thenbody->body.data[0]->as<AstStatReturn>()->list.size, 0);

    AstStatBlock* ifElse = parse("local x = ...\nreturn if x then 1 else 2");
    REQUIRE_EQ(ifElse->body.size, 2);
    AstStatReturn* ret = ifElse->body.data[1]->as<AstStatReturn>();
    REQUIRE(ret);
    REQUIRE_EQ(ret->list.size, 1);
    CHECK(ret->list.data[0]->is<AstExprIfElse>());

    // the values can span lines; the `if` starts on the line they end on
    AstStatBlock* spread = parse("local c = ...\nreturn 1,\n    2 if c\nreturn 3");
    REQUIRE_EQ(spread->body.size, 3);
    CHECK(spread->body.data[1]->is<AstStatIf>());

    // an `if` on the next line isn't a guard
    matchParseError("for i = 1, 3 do\n    continue\n    if i then end\nend", "Expected 'end' (to close 'do' at line 1), got 'if'");

    // the condition-first statements still parse; ConfusingGuard lints the ones that read badly
    for (const char* source : {
             "local t = {}\n#t > 0 or return nil",
             "for _, v in {} do\n    v == 2 and break\nend",
             "for _, v in {} do\n    v and continue or break\nend",
             "local x = ...\nnot x or (return 1, 2)",
         })
    {
        INFO(source);
        CHECK_EQ(tryParse(source).errors.size(), 0);
    }

    // a bare `or return` inside brackets needs no parentheses: the bracket ends it
    CHECK_EQ(tryParse("local function f(x)\n    print(x or return)\n    print(x, x or return, 1)\nend").errors.size(), 0);
    matchParseError("for _, v in {} do\n    continue if v =\nend", "Expected '==' or '~=' to compare, got '='");
    matchParseError("for _, v in {} do\n    continue if\nend", "Expected a condition after 'if'");
}

TEST_CASE_FIXTURE(Fixture, "table_comprehension_parse_errors")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuTableComprehensions, true},
        {FFlag::LuwuDoExpr, true},
    };

    matchParseError("local a = { for _, v in xs give v, 1 }", "A table comprehension must be the only item in its table");
    matchParseError("local a = { 1, for _, v in xs do v }", "A table comprehension must be the only item in its table");
    matchParseError(
        "local a = { for _, v in xs give x = v }", "A table comprehension's item is a value or '[key] = value'; 'name = value' writes one key"
    );
    matchParseError("local a = { for _, v in xs v }", "Expected 'give' or 'do' when parsing table comprehension, got 'v'");
    // a `do` item follows the rules of a `do` expression
    matchParseError("local a = { for _, v in xs do v }", "Incomplete statement: to give a value from a 'do' expression, write 'give <value>'");
    matchParseError(
        "local a = { for _, v in xs do print(v) }", "A 'do' expression must end with 'give <value>', 'return', 'break' or 'continue'"
    );
    matchParseError(
        "local a = { for _, v in xs give [v] /= 2 }", "A table comprehension can accumulate with '+=', '-=', '*=' or '..=', not '/='"
    );

    // the `give`s of a `do` item all write keys or none does
    matchParseError(
        "local a = { for _, v in xs do\n    v or give [v] = 1\n    give v\n}",
        "A table comprehension's 'give's either all write '[key] = value' or all give values"
    );
    matchParseError(
        "local a = { for _, v in xs do\n    v or give v\n    give [v] = 1\n}",
        "A table comprehension's 'give's either all write '[key] = value' or all give values"
    );
    matchParseError(
        "local a = { for _, v in xs do\n    local w = do give [v] = 1\n    give [v] = w\n}",
        "Only a table comprehension's 'do' item can 'give [key] = value', not a 'do' expression inside it"
    );

    // an accumulating item records its operator
    AstStatBlock* tally = parse("local a = { for _, v in xs give [v] += 1 }");
    AstExprTableComprehension* counted = tally->body.data[0]->as<AstStatLocal>()->values.data[0]->as<AstExprTableComprehension>();
    REQUIRE(counted);
    CHECK(counted->item->accumulate == AstExprBinary::Add);

    // `give [k] = v` in a `do` item holds the item it writes, and the item lists them
    AstStatBlock* keyed = parse("local a = { for _, v in xs do\n    v or give [v] = 0\n    give [v] += 1\n}");
    AstExprTableComprehension* map = keyed->body.data[0]->as<AstStatLocal>()->values.data[0]->as<AstExprTableComprehension>();
    REQUIRE(map);
    CHECK(map->item->isMap());
    CHECK(!map->item->key);
    REQUIRE_EQ(map->item->givenItems.size, 2);
    CHECK(map->item->givenItems.data[1]->accumulate == AstExprBinary::Add);

    // a comprehension inside the block has its own item
    AstStatBlock* inner = parse("local a = { for _, v in xs do\n    local w = { for i = 1, 2 do give [i] = v }\n    give w\n}");
    AstExprTableComprehension* outer = inner->body.data[0]->as<AstStatLocal>()->values.data[0]->as<AstExprTableComprehension>();
    REQUIRE(outer);
    CHECK(!outer->item->isMap());

    // the bindings aren't visible after the comprehension
    AstStatBlock* block = parse("local a = { for i = 1, 2 give i } local b = i");
    REQUIRE_EQ(block->body.size, 2);
    CHECK(block->body.data[1]->as<AstStatLocal>()->values.data[0]->is<AstExprGlobal>());
}

TEST_CASE_FIXTURE(Fixture, "table_comprehension_needs_its_flag")
{
    ScopedFastFlag comprehensions{FFlag::LuwuTableComprehensions, false};

    matchParseError(
        "local a = { for _, v in xs give v }", "attempt to use disabled Luwu feature table comprehensions; enable via FFlag 'LuwuTableComprehensions'"
    );
}

TEST_CASE_FIXTURE(Fixture, "table_function_fields")
{
    ScopedFastFlag tableFunctions{FFlag::LuwuTableFunctionFields, true};

    AstStatBlock* block = parse(R"(
        local t = {
            function foo(a: number): number return a end,
            function() end;
            bar = 1,
        }
    )");

    REQUIRE_EQ(block->body.size, 1);
    AstExprTable* table = block->body.data[0]->as<AstStatLocal>()->values.data[0]->as<AstExprTable>();
    REQUIRE(table);
    REQUIRE_EQ(table->items.size, 3);

    // `function foo() end` is `foo = function() end`, named after its key
    const AstExprTable::Item& foo = table->items.data[0];
    CHECK(foo.kind == AstExprTable::Item::Kind::Record);
    REQUIRE(foo.key->is<AstExprConstantString>());
    CHECK_EQ(std::string(foo.key->as<AstExprConstantString>()->value.data, 3), "foo");
    AstExprFunction* fn = foo.value->as<AstExprFunction>();
    REQUIRE(fn);
    CHECK_EQ(std::string(fn->debugname.value), "foo");
    CHECK_EQ(fn->args.size, 1);
    CHECK(!fn->self);

    // an anonymous function is still a list item
    CHECK(table->items.data[1].kind == AstExprTable::Item::Kind::List);
    CHECK(table->items.data[1].value->is<AstExprFunction>());

    matchParseError("local t = {\n    function a() end\n    function b() end\n}", "Expected ',' after table constructor element");
}

TEST_CASE_FIXTURE(Fixture, "table_function_fields_need_their_flag")
{
    ScopedFastFlag tableFunctions{FFlag::LuwuTableFunctionFields, false};

    matchParseError(
        "local t = { function foo() end }",
        "attempt to use disabled Luwu feature named functions in table literals; enable via FFlag 'LuwuTableFunctionFields'"
    );
}

static AstExprDo* doExprValue(AstStatBlock* block, size_t index)
{
    REQUIRE(index < block->body.size);
    AstStatLocal* local = block->body.data[index]->as<AstStatLocal>();
    REQUIRE(local);
    REQUIRE_EQ(local->values.size, 1);
    AstExprDo* expr = local->values.data[0]->as<AstExprDo>();
    REQUIRE(expr);
    return expr;
}

TEST_CASE_FIXTURE(Fixture, "do_expression_ends_at_its_terminator")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    AstStatBlock* block = parse(R"(
        local x = do
            local a = 1
            if a then
                give a
            end
            give 2
        print(x)
    )");

    REQUIRE_EQ(block->body.size, 2);
    AstExprDo* expr = doExprValue(block, 0);
    CHECK(!expr->shorthand);
    CHECK(expr->luwuOnly);
    REQUIRE_EQ(expr->body->body.size, 3);
    CHECK(expr->body->body.data[2]->is<AstStatGive>());
    CHECK(block->body.data[1]->is<AstStatExpr>());

    // the give's value sees the block's locals
    AstStatGive* give = expr->body->body.data[2]->as<AstStatGive>();
    CHECK(give->value->is<AstExprConstantNumber>());
    AstStatIf* stat = expr->body->body.data[1]->as<AstStatIf>();
    REQUIRE(stat);
    AstStatGive* early = stat->thenbody->body.data[0]->as<AstStatGive>();
    REQUIRE(early);
    CHECK_EQ(early->value->as<AstExprLocal>()->local, expr->body->body.data[0]->as<AstStatLocal>()->vars.data[0]);
}

TEST_CASE_FIXTURE(Fixture, "do_expression_terminators")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    for (const char* source : {
             "local x = do give 1",
             "local function f() local x = do return 1 end",
             "for i = 1, 2 do local x = do break end",
             "for i = 1, 2 do local x = do continue end",
             "local x = 1 or (do return)",
             "local x = f(do give 1, 2)",
             "local x = if a then do give 1 else 2",
         })
    {
        INFO(source);
        ParseResult result = tryParse(source);
        CHECK(result.errors.empty());
    }
}

static void matchOnlyDoExprError(Fixture& fixture, const std::string& source, const std::string& message)
{
    ParseResult result = fixture.tryParse(source);
    INFO(source);
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.errors[0].getMessage(), message);
}

TEST_CASE_FIXTURE(Fixture, "do_expression_mistakes_get_one_error")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    const std::string mustEnd = "A 'do' expression must end with 'give <value>', 'return', 'break' or 'continue'";
    matchOnlyDoExprError(*this, "local x = do local y = 1", mustEnd);
    matchOnlyDoExprError(*this, "local x = f(do local y = 1)", mustEnd);
    matchOnlyDoExprError(*this, "local x = do if a then give 1 end", mustEnd);
    matchOnlyDoExprError(*this, "local x = do error('x')", mustEnd + "; to raise an error there, write 'give error(...)'");
    matchOnlyDoExprError(
        *this,
        "local x = a or do return",
        "A 'do' expression that ends in a bare 'return' must be parenthesized, '(do return)', so a value on the next line isn't read as "
        "the value to return"
    );
    matchOnlyDoExprError(
        *this,
        "local x = a or return",
        "Write 'or (return)' or end the statement with ';': otherwise the next line is read as the value to return"
    );
    matchOnlyDoExprError(*this, "local x = do if a then give 1, 2 end give 3", "'give' gives exactly one value");
    matchOnlyDoExprError(*this, "local x = do give", "Expected a value after 'give'");
    matchOnlyDoExprError(*this, "local x = do local give = 1 give 1", "'give' is a keyword inside a 'do' expression and can't name a variable there");
    matchOnlyDoExprError(*this, "local x = do print(continue) give 1", "'continue' is a keyword inside a 'do' expression and can't name a variable there");
    matchOnlyDoExprError(*this, "local function f(a = do return 1) end", "A default value can't 'return': it runs before the function's body does");
    matchOnlyDoExprError(*this, "local function f(a = nil or return 1) end", "A default value can't 'return': it runs before the function's body does");
    matchOnlyDoExprError(*this, "for i = 1, 2 do local function f(a = do break) end end", "break statement must be inside a loop");
}

TEST_CASE_FIXTURE(Fixture, "malformed_do_expressions_do_not_cascade")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    const std::string mustEnd = "A 'do' expression must end with 'give <value>', 'return', 'break' or 'continue'";
    matchOnlyDoExprError(*this, "local x = do", mustEnd);
    matchOnlyDoExprError(*this, "local x = do\nprint(1)", mustEnd);
    matchOnlyDoExprError(*this, "local x = do do end", mustEnd);
    matchOnlyDoExprError(*this, "local x = do do end\nprint(1)", mustEnd);
    matchOnlyDoExprError(*this, "print(do, 2)\nprint(3)", mustEnd);
    matchOnlyDoExprError(*this, "local t = { do, 2 }", mustEnd);
    matchOnlyDoExprError(*this, "if do then print(1) end", mustEnd);
    matchOnlyDoExprError(*this, "local x = do do\nprint(1)", "Expected 'end' (to close 'do' at line 1), got <eof>");
    matchOnlyDoExprError(*this, "local x = do do do do", "Expected 'end' (to close 'do' at column 20), got <eof>");

    // a value right after `do`, or where a statement goes, was meant as the result
    for (const char* source : {"local x = do 1", "local x = do 'x'\nprint(x)", "local x = do { 1 }", "local x = do -y", "local x = do not y"})
        matchOnlyDoExprError(*this, source, "A 'do' expression's block holds statements; to give a value, write 'do give <value>'");
    matchOnlyDoExprError(*this, "local x = do x + 1 * 2\nprint(x)", "Incomplete statement: to give a value from a 'do' expression, write 'give <value>'");
    matchOnlyDoExprError(*this, "local x = do local a = 1 a .. 'b'", "Incomplete statement: to give a value from a 'do' expression, write 'give <value>'");
}

// While a do or if-else expression is still being written, only its keyword is an error, and the next statement is
// left alone
TEST_CASE_FIXTURE(Fixture, "incomplete_expression_errors_go_on_the_keyword")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    ParseResult result = tryParse("local x = do\n    local a = 1\nprint(x)");
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.errors[0].getLocation(), Location(Position(0, 10), Position(0, 12)));

    result = tryParse("local x = if a then 1\nprint(x)");
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.errors[0].getMessage(), "Expected 'else' when parsing if then else expression, got 'print'");
    CHECK_EQ(result.errors[0].getLocation(), Location(Position(0, 10), Position(0, 12)));
    REQUIRE_EQ(result.root->body.size, 2);
    CHECK(result.root->body.data[1]->is<AstStatExpr>());

    result = tryParse("local x = if a\nprint(x)");
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.errors[0].getMessage(), "Expected 'then' when parsing if then else expression, got 'print'");
    REQUIRE_EQ(result.root->body.size, 2);
    CHECK(result.root->body.data[1]->is<AstStatExpr>());

    // a missing keyword with a value after it on the same line is a typo, and that value is still the arm
    result = tryParse("local a = if true 1 else 2");
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.root->body.size, 1);
}

TEST_CASE_FIXTURE(Fixture, "an_end_after_an_expression_that_takes_none_gets_one_error")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    const std::string ifElse = "Remove this 'end'; an if-else expression ends at the value after its 'else'";
    const std::string doEnd = "Remove this 'end'; a 'do' expression ends at its 'give', 'return', 'break' or 'continue'";

    matchOnlyDoExprError(*this, "local x = if a then 1 else 2 end", ifElse);
    matchOnlyDoExprError(*this, "local x = do give 1 end", doEnd);
    matchOnlyDoExprError(*this, "while true do\n    local x = do give 1 end\nend", doEnd);

    // the stray `end` closes the function early, and the function's own `end` is left over: the stray one is blamed, and
    // skipped, so the rest of the function and the code after it parse where they belong
    ParseResult result = tryParse("local function f()\n    local x = do\n        give 1\n    end\n    return x\nend\nprint(f())");
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.errors[0].getMessage(), doEnd);
    CHECK_EQ(result.errors[0].getLocation().begin, Position(3, 4));
    REQUIRE_EQ(result.root->body.size, 2);
    AstStatLocalFunction* f = result.root->body.data[0]->as<AstStatLocalFunction>();
    REQUIRE(f);
    CHECK_EQ(f->func->body->body.size, 2);

    result = tryParse("local function f()\n    local y = if a then 1 else 2 end\n    return y\nend\nprint(f())");
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.errors[0].getMessage(), ifElse);
    CHECK_EQ(result.errors[0].getLocation().begin, Position(1, 33));
    REQUIRE_EQ(result.root->body.size, 2);
    f = result.root->body.data[0]->as<AstStatLocalFunction>();
    REQUIRE(f);
    CHECK_EQ(f->func->body->body.size, 2);

    // an `end` on its own line, dedented past the statement holding a complete expression, closes the block around it:
    // the `end` left over is the one reported
    result = tryParse("local function f(b)\n    if b then\n    else\n        local d = do give 42\n    end\nend\nend");
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_NE(result.errors[0].getMessage(), doEnd);
    CHECK_EQ(result.errors[0].getLocation().begin, Position(6, 0));

    // an error further down that leaves an `end` over isn't blamed on a `do` expression above it
    result = tryParse(
        "local function h()\n    for i = 1, 3 do\n        local d = do\n            print(i)\n            continue\n    end\nend\n"
        "local function g()\n    local r = (1 + )\n    end\n    return r\nend"
    );
    REQUIRE(!result.errors.empty());
    for (const ParseError& error : result.errors)
    {
        INFO(error.getMessage());
        CHECK_NE(error.getMessage(), doEnd);
        CHECK_GE(error.getLocation().begin.line, 8);
    }

    matchOnlyDoExprError(
        *this, "local x = do foo() end", "A 'do' expression doesn't end with 'end'; end it with 'give <value>', 'return', 'break' or 'continue'"
    );
    matchOnlyDoExprError(
        *this,
        "local x = if a then 1 end",
        "Expected 'else' when parsing if then else expression, got 'end'; an if-else expression doesn't end with 'end'"
    );

    // an `end` after an expression that closes the block around it is fine, however it's indented
    for (const char* source : {
             "local function f()\n    return if a then 1 else 2\nend",
             "local function f()\nreturn if a then 1 else 2\nend",
             "function f() return if a then 1 else 2 end",
             "local function f()\nlocal x = do give 1\nend",
         })
    {
        INFO(source);
        CHECK(tryParse(source).errors.empty());
    }
}

TEST_CASE_FIXTURE(Fixture, "give_and_continue_are_keywords_only_in_do_expression_variable_positions")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    for (const char* source : {
             "local x = do local t = { give = 1, continue = 2 } t.give = 3 give t:continue()",
             "local x = do local function f() local give = 1 return give end give f()",
             "local give = 1 local continue = 2 print(give, continue)",
         })
    {
        INFO(source);
        ParseResult result = tryParse(source);
        CHECK(result.errors.empty());
    }

    // `give (f)(x)` is a give of `(f)(x)`, not a call to a function named give
    AstStatBlock* block = parse("local x = do give (f)(x)");
    AstExprDo* expr = doExprValue(block, 0);
    AstStatGive* give = expr->body->body.data[0]->as<AstStatGive>();
    REQUIRE(give);
    CHECK(give->value->is<AstExprCall>());
}

TEST_CASE_FIXTURE(Fixture, "if_local_destructures_into_one_clause_per_name")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDestructuring, true},
    };

    AstStatBlock* block = parse(R"(
        if const .{x, y} = p when x > y then
        end
    )");

    AstStatIf* stat = block->body.data[0]->as<AstStatIf>();
    REQUIRE(stat);
    REQUIRE_EQ(stat->clauses.size, 4);

    AstStatLocal* source = stat->clauses.data[0].declaration;
    REQUIRE(source);
    CHECK(source->destructure);
    CHECK(source->keywordLocation);
    CHECK_EQ(std::string(source->vars.data[0]->name.value), kDestructuredLocalName);

    for (size_t i = 1; i < 3; ++i)
    {
        AstStatLocal* field = stat->clauses.data[i].declaration;
        REQUIRE(field);
        CHECK_EQ(field->destructuredFrom, source);
        CHECK(field->vars.data[0]->isConst);
        CHECK(!stat->clauses.data[i].whenLocation);
    }

    CHECK(!stat->clauses.data[3].declaration);
    CHECK(stat->clauses.data[3].whenLocation);
}

TEST_CASE_FIXTURE(Fixture, "or_leave_statements")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    AstStatBlock* block = parse(R"(
        local function f(x, s)
            x or return nil
            ok and valid or (return "no", "pair")
            for _, v in s do
                string.find(v, "^a") or continue
                v ~= "stop" or break
            end
            x or do
                print("x")
                return 1
        end
    )");

    AstStatBlock* body = block->body.data[0]->as<AstStatLocalFunction>()->func->body;
    REQUIRE_EQ(body->body.size, 4);

    for (size_t i : {size_t(0), size_t(1), size_t(3)})
    {
        AstStatExpr* stat = body->body.data[i]->as<AstStatExpr>();
        REQUIRE(stat);
        CHECK(stat->luwuOnly);
        CHECK(asOrLeave(stat->expr));
    }

    // `ok and valid or ...` is `(ok and valid) or ...`
    AstExprBinary* andOr = body->body.data[1]->as<AstStatExpr>()->expr->as<AstExprBinary>();
    CHECK(andOr->left->is<AstExprBinary>());

    AstStatBlock* loopBody = body->body.data[2]->as<AstStatForIn>()->body;
    REQUIRE_EQ(loopBody->body.size, 2);
    CHECK(asOrLeave(loopBody->body.data[0]->as<AstStatExpr>()->expr));
    CHECK(asOrLeave(loopBody->body.data[1]->as<AstStatExpr>()->expr));
}

TEST_CASE_FIXTURE(Fixture, "leave_statements_can_start_with_any_value")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    AstStatBlock* block = parse(R"(
        for _, t in ts do
            #t >= 0 or continue
            not t.skip or continue
            -t.n < 0 or break
            "stop" ~= t.name or break
            nil == t.next and continue
        end
    )");

    AstStatBlock* loopBody = block->body.data[0]->as<AstStatForIn>()->body;
    REQUIRE_EQ(loopBody->body.size, 5);

    for (AstStat* stat : loopBody->body)
    {
        AstStatExpr* expr = stat->as<AstStatExpr>();
        REQUIRE(expr);
        CHECK(isLeaveStatement(expr->expr));
    }

    // a value that doesn't leave is an incomplete statement, not a missing identifier
    matchOnlyIfLocalError(
        *this,
        "local t\n#t > 0",
        "Incomplete statement: expected assignment, a function call, or an expression ending in 'or return', 'or break' or 'or continue'"
    );
}

TEST_CASE_FIXTURE(Fixture, "and_takes_the_leave_forms")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    AstStatBlock* block = parse(R"(
        for _, v in t do
            v.done and break
            v.a or v.b and continue
            local w = v.c and return 1
        end
    )");

    AstStatBlock* loopBody = block->body.data[0]->as<AstStatForIn>()->body;
    REQUIRE_EQ(loopBody->body.size, 3);

    AstStatExpr* andBreak = loopBody->body.data[0]->as<AstStatExpr>();
    REQUIRE(andBreak);
    AstExprBinary* guard = asLeaveGuard(andBreak->expr);
    REQUIRE(guard);
    CHECK_EQ(guard->op, AstExprBinary::And);
    CHECK(!asOrLeave(andBreak->expr));

    // `v.a or (v.b and continue)`: only the right operand leaves
    AstStatExpr* nested = loopBody->body.data[1]->as<AstStatExpr>();
    REQUIRE(nested);
    CHECK(isLeaveStatement(nested->expr));
    CHECK(!asLeaveGuard(nested->expr));
    AstExprBinary* orExpr = nested->expr->as<AstExprBinary>();
    REQUIRE(orExpr);
    CHECK(asLeaveGuard(orExpr->right));

    AstExprBinary* value = loopBody->body.data[2]->as<AstStatLocal>()->values.data[0]->as<AstExprBinary>();
    REQUIRE(value);
    CHECK(asLeave(value->right));
}

TEST_CASE_FIXTURE(Fixture, "parenthesized_continue_is_the_shorthand")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    AstStatBlock* block = parse(R"(
        for i = 1, 3 do
            local a = f(i) or (continue)
            local b = do
                give if i == 2 then (continue) else i
        end
    )");

    AstStatBlock* loopBody = block->body.data[0]->as<AstStatFor>()->body;
    REQUIRE_EQ(loopBody->body.size, 2);
    AstExprBinary* a = loopBody->body.data[0]->as<AstStatLocal>()->values.data[0]->as<AstExprBinary>();
    REQUIRE(a);
    CHECK(asLeave(a->right));

    // followed by a call or an index, it is a variable read, as in Luau
    AstStatBlock* reads = parse(R"(
        for i = 1, 3 do
            local c = f(i) or (continue).x
            local d = f(i) or (continue)(i)
        end
    )");

    AstStatBlock* readsBody = reads->body.data[0]->as<AstStatFor>()->body;
    REQUIRE_EQ(readsBody->body.size, 2);
    for (AstStat* stat : readsBody->body)
    {
        AstExprBinary* value = stat->as<AstStatLocal>()->values.data[0]->as<AstExprBinary>();
        REQUIRE(value);
        CHECK(!asLeave(value->right));
    }
}

TEST_CASE_FIXTURE(Fixture, "or_continue_reading_a_variable_is_valid_luau")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    ParseOptions luau;
    luau.language = Language::Luau;

    // `continue` names a variable in this module, so each `or continue` reads it: valid Luau, not the Luwu shorthand
    ParseResult reads = tryParse("continue = 1\nfor i = 1, 2 do\n    local a = i or continue\n    local b = i or (continue)\nend", luau);
    CHECK(reads.errors.empty());

    ParseResult shorthand = tryParse("for i = 1, 2 do\n    local a = i or continue\nend", luau);
    REQUIRE_EQ(shorthand.errors.size(), 1);
    CHECK_EQ(shorthand.errors[0].getMessage(), "attempt to use a Luwu-only feature in a Luau module: 'or return', 'or break' and 'or continue'");
}

TEST_CASE_FIXTURE(Fixture, "or_continue_statement_is_the_keyword_even_where_continue_is_a_name")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    // `continue` names a variable here, so `x or continue` in an expression reads it; a statement has no value to read
    // it into, so there it is the keyword
    AstStatBlock* block = parse(R"(
        continue = 1
        for _, v in t do
            local a = v or continue
            v or continue
        end
    )");

    REQUIRE_EQ(block->body.size, 2);
    AstStatForIn* loop = block->body.data[1]->as<AstStatForIn>();
    REQUIRE(loop);
    AstStatBlock* loopBody = loop->body;
    REQUIRE_EQ(loopBody->body.size, 2);
    AstExprBinary* value = loopBody->body.data[0]->as<AstStatLocal>()->values.data[0]->as<AstExprBinary>();
    REQUIRE(value);
    CHECK(value->right->is<AstExprGlobal>());
    CHECK(asOrLeave(loopBody->body.data[1]->as<AstStatExpr>()->expr));
}

TEST_CASE_FIXTURE(Fixture, "expression_statements_that_dont_leave_get_one_error")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    const char* message =
        "Incomplete statement: expected assignment, a function call, or an expression ending in 'or return', 'or break' or 'or continue'";
    matchOnlyIfLocalError(*this, "local x, y\nx or y", message);
    matchOnlyIfLocalError(*this, "local a, b\na + b", message);
    matchOnlyIfLocalError(*this, "local x\nx or do give 1", message);
    matchOnlyIfLocalError(*this, "local x\nf() or x", message);
    // nothing around a statement can take a second value
    matchOnlyIfLocalError(
        *this,
        "local function f(x, a, b)\n    x or return a, b\n    return x\nend",
        "'or return' returns one value unless parenthesized: 'x or (return a, b)'"
    );
    matchOnlyIfLocalError(
        *this,
        "local function f(x, a, b)\n    x and return a, b\n    return x\nend",
        "'and return' returns one value unless parenthesized: 'x and (return a, b)'"
    );

    // a statement keyword can't be the value of a bare `or return`
    matchOnlyIfLocalError(
        *this,
        "local x\nx or return\nlocal y = 1",
        "Write 'or (return)' or end the statement with ';': otherwise the next line is read as the value to return"
    );

    // a `;` ends a bare `or return` as a statement or as a declaration's value
    ParseResult semicolons = tryParse("local function f(x)\n    x or return;\n    const y = f(x) or return;\n    return y\nend");
    CHECK(semicolons.errors.empty());
}

TEST_CASE_FIXTURE(Fixture, "or_return_and_or_break_are_do_expressions")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    AstStatBlock* block = parse(R"(
        local function f()
            local a = x or return 1
            local b, c = x or return 2, 3
            local d = x or (return 4, 5)
            for i = 1, 2 do
                local e = x or break
            end
        end
    )");

    AstExprFunction* func = block->body.data[0]->as<AstStatLocalFunction>()->func;
    AstStatBlock* body = func->body;

    AstExprBinary* a = body->body.data[0]->as<AstStatLocal>()->values.data[0]->as<AstExprBinary>();
    REQUIRE(a);
    CHECK_EQ(a->op, AstExprBinary::Or);
    AstExprDo* aDo = a->right->as<AstExprDo>();
    REQUIRE(aDo);
    CHECK(aDo->shorthand);
    REQUIRE_EQ(aDo->body->body.size, 1);
    CHECK_EQ(aDo->body->body.data[0]->as<AstStatReturn>()->list.size, 1);

    // the comma after an unparenthesized `or return` belongs to the local
    AstStatLocal* bc = body->body.data[1]->as<AstStatLocal>();
    REQUIRE_EQ(bc->values.size, 2);

    AstExprGroup* d = body->body.data[2]->as<AstStatLocal>()->values.data[0]->as<AstExprBinary>()->right->as<AstExprGroup>();
    REQUIRE(d);
    CHECK_EQ(d->expr->as<AstExprDo>()->body->body.data[0]->as<AstStatReturn>()->list.size, 2);

    AstStatFor* loop = body->body.data[3]->as<AstStatFor>();
    AstExprDo* e = loop->body->body.data[0]->as<AstStatLocal>()->values.data[0]->as<AstExprBinary>()->right->as<AstExprDo>();
    REQUIRE(e);
    CHECK(e->body->body.data[0]->is<AstStatBreak>());
}

// A leave where no other path gives the value always leaves before the expression around it can finish
TEST_CASE_FIXTURE(Fixture, "leave_where_a_value_goes_is_an_error")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};
    ScopedFastFlag ifLocal{FFlag::LuwuIfLocal, true};
    ScopedFastFlag matchExpressions{FFlag::DebugLuwuMatchExpressions, true};

    const std::string returnError = "Did you mean 'do return ...'? A bare 'return' can't be used as a value here.";
    const std::string bareReturnError = "Did you mean 'do return'? A bare 'return' can't be used as a value here.";

    auto checkOneError = [&](const std::string& source, const std::string& message)
    {
        INFO(source);
        ParseResult result = tryParse(source);
        REQUIRE_EQ(result.errors.size(), 1);
        CHECK_EQ(result.errors[0].getMessage(), message);
    };

    // the code after the leave parses as usual
    checkOneError("local function f()\n    local y = (return 5)\n    print(y)\nend", returnError);
    checkOneError("local function f()\n    local y = return 5\n    print(y)\nend", returnError);
    checkOneError("local function f()\n    local y = not (return 5)\n    print(y)\nend", returnError);
    checkOneError("local function f()\n    local y = (return 1, 2)\n    print(y)\nend", returnError);
    checkOneError("local function f()\n    local y = 1 + (return)\n    print(y)\nend", bareReturnError);
    checkOneError("local function f()\n    print(return 1, 2)\nend", returnError);
    checkOneError("local function f(r)\n    if const value = r when (return value) then end\nend", returnError);
    checkOneError("local function f(r)\n    if r is Ok when return r then end\nend", returnError);
    checkOneError("local function f(r)\n    if r is Ok when return then end\nend", bareReturnError);

    checkOneError("for i = 1, 2 do\n    local y = not (break)\nend", "Did you mean 'do break'? A bare 'break' can't be used as a value here.");
    checkOneError(
        "for i = 1, 2 do\n    local r = do\n        local y = (continue)\n        give y\nend",
        "Did you mean 'do continue'? A bare 'continue' can't be used as a value here."
    );
    // The message can't suggest `do give`: it gives from a new `do` expression
    checkOneError(
        "local r = do\n    local y = not (give 1)\n    give y", "Use 'give' as a value only after 'or', after 'and', or in an 'if' or 'match' arm"
    );

    // the quick fix writes the `do`
    ParseResult fixable = tryParse("local y = return 5");
    REQUIRE_EQ(fixable.errors.size(), 1);
    REQUIRE_EQ(fixable.errors[0].getFixes().size(), 1);
    CHECK_EQ(fixable.errors[0].getFixes()[0].replacement, "do ");
    CHECK_EQ(fixable.errors[0].getFixes()[0].range, Location{{0, 10}, {0, 10}});

    // where another path gives the value, a leave is one
    const char* allowed[] = {
        "local function f(x)\n    local y = x or return 5\n    local z = x and return 5\n    return y, z\nend",
        "local function f(x)\n    local y = x or (return 1, 2)\n    local z = x or (return)\n    return y, z\nend",
        "local function f(x)\n    local y = if x then x else return 5\n    local z = if x then return 5 else x\n    return y, z\nend",
        "local function f(x)\n    local y = match x\n        case is 1 then 'one'\n        else return 'other'\n    return y\nend",
        "local function f(x)\n    local y = (do return 5)\n    local z = not do return 5\n    return y, z\nend",
        "for i = 1, 2 do\n    local y = i or break\n    local z = if i then i else continue\nend",
        "local r = do\n    local y = x or give 1\n    give y",
        // outside a `do` expression, `give` and `continue` are names
        "local y = (give)\nlocal z = not continue",
    };
    for (const char* source : allowed)
    {
        INFO(source);
        CHECK(tryParse(source).errors.empty());
    }

    // `return` on the next line starts the next statement after a missing value
    checkOneError("local function f()\n    local y =\n    return 5\nend", "Expected identifier when parsing expression, got 'return'");
    // outside a loop, a `break` has nothing to leave
    ParseResult outsideLoop = tryParse("local y = (break)");
    REQUIRE_FALSE(outsideLoop.errors.empty());
    CHECK_EQ(outsideLoop.errors[0].getMessage(), "Expected identifier when parsing expression, got 'break'");

    // a Luau module keeps Luau's error
    ParseOptions luau;
    luau.language = Language::Luau;
    ParseResult inLuau = tryParse("local function f()\n    local y = (return 5)\nend", luau);
    REQUIRE_FALSE(inLuau.errors.empty());
    CHECK_EQ(inLuau.errors[0].getMessage(), "Expected identifier when parsing expression, got 'return'");
}

TEST_CASE_FIXTURE(Fixture, "or_give_and_and_give_give_from_the_enclosing_do_expression")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    AstStatBlock* block = parse(R"(
        local r = do
            local a = x or give nil
            const b = y and give 1
            local c, d = z or give 2, 3
            local e = w or (give 4)
            give a
    )");

    AstStatBlock* body = block->body.data[0]->as<AstStatLocal>()->values.data[0]->as<AstExprDo>()->body;
    REQUIRE_EQ(body->body.size, 5);

    for (size_t i = 0; i < 2; i++)
    {
        AstExprBinary* binary = body->body.data[i]->as<AstStatLocal>()->values.data[0]->as<AstExprBinary>();
        REQUIRE(binary);
        AstExprDo* shorthand = binary->right->as<AstExprDo>();
        REQUIRE(shorthand);
        CHECK(shorthand->shorthand);
        REQUIRE_EQ(shorthand->body->body.size, 1);
        CHECK(shorthand->body->body.data[0]->is<AstStatGive>());
    }

    // the comma after an unparenthesized `or give` belongs to the local
    CHECK_EQ(body->body.data[2]->as<AstStatLocal>()->values.size, 2);

    AstExprGroup* e = body->body.data[3]->as<AstStatLocal>()->values.data[0]->as<AstExprBinary>()->right->as<AstExprGroup>();
    REQUIRE(e);
    CHECK(e->expr->as<AstExprDo>()->body->body.data[0]->is<AstStatGive>());

    // the enclosing `do` expression still gives a value
    CHECK_FALSE(block->body.data[0]->as<AstStatLocal>()->values.data[0]->as<AstExprDo>()->alwaysLeaves());

    // outside a `do` expression, `give` is a name
    CHECK(tryParse("local a = x or give").errors.empty());

    ParseResult statement = tryParse("local r = do\n    x or give 1, 2\n    give 3");
    REQUIRE_EQ(statement.errors.size(), 1);
    CHECK_EQ(statement.errors[0].getMessage(), "'give' gives exactly one value");

    ParseResult parenthesized = tryParse("local r = do\n    local a = x or (give 1, 2)\n    give a");
    REQUIRE_EQ(parenthesized.errors.size(), 1);
    CHECK_EQ(parenthesized.errors[0].getMessage(), "'give' gives exactly one value");

    ParseResult missing = tryParse("local r = do\n    local a = x or give\n    give a");
    REQUIRE_EQ(missing.errors.size(), 1);
    CHECK_EQ(missing.errors[0].getMessage(), "Expected a value after 'give'");
}

TEST_CASE_FIXTURE(Fixture, "a_comma_after_an_empty_leaving_do_is_an_error")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    // `x and do` while its body is still being typed
    for (const char* source : {"local x = 1\nx and do,\n", "local x = 1\nx or do, 2\n", "local x = 1\nx or y and do, 2\n"})
    {
        ParseResult result = tryParse(source);
        CHECK_FALSE(result.errors.empty());
    }
}

// `x or continue` is the shorthand in a loop of a module that never uses `continue` as a name; anywhere else it keeps
// Luau's meaning, a read of the variable
TEST_CASE_FIXTURE(Fixture, "or_continue_is_the_shorthand_unless_the_module_names_continue")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    auto orRight = [](AstStatBlock* loopBody) -> AstExpr*
    {
        AstStatLocal* local = loopBody->body.data[0]->as<AstStatLocal>();
        REQUIRE(local);
        AstExprBinary* binary = local->values.data[0]->as<AstExprBinary>();
        REQUIRE(binary);
        return binary->right;
    };

    AstStatBlock* block = parse("for i = 1, 2 do local x = i or continue end");
    AstExprDo* shorthand = orRight(block->body.data[0]->as<AstStatFor>()->body)->as<AstExprDo>();
    REQUIRE(shorthand);
    CHECK(shorthand->shorthand);
    CHECK(shorthand->body->body.data[0]->is<AstStatContinue>());

    // a use of the name anywhere, even after the loop, keeps the read
    for (const char* source : {
             "for i = 1, 2 do local x = i or continue end local continue = 1",
             "for i = 1, 2 do local x = i or continue end print(continue)",
             "continue = 5 for i = 1, 2 do local x = i or continue end",
             "for i = 1, 2 do local x = i or continue end local function f(continue) end",
         })
    {
        INFO(source);
        ParseResult result = tryParse(source);
        REQUIRE(result.errors.empty());
        AstStatFor* loop = nullptr;
        for (AstStat* stat : result.root->body)
            if (AstStatFor* found = stat->as<AstStatFor>())
                loop = found;
        REQUIRE(loop);
        AstExprGlobal* global = orRight(loop->body)->as<AstExprGlobal>();
        REQUIRE(global);
        CHECK_EQ(std::string(global->name.value), "continue");
    }

    // a `continue` statement isn't a use of the name
    block = parse("for i = 1, 2 do local x = i or continue if i then continue end end");
    CHECK(orRight(block->body.data[0]->as<AstStatFor>()->body)->is<AstExprDo>());

    // outside a loop, or followed by a call or index, it is the variable
    CHECK(parse("local x = y or continue")->body.data[0]->as<AstStatLocal>()->values.data[0]->as<AstExprBinary>()->right->is<AstExprGlobal>());
    CHECK(orRight(parse("for i = 1, 2 do local x = i or continue() end")->body.data[0]->as<AstStatFor>()->body)->is<AstExprCall>());
}

TEST_CASE_FIXTURE(Fixture, "if_else_expression_arms_can_leave")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    AstStatBlock* block = parse(R"(
        local function f(x)
            for i = 1, 2 do
                local a = if x then break else x
                local b = if x then x else return 1
                local c = if x then return else continue
                local d = if x then (return 1, 2) else x
            end
        end
    )");

    AstStatBlock* body = block->body.data[0]->as<AstStatLocalFunction>()->func->body->body.data[0]->as<AstStatFor>()->body;
    auto arms = [&](size_t i) -> AstExprIfElse*
    {
        AstExprIfElse* expr = body->body.data[i]->as<AstStatLocal>()->values.data[0]->as<AstExprIfElse>();
        REQUIRE(expr);
        return expr;
    };
    auto leave = [](AstExpr* arm) -> AstStat*
    {
        AstExprDo* expr = arm->as<AstExprDo>();
        REQUIRE(expr);
        CHECK(expr->shorthand);
        REQUIRE_EQ(expr->body->body.size, 1);
        return expr->body->body.data[0];
    };

    CHECK(leave(arms(0)->trueExpr)->is<AstStatBreak>());
    REQUIRE(leave(arms(1)->falseExpr)->is<AstStatReturn>());
    CHECK_EQ(leave(arms(1)->falseExpr)->as<AstStatReturn>()->list.size, 1);
    REQUIRE(leave(arms(2)->trueExpr)->is<AstStatReturn>());
    CHECK_EQ(leave(arms(2)->trueExpr)->as<AstStatReturn>()->list.size, 0);
    CHECK(leave(arms(2)->falseExpr)->is<AstStatContinue>());
    AstExprGroup* group = arms(3)->trueExpr->as<AstExprGroup>();
    REQUIRE(group);
    REQUIRE(leave(group->expr)->is<AstStatReturn>());
    CHECK_EQ(leave(group->expr)->as<AstStatReturn>()->list.size, 2);

    // a bare `return` needs parentheses unless `else` or `elseif` follows it
    matchOnlyDoExprError(
        *this,
        "local function f(x) local v = if x then x else return end",
        "Write 'else (return)' or end the statement with ';': otherwise the next line is read as the value to return"
    );
}

TEST_CASE_FIXTURE(Fixture, "do_expression_without_the_flag_says_how_to_enable_it")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, false};

    matchParseError("local x = do give 1", "attempt to use disabled Luwu feature 'do' expressions; enable via FFlag 'LuwuDoExpr'");
    matchParseError(
        "local function f() local x = y or return 1 end",
        "attempt to use disabled Luwu feature 'or return', 'or break' and 'or continue'; enable via FFlag 'LuwuDoExpr'"
    );

    // without the flag, `give` and `continue` outside a do expression are untouched
    ParseResult result = tryParse("local give = 1 for i = 1, 2 do local continue = give end");
    CHECK(result.errors.empty());
}

TEST_CASE("control_flow_error_fixes")
{
    ScopedFastFlag luwuIfLocal{FFlag::LuwuIfLocal, true};
    ScopedFastFlag luwuDoExpr{FFlag::LuwuDoExpr, true};
    ScopedFastFlag luwuMatchExpressions{FFlag::DebugLuwuMatchExpressions, true};

    checkParseFix("Remove 'end'", "local x = do give 1 end", "local x = do give 1");
    checkParseFix(
        "Remove 'end'",
        R"(
        local function f()
            local x = if a then 1 else 2 end
            return x
        end
    )",
        R"(
        local function f()
            local x = if a then 1 else 2
            return x
        end
    )"
    );
    checkParseFix(
        "Insert 'give'",
        R"(
        local x = do
            print(1)
            1 + 2
    )",
        R"(
        local x = do
            print(1)
            give 1 + 2
    )"
    );
    checkParseFix(
        "Replace 'and' with 'when'",
        R"(
        if a and const x = f() then
        end
    )",
        R"(
        if a when const x = f() then
        end
    )"
    );
    checkParseFix("Insert 'give'", "local x = do error(\"a\")", "local x = do give error(\"a\")");
    checkParseFix("Replace 'inherits' with 'is'", "local x = a inherits B", "local x = a is B");
    checkParseFix(
        "Put 'return' in parentheses",
        R"(
        local function f(x)
            local y = x or return

        end
    )",
        R"(
        local function f(x)
            local y = x or (return)

        end
    )"
    );
    checkParseFix(
        "Insert ';'",
        R"(
        local function f(x)
            local y = x or return

        end
    )",
        R"(
        local function f(x)
            local y = x or return;

        end
    )"
    );
    checkParseFix(
        "Put 'do return' in parentheses",
        R"(
        local function f(x)
            local y = x or do return
        end
    )",
        R"(
        local function f(x)
            local y = x or (do return)
        end
    )"
    );
}

TEST_CASE("fixes_in_class_patterns")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag luwuGenericNominals{FFlag::LuwuGenericNominals, true};
    ScopedFastFlag luwuIfLocal{FFlag::LuwuIfLocal, true};
    ScopedFastFlag luwuMatchExpressions{FFlag::DebugLuwuMatchExpressions, true};
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    checkParseFix(
        "Replace 'Box<string>' with 'Box(inner is string)'",
        R"(
        class Box<T>(public inner: T)
        end
        if x is Box<string> then
        end
    )",
        R"(
        class Box<T>(public inner: T)
        end
        if x is Box(inner is string) then
        end
    )"
    );
    checkParseFix(
        "Remove '.'",
        R"(
        if x is Cat.(name) then
        end
    )",
        R"(
        if x is Cat(name) then
        end
    )"
    );
    checkParseFix(
        "Remove '(name)'",
        R"(
        if x is not Cat(name) then
        end
    )",
        R"(
        if x is not Cat then
        end
    )"
    );
    checkParseFix(
        "Remove '{name}'",
        R"(
        if x is not Cat {name} then
        end
    )",
        R"(
        if x is not Cat then
        end
    )"
    );
}

TEST_CASE_FIXTURE(Fixture, "expressive_control_flow_is_an_error_in_a_luau_module")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuTableComprehensions, true},
        {FFlag::LuwuTableFunctionFields, true},
    };

    ParseOptions luau;
    luau.language = Language::Luau;

    ParseResult ifLocal = tryParse("if local a = f() then end", luau);
    REQUIRE(!ifLocal.errors.empty());
    CHECK_EQ(ifLocal.errors[0].getMessage(), "attempt to use a Luwu-only feature in a Luau module: 'if local' and 'when'");

    ParseResult loopWhen = tryParse("for i = 1, 2 when i > 1 do end", luau);
    REQUIRE(!loopWhen.errors.empty());
    CHECK_EQ(loopWhen.errors[0].getMessage(), "attempt to use a Luwu-only feature in a Luau module: 'when' on a loop");

    ParseResult doExpr = tryParse("local x = do give 1", luau);
    REQUIRE(!doExpr.errors.empty());
    CHECK_EQ(doExpr.errors[0].getMessage(), "attempt to use a Luwu-only feature in a Luau module: 'do' expressions");

    ParseResult orReturn = tryParse("local function f() local x = y or return 1 end", luau);
    REQUIRE(!orReturn.errors.empty());
    CHECK_EQ(orReturn.errors[0].getMessage(), "attempt to use a Luwu-only feature in a Luau module: 'or return', 'or break' and 'or continue'");

    ParseResult comprehension = tryParse("local a = { for _, v in xs give v }", luau);
    REQUIRE(!comprehension.errors.empty());
    CHECK_EQ(comprehension.errors[0].getMessage(), "attempt to use a Luwu-only feature in a Luau module: table comprehensions");

    ParseResult functionField = tryParse("local t = { function foo() end }", luau);
    REQUIRE(!functionField.errors.empty());
    CHECK_EQ(functionField.errors[0].getMessage(), "attempt to use a Luwu-only feature in a Luau module: named functions in table literals");
}

// Parses as ordinary source, the way the compiler and the Frontend do, rather than as a definition file.
static ParseResult parseSource(Allocator& allocator, AstNameTable& names, const std::string& source)
{
    return Parser::parse(source.c_str(), source.size(), names, allocator, ParseOptions{});
}

static std::vector<std::string> sourceParseErrors(const std::string& source)
{
    Allocator allocator;
    AstNameTable names(allocator);
    std::vector<std::string> messages;
    for (const ParseError& error : parseSource(allocator, names, source).errors)
        messages.push_back(error.getMessage());
    return messages;
}

TEST_CASE_FIXTURE(Fixture, "declare_statements_in_source")
{
    ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, true};

    Allocator allocator;
    AstNameTable names(allocator);
    ParseResult result = parseSource(allocator, names, R"(
declare script: { path: string }
declare function exit(code: number): never
do
    declare shared: number
    do
        declare nested: string
    end
end
)");

    REQUIRE(result.errors.empty());
    REQUIRE_EQ(result.root->body.size, 3);
    CHECK(result.root->body.data[0]->is<AstStatDeclareGlobal>());
    CHECK(result.root->body.data[1]->is<AstStatDeclareFunction>());
    // Ends at its return type, not at the next statement
    CHECK_EQ(result.root->body.data[1]->location.end, Position{2, 42});
    AstStatBlock* block = result.root->body.data[2]->as<AstStatBlock>();
    REQUIRE(block);
    REQUIRE_EQ(block->body.size, 2);
    CHECK(block->body.data[0]->is<AstStatDeclareGlobal>());
}

TEST_CASE_FIXTURE(Fixture, "declare_statements_with_a_broken_unicode_character_are_errors")
{
    ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, true};

    // U+0710 isn't a name character, so it lexes as broken Unicode where a contextual keyword could go
    for (const char* source : {
             "declare \xdc\x90\n",
             "declare extern \xdc\x90\n",
             "declare extern type X \xdc\x90\nend\n",
             "declare extern type X extends \xdc\x90\nend\n",
         })
    {
        Allocator allocator;
        AstNameTable names(allocator);
        ParseResult result = parseSource(allocator, names, source);
        CHECK_FALSE(result.errors.empty());
    }
}

TEST_CASE_FIXTURE(Fixture, "declare_statements_need_the_flag_outside_definition_files")
{
    ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, false};

    std::vector<std::string> errors = sourceParseErrors("declare x: number");
    REQUIRE_FALSE(errors.empty());
    CHECK_EQ(errors[0], "Incomplete statement: expected assignment or a function call");
}

TEST_CASE_FIXTURE(Fixture, "declare_statements_only_where_the_whole_file_sees_them")
{
    ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, true};

    const std::string placement =
        "'declare' applies to the whole file, so it must be at the top level of the file or in a 'do' block there";

    for (const char* source : {
             "local function f()\n    declare x: number\nend",
             "if true then\n    declare x: number\nend",
             "while true do\n    declare x: number\nend",
             "for i = 1, 2 do\n    declare function f(): ()\nend",
             "repeat\n    declare x: number\nuntil true",
             "local function f()\n    do\n        declare x: number\n    end\nend",
         })
    {
        INFO(source);
        std::vector<std::string> errors = sourceParseErrors(source);
        REQUIRE_EQ(errors.size(), 1);
        CHECK_EQ(errors[0], placement);
    }

    // Definition files keep upstream's rules
    ParseResult result = tryParse("local function f()\n    declare x: number\nend");
    CHECK(result.errors.empty());
}

TEST_CASE_FIXTURE(Fixture, "declare_statements_declare_each_global_once")
{
    ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, true};

    std::vector<std::string> errors = sourceParseErrors("declare x: number\ndo\n    declare function x(): ()\nend");
    REQUIRE_EQ(errors.size(), 1);
    CHECK_EQ(errors[0], "'x' is already declared on line 1");

    errors = sourceParseErrors("declare x: number\ndeclare x: number");
    REQUIRE_EQ(errors.size(), 1);
    CHECK_EQ(errors[0], "'x' is already declared on line 1");

    // Definition files keep upstream's rules
    ParseResult result = tryParse("declare x: number\ndeclare x: number");
    CHECK(result.errors.empty());
}

TEST_CASE_FIXTURE(Fixture, "declare_is_still_an_ordinary_name")
{
    ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, true};

    for (const char* source : {"declare(x)", "declare = 1", "declare.x = 1", "declare, x = 1, 2", "declare 'x'", "declare { x = 1 }", "declare:x()"})
    {
        INFO(source);
        CHECK(sourceParseErrors(source).empty());
    }
}

TEST_CASE_FIXTURE(Fixture, "export_declare_extern_type")
{
    ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, true};

    Allocator allocator;
    AstNameTable names(allocator);
    ParseResult result = parseSource(allocator, names, R"(
export declare extern type Path
    function exists(self): boolean
end
declare extern type Hidden with
    name: string
end
declare export: number
)");

    REQUIRE(result.errors.empty());
    REQUIRE_EQ(result.root->body.size, 3);

    AstStatDeclareExternType* path = result.root->body.data[0]->as<AstStatDeclareExternType>();
    REQUIRE(path);
    CHECK(path->exportLocation);
    CHECK_FALSE(path->withLocation);
    REQUIRE_EQ(path->props.size, 1);

    AstStatDeclareExternType* hidden = result.root->body.data[1]->as<AstStatDeclareExternType>();
    REQUIRE(hidden);
    CHECK_FALSE(hidden->exportLocation);
    CHECK(hidden->withLocation);

    // `export` followed by `:` is the name of a global
    AstStatDeclareGlobal* global = result.root->body.data[2]->as<AstStatDeclareGlobal>();
    REQUIRE(global);
    CHECK_EQ(std::string(global->name.value), "export");
}

TEST_CASE_FIXTURE(Fixture, "export_declare_is_for_types_only")
{
    ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, true};

    // One error each, and the declaration after `export` still parses
    for (const char* source : {"export declare x: number", "export declare function f(): ()"})
    {
        INFO(source);
        Allocator allocator;
        AstNameTable names(allocator);
        ParseResult result = parseSource(allocator, names, source);

        REQUIRE_EQ(result.errors.size(), 1);
        CHECK_EQ(
            result.errors[0].getMessage(),
            "'export declare' exports extern types only; to declare a global for several files, use a definitions file"
        );
        REQUIRE_EQ(result.root->body.size, 1);
        bool declaresValue = result.root->body.data[0]->is<AstStatDeclareGlobal>() || result.root->body.data[0]->is<AstStatDeclareFunction>();
        CHECK(declaresValue);
    }
}

TEST_CASE_FIXTURE(Fixture, "export_declare_class_is_not_an_export")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuauExportValueSyntax, true},
    };

    // A declared class is a global, and globals can't be exported. The class is still declared.
    Allocator allocator;
    AstNameTable names(allocator);
    ParseResult result = parseSource(allocator, names, "export declare class Semver\n    major: number\nend\nreturn 1");
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.errors[0].getMessage(), "Globals can't be exported; to export the type, write 'export class type Semver'");
    CHECK_EQ(result.errors[0].getLocation(), Location{{0, 0}, {0, 6}});
    REQUIRE_EQ(result.root->body.size, 3);
    CHECK(result.root->body.data[1]->is<AstStatDeclareGlobal>());

    // Luwu Traits (rfcs/classes/traits.md): a declared trait is a global too
    ParseResult trait = parseSource(allocator, names, "export declare trait Named\n    name: string\nend");
    REQUIRE_EQ(trait.errors.size(), 1);
    CHECK_EQ(trait.errors[0].getMessage(), "Globals can't be exported; to export the type, write 'export trait type Named'");

    // Exported class, trait and extern types are types, so a module that exports them can still return a value
    const char* types = "export class type A\nend\nexport trait type B\nend\nexport declare extern type C\nend\nreturn 1";
    CHECK(sourceParseErrors(types).empty());
}

TEST_CASE_FIXTURE(Fixture, "declare_extern_type_property_named_with")
{
    ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, true};

    for (const char* source : {"declare extern type A\n    with: number\nend", "declare extern type A with\n    with: number\nend"})
    {
        INFO(source);
        Allocator allocator;
        AstNameTable names(allocator);
        ParseResult result = parseSource(allocator, names, source);

        REQUIRE(result.errors.empty());
        REQUIRE_EQ(result.root->body.size, 1);
        AstStatDeclareExternType* declaration = result.root->body.data[0]->as<AstStatDeclareExternType>();
        REQUIRE(declaration);
        REQUIRE_EQ(declaration->props.size, 1);
        CHECK_EQ(std::string(declaration->props.data[0].name.value), "with");
    }
}

TEST_CASE_FIXTURE(Fixture, "declare_extern_type_needs_with_without_the_flag")
{
    ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, false};

    matchParseError(
        "declare extern type Path\n    name: string\nend", "Expected `with` keyword before listing properties of the external type, but got name instead"
    );
}

TEST_CASE_FIXTURE(Fixture, "declare_class")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuDeclareStatements, true}, {FFlag::LuwuClasses, true}};

    Allocator allocator;
    AstNameTable names(allocator);
    ParseResult result = parseSource(allocator, names, R"(
export class type Path(public raw: string, public sep = string)
    public const drive: string?
    private cache = { string }
    public function join(self, other: string): Path
    public function cwd(): Path
    public function __tostring(self): string
end
class type Counter
    function __init(self, start: number)
    function bump(self)
end
declare class: number
)");

    REQUIRE(result.errors.empty());
    REQUIRE_EQ(result.root->body.size, 3);

    AstStatDeclareClass* path = result.root->body.data[0]->as<AstStatDeclareClass>();
    REQUIRE(path);
    AstStatClass* shape = path->shape;
    CHECK(shape->exported);
    CHECK_EQ(std::string(shape->name->name.value), "Path");
    REQUIRE(shape->primaryConstructor);
    REQUIRE_EQ(shape->primaryConstructor->args.size, 2);
    CHECK_FALSE(shape->primaryConstructor->argsQualifiers.data[0].declaredDefaultLocation);
    CHECK(shape->primaryConstructor->argsQualifiers.data[1].declaredDefaultLocation);
    REQUIRE(shape->primaryConstructor->args.data[1]->annotation);

    REQUIRE_EQ(shape->members.size, 5);
    const AstClassProperty* cache = shape->members.data[1].get_if<AstClassProperty>();
    REQUIRE(cache);
    CHECK(cache->ty);
    CHECK(cache->equalsLocation);
    CHECK_FALSE(cache->defaultValue);
    const AstClassMethod* join = shape->members.data[2].get_if<AstClassMethod>();
    REQUIRE(join);
    CHECK_EQ(join->function->body->body.size, 0);
    CHECK(join->function->returnAnnotation);

    AstStatDeclareClass* counter = result.root->body.data[1]->as<AstStatDeclareClass>();
    REQUIRE(counter);
    CHECK_FALSE(counter->shape->exported);
    REQUIRE_EQ(counter->shape->members.size, 2);

    // `class` followed by `:` is the name of a global
    CHECK(result.root->body.data[2]->is<AstStatDeclareGlobal>());
}

TEST_CASE_FIXTURE(Fixture, "declare_trait")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuDeclareStatements, true}, {FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::LuwuGenericNominals, true}
    };

    Allocator allocator;
    AstNameTable names(allocator);
    ParseResult result = parseSource(allocator, names, R"(
export trait type Container<T>
    expect public function __len(self): number
    expect public function front?(self): T?
    expect public function back?(self): T?
end
trait type Handler(public name = string) needs Container<string>
    private cb: (() -> ())?
    public final tag: string
    public final function on_callback(self, cb: () -> ())
    public function describe(self): string
end
declare trait: number
)");

    REQUIRE(result.errors.empty());
    REQUIRE_EQ(result.root->body.size, 3);

    AstStatDeclareClass* container = result.root->body.data[0]->as<AstStatDeclareClass>();
    REQUIRE(container);
    CHECK(container->shape->isTrait);
    CHECK(container->shape->exported);
    REQUIRE_EQ(container->shape->members.size, 3);
    const AstClassMethod* front = container->shape->members.data[1].get_if<AstClassMethod>();
    REQUIRE(front);
    CHECK(front->expectLocation);
    CHECK(front->isOptional);

    AstStatDeclareClass* handler = result.root->body.data[1]->as<AstStatDeclareClass>();
    REQUIRE(handler);
    AstStatClass* shape = handler->shape;
    CHECK(shape->isTrait);
    CHECK_FALSE(shape->exported);
    REQUIRE(shape->primaryConstructor);
    CHECK(shape->primaryConstructor->argsQualifiers.data[0].declaredDefaultLocation);
    REQUIRE_EQ(shape->needs.size, 1);
    REQUIRE_EQ(shape->members.size, 4);
    const AstClassProperty* tag = shape->members.data[1].get_if<AstClassProperty>();
    REQUIRE(tag);
    CHECK(tag->finalLocation);
    const AstClassMethod* describe = shape->members.data[3].get_if<AstClassMethod>();
    REQUIRE(describe);
    CHECK_EQ(describe->function->body->body.size, 0);

    // `trait` followed by `:` is the name of a global
    CHECK(result.root->body.data[2]->is<AstStatDeclareGlobal>());
}

TEST_CASE_FIXTURE(Fixture, "declare_trait_mistakes")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuDeclareStatements, true}, {FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    auto onlyError = [](const char* source, const std::string& message)
    {
        INFO(std::string(source));
        std::vector<std::string> errors = sourceParseErrors(source);
        REQUIRE_EQ(errors.size(), 1);
        CHECK_EQ(errors[0], message);
    };

    onlyError(
        "declare trait type Handler\nend",
        "Write 'trait type Handler' for the type alone, or 'declare trait Handler' for the trait and its type: 'declare' declares a value"
    );
    onlyError("export declare trait type Handler\nend", "Remove 'declare' to export the type alone: write 'export trait type Handler'");
    onlyError("trait type A\n    expect x = number\nend", "Expected fields can't have default values");
    onlyError("trait type A\n    c\nend", "Declared trait field 'c' needs a type: 'name: T', or 'name = T' if it has a default");
    onlyError("trait type A\n    function f(self, x)\nend", "All declaration parameters must be annotated");
    onlyError("trait type A\n    function make(Self, x)\nend", "All declaration parameters must be annotated");
    CHECK(sourceParseErrors("trait type A\n    function make(Self): A\n    scoped function read(Self, x: number): A\nend").empty());
    onlyError("trait type A\n    x: number = 1\nend", "In a declaration, a default is written as its type: 'name = T'");
    onlyError("trait type A implements B\nend", "Traits can't implement traits; did you mean 'needs'?");
    onlyError("trait A extends B\nend", "Traits can't extend traits; did you mean 'needs'?");

    // A declared trait is a global, wherever `export` goes, and the trait is still declared
    Allocator allocator;
    AstNameTable names(allocator);
    ParseResult result = parseSource(allocator, names, "declare export trait A\nend");
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.errors[0].getMessage(), "Globals can't be exported; to export the type, write 'export trait type A'");
    AstStatDeclareClass* trait = result.root->body.data[0]->as<AstStatDeclareClass>();
    REQUIRE(trait);
    CHECK(!trait->shape->exported);
}

// A declaration can annotate `self` to limit a method to some instantiations of a generic class. A class body can't.
TEST_CASE_FIXTURE(Fixture, "declared_methods_can_annotate_self")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuDeclareStatements, true}, {FFlag::LuwuClasses, true}, {FFlag::LuwuGenericNominals, true}};

    CHECK(sourceParseErrors("class type Box<T>\n    function describe(self: Box<string> | Box<number>): string\nend").empty());
    std::vector<std::string> errors = sourceParseErrors("class Box\n    function describe(self: Box)\n    end\nend");
    REQUIRE_EQ(errors.size(), 1);
    CHECK_EQ(errors[0], "The 'self' parameter cannot have a type annotation");
}

TEST_CASE_FIXTURE(Fixture, "declare_class_mistakes")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuDeclareStatements, true}, {FFlag::LuwuClasses, true}};

    auto onlyError = [](const char* source, const std::string& message)
    {
        INFO(std::string(source));
        std::vector<std::string> errors = sourceParseErrors(source);
        REQUIRE_EQ(errors.size(), 1);
        CHECK_EQ(errors[0], message);
    };

    onlyError("class type A\n    x: number = 1\nend", "In a declaration, a default is written as its type: 'name = T'");
    onlyError("class type A\n    x: number = {}\n    y: string\nend", "In a declaration, a default is written as its type: 'name = T'");
    onlyError("class type A(x: number = string)\nend", "In a declaration, a default is written as its type: 'name = T'");
    onlyError("class type A\n    function f(self, x)\nend", "All declaration parameters must be annotated");
    onlyError("class type A(x)\nend", "All declaration parameters must be annotated");
    onlyError("class type A\n    function f(self, ...)\nend", "All declaration parameters must be annotated");
}

TEST_CASE_FIXTURE(Fixture, "declared_parameter_defaults_are_types")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuDeclareStatements, true}, {FFlag::LuwuClasses, true}};

    Allocator allocator;
    AstNameTable names(allocator);
    ParseResult result = parseSource(allocator, names, R"(
declare function split(s: string, sep = string): { string }
declare extern type File
    function read(self, count = number): string
end
class type Path
    function join(self, other = string): Path
end
)");

    REQUIRE(result.errors.empty());
    AstStatDeclareFunction* split = result.root->body.data[0]->as<AstStatDeclareFunction>();
    REQUIRE(split);
    REQUIRE_EQ(split->params.types.size, 2);
    // `sep = string` is a `string?` parameter
    AstTypeUnion* sep = split->params.types.data[1]->as<AstTypeUnion>();
    REQUIRE(sep);
    REQUIRE_EQ(sep->types.size, 2);
    CHECK(sep->types.data[0]->is<AstTypeReference>());
    CHECK(sep->types.data[1]->is<AstTypeOptional>());

    // A value written after an annotation gets one error, and parsing carries on
    std::vector<std::string> errors = sourceParseErrors("declare function f(x: number = 1, y: string): ()\nlocal z = 1");
    REQUIRE_EQ(errors.size(), 1);
    CHECK_EQ(errors[0], "In a declaration, a default is written as its type: 'name = T'");
}

TEST_CASE_FIXTURE(Fixture, "declare_class_is_followed_by_its_global")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuDeclareStatements, true}, {FFlag::LuwuClasses, true}};

    AstStatBlock* block = parse("declare class Semver(public major: number)\nend\nclass type Path\nend\n");

    // `declare class Semver` is the class's type and `declare Semver: class<Semver>`; `class type Path` is the type alone
    REQUIRE(block->body.size == 3);
    AstStatDeclareClass* semver = block->body.data[0]->as<AstStatDeclareClass>();
    REQUIRE(semver);
    CHECK(semver->declareLocation);

    AstStatDeclareGlobal* global = block->body.data[1]->as<AstStatDeclareGlobal>();
    REQUIRE(global);
    CHECK(global->name == "Semver");
    AstTypeReference* type = global->type ? global->type->as<AstTypeReference>() : nullptr;
    REQUIRE(type);
    CHECK(type->name == "class");
    CHECK(type->parameters.size == 1);

    AstStatDeclareClass* path = block->body.data[2]->as<AstStatDeclareClass>();
    REQUIRE(path);
    CHECK(!path->declareLocation);
}

TEST_CASE_FIXTURE(Fixture, "declare_export_is_written_export_declare")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuDeclareStatements, true}, {FFlag::LuwuClasses, true}};

    {
        // One error, and the declaration is still exported
        Allocator allocator;
        AstNameTable names(allocator);
        ParseResult result = parseSource(allocator, names, "declare export extern type Path\nend");
        REQUIRE_EQ(result.errors.size(), 1);
        CHECK_EQ(result.errors[0].getMessage(), "'export' goes before 'declare': write 'export declare'");
        REQUIRE_EQ(result.root->body.size, 1);
        AstStatDeclareExternType* externType = result.root->body.data[0]->as<AstStatDeclareExternType>();
        REQUIRE(externType);
        CHECK(externType->exportLocation);
    }

    {
        // A declared class can't be exported at all, so its error is the one reported
        Allocator allocator;
        AstNameTable names(allocator);
        ParseResult result = parseSource(allocator, names, "declare export class Path\nend");
        REQUIRE_EQ(result.errors.size(), 1);
        CHECK_EQ(result.errors[0].getMessage(), "Globals can't be exported; to export the type, write 'export class type Path'");
    }

    // The statement starts at `export`
    Allocator allocator;
    AstNameTable names(allocator);
    ParseResult result = parseSource(allocator, names, "export class type Path\nend");
    REQUIRE(result.errors.empty());
    REQUIRE_EQ(result.root->body.size, 1);
    CHECK_EQ(result.root->body.data[0]->location.begin, Position{0, 0});
}

TEST_CASE("parse_error_fixes_declare")
{
    ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, true};
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ParseOptions declarations;
    declarations.allowDeclarationSyntax = true;

    checkParseFix(
        "Replace 'declare export class X' with 'export class type X'",
        R"(
        declare export class X
            y: number
        end
    )",
        R"(
        export class type X
            y: number
        end
    )",
        declarations
    );
    checkParseFix(
        "Remove 'declare'",
        R"(
        export declare class type X
            y: number
        end
    )",
        R"(
        export class type X
            y: number
        end
    )",
        declarations
    );
    checkParseFix(
        "Remove 'declare'",
        R"(
        declare class type X
            y: number
        end
    )",
        R"(
        class type X
            y: number
        end
    )",
        declarations
    );
    checkParseFix(
        "Replace '=' with ':'",
        R"(
        declare extern type X with
            y = number
        end
    )",
        R"(
        declare extern type X with
            y: number
        end
    )",
        declarations
    );
    checkParseFix(
        "Replace 'const' with 'read'",
        R"(
        declare extern type X with
            const y: number
        end
    )",
        R"(
        declare extern type X with
            read y: number
        end
    )",
        declarations
    );
    checkParseFix(
        "Remove 'public'",
        R"(
        declare extern type X with
            public y: number
        end
    )",
        R"(
        declare extern type X with
            y: number
        end
    )",
        declarations
    );
    checkParseFix(
        "Remove 'export'",
        R"(
        export declare export extern type X with
        end
    )",
        R"(
        export declare extern type X with
        end
    )",
        declarations
    );
    checkParseFix(
        "Replace 'declare export' with 'export declare'",
        R"(
        declare export extern type X with
        end
    )",
        R"(
        export declare extern type X with
        end
    )",
        declarations
    );
}

TEST_CASE("trait_error_fixes")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag luwuTraits{FFlag::LuwuTraits, true};
    ScopedFastFlag declareStatements{FFlag::LuwuDeclareStatements, true};
    ParseOptions declarations;
    declarations.allowDeclarationSyntax = true;

    checkParseFix(
        "Remove '& own'",
        R"(
        trait T
        end
        class A implements T
            inherit(own & own) function f() end
        end
    )",
        R"(
        trait T
        end
        class A implements T
            inherit(own) function f() end
        end
    )"
    );
    checkParseFix(
        "Replace ',' with '&'",
        R"(
        trait T
            inherit(own, traits) function f() end
        end
    )",
        R"(
        trait T
            inherit(own & traits) function f() end
        end
    )"
    );
    checkParseFix(
        "Insert '&'",
        R"(
        trait T
            inherit(own traits) function f() end
        end
    )",
        R"(
        trait T
            inherit(own & traits) function f() end
        end
    )"
    );
    checkParseFix(
        "Replace 'inherit' with 'inherit(traits)'",
        R"(
        trait T
            inherit function f() end
        end
    )",
        R"(
        trait T
            inherit(traits) function f() end
        end
    )"
    );
    checkParseFix(
        "Replace 'static public' with 'public static'",
        R"(
        class A
            static public x: number = 1
        end
    )",
        R"(
        class A
            public static x: number = 1
        end
    )"
    );
    checkParseFix(
        "Replace 'extends' with 'needs'",
        R"(
        trait A
        end
        trait B extends A
        end
    )",
        R"(
        trait A
        end
        trait B needs A
        end
    )"
    );
    checkParseFix(
        "Replace 'needs' with 'implements'",
        R"(
        trait A
        end
        class B needs A
        end
    )",
        R"(
        trait A
        end
        class B implements A
        end
    )"
    );
    checkParseFix(
        "Replace 'private' with 'public'",
        R"(
        class A
            private function __add(self, b) return self end
        end
    )",
        R"(
        class A
            public function __add(self, b) return self end
        end
    )"
    );
    checkParseFix(
        "Remove 'const'",
        R"(
        class A
            const function f() end
        end
    )",
        R"(
        class A
            function f() end
        end
    )"
    );
    checkParseFix(
        "Replace 'traitonly' with 'own'",
        R"(
        trait A
            traitonly function f() end
        end
    )",
        R"(
        trait A
            own function f() end
        end
    )"
    );
    checkParseFix(
        "Replace 'override' with 'implement'",
        R"(
        trait A
            expect class to override function f()
        end
    )",
        R"(
        trait A
            expect class to implement function f()
        end
    )"
    );
    checkParseFix(
        "Replace 'inherit(own & traits)' with 'inherit(own)'",
        R"(
        class A
            inherit(own & traits) function f() end
        end
    )",
        R"(
        class A
            inherit(own) function f() end
        end
    )"
    );
    checkParseFix(
        "Insert 'expect'",
        R"(
        trait A
            trait to implement function f()
        end
    )",
        R"(
        trait A
            expect trait to implement function f()
        end
    )"
    );
    checkParseFix(
        "Replace 'scoped function f' with 'function A.f'",
        R"(
        trait A
            scoped function f(self) end
        end
        class B implements A
            scoped function f(self) end
        end
    )",
        R"(
        trait A
            scoped function f(self) end
        end
        class B implements A
            function A.f(self) end
        end
    )"
    );
    checkParseFix(
        "Remove 'final'",
        R"(
        trait A
            own final function f() end
        end
    )",
        R"(
        trait A
            own function f() end
        end
    )"
    );
    checkParseFix(
        "Remove 'scoped'",
        R"(
        trait A
            scoped const x: number = 1
        end
        class B implements A
            scoped A.x = 2
        end
    )",
        R"(
        trait A
            scoped const x: number = 1
        end
        class B implements A
            A.x = 2
        end
    )"
    );
    checkParseFix(
        "Remove 'scoped'",
        R"(
        trait A
            x: number = 1
        end
        class B implements A
            scoped function A.f(self) end
        end
    )",
        R"(
        trait A
            x: number = 1
        end
        class B implements A
            function A.f(self) end
        end
    )"
    );
    checkParseFix(
        "Insert 'expect'",
        R"(
        trait A
            x: number
        end
    )",
        R"(
        trait A
            expect x: number
        end
    )"
    );
    checkParseFix(
        "Replace 'self' with 'Self'",
        R"(
        trait A
            static function f(self) end
        end
    )",
        R"(
        trait A
            static function f(Self) end
        end
    )"
    );
    checkParseFix(
        "Remove 'self'",
        R"(
        trait A
            static function f(self) end
        end
    )",
        R"(
        trait A
            static function f() end
        end
    )"
    );
    checkParseFix(
        "Replace 'self' with 'Self'",
        R"(
        trait A
            inherit(own & classes) function f(self) end
        end
    )",
        R"(
        trait A
            inherit(own & classes) function f(Self) end
        end
    )"
    );
    checkParseFix(
        "Remove 'shared'",
        R"(
        trait A
            shared function f(Self) end
        end
    )",
        R"(
        trait A
            function f(Self) end
        end
    )"
    );
    checkParseFix(
        "Replace 'inherit(classes & objects)' with 'inherit(classes)'",
        R"(
        trait A
            inherit(classes & objects) function f(Self) end
        end
    )",
        R"(
        trait A
            inherit(classes) function f(Self) end
        end
    )"
    );
    checkParseFix(
        "Insert 'final'",
        R"(
        trait A
            function __implemented(cls) end
        end
    )",
        R"(
        trait A
            final function __implemented(cls) end
        end
    )"
    );
    checkParseFix(
        "Replace 'Self' with 'A'",
        R"(
        trait A
            x: number = 1
            static function f() return Self.x end
        end
    )",
        R"(
        trait A
            x: number = 1
            static function f() return A.x end
        end
    )"
    );
    checkParseFix(
        "Remove 'own'",
        R"(
        trait A
            scoped own x: number = 1
        end
    )",
        R"(
        trait A
            scoped x: number = 1
        end
    )"
    );
    checkParseFix(
        "Replace 'scoped x' with 'A.x'",
        R"(
        trait A
            scoped x: number = 1
        end
        class B implements A
            scoped x: number = 2
        end
    )",
        R"(
        trait A
            scoped x: number = 1
        end
        class B implements A
            A.x: number = 2
        end
    )"
    );
    checkParseFix(
        "Remove 'declare'",
        R"(
        declare export trait type X
            y: number
        end
    )",
        R"(
        export trait type X
            y: number
        end
    )",
        declarations
    );
}

TEST_CASE_FIXTURE(Fixture, "declared_types_are_written_out_and_never_shadowed")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuDeclareStatements, true}, {FFlag::LuwuClasses, true}};

    auto onlyError = [](const char* source, const std::string& message)
    {
        INFO(std::string(source));
        std::vector<std::string> errors = sourceParseErrors(source);
        REQUIRE_EQ(errors.size(), 1);
        CHECK_EQ(errors[0], message);
    };

    onlyError(
        "declare class type Path\nend",
        "Write 'class type Path' for the type alone, or 'declare class Path' for the class and its type: 'declare' declares a value"
    );

    // With `export`, removing `declare` gives `export class type Path`. The error is on `declare`, and the statement is
    // still the exported type.
    Allocator allocator;
    AstNameTable names(allocator);
    ParseResult exported = parseSource(allocator, names, "export declare class type Path\n    raw: string\nend\nprint(1)");
    REQUIRE_EQ(exported.errors.size(), 1);
    CHECK_EQ(exported.errors[0].getMessage(), "Remove 'declare' to export the type alone: write 'export class type Path'");
    CHECK_EQ(exported.errors[0].getLocation(), Location{{0, 7}, {0, 14}});
    REQUIRE_EQ(exported.root->body.size, 2);
    AstStatDeclareClass* exportedType = exported.root->body.data[0]->as<AstStatDeclareClass>();
    REQUIRE(exportedType);
    CHECK(exportedType->shape->exported);
    CHECK_EQ(exportedType->shape->name->name, "Path");
    CHECK_EQ(exportedType->shape->members.size, 1);
    onlyError("class type A\n    c\nend", "Declared class field 'c' needs a type: 'name: T', or 'name = T' if it has a default");

    const std::string declaredOnLine1 = "Type 'A' is declared on line 1, and a declared type can't be shadowed";
    onlyError("declare extern type A\nend\nclass type A\nend", declaredOnLine1);
    onlyError("declare extern type A\nend\nlocal function f()\n    type A = number\nend", declaredOnLine1);
    onlyError("class type A\nend\nclass A\nend", declaredOnLine1);
    onlyError("declare extern type A\nend\ntype function A()\n    return types.number\nend", declaredOnLine1);
    onlyError("type A = number\ndeclare extern type A\nend", "Type 'A' is already defined on line 1, and a declared type can't shadow it");

    // Different names, and two aliases, are fine
    CHECK(sourceParseErrors("declare extern type A\nend\ntype B = A\ndo\n    type B = number\nend").empty());
}

TEST_CASE_FIXTURE(Fixture, "value_declarations_may_leave_types_out")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuDeclareStatements, true}, {FFlag::LuwuClasses, true}};

    Allocator allocator;
    AstNameTable names(allocator);
    ParseResult result = parseSource(allocator, names, R"(
declare bundled
declare function helper(a, b: number, ...)
declare typed: number
)");

    REQUIRE(result.errors.empty());
    REQUIRE_EQ(result.root->body.size, 3);

    AstStatDeclareGlobal* bundled = result.root->body.data[0]->as<AstStatDeclareGlobal>();
    REQUIRE(bundled);
    CHECK_FALSE(bundled->type);
    // Ends at its name, so the next line is its own statement
    CHECK_EQ(bundled->location.end, Position{1, 15});

    // An untyped parameter is `any`, an untyped `...` is `...any`
    AstStatDeclareFunction* helper = result.root->body.data[1]->as<AstStatDeclareFunction>();
    REQUIRE(helper);
    REQUIRE_EQ(helper->params.types.size, 2);
    AstTypeReference* a = helper->params.types.data[0]->as<AstTypeReference>();
    REQUIRE(a);
    CHECK_EQ(std::string(a->name.value), "any");
    REQUIRE(helper->params.tailType);
    CHECK(helper->params.tailType->is<AstTypePackVariadic>());

    // Type declarations still write their types
    std::vector<std::string> errors = sourceParseErrors("declare extern type A\n    function f(self, x)\nend");
    REQUIRE_FALSE(errors.empty());
    errors = sourceParseErrors("class type A\n    function f(self, x)\nend");
    REQUIRE_EQ(errors.size(), 1);
    CHECK_EQ(errors[0], "All declaration parameters must be annotated");
}

TEST_CASE_FIXTURE(Fixture, "class_and_trait_keywords_in_an_extern_type")
{
    ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, true};

    auto onlyError = [](const char* source, const std::string& message)
    {
        INFO(std::string(source));
        std::vector<std::string> errors = sourceParseErrors(source);
        REQUIRE_EQ(errors.size(), 1);
        CHECK_EQ(errors[0], message);
    };

    const std::string accessSpecifier = "': every member of an extern type is public. For a class's type, use 'class type'";
    onlyError("declare extern type Cat\n    public function meow(self)\nend", "Remove 'public" + accessSpecifier);
    onlyError("declare extern type Cat\n    private name: string\nend", "Remove 'private" + accessSpecifier);
    onlyError("declare extern type Cat\n    const name: string\nend", "Write 'read' to make a property read-only: extern types have no 'const'");
    onlyError("declare extern type Cat\n    expect function meow(self)\nend", "'expect' belongs in a trait, not an extern type");
    onlyError("declare extern type Cat\n    age = number\nend", "Write 'name: T' here: extern type properties have no defaults");

    // Names that happen to be those keywords are still properties
    CHECK(sourceParseErrors("declare extern type Cat\n    public: number\n    const: string\nend").empty());
}

TEST_CASE_FIXTURE(Fixture, "declarations_have_no_value")
{
    ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, true};

    const std::string message = "Assign to 'cat' on a new line: 'declare' can't give a global its value";
    for (const char* source : {"declare cat = 2\nprint(cat)", "declare cat: number = 2\nprint(cat)"})
    {
        INFO(std::string(source));
        Allocator allocator;
        AstNameTable names(allocator);
        ParseResult result = parseSource(allocator, names, source);

        // One error, and both the declaration and the next statement are intact
        REQUIRE_EQ(result.errors.size(), 1);
        CHECK_EQ(result.errors[0].getMessage(), message);
        REQUIRE_EQ(result.root->body.size, 2);
        CHECK(result.root->body.data[0]->is<AstStatDeclareGlobal>());
    }
}

TEST_CASE_FIXTURE(Fixture, "lint_attributes_take_bare_lint_names")
{
    ScopedFastFlag cstAttr{FFlag::LuauCstAttr, true};

    AstStatBlock* stat = parse(R"(
@[nolint(LocalUnused, "LoopConcat")]
local function f() end
@[nolint]
local function g() end
@[lint(LocalUnused)]
local function h() end
)");
    REQUIRE(stat != nullptr);
    REQUIRE(3 == stat->body.size);

    AstStatLocalFunction* f = stat->body.data[0]->as<AstStatLocalFunction>();
    REQUIRE(f);
    REQUIRE(1 == f->func->attributes.size);
    CHECK(f->func->attributes.data[0]->type == AstAttr::Type::Nolint);
    CHECK(2 == f->func->attributes.data[0]->args.size);

    AstStatLocalFunction* h = stat->body.data[2]->as<AstStatLocalFunction>();
    REQUIRE(h);
    REQUIRE(1 == h->func->attributes.size);
    CHECK(h->func->attributes.data[0]->type == AstAttr::Type::Lint);
}

TEST_CASE_FIXTURE(Fixture, "lint_attributes_reject_other_arguments")
{
    ScopedFastFlag cstAttr{FFlag::LuauCstAttr, true};

    ParseResult result = tryParse(R"(
@[nolint(1)]
local function f() end
@[lint]
local function g() end
)");

    REQUIRE(2 == result.errors.size());
    CHECK_EQ("Lint attributes take lint names, like '@[nolint(LocalUnused)]'", result.errors[0].getMessage());
    CHECK_EQ("@lint needs the lints to turn on, like '@[lint(LocalUnused)]'", result.errors[1].getMessage());
}

TEST_CASE_FIXTURE(Fixture, "nodiscard_takes_an_optional_reason")
{
    ScopedFastFlag cstAttr{FFlag::LuauCstAttr, true};

    ParseResult result = tryParse(R"(
@nodiscard
local function a() end
@[nodiscard("use the copy")]
local function b() end
@[nodiscard(1)]
local function c() end
)");

    REQUIRE(1 == result.errors.size());
    CHECK_EQ("@nodiscard takes at most one string, the reason: '@[nodiscard(\"use the returned copy\")]'", result.errors[0].getMessage());
}

TEST_CASE_FIXTURE(Fixture, "luau_modules_write_attributes_outside_functions_as_comments")
{
    ScopedFastFlag attributesEverywhere{FFlag::LuwuAttributesEverywhere, true};

    ParseOptions options;
    options.language = Language::Luau;

    ParseResult result = tryParse(
        R"(
type Fs = {
    @[deprecated { use = "readfile" }]
    read: (string) -> string,
}

@deprecated
local x = 1

@native
local function f() end
)",
        options
    );

    // `@native` on a function stays valid Luau: upstream parses attributes on functions
    REQUIRE_EQ(result.errors.size(), 2);
    CHECK_EQ(
        result.errors[0].getMessage(),
        "Attributes on a table type field are Luwu-only; in a Luau file, write it as the comment '--@[deprecated ...]' on the line above"
    );
    CHECK_EQ(result.errors[0].getLocation().begin, Position(2, 6));
    CHECK_EQ(
        result.errors[1].getMessage(),
        "Attributes on a local variable are Luwu-only; in a Luau file, write it as the comment '--@[deprecated]' on the line above"
    );
}

TEST_CASE("parse_error_fixes_allow_attributes")
{
    ScopedFastFlag luwuAttributesEverywhere{FFlag::LuwuAttributesEverywhere, true};
    ParseOptions luau;
    luau.language = Language::Luau;

    checkParseFix("Replace '@[deprecated]' with '--@[deprecated]'", "@[deprecated] local x = 1", "--@[deprecated]\nlocal x = 1", luau);
    checkParseFix(
        "Replace '@[deprecated { use = \"y\" }]' with '--@[deprecated { use = \"y\" }]'",
        R"(
        type T = {
            @[deprecated { use = "y" }] x: number,
        }
    )",
        R"(
        type T = {
            --@[deprecated { use = "y" }]
            x: number,
        }
    )",
        luau
    );

    // No fix is offered for arguments on several lines, because `--` only comments out the first one.
    const std::string severalLines = "type T = {\n@[deprecated {\nuse = \"y\",\n}]\nx: number }";
    Allocator allocator;
    AstNameTable names(allocator);
    ParseResult result = Parser::parse(severalLines.c_str(), severalLines.size(), names, allocator, luau);
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK(result.errors[0].getFixes().empty());
}

TEST_CASE_FIXTURE(Fixture, "comment_attributes_mean_the_same_as_written_ones")
{
    ScopedFastFlag attributesEverywhere{FFlag::LuwuAttributesEverywhere, true};

    ParseOptions options;
    options.language = Language::Luau;
    options.analysisErrors = true;

    ParseResult result = tryParse(
        R"(
type Fs = {
    --- reads a file
    --@[deprecated { use = "readfile" }]
    read: (string) -> string,
    readfile: (string) -> string,
}

--@[deprecated] text after the attribute is free
local x = 1

--@[deprecated]
y = 2
)",
        options
    );

    REQUIRE_EQ(result.errors.size(), 0);
    REQUIRE_EQ(result.root->body.size, 3);

    const AstStatTypeAlias* alias = result.root->body.data[0]->as<AstStatTypeAlias>();
    REQUIRE(alias);
    const AstTypeTable* table = alias->type->as<AstTypeTable>();
    REQUIRE(table);
    REQUIRE_EQ(table->props.size, 2);
    REQUIRE_EQ(table->props.data[0].attributes.size, 1);
    const AstAttr* read = table->props.data[0].attributes.data[0];
    CHECK(read->type == AstAttr::Type::Deprecated);
    CHECK(read->comment);
    CHECK(read->deprecatedInfo().use == "readfile");
    // The location is the attribute's name in the comment
    CHECK_EQ(read->location.begin, Position(3, 8));
    CHECK_EQ(table->props.data[1].attributes.size, 0);

    const AstStatLocal* local = result.root->body.data[1]->as<AstStatLocal>();
    REQUIRE(local);
    REQUIRE_EQ(local->attributes.size, 1);
    CHECK(local->attributes.data[0]->type == AstAttr::Type::Deprecated);
    // The statement starts at its keyword, not at the comment above it
    CHECK_EQ(local->location.begin, Position(9, 0));

    const AstStatAssign* assign = result.root->body.data[2]->as<AstStatAssign>();
    REQUIRE(assign);
    REQUIRE_EQ(assign->attributes.size, 1);
    CHECK(assign->attributes.data[0]->type == AstAttr::Type::Deprecated);
}

TEST_CASE_FIXTURE(Fixture, "comment_attributes_are_checked_like_written_ones")
{
    ScopedFastFlag attributesEverywhere{FFlag::LuwuAttributesEverywhere, true};

    const char* source = R"(
--@[deprecate]
local x = 1

--@[deprecated]
print(x)

--@[deprecated(1, 2)]
local function f() end

--@[deprecated]
@deprecated
function g() end
)";

    ParseOptions analysis;
    analysis.analysisErrors = true;
    ParseResult result = tryParse(source, analysis);

    REQUIRE_EQ(result.errors.size(), 3);
    CHECK_EQ(result.errors[0].getMessage(), "Attribute '@deprecated' cannot be applied to this statement");
    CHECK_EQ(result.errors[0].getLocation().begin, Position(4, 4));
    CHECK_EQ(result.errors[1].getMessage(), "@deprecated can be parametrized only by 1 argument");
    CHECK_EQ(result.errors[2].getMessage(), "Cannot duplicate attribute '@deprecated'");

    // A compiler reports none of them: the source is valid Luau
    ParseOptions compiler;
    compiler.language = Language::Luau;
    result = tryParse(source, compiler);
    CHECK_EQ(result.errors.size(), 0);

    // Only `--@[` starts an attribute
    result = tryParse(R"(
--@ the next local
-- @[deprecated]
--- @[deprecated]
local y = 1
)");
    CHECK_EQ(result.errors.size(), 0);
    REQUIRE_EQ(result.root->body.size, 1);
    CHECK_EQ(result.root->body.data[0]->as<AstStatLocal>()->attributes.size, 0);
}

TEST_CASE_FIXTURE(Fixture, "lint_comments_are_left_to_the_linter")
{
    ScopedFastFlag attributesEverywhere{FFlag::LuwuAttributesEverywhere, true};

    ParseOptions analysis;
    analysis.analysisErrors = true;

    // The linter applies them to the next statement, whatever it is
    ParseResult result = tryParse(
        R"(
--@[nolint(LocalUnused)]
if true then
end

--@[lint(ConstLocal)]
local x = 1
)",
        analysis
    );

    CHECK_EQ(result.errors.size(), 0);
    REQUIRE_EQ(result.root->body.size, 2);
    CHECK_EQ(result.root->body.data[1]->as<AstStatLocal>()->attributes.size, 0);
}

TEST_CASE_FIXTURE(Fixture, "commented_out_attributes_stay_off")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuAttributesEverywhere, true},
        {FFlag::LuwuNoinlineAttribute, true},
        {FFlag::DebugLuwuEncourageInline, true},
    };

    const char* source = R"(
--@[native]
local function f() end

--@[noinline]
local function g() end

--@[inline("hot")]
local function h() end

--@[native]
local x = 1

--@[some notes about y]
local y = 1

--@[deprecated, native]
local z = 1

--@[checked]
local function k() end
)";
    auto attributeCounts = [](const ParseResult& result)
    {
        std::vector<size_t> counts;
        for (AstStat* stat : result.root->body)
        {
            if (AstStatLocalFunction* function = stat->as<AstStatLocalFunction>())
                counts.push_back(function->func->attributes.size);
            else if (AstStatLocal* local = stat->as<AstStatLocal>())
                counts.push_back(local->attributes.size);
        }
        return counts;
    };

    ParseOptions analysis;
    analysis.analysisErrors = true;
    ParseResult result = tryParse(source, analysis);
    CHECK_EQ(result.errors.size(), 0);
    CHECK(attributeCounts(result) == std::vector<size_t>{0, 0, 0, 0, 0, 1, 1});

    // the compiler reads no comment at all
    result = tryParse(source);
    CHECK_EQ(result.errors.size(), 0);
    CHECK(attributeCounts(result) == std::vector<size_t>{0, 0, 0, 0, 0, 0, 0});
}

TEST_CASE_FIXTURE(Fixture, "comment_attributes_are_comments_without_the_flag")
{
    ScopedFastFlag attributesEverywhere{FFlag::LuwuAttributesEverywhere, false};

    ParseResult result = tryParse(R"(
--@[deprecated]
local x = 1
)");

    CHECK_EQ(result.errors.size(), 0);
}

TEST_CASE_FIXTURE(Fixture, "comment_attributes_typewriting")
{
    ScopedFastFlag attributesEverywhere{FFlag::LuwuAttributesEverywhere, true};
    configResolver.defaultConfig.language = Language::Luau;

    // The `--` is already typed: typing a lone `-` above code cascades without attributes too
    checkTypewriting(
        *this,
        "type Fs = {\n    --",
        "@[deprecated { use = \"readfile\" }]",
        "\n    read: (string) -> string,\n    readfile: (string) -> string,\n}\n"
    );
    checkTypewriting(*this, "--", "@[deprecated]", "\ntype Old = number\n");
}

// Luwu Tags (rfcs/tags.md)
TEST_CASE_FIXTURE(Fixture, "typing_a_declared_tag_reports_nothing")
{
    ScopedFastFlag _[4]{
        {FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuTags, true}, {FFlag::LuwuDeclareStatements, true}
    };
    ScopedFastFlag nestedDeclarations{FFlag::DebugLuwuNestedDeclarations, true};

    checkTypewriting(*this, "", "declare trait Memory\n    tag Ptr(to: unknown)\nend", "\nreturn 1\n");
}

// Luwu Tags (rfcs/tags.md)
TEST_CASE_FIXTURE(Fixture, "tag_declarations_parse")
{
    ScopedFastFlag _[4]{
        {FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuTags, true}, {FFlag::LuauExportValueSyntax, true}
    };

    AstStatBlock* block = parse(R"(
        tag Continue
        tag Wins(count: number)
        tag Cats, Dogs
        export tag Shared
        tag Meters(value: number) with
            function __add(self, other: Meters): Meters
                return Meters(self.value + other.value)
            end
        end
    )");

    REQUIRE_EQ(block->body.size, 7);

    AstStatClass* cont = block->body.data[0]->as<AstStatClass>();
    REQUIRE(cont);
    CHECK(cont->tagKind == AstTagKind::Bodyless);
    CHECK(!cont->primaryConstructor);

    AstStatClass* wins = block->body.data[1]->as<AstStatClass>();
    REQUIRE(wins);
    CHECK(wins->tagKind == AstTagKind::OneValue);
    REQUIRE(wins->primaryConstructor);
    CHECK_EQ(wins->primaryConstructor->args.size, 1);

    AstStatClass* dogs = block->body.data[3]->as<AstStatClass>();
    REQUIRE(dogs);
    CHECK_EQ(std::string(dogs->name->name.value), "Dogs");
    CHECK(dogs->tagStatement.continuesList);

    AstStatClass* shared = block->body.data[4]->as<AstStatClass>();
    REQUIRE(shared);
    CHECK(shared->exported);

    // the body is a trait before its tag
    AstStatClass* body = block->body.data[5]->as<AstStatClass>();
    REQUIRE(body);
    CHECK(body->tagStatement.isBody);
    CHECK_EQ(body->members.size, 1);

    AstStatClass* meters = block->body.data[6]->as<AstStatClass>();
    REQUIRE(meters);
    CHECK(meters->tagKind == AstTagKind::OneValue);
    CHECK(meters->tagStatement.body == body);

    // A tag can be declared in a function or block. Its name is a const local there.
    ParseResult local = tryParse("local function f()\n    tag Ready, Done\n    return Ready, Done\nend");
    CHECK(local.errors.empty());
    CHECK(tryParse("local function f()\n    tag Ready\n    Ready = 1\nend").errors.at(0).getMessage().find("'Ready' is final and can't be reassigned") == 0);
    {
        ScopedFastFlag inFunctions{FFlag::DebugLuwuClassesInFunctions, true};
        ParseResult withBody = tryParse("local function f()\n    tag Wins(count: number) with end\n    return Wins\nend");
        CHECK(withBody.errors.empty());
    }

    // `tag` is only a keyword where a declaration starts
    CHECK(tryParse("local tag = 1\ntag = tag + 1\nprint(tag)").errors.empty());
}

// Luwu Tags (rfcs/tags.md): `tags` is a placement word, which `shared` includes
TEST_CASE_FIXTURE(Fixture, "inherit_tags_word")
{
    ScopedFastFlag _[3]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuTags, true}};

    AstStatBlock* block = parse(R"(
        trait Moody
            inherit(objects & tags) function a(self) end
            inherit(own & classes & objects & tags) function b(self) end
            shared function c(self) end
            function d(self) end
        end
    )");
    REQUIRE(block);
    AstStatClass* moody = block->body.data[0]->as<AstStatClass>();
    REQUIRE(moody);
    REQUIRE(moody->members.size == 4);

    const Placement expected[] = {PlacementWord::Objects | PlacementWord::Tags, kSharedPlacement, kSharedPlacement, kSharedPlacement};
    for (size_t i = 0; i < moody->members.size; ++i)
    {
        const AstClassMethod* method = moody->members.data[i].get_if<AstClassMethod>();
        REQUIRE(method);
        CHECK(method->placement == expected[i]);
    }

    matchParseError("trait T inherit(own & bogus) x = 1 end", "Expected 'own', 'classes', 'objects', 'traits' or 'tags' in 'inherit(...)', got 'bogus'");
    matchParseError(
        "tag Meters(value: number) with\n    inherit(Animal)\nend",
        "Did you mean 'Meters implements Animal'? The 'inherit' modifier is mostly for traits and enums and accepts one or more placement words "
        "'own', 'classes', 'objects', 'traits' or 'tags' separated by '&'"
    );

    // a tag's metamethod is passed the tag first, as an object's is
    matchParseError("trait T inherit(tags) function __lt(a, b) end end", "'__lt' takes the object first: name its first parameter 'self'");
}

TEST_CASE_FIXTURE(Fixture, "tag_declaration_errors")
{
    ScopedFastFlag _[3]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuTags, true}};

    auto onlyError = [&](const char* code) -> std::string
    {
        ParseResult result = tryParse(code);
        REQUIRE_MESSAGE(result.errors.size() == 1, code);
        return result.errors[0].getMessage();
    };

    CHECK(onlyError("tag Point(x: number, y: number) with end").find("A tag holds at most one field") == 0);
    CHECK(onlyError("tag Weird(x: number) with\n    function __eq(self, other) return true end\nend").find("'__eq'") != std::string::npos);
    CHECK(tryParse("tag Wins implements Thing, Other").errors.empty());
    CHECK(onlyError("tag Wins implements Thing(1)").find("Tags can't pass trait arguments") == 0);
    CHECK(tryParse("do\n    tag Wins implements Thing\nend").errors.empty());
    CHECK(onlyError("tag Cats, Dogs(n: number)").find("Declare 'tag Dogs(...)' on a separate line") == 0);
    CHECK(onlyError("tag Cats(n: number), Dogs, Birds(n: number)").find("Declare 'tag Cats(...)' on a separate line") == 0);
    CHECK(onlyError("tag Point(x: number, y: number)").find("A tag holds at most one field") == 0);
    CHECK(onlyError("tag Ping()").find("Write 'tag Ping' without parentheses") == 0);
    CHECK(onlyError("tag Pin private (digits: number)").find("Write 'tag Pin private (...) with ... end'") == 0);
    CHECK(onlyError("tag Pin private (digits: number) end").find("Write 'tag Pin private (...) with ... end'") == 0);
    CHECK(onlyError("tag Ping() with function f(self) end end").find("Write 'tag Ping' without parentheses") == 0);

    // Luwu Tags (rfcs/tags.md): a tag constructs through the `__wrap` of its body. It has no `self`.
    CHECK(onlyError("tag Celsius(value: number) with\n    function __init(self, d) end\nend").find("tags can't define '__init'") != std::string::npos);
    CHECK(onlyError("tag Celsius(value: number) with\n    function __wrap(self, d) return d end\nend").find("'__wrap' can't take 'self'") == 0);
    CHECK(onlyError("class Celsius\n    value: number\n    function __wrap(d) return d end\nend").find("Only tags can define '__wrap'") == 0);
    CHECK(tryParse("tag Celsius(value: number) with\n    function __wrap(d) return d end\nend").errors.empty());

    // Static members aren't fields
    CHECK(tryParse("tag Meters(value: number) with\n    static unit = \"m\"\nend").errors.empty());
}

// Luwu Tags (rfcs/tags.md): `tag class` isn't a declaration. Its header and members still parse as a tag's.
TEST_CASE_FIXTURE(Fixture, "tag_class_recovers_as_a_tag")
{
    ScopedFastFlag _[4]{
        {FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuTags, true}, {FFlag::DebugLuwuNestedDeclarations, true}
    };

    auto parseTagClass = [&](const std::string& code, size_t statements) -> AstStatBlock*
    {
        ParseResult result = tryParse(code);
        REQUIRE_MESSAGE(result.errors.size() == 1, code);
        CHECK(result.errors[0].getMessage().find("Remove 'class'") == 0);
        CHECK(result.errors[0].getMessage().find(" with ... end'") != std::string::npos);
        REQUIRE(result.root);
        CHECK_MESSAGE(result.root->body.size == statements, code);
        return result.root;
    };

    parseTagClass("tag class Wins(count: number) end\nlocal x = 1", 2);
    parseTagClass("tag class Wins(count: number)\nend\nlocal x = 1", 2);
    parseTagClass("tag class Ping end\nlocal x = 1", 2);
    parseTagClass("tag class Pin private (private digits: string)\n    function show(self) return 1 end\nend\nlocal x = 1", 3);
    parseTagClass("tag class Celsius\n    value: number\n    function __wrap(d) return d end\nend\nlocal x = 1", 3);
    parseTagClass("tag class Wins(count: number) with\n    function f(self) end\nend\nlocal x = 1", 3);

    // a body is a second error in a block
    ParseResult inBlock = tryParse("do\n    tag class Wins(count: number)\n        function f(self) end\n    end\nend\nlocal x = 1");
    CHECK_EQ(inBlock.errors.size(), 2);
    CHECK_EQ(inBlock.root->body.size, 2);

    // the `end` and the other declarations stay in the enclosing body
    AstStatBlock* nested = parseTagClass("enum E\n    tag class Start(date: number) end\n    tag B\nend\nlocal x = 1", 2);
    CHECK_EQ(nested->body.data[0]->as<AstStatClass>()->nestedDeclarations.size, 2);
    AstStatBlock* unfinished = parseTagClass("enum E\n    tag class Start(date: number)\nend\nlocal x = 1", 2);
    CHECK_EQ(unfinished->body.data[0]->as<AstStatClass>()->nestedDeclarations.size, 1);
    parseTagClass("do\n    tag class Start(date: number)\nend\nlocal x = 1", 2);

    // each step of writing a finished header has the one error, and the code after it parses
    std::string header = "tag class Wins(count: number)";
    for (size_t length = std::string("tag class W").size(); length <= header.size(); length++)
    {
        ParseResult result = tryParse(header.substr(0, length) + "\nlocal x = 1\n");
        bool complete = length < std::string("tag class Wins(").size() || length == header.size();
        if (complete)
            CHECK_MESSAGE(result.errors.size() == 1, header.substr(0, length));
        CHECK_MESSAGE(result.root->body.size == 2, header.substr(0, length));
    }

    checkParseFix("Replace 'class A(x: number) end' with 'A(x: number)'", "tag class A(x: number) end", "tag A(x: number)");
}

TEST_CASE_FIXTURE(Fixture, "typing_a_tag_with_a_body")
{
    ScopedFastFlag _[3]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuTags, true}};

    checkTypewriting(*this, "", "tag Meters(value: number) with\n    function add(self, other) return 1 end\nend", "\nreturn 1\n");
}

TEST_CASE("tag_error_fixes")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag luwuTraits{FFlag::LuwuTraits, true};
    ScopedFastFlag luwuTags{FFlag::DebugLuwuTags, true};

    checkParseFix("Remove 'end'", "tag A end", "tag A");
    checkParseFix("Remove '()'", "tag A()", "tag A");
    checkParseFix(
        "Insert 'with'",
        R"(
        tag A(x: number)
            function f(self) end
        end
    )",
        R"(
        tag A(x: number) with
            function f(self) end
        end
    )"
    );
    checkParseFix(
        "Insert 'with'",
        R"(
        tag A(private x: number)
        end
    )",
        R"(
        tag A(private x: number) with
        end
    )"
    );
    checkParseFix(
        "Remove 'end'",
        R"(
        tag A(const x: number)
        end
    )",
        R"(
        tag A(const x: number)
    )"
    );
    checkParseFix(
        "Insert 'with'",
        R"(
        tag A
            function f(self) end
        end
    )",
        R"(
        tag A with
            function f(self) end
        end
    )"
    );
    checkParseFix(
        "Replace 'class A(x: number)' with 'A(x: number) with'",
        R"(
        tag class A(x: number)
            function f(self) end
        end
    )",
        R"(
        tag A(x: number) with
            function f(self) end
        end
    )"
    );
    checkParseFix(
        "Remove 'class'",
        R"(
        tag class A(x: number) with
        end
    )",
        R"(
        tag A(x: number) with
        end
    )"
    );
}

TEST_CASE_FIXTURE(Fixture, "bodyless_tags_implement_traits")
{
    ScopedFastFlag _[4]{
        {FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuTags, true}, {FFlag::DebugLuwuNestedDeclarations, true}
    };

    // `variant` or `associated` covers a whole comma list, which is reported once when it has neither
    matchParseError(
        "enum E\n    associated trait A end\n    tag B, C\nend",
        "Write 'variant' or 'associated' before tag 'B': enum 'E' writes 'associated' on a declaration, so every class, trait, enum and "
        "tag in it says which it is"
    );

    AstStatBlock* block = parse(R"(
        trait Named end
        tag Idle implements Named
        enum Status
            tag Working
            tag Paused implements Named
            function f(self) end
        end
        tag Cats, Dogs, Birds implements Named, Status.Unknown
        enum Sound
            tag Meow, Woof implements Named
        end
    )");

    REQUIRE_EQ(block->body.size, 7);

    // the traits after the last name are every tag's, and only that tag says where they're written
    for (size_t i = 3; i < 6; i++)
    {
        AstStatClass* listed = block->body.data[i]->as<AstStatClass>();
        REQUIRE(listed);
        REQUIRE_EQ(listed->implements.size, 2);
        CHECK_EQ(listed->implements.data[0].trait->as<AstExprGlobal>()->name, "Named");
        CHECK_EQ(listed->implements.data[1].trait->as<AstExprIndexName>()->index, "Unknown");
        CHECK_EQ(listed->implementsLocation.has_value(), i == 5);
    }

    AstStatClass* sound = block->body.data[6]->as<AstStatClass>();
    REQUIRE(sound);
    for (const AstClassNestedDeclaration& nested : sound->nestedDeclarations)
    {
        REQUIRE_EQ(nested.classDecl->implements.size, 2);
        CHECK(nested.classDecl->implements.data[0].isVariantOf);
    }
    AstStatClass* idle = block->body.data[1]->as<AstStatClass>();
    REQUIRE(idle);
    CHECK(idle->tagKind == AstTagKind::Bodyless);
    CHECK_EQ(idle->implements.size, 1);

    // a variant's enum comes first in its list
    AstStatClass* status = block->body.data[2]->as<AstStatClass>();
    REQUIRE(status);
    REQUIRE_EQ(status->nestedDeclarations.size, 2);
    CHECK(status->nestedDeclarations.data[0].classDecl->variantOf == status);
    CHECK_EQ(status->nestedDeclarations.data[0].classDecl->implements.size, 1);
    CHECK_EQ(status->nestedDeclarations.data[1].classDecl->implements.size, 2);
    CHECK_EQ(status->members.size, 1);
}

TEST_CASE_FIXTURE(Fixture, "tag_stray_end_recovery")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::DebugLuwuTags, true}};

    ParseResult sameLine = tryParse("tag Name end");
    REQUIRE_EQ(sameLine.errors.size(), 1);
    CHECK_EQ(sameLine.errors[0].getMessage(), "Remove this 'end': tag 'Name' has no body to end");
    CHECK_EQ(sameLine.errors[0].getLocation(), Location({0, 9}, {0, 12}));

    // The functions were meant to be its methods
    ParseResult functions = tryParse(R"(tag Name
    function foo(self) end
end)");
    REQUIRE_EQ(functions.errors.size(), 1);
    CHECK_EQ(functions.errors[0].getMessage(), "Write 'with' here to give tag 'Name' a body for its functions");
    CHECK_EQ(functions.errors[0].getLocation(), Location({0, 8}, {0, 8}));

    // An `end` that isn't after a bodyless tag keeps the usual error
    ParseResult other = tryParse("tag Name\nlocal x = 1\nend");
    REQUIRE_EQ(other.errors.size(), 1);
    CHECK(other.errors[0].getMessage().find("Expected <eof>") == 0);
}

TEST_CASE_FIXTURE(Fixture, "tag_shorthand_parses")
{
    ScopedFastFlag _[7]{
        {FFlag::LuwuDefaultArguments, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuTags, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuauExportValueSyntax, true},
    };

    AstStatBlock* block = parse(R"(
        trait Named end
        tag Wins(count: number)
        export tag Losses(count: number)
        tag Box<T>(value: T) implements Named
        function after() end
        enum Status
            variant tag Start(date: number)
            variant tag Idle
            associated tag Note(text: string)
            function f(self) end
        end
        local function f()
            tag Step(n: number = -1)
            do tag Inner(n: number) end
            return Step
        end
    )");

    REQUIRE_EQ(block->body.size, 7);
    for (size_t i = 1; i < 4; i++)
    {
        AstStatClass* tag = block->body.data[i]->as<AstStatClass>();
        REQUIRE(tag);
        CHECK(tag->tagKind == AstTagKind::OneValue);
        CHECK(!tag->tagStatement.isLocal);
        CHECK(tag->hasEnd);
        REQUIRE(tag->primaryConstructor);
        CHECK(tag->primaryConstructor->argsQualifiers.data[0].isConst);
    }
    CHECK(block->body.data[2]->as<AstStatClass>()->exported);
    CHECK_EQ(block->body.data[1]->location, Location({2, 8}, {2, 31}));
    CHECK(block->body.data[4]->is<AstStatFunction>());

    AstStatClass* status = block->body.data[5]->as<AstStatClass>();
    REQUIRE(status);
    REQUIRE_EQ(status->nestedDeclarations.size, 3);
    CHECK(status->nestedDeclarations.data[0].classDecl->variantOf == status);
    CHECK(status->nestedDeclarations.data[2].classDecl->variantOf == nullptr);
    CHECK_EQ(status->members.size, 1);

    AstStatLocalFunction* function = block->body.data[6]->as<AstStatLocalFunction>();
    REQUIRE(function);
    AstStatClass* step = function->func->body->body.data[0]->as<AstStatClass>();
    REQUIRE(step);
    CHECK(step->tagStatement.isLocal);

    // code after it is the enclosing body's, however it's laid out
    for (const char* source : {
             "tag Wins(count: number)\n    function f() end\n",
             "tag Wins(count: number)\n    function f()\n        g()\nend\n",
             "enum E\n    tag A(x: number)\n        function f(self) end\nend\n",
             "enum E\n    tag A(x: number)\n        function f(self) end\n    end\nlocal x = 1\n",
             "enum E\ntag A(x: number)\n    function f(self) end\nend\n",
             "enum E\n    tag A(x: number) end\nlocal x = 1\n",
             "enum E tag A(x: number) end\n",
             "do\n    tag A(x: number) end\nlocal x = 1\n",
             "do\ndo\ntag A(x: number) end\nend\n",
             "f(function()\n    tag A(x: number) end)\n",
         })
    {
        CHECK_MESSAGE(tryParse(source).errors.empty(), source);
    }
}

// Luwu Tags (rfcs/tags.md): a body or an `end` written after the shorthand is reported once, and the file around it parses
TEST_CASE_FIXTURE(Fixture, "tag_shorthand_with_a_body_recovers")
{
    ScopedFastFlag _[4]{
        {FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuTags, true}, {FFlag::DebugLuwuNestedDeclarations, true}
    };

    const std::string body = "Write 'with' here to give the tag a body: 'tag Wins(...)' ends at its ')'";
    const std::string extraEnd = "Remove this 'end': 'tag Wins(...)' has no body and ends at its ')'";

    auto parseWithError = [&](const std::string& code, const std::string& message, size_t statements) -> AstStatBlock*
    {
        ParseResult result = tryParse(code);
        REQUIRE_MESSAGE(result.errors.size() == 1, code);
        CHECK_EQ(result.errors[0].getMessage(), message);
        REQUIRE(result.root);
        CHECK_EQ(result.root->body.size, statements);
        return result.root;
    };

    AstStatBlock* top = parseWithError(
        "tag Wins(count: number)\n    function a(self)\n        if a then return 1 end\n    end\n    static function b() return 1 end\nend\nlocal x = 1",
        body,
        3
    );
    AstStatClass* wins = top->body.data[1]->as<AstStatClass>();
    REQUIRE(wins);
    CHECK(wins->tagKind == AstTagKind::OneValue);
    REQUIRE(wins->tagStatement.body);
    CHECK_EQ(wins->tagStatement.body->members.size, 2);

    AstStatBlock* nested = parseWithError(
        "enum E\n    tag Wins(count: number)\n        function a(self) end\n    end\n    tag B\n    tag C(x: number)\nend\nlocal x = 1", body, 2
    );
    AstStatClass* e = nested->body.data[0]->as<AstStatClass>();
    REQUIRE(e);
    // the body is a separate declaration before `Wins`
    CHECK_EQ(e->nestedDeclarations.size, 4);

    // as the last declaration of the enum
    parseWithError("enum E\n    tag Wins(count: number)\n        function a(self) end\n    end\nend\nlocal x = 1", body, 2);

    parseWithError("tag Wins(count: number) end\nlocal x = 1", extraEnd, 2);
    parseWithError("tag Wins(count: number)\nend\nlocal x = 1", extraEnd, 2);
    AstStatBlock* oldSyntax = parseWithError("enum E\n    tag Wins(count: number) end\n    tag B\nend\nlocal x = 1", extraEnd, 2);
    CHECK_EQ(oldSyntax->body.data[0]->as<AstStatClass>()->nestedDeclarations.size, 2);
    parseWithError("local function f()\n    tag Wins(count: number) end\n    return Wins\nend\nlocal x = 1", extraEnd, 2);

    ScopedFastFlag inFunctions{FFlag::DebugLuwuClassesInFunctions, true};
    parseWithError("local function f()\n    tag Wins(count: number)\n        function a(self) end\n    end\n    return 1\nend\nlocal x = 1", body, 2);
}

// Luwu Tags (rfcs/tags.md): a `with` body is a trait declared before the tags that share it
TEST_CASE_FIXTURE(Fixture, "tag_bodies_parse_as_a_trait")
{
    ScopedFastFlag flags[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuTags, true}};

    AstStatBlock* block = parse("tag A, B implements C<number> with\n    function f(self) end\nend\nlocal with = 1\n");
    REQUIRE_EQ(block->body.size, 4);

    AstStatClass* body = block->body.data[0]->as<AstStatClass>();
    AstStatClass* first = block->body.data[1]->as<AstStatClass>();
    AstStatClass* second = block->body.data[2]->as<AstStatClass>();
    REQUIRE(body);
    REQUIRE(first);
    REQUIRE(second);

    CHECK(body->isTrait);
    CHECK(body->tagStatement.isBody);
    CHECK_EQ(body->needs.size, 1);
    CHECK_EQ(second->tagStatement.body, body);
    for (AstStatClass* tag : {first, second})
    {
        REQUIRE_EQ(tag->implements.size, 2);
        CHECK(tag->implements.data[1].isTagBody);
    }

    AstStatClass* single = parse("tag A with\n    function f(self) end\nend\n")->body.data[0]->as<AstStatClass>();
    REQUIRE(single);
    REQUIRE(single->tagStatement.bodyOf);
    CHECK_EQ(std::string(single->tagStatement.bodyOf->name->name.value), "A");
}

// Luwu Tags (rfcs/tags.md): the names a body can't declare, each reported once on the member
TEST_CASE_FIXTURE(Fixture, "tag_body_errors")
{
    ScopedFastFlag flags[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuTags, true}};

    auto errorLine = [&](const std::string& source)
    {
        ParseResult result = tryParse(source);
        CHECK_MESSAGE(result.errors.size() == 1, source);
        return result.errors.empty() ? -1 : int(result.errors[0].getLocation().begin.line);
    };

    for (const char* name : {"__init", "__create", "__eq"})
        CHECK_EQ(errorLine("tag A(x: number) with\n    function " + std::string(name) + "(self) end\nend\n"), 1);

    // no value to wrap
    CHECK_EQ(errorLine("tag A with\n    function __wrap() end\nend\n"), 1);
    // the tag's one field is in its header
    CHECK_EQ(errorLine("tag A with\n    y: number\nend\n"), 1);
    CHECK_EQ(errorLine("tag A(x: number) with\n    function x(self) end\nend\n"), 1);
    CHECK_EQ(errorLine("local function f()\n    tag A with\n        function a(self) end\n    end\n    return A\nend\n"), 1);
}

// Luwu Tags (rfcs/tags.md): typing a body keeps the code below it apart from the tag
TEST_CASE_FIXTURE(Fixture, "tag_bodies_typewriting")
{
    ScopedFastFlag flags[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuTags, true}};
    const std::string after = "\nlocal with: number = 1\nreturn with\n";
    const std::string get = "    function get(self): number\n        return self.value\n    end\nend\n";

    checkTypewriting(*this, "", "tag Meters(value: number) with\n" + get, after);
    checkTypewriting(*this, "tag Before\n", "tag Start, Finish with\n    static function zero(): number\n        return 0\n    end\nend\n", after);
}

// Luwu Tags (rfcs/tags.md): a default is any expression. A tag declared in a function can be read in its default.
TEST_CASE_FIXTURE(Fixture, "tag_defaults_are_any_expression")
{
    ScopedFastFlag _[4]{
        {FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuTags, true}, {FFlag::LuwuDefaultArguments, true}
    };

    for (const char* value : {"4", "nil", "limit", "outer", "{ limit + 1 }", "os.clock()", "function() return limit end"})
    {
        std::string tag = "tag Wins(count: unknown = " + std::string(value) + ")\n";
        CHECK_MESSAGE(tryParse("local outer = 1\n" + tag).errors.empty(), value);
        CHECK_MESSAGE(tryParse("local outer = 1\nlocal function f(limit)\n" + tag + "return Wins\nend").errors.empty(), value);
    }

    AstStatBlock* block = parse("local function f()\n    tag Next(value: unknown = Next)\nend");
    AstStatClass* next = block->body.data[0]->as<AstStatLocalFunction>()->func->body->body.data[0]->as<AstStatClass>();
    REQUIRE(next);
    AstExprLocal* itself = next->primaryConstructor->argsDefaults.data[0]->as<AstExprLocal>();
    REQUIRE(itself);
    CHECK_EQ(itself->local, next->name);
}

// Luwu Tags (rfcs/tags.md): no code outside a tag's body could read the field
TEST_CASE_FIXTURE(Fixture, "a_tag_without_a_body_has_no_private_field")
{
    ScopedFastFlag _[3]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuTags, true}};

    ParseResult result = tryParse("tag Wins(private count: number)\nlocal x = 1");
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.errors[0].getLocation().begin.line, 0);
    CHECK(result.errors[0].getMessage().find("with ... end") != std::string::npos);
    CHECK_EQ(result.root->body.size, 2);

    CHECK(tryParse("tag Wins(private count: number) with\nend").errors.empty());
}

// Luwu Tags (rfcs/tags.md): a default nests like any other expression and has the parser's depth limit
TEST_CASE_FIXTURE(Fixture, "deeply_nested_tag_defaults_hit_the_recursion_limit")
{
    ScopedFastFlag _[3]{{FFlag::LuwuClasses, true}, {FFlag::DebugLuwuTags, true}, {FFlag::LuwuDefaultArguments, true}};

    std::string nested = "nil";
    for (int i = 0; i < 2000; ++i)
        nested = "function() tag A(value: unknown = " + nested + ") end";

    ParseResult result = tryParse("tag Top(value: unknown = " + nested + ")");
    REQUIRE(!result.errors.empty());
    CHECK(result.errors[0].getMessage().find("recursion depth") != std::string::npos);
}

TEST_CASE_FIXTURE(Fixture, "tag_trait_arguments_are_refused")
{
    ScopedFastFlag _[3]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuTags, true}};

    ParseResult result = tryParse("trait Tagged(tag: string)\nend\ntag Meters(value: number) implements Tagged(\"m\") with\nend");
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK(result.errors[0].getMessage().find("Tags can't pass trait arguments") == 0);
}

TEST_CASE_FIXTURE(Fixture, "tags_nest_in_class_bodies")
{
    ScopedFastFlag _[3]{{FFlag::LuwuClasses, true}, {FFlag::DebugLuwuTags, true}, {FFlag::DebugLuwuNestedDeclarations, true}};

    AstStatBlock* block = parse(R"(
        class Status
            tag Start(date: number)
            tag InProgress
            tag Paused, Cancelled
        end
    )");

    REQUIRE_EQ(block->body.size, 1);
    AstStatClass* status = block->body.data[0]->as<AstStatClass>();
    REQUIRE(status);
    REQUIRE_EQ(status->nestedDeclarations.size, 4);
    CHECK(status->nestedDeclarations.data[0].classDecl->tagKind == AstTagKind::OneValue);
    CHECK(status->nestedDeclarations.data[1].classDecl->tagKind == AstTagKind::Bodyless);
    CHECK_EQ(std::string(status->nestedDeclarations.data[3].classDecl->declaredName()), "Cancelled");
    CHECK(status->nestedDeclarations.data[3].classDecl->tagStatement.continuesList);
}

TEST_CASE_FIXTURE(Fixture, "an_access_specifier_on_the_next_line_starts_a_member")
{
    ScopedFastFlag _[4]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuTags, true}, {FFlag::DebugLuwuNestedDeclarations, true}};

    AstStatBlock* block = parse(R"(
        tag P(public x: number) with
            public tag Q
            public function f(self)
                return 1
            end
        end
        tag Color private (
            public bits: number
        ) with end
        print(P.Q)
    )");

    // each tag comes after the trait made from its body
    REQUIRE_EQ(block->body.size, 5);
    AstStatClass* p = block->body.data[0]->as<AstStatClass>();
    REQUIRE(p);
    REQUIRE_EQ(p->nestedDeclarations.size, 1);
    CHECK(p->nestedDeclarations.data[0].classDecl->tagKind == AstTagKind::Bodyless);
    AstStatClass* color = block->body.data[3]->as<AstStatClass>();
    REQUIRE(color);
    CHECK(color->tagKind == AstTagKind::OneValue);
}

TEST_CASE_FIXTURE(Fixture, "tags_need_their_flag")
{
    ScopedFastFlag _[2]{{FFlag::LuwuClasses, true}, {FFlag::DebugLuwuTags, false}};

    ParseResult result = tryParse("tag Wins(count: number)");
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK(result.errors[0].getMessage().find("DebugLuwuTags") != std::string::npos);
}

// Luwu Nested Declarations (rfcs/nested-declarations.md)
TEST_CASE_FIXTURE(Fixture, "nested_type_declarations_parse")
{
    ScopedFastFlag nestedDeclarations{FFlag::DebugLuwuNestedDeclarations, true};

    AstStatBlock* block = parse(R"(
export type Response.Success = {
    export type Animal = { name: string },
    type Reason = | "A" | "B";
    content: { Animal },
}
local a: m.Response<number>.Success.Animal
)");
    REQUIRE(block);
    REQUIRE_EQ(block->body.size, 2);

    AstStatTypeAlias* success = block->body.data[0]->as<AstStatTypeAlias>();
    REQUIRE(success);
    CHECK(success->exported);
    REQUIRE_EQ(success->qualifiers.size, 1);
    CHECK_EQ(std::string(success->qualifiers.data[0].name.value), "Response");
    CHECK_EQ(std::string(success->name.value), "Success");

    AstTypeTable* table = success->type->as<AstTypeTable>();
    REQUIRE(table);
    REQUIRE_EQ(table->declarations.size, 2);
    CHECK(table->declarations.data[0]->exported);
    CHECK_EQ(std::string(table->declarations.data[1]->name.value), "Reason");
    // a union value ends at the entry's separator
    REQUIRE(table->declarations.data[1]->type->is<AstTypeUnion>());
    CHECK_EQ(table->declarations.data[1]->type->as<AstTypeUnion>()->types.size, 2);
    REQUIRE_EQ(table->props.size, 1);

    AstStatLocal* local = block->body.data[1]->as<AstStatLocal>();
    REQUIRE(local);
    AstTypeReference* ref = local->vars.data[0]->annotation->as<AstTypeReference>();
    REQUIRE(ref);
    REQUIRE_EQ(ref->qualifiers.size, 3);
    CHECK_EQ(std::string(ref->prefix->value), "m");
    CHECK(ref->qualifiers.data[1].hasParameterList);
    CHECK_EQ(ref->qualifiers.data[1].parameters.size, 1);
    CHECK_EQ(ref->prefixKey(), "m.Response.Success");
    CHECK_EQ(std::string(ref->name.value), "Animal");
    std::vector<AstTypeOrPack> storage;
    CHECK_EQ(ref->allParameters(storage).size, 1);
}

TEST_CASE_FIXTURE(Fixture, "nested_class_declarations_parse")
{
    ScopedFastFlag flags[3]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuNestedDeclarations, true}};

    AstStatBlock* block = parse(R"(
class List
    public type Value = number
    private static type Cached = number
    public class Node(public value: number)
        public type Id = string
    end
    private trait Visitor
    end
    public head: List.Node? = nil
end
)");
    REQUIRE(block);
    REQUIRE_EQ(block->body.size, 1);

    AstStatClass* list = block->body.data[0]->as<AstStatClass>();
    REQUIRE(list);
    REQUIRE_EQ(list->nestedDeclarations.size, 4);
    REQUIRE_EQ(list->members.size, 1);

    const AstClassNestedDeclaration& cached = list->nestedDeclarations.data[1];
    REQUIRE(cached.typeAlias);
    CHECK(cached.visibility == AstClassMemberVisibility::Private);
    CHECK(cached.placement == kStaticPlacement);

    AstStatClass* node = list->nestedDeclarations.data[2].classDecl;
    REQUIRE(node);
    CHECK_EQ(std::string(node->name->name.value), "List.Node");
    CHECK_EQ(std::string(node->declaredName()), "Node");
    CHECK_EQ(node->outerClass, list);
    CHECK_EQ(node->nestedDeclarations.size, 1);

    AstStatClass* visitor = list->nestedDeclarations.data[3].classDecl;
    REQUIRE(visitor);
    CHECK(visitor->isTrait);
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): `own const Argument = class InvalidArgument` declares a nested class
// under another member name
TEST_CASE_FIXTURE(Fixture, "nested_class_declarations_take_another_member_name")
{
    ScopedFastFlag flags[4]{
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuGenericNominals, true}
    };

    AstStatBlock* block = parse(R"(
trait Error
    public own const Argument = class InvalidArgument<T>(public value: T)
    end
    public own const Group = trait Grouped
    end
end
)");
    REQUIRE(block);
    REQUIRE_EQ(block->body.size, 1);

    AstStatClass* error = block->body.data[0]->as<AstStatClass>();
    REQUIRE(error);
    REQUIRE_EQ(error->nestedDeclarations.size, 2);

    AstStatClass* argument = error->nestedDeclarations.data[0].classDecl;
    REQUIRE(argument);
    CHECK_EQ(std::string(argument->name->name.value), "Error.Argument");
    CHECK_EQ(std::string(argument->declaredName()), "InvalidArgument");
    CHECK_EQ(std::string(argument->memberName()), "Argument");
    CHECK(argument->equalsLocation);
    CHECK_EQ(argument->generics.size, 1);

    AstStatClass* group = error->nestedDeclarations.data[1].classDecl;
    REQUIRE(group);
    CHECK(group->isTrait);
    CHECK_EQ(std::string(group->memberName()), "Group");

    // without a placement, `Argument = class` would read like a field of each object
    ParseResult unplaced = tryParse("trait Error\n    Argument = class InvalidArgument\n    end\nend");
    REQUIRE_EQ(unplaced.errors.size(), 1);
    CHECK_EQ(unplaced.errors[0].getLocation().begin.line, 1);

    // fields named `as` and `dog` stay fields
    ParseResult fields = tryParse("class Cat\n    class Inner\n        as\n        dog\n    end\nend");
    CHECK(fields.errors.empty());
}

TEST_CASE_FIXTURE(Fixture, "nested_class_declarations_take_placements")
{
    ScopedFastFlag flags[3]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuNestedDeclarations, true}};

    AstStatBlock* block = parse(R"(
trait Health
    class Owned end
    inherit(traits) class Points end
    shared trait Damage end
    static class Tally end
end
class Npc
    own class Owned end
    inherit(objects) class Seen end
end
)");
    REQUIRE(block);
    REQUIRE_EQ(block->body.size, 2);

    AstStatClass* health = block->body.data[0]->as<AstStatClass>();
    REQUIRE(health);
    REQUIRE_EQ(health->nestedDeclarations.size, 4);
    CHECK(health->nestedDeclarations.data[0].placement == PlacementWord::Own);
    CHECK(health->nestedDeclarations.data[1].placement == PlacementWord::Traits);
    CHECK(health->nestedDeclarations.data[2].placement == kSharedPlacement);
    CHECK(health->nestedDeclarations.data[3].placement == kStaticPlacement);
    CHECK(reachesImplementingClasses(health->nestedDeclarations.data[3]));
    CHECK(!reachesImplementingClasses(health->nestedDeclarations.data[0]));

    AstStatClass* npc = block->body.data[1]->as<AstStatClass>();
    REQUIRE(npc);
    REQUIRE_EQ(npc->nestedDeclarations.size, 2);
    CHECK(npc->nestedDeclarations.data[0].placement == kOwnPlacement);
    CHECK(npc->nestedDeclarations.data[1].placement == PlacementWord::Objects);
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): a nested class is `own const` by default, and a written placement
// replaces both words, so it's const only when `const` is written too
TEST_CASE_FIXTURE(Fixture, "nested_classes_are_const_unless_a_placement_is_written")
{
    ScopedFastFlag flags[3]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuNestedDeclarations, true}};

    AstStatBlock* block = parse(R"(
trait Dad
    class Default end
    own class Child(name) end
    own const class Pinned end
    const class Restated end
    shared class Shared end
end
)");
    REQUIRE(block);
    AstStatClass* dad = block->body.data[0]->as<AstStatClass>();
    REQUIRE(dad);
    REQUIRE_EQ(dad->nestedDeclarations.size, 5);
    CHECK(dad->nestedDeclarations.data[0].isConst);
    CHECK(!dad->nestedDeclarations.data[1].isConst);
    CHECK(dad->nestedDeclarations.data[2].isConst);
    CHECK(dad->nestedDeclarations.data[3].isConst);
    CHECK(!dad->nestedDeclarations.data[4].isConst);

    matchParseError("class C own const type T = number end", "Remove 'const': types are always immutable");
}

TEST_CASE_FIXTURE(Fixture, "nested_declaration_parse_errors")
{
    ScopedFastFlag flags[3]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuNestedDeclarations, true}};

    matchParseError("class C const type X = number end", "Remove 'const': types are always immutable");
    matchParseError("class C type X.Y = number end", "Write 'type Y' here: a type in a class body declares a member of the class");
    matchParseError("class C inherit(traits) class D end end", "Remove 'traits': a class has no traits that need it, only a trait does");
    matchParseError("class C type X = number type X = string end", "Duplicate member type 'X' in class 'C'");
    matchParseError("class C class D end static D = 1 end", "Duplicate class member 'D'");
    matchParseError("type T = { type A.B = number }", "Write 'type B' here: an entry declares a member of the type whose braces it's in");
    matchParseError("type T = { type A = number a: A }", "Expected ',' after 'type A = ...', got 'a'");
    matchParseError(
        "local x: { export type function F(t: type): type return t end }",
        "Declare type functions in a 'type function' statement: a table type's entries can only be type aliases"
    );
    matchParseError(
        "class C\n    private x = 1\n    class D end\nend",
        "This class contains non-public members; put the 'public' or 'private' keyword in front of this class to prevent ambiguity"
    );
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): `type X = T` where a type is expected
TEST_CASE_FIXTURE(Fixture, "misplaced_type_declaration_errors")
{
    ScopedFastFlag flags[4]{
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    const std::string tableError = "Did you mean 'type Reason = ..., err: Reason'? A type can't be declared after 'err:'";
    matchParseError("type T = { err: type Reason = string }", tableError);
    matchParseError("type T = { read err: type Reason = string }", tableError);
    matchParseError(
        "type T = { [string]: type Value = number }",
        "Did you mean 'type Value = ..., [string]: Value'? A type can't be declared after '[string]:'"
    );

    const std::string unmarked = "Did you mean 'gold: Gold'? Declare 'type Gold = ...' in the class body";
    matchParseError("class P(gold: type Gold = number) end", unmarked);
    matchParseError("class P gold: type Gold = number end", unmarked);

    const std::string isPrivate = "Did you mean 'private gold: Gold'? Declare 'private type Gold = ...' in the class body";
    matchParseError("class P(private gold: type Gold = number) end", isPrivate);
    matchParseError("class P(private const gold: type Gold = number) end", isPrivate);
    matchParseError("class P private gold: type Gold = number end", isPrivate);
    matchParseError(
        "class P public gold: type Gold = number end", "Did you mean 'public gold: Gold'? Declare 'public type Gold = ...' in the class body"
    );

    matchParseError("trait P gold: type Gold = number end", "Did you mean 'gold: Gold'? Declare 'type Gold = ...' in the trait body");
    matchParseError("enum P gold: type Gold = number end", "Did you mean 'gold: Gold'? Declare 'type Gold = ...' in the enum body");
    matchParseError(
        "class P(private gold: (type Gold = number)?) end", "Did you mean 'Gold'? Declare 'private type Gold = ...' in the class body"
    );

    const std::string statementError = "Did you mean 'X'? Declare 'type X = ...' in a separate statement";
    matchParseError("local x: type X = number", statementError);
    matchParseError("local x: { (type X = number)? }", statementError);
    // a function in a parameter's default isn't the parameter
    matchParseError("class P(f: unknown = function(x: type X = number) end) end", statementError);
}

TEST_CASE("misplaced_type_declaration_fixes")
{
    ScopedFastFlag flags[3]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuNestedDeclarations, true}};
    ParseOptions comments;
    comments.captureComments = true;

    const std::string beforeErr = "Declare 'type Reason' before 'err'";
    checkParseFix(beforeErr, "type T = { err: type Reason = string }", "type T = { type Reason = string, err: Reason }");
    checkParseFix(
        beforeErr,
        "type T = {\n    ok: false,\n    -- why\n    read err: type Reason = | \"A\" | \"B\",\n}",
        "type T = {\n    ok: false,\n    type Reason = | \"A\" | \"B\",\n    -- why\n    read err: Reason,\n}",
        comments
    );

    const std::string unmarked = "Declare 'type Gold' in the class body";
    const std::string isPrivate = "Declare 'private type Gold' in the class body";
    checkParseFix(unmarked, "class P(gold: type Gold = number) end", "class P(gold: Gold) type Gold = number end");
    checkParseFix(unmarked, "class P(gold: type Gold = number)end", "class P(gold: Gold) type Gold = number end");
    checkParseFix(unmarked, "class P(gold: type Gold = number)\nend", "class P(gold: Gold)\n    type Gold = number\nend");
    checkParseFix(
        isPrivate,
        "class P(private const gold: type Gold = number, private x: number) -- a player\n  private y = 1\nend",
        "class P(private const gold: Gold, private x: number) -- a player\n  private type Gold = number\n  private y = 1\nend"
    );
    checkParseFix(
        isPrivate,
        "class P\n    --- coins\n    private gold: type Gold = number = 5\nend",
        "class P\n    private type Gold = number\n    --- coins\n    private gold: Gold = 5\nend",
        comments
    );
    checkParseFix(
        "Declare 'type Gold' in the trait body", "trait P\n    expect gold: type Gold = number\nend", "trait P\n    type Gold = number\n    expect gold: Gold\nend"
    );

    const std::string statement = "Declare 'type X' in a separate statement";
    checkParseFix(statement, "local x: type X = number", "type X = number\nlocal x: X");
    checkParseFix(statement, "do local x: type X = number end", "do type X = number local x: X end");
    checkParseFix(
        statement,
        "--!strict\n-- the x\nfunction f(x: (type X = number)?)\nend",
        "--!strict\ntype X = number\n-- the x\nfunction f(x: (X)?)\nend",
        comments
    );

    // a generic type has no fix: its use needs type arguments
    CHECK(!applyParseFix("local x: type X<T> = { T }", statement));
}

// Luwu Enums (rfcs/nested-declarations.md): an enum's nested classes, traits and enums are its variants unless they're
// written `associated`. A variant gets its enum as the first entry of its `implements` or `needs` list.
TEST_CASE_FIXTURE(Fixture, "enums_and_variants_parse")
{
    ScopedFastFlag flags[3]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuNestedDeclarations, true}};

    AstStatBlock* block = parse(R"(
enum Shape
    variant class Circle(radius: number) implements Drawable end
    associated class Helper end
    variant enum Polygon
        class Triangle end
    end
end
trait Error
    associated enum Blame end
    variant trait Io needs Display end
    variant: number = 0
end
)");
    REQUIRE(block);
    REQUIRE_EQ(block->body.size, 2);

    AstStatClass* shape = block->body.data[0]->as<AstStatClass>();
    REQUIRE(shape);
    CHECK(shape->isEnum);
    CHECK(shape->isTrait);
    REQUIRE_EQ(shape->nestedDeclarations.size, 3);

    AstStatClass* circle = shape->nestedDeclarations.data[0].classDecl;
    CHECK_EQ(circle->variantOf, shape);
    REQUIRE_EQ(circle->implements.size, 2);
    CHECK(circle->implements.data[0].isVariantOf);
    CHECK_EQ(circle->implements.data[0].trait->as<AstExprGlobal>()->name, "Shape");
    CHECK(!circle->implements.data[1].isVariantOf);

    CHECK(shape->nestedDeclarations.data[1].associatedLocation);
    CHECK_EQ(shape->nestedDeclarations.data[1].classDecl->variantOf, nullptr);
    CHECK_EQ(shape->nestedDeclarations.data[1].classDecl->implements.size, 0);

    // a variant of a nested enum names it by its path
    AstStatClass* polygon = shape->nestedDeclarations.data[2].classDecl;
    CHECK(polygon->isEnum);
    REQUIRE_EQ(polygon->needs.size, 1);
    AstStatClass* triangle = polygon->nestedDeclarations.data[0].classDecl;
    REQUIRE_EQ(triangle->implements.size, 1);
    AstExprIndexName* path = triangle->implements.data[0].trait->as<AstExprIndexName>();
    REQUIRE(path);
    CHECK_EQ(path->index, "Polygon");
    CHECK_EQ(path->expr->as<AstExprGlobal>()->name, "Shape");

    // in a trait, only a declaration written `variant` is one, and a field named `variant` has a type
    AstStatClass* error = block->body.data[1]->as<AstStatClass>();
    REQUIRE(error);
    CHECK(!error->isEnum);
    REQUIRE_EQ(error->nestedDeclarations.size, 2);
    CHECK_EQ(error->nestedDeclarations.data[0].classDecl->variantOf, nullptr);
    AstStatClass* io = error->nestedDeclarations.data[1].classDecl;
    CHECK_EQ(io->variantOf, error);
    REQUIRE_EQ(io->needs.size, 2);
    CHECK(io->needs.data[0].isVariantOf);
    REQUIRE_EQ(error->members.size, 1);
}

TEST_CASE_FIXTURE(Fixture, "enum_and_variant_errors")
{
    ScopedFastFlag flags[3]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuNestedDeclarations, true}};

    matchParseError("class C variant class A end end", "Remove 'variant': only traits and enums have variants");
    matchParseError("class C associated class A end end", "Remove 'associated': only traits and enums have variants");
    matchParseError("enum E variant type K = number end", "Remove 'variant': a type is never a variant");
    matchParseError("enum E variant function f(self) end end", "Remove 'variant': only a class, trait or enum can be a variant");
    matchParseError(
        "enum E\n    variant\n    x: number = 1\nend",
        "Write 'variant: T' to declare a field named 'variant'. As a modifier, 'variant' only goes before a class, trait or enum"
    );
    matchParseError("enum E own class A end end", "Remove 'own': a variant is always an 'own const' member");
    matchParseError("enum E inherit(classes) class A end end", "Remove 'inherit(classes)': a variant is always an 'own const' member");
    matchParseError(
        "trait T\n    variant class A end\n    class B end\nend",
        "Write 'variant' or 'associated' before class 'B': trait 'T' writes 'variant' on a declaration, so every class, trait, enum and "
        "tag in it says which it is"
    );
    matchParseError(
        "enum E\n    class B end\n    associated trait A end\nend",
        "Write 'variant' or 'associated' before class 'B': enum 'E' writes 'associated' on a declaration, so every class, trait, enum and "
        "tag in it says which it is"
    );
    matchParseError("enum E class A implements E end end", "Remove 'E' from this list: a variant of enum 'E' implements it already");
    matchParseError(
        "enum E associated class A implements E end end", "Make 'A' a variant instead: only the variants declared in enum 'E' can implement it"
    );
    matchParseError(
        "enum E\n    associated class A\n        class B implements E end\n    end\nend",
        "'B' can't implement enum 'E': only the variants declared in its body can"
    );
    // a trait that is a variant of an enum can be implemented by any class, but the enum itself can't
    CHECK(parse("enum E\n    variant trait V\n        class X implements E.V end\n    end\nend"));
    CHECK(parse("trait T\n    associated enum Markers\n        trait Ready end\n    end\n    variant class A implements T.Markers.Ready end\nend"));
    matchParseError(
        "trait T\n    associated enum Markers\n        trait Ready end\n    end\n    variant class A implements T.Markers end\nend",
        "'A' can't implement enum 'Markers': only the variants declared in its body can"
    );
    // the enum named by scope
    matchParseError(
        "trait T\n    associated enum E\n        class A implements E end\n    end\nend", "Remove 'E' from this list: a variant of enum 'E' implements it already"
    );
    matchParseError(
        "trait T\n    associated class A implements Self.B end\n    associated trait B end\nend",
        "Write the trait's name without 'Self' here: 'Self' can't be used in an 'implements' list"
    );
    matchParseError(
        "trait T\n    associated class A implements B end\n    associated trait B end\nend",
        "Move this class below trait 'T.B' (line 3): 'T.A' relies on 'T.B' being fully initialized before its declaration"
    );
    matchParseError(
        "class T\n    class A end\n    function f() A = 1 end\nend", "'A' is final and can't be reassigned (declared on line 2)"
    );
    matchParseError("enum E variant associated class A end end", "Remove 'associated': this member is already 'variant'");
    matchParseError("enum E own variant const Short = class A end end", "Write 'variant own const' instead: " + std::string("modifiers go in the order expect, 'class to implement' or 'trait to implement', public or private, variant or associated, scoped, shared, static or own, final, const, position(n)"));
}

TEST_CASE_FIXTURE(Fixture, "a_nested_class_that_takes_the_enclosing_end_is_reported_itself")
{
    ScopedFastFlag flags[3]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuNestedDeclarations, true}};

    ParseResult atEof = tryParse("enum Option\n    class Some\n        public x: number\n\nend\n");
    REQUIRE(1 == atEof.errors.size());
    CHECK_EQ(atEof.errors[0].getLocation().begin.line, 1);
    CHECK_EQ(atEof.errors[0].getMessage(), "Expected 'end' (to close 'Option.Some'); the 'end' at line 5 lines up with 'enum' at line 1");

    ParseResult beforeStatement = tryParse("enum Option\n    class Some\n        public x: number\n\nend\n\nlocal y = 1\n");
    REQUIRE(1 == beforeStatement.errors.size());
    CHECK_EQ(beforeStatement.errors[0].getLocation().begin.line, 1);

    // a dedented `end` in a file that closes everything is only formatting
    CHECK(tryParse("enum Option\n    class Some\n        public x: number\nend\nend\n").errors.empty());
}

TEST_CASE_FIXTURE(Fixture, "a_tag_needs_a_name")
{
    ScopedFastFlag flags[] = {
        {FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuNestedDeclarations, true}, {FFlag::DebugLuwuTags, true}
    };

    for (const char* source : {"tag class", "enum E\n    tag class\nend\n"})
    {
        ParseResult result = tryParse(source);
        REQUIRE(1 == result.errors.size());
        CHECK_EQ(result.errors[0].getMessage(), "Expected a name after 'tag', got 'class'");
    }
}

// Luwu Enums (rfcs/nested-declarations.md): `declare enum Name` declares the enum and its type, `enum type Name` the type alone
TEST_CASE_FIXTURE(Fixture, "declared_enums_parse")
{
    ScopedFastFlag flags[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    AstStatBlock* block = parse(R"(
declare enum Shape
    variant class Circle(radius: number)
        function area(self): number
    end
    associated class Helper end
end
enum type Door
    class Open end
end
export enum type Lock
    class Shut end
end
declare enum: number
)");
    REQUIRE(block);
    REQUIRE_EQ(block->body.size, 5);

    AstStatDeclareClass* shape = block->body.data[0]->as<AstStatDeclareClass>();
    REQUIRE(shape);
    CHECK(shape->declareLocation);
    CHECK(shape->shape->isEnum);
    REQUIRE_EQ(shape->shape->nestedDeclarations.size, 2);
    CHECK_EQ(shape->shape->nestedDeclarations.data[0].classDecl->variantOf, shape->shape);
    CHECK_EQ(shape->shape->nestedDeclarations.data[1].classDecl->variantOf, nullptr);

    AstStatDeclareGlobal* value = block->body.data[1]->as<AstStatDeclareGlobal>();
    REQUIRE(value);
    CHECK_EQ(value->name, "Shape");

    AstStatDeclareClass* door = block->body.data[2]->as<AstStatDeclareClass>();
    REQUIRE(door);
    CHECK(!door->declareLocation);
    CHECK(door->shape->isEnum);
    CHECK(!door->shape->exported);

    AstStatDeclareClass* lock = block->body.data[3]->as<AstStatDeclareClass>();
    REQUIRE(lock);
    CHECK(lock->shape->isEnum);
    CHECK(lock->shape->exported);

    // `enum` followed by `:` is the name of a global
    CHECK(block->body.data[4]->is<AstStatDeclareGlobal>());
}

TEST_CASE_FIXTURE(Fixture, "declared_enum_mistakes")
{
    ScopedFastFlag flags[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    matchParseError(
        "declare enum type Door\nend",
        "Write 'enum type Door' for the type alone, or 'declare enum Door' for the enum and its type: 'declare' declares a value"
    );
    matchParseError("export declare enum type Door\nend", "Remove 'declare' to export the type alone: write 'export enum type Door'");
    matchParseError("export declare enum Door\nend", "Globals can't be exported; to export the type, write 'export enum type Door'");
    matchParseError("declare export enum Door\nend", "Globals can't be exported; to export the type, write 'export enum type Door'");
    matchParseError("enum type Door\n    class Locked(key: string = \"\") end\nend", "In a declaration, a default is written as its type: 'name = T'");
}

TEST_CASE_FIXTURE(Fixture, "a_variable_named_enum_is_not_an_enum")
{
    ScopedFastFlag flags[3]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuNestedDeclarations, true}};

    AstStatBlock* block = parse("local enum = 5\nenum = enum + 1\nlocal t = { enum = 1, variant = 2 }\nprint(t.enum)");
    REQUIRE(block);
    CHECK_EQ(block->body.size, 4);
}

TEST_CASE_FIXTURE(Fixture, "deeply_nested_declarations_hit_the_recursion_limit")
{
    ScopedFastFlag flags[3]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuNestedDeclarations, true}};
    ScopedFastInt sfis{FInt::LuauRecursionLimit, 10};

    // each nested class is indented one column more than the one it's in
    std::string code;
    for (int i = 0; i < 20; i++)
        code += std::string(i, ' ') + "class C" + std::to_string(i) + "\n";
    for (int i = 19; i >= 0; i--)
        code += std::string(i, ' ') + "end\n";

    matchParseError(code, "Exceeded allowed recursion depth; simplify your nested declarations to make the code compile");
}

TEST_CASE_FIXTURE(Fixture, "deeply_nested_tag_declarations_hit_the_recursion_limit")
{
    ScopedFastFlag flags[4]{
        {FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuNestedDeclarations, true}, {FFlag::DebugLuwuTags, true}
    };
    ScopedFastInt sfis{FInt::LuauRecursionLimit, 10};

    // each nested tag is indented one column more than the one it's in
    std::string code;
    for (int i = 0; i < 20; i++)
        code += std::string(i, ' ') + "tag S" + std::to_string(i) + "(x: number) with\n";
    for (int i = 19; i >= 0; i--)
        code += std::string(i, ' ') + "end\n";

    matchParseError(code, "Exceeded allowed recursion depth; simplify your nested declarations to make the code compile");
}

TEST_CASE_FIXTURE(Fixture, "nested_declarations_report_the_disabled_feature")
{
    ScopedFastFlag flags[3]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuNestedDeclarations, false}};

    for (const char* code : {"type A.B = number", "type T = { type A = number }", "local a: A.B.C", "local a: A<number>.B", "class C type X = number end"})
    {
        ParseResult result = tryParse(code);
        REQUIRE_EQ(result.errors.size(), 1);
        CHECK(result.errors[0].getMessage().find("DebugLuwuNestedDeclarations") != std::string::npos);
    }
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): a name means the innermost local or nested class with that name
TEST_CASE_FIXTURE(Fixture, "nested_class_names_and_locals_shadow_each_other")
{
    ScopedFastFlag flags[3]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuNestedDeclarations, true}};

    AstStatBlock* block = parse(R"(
local Outer, Inner = 1, 2
class K(Param: number)
    class Outer end
    class Param end
    x = Param
    function f()
        local Inner = 3
        return Outer, Inner
    end
    class Inner end
    function g()
        return Inner
    end
end
)");
    REQUIRE(block);

    struct NameCollector : AstVisitor
    {
        std::vector<std::string> names;

        bool visit(AstExprLocal* expr) override
        {
            names.push_back("local " + std::string(expr->local->name.value));
            return true;
        }

        bool visit(AstExprGlobal* expr) override
        {
            names.push_back(expr->name.value);
            return true;
        }

        bool visit(AstStatClass*) override
        {
            return true;
        }
    };

    NameCollector collector;
    block->visit(&collector);
    std::sort(collector.names.begin(), collector.names.end());
    CHECK_EQ(collector.names, std::vector<std::string>{"K.Inner", "K.Outer", "local Inner", "local Param"});
}

TEST_CASE("nested_declaration_error_fixes")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag luwuTraits{FFlag::LuwuTraits, true};
    ScopedFastFlag luwuNestedDeclarations{FFlag::DebugLuwuNestedDeclarations, true};

    checkParseFix(
        "Remove 'const'",
        R"(
        class A
            const type T = number
        end
    )",
        R"(
        class A
            type T = number
        end
    )"
    );
    checkParseFix(
        "Remove 'variant'",
        R"(
        class A
            variant type T = number
        end
    )",
        R"(
        class A
            type T = number
        end
    )"
    );
    checkParseFix(
        "Remove 'variant'",
        R"(
        class A
            variant class B
            end
        end
    )",
        R"(
        class A
            class B
            end
        end
    )"
    );
    checkParseFix(
        "Insert 'own const'",
        R"(
        class B
        end
        class A
            C = class B2
            end
        end
    )",
        R"(
        class B
        end
        class A
            own const C = class B2
            end
        end
    )"
    );
    checkParseFix(
        "Replace 'own const variant' with 'variant own const'",
        R"(
        trait A
            own const variant class B
            end
        end
    )",
        R"(
        trait A
            variant own const class B
            end
        end
    )"
    );
    checkParseFix(
        "Remove 'own'",
        R"(
        trait A
            own variant class B
            end
        end
    )",
        R"(
        trait A
            variant class B
            end
        end
    )"
    );
    checkParseFix(
        "Replace 'A.T' with 'T'",
        R"(
        class A
            type A.T = number
        end
    )",
        R"(
        class A
            type T = number
        end
    )"
    );
    checkParseFix(
        "Remove 'implements A'",
        R"(
        trait A
            variant class B implements A
            end
        end
    )",
        R"(
        trait A
            variant class B
            end
        end
    )"
    );
    checkParseFix(
        "Replace 'T.X' with 'X'",
        R"(
        type T = {
            type T.X = number,
        }
    )",
        R"(
        type T = {
            type X = number,
        }
    )"
    );
    checkParseFix(
        "Remove 'Self.'",
        R"(
        trait A
        end
        class B implements Self.A
        end
    )",
        R"(
        trait A
        end
        class B implements A
        end
    )"
    );
    checkParseFix(
        "Insert 'variant'",
        R"(
        trait A
            variant class B
            end
            own const C = class D
            end
        end
    )",
        R"(
        trait A
            variant class B
            end
            variant own const C = class D
            end
        end
    )"
    );
    checkParseFix(
        "Insert 'associated'",
        R"(
        trait A
            variant class B
            end
            own const C = class D
            end
        end
    )",
        R"(
        trait A
            variant class B
            end
            associated own const C = class D
            end
        end
    )"
    );
}

// A search through every local in scope for each name would take several seconds here
TEST_CASE_FIXTURE(Fixture, "names_in_a_class_body_parse_in_linear_time" * doctest::timeout(4))
{
    ScopedFastFlag classes{FFlag::LuwuClasses, true};

    std::string source = "local a\n";
    for (int i = 0; i < 200'000; ++i)
        source += "local z ";
    source += "\nclass K function f(self)\n";
    for (int i = 0; i < 200'000; ++i)
        source += "a();";
    source += " end end";

    CHECK(tryParse(source).errors.empty());
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): a class whose `end` is missing ends before a declaration that
// isn't indented into its body
TEST_CASE_FIXTURE(Fixture, "unindented_declaration_after_a_class_is_not_nested")
{
    ScopedFastFlag flags[3]{{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuNestedDeclarations, true}};

    ParseResult result = tryParse(R"(
class A
    x = 1
class B
end
)");
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.errors[0].getMessage(), "Expected 'end' (to close 'class' at line 2), got 'class'");
}

// Luwu Export Values (rfcs/export-values.md): only a plain name can be exported, never a function path like `t.foo`
TEST_CASE_FIXTURE(Fixture, "export_function_takes_a_plain_name")
{
    ScopedFastFlag exportValues{FFlag::LuauExportValueSyntax, true};

    for (const auto& [source, path] : {
             std::pair{"local t = {}\nexport function t.foo() end\nexport function t.bar() end", "t.foo"},
             std::pair{"local t = {}\nexport function t.a.b:c() end", "t.a.b:c"},
             std::pair{"export function t.foo() end", "t.foo"},
         })
    {
        ParseResult result = tryParse(source);
        REQUIRE(!result.errors.empty());
        CHECK_EQ(format("'export function' takes a plain name, not '%s'", path), result.errors[0].getMessage());

        for (const ParseError& error : result.errors)
            CHECK(error.getMessage().find("Duplicate") == std::string::npos);
    }

    checkTypewriting(
        *this, "local t = {}\n", "export function t.foo() end\n", "", {"takes a plain name"}
    );
}

// Luwu Export Values (rfcs/export-values.md): `export` typed above a statement leaves that statement alone
TEST_CASE_FIXTURE(Fixture, "export_stops_at_a_statement_on_the_next_line")
{
    ScopedFastFlag exportValues{FFlag::LuauExportValueSyntax, true};

    for (const char* next : {
             "set()",
             "set.x = 1",
             "set[1] = 2",
             "set \"a\"",
             "set { 1 }",
             "set += 1",
             "set:run()",
             "local x = 1",
             "const y = 2",
         })
    {
        ParseResult result = tryParse(std::string("local set\nexport\n") + next);
        REQUIRE_EQ(1, result.errors.size());
        CHECK_EQ("'export' must be followed by an identifier or 'function'", result.errors[0].getMessage());
        CHECK_EQ(3, result.root->body.size);
    }

    // what can be exported may start on the next line
    for (const char* next : {"x = 1", "x: number = 1", "x: typeof(1) = 1", "a, b = 1, 2", "function f() end"})
        CHECK(tryParse(std::string("export\n") + next).errors.empty());

    checkTypewriting(*this, "local function set() end\n", "export function fib() end", "\nset()\n");
    checkTypewriting(*this, "local function use(a: number) return a end\n", "export function fib() end", "\nlocal x = 1\nuse(x)\n");
}

// Luwu: the statement covers its attributes, so tools that move or remove it take them along
TEST_CASE_FIXTURE(Fixture, "declared_function_with_attributes_starts_at_the_first_one")
{
    // only the CST keeps where the `@[` of a bracketed attribute is
    ScopedFastFlag cstAttr{FFlag::LuauCstAttr, true};

    ParseOptions options;
    options.allowDeclarationSyntax = true;
    options.storeCstData = true;
    ParseResult result = tryParse("@deprecated\ndeclare function f()\n@[deprecated] declare function g()", options);
    REQUIRE(result.errors.empty());
    REQUIRE_EQ(result.root->body.size, 2);

    CHECK_EQ(result.root->body.data[0]->location.begin, Position(0, 0));
    CHECK_EQ(result.root->body.data[1]->location.begin, Position(2, 0));
}

TEST_CASE_FIXTURE(Fixture, "push_and_pop")
{
    ScopedFastFlag poperators{FFlag::DebugLuwuPoperators, true};

    AstStatBlock* block = parse(R"(
        const t = {}
        t <+ 1, f()
        local x = <-t.items
        local y = a<-b
    )");

    REQUIRE_EQ(block->body.size, 4);

    // a const variable can be pushed to: the push changes the table, not the variable
    AstStatPush* push = block->body.data[1]->as<AstStatPush>();
    REQUIRE(push);
    CHECK(push->luwuOnly);
    CHECK(push->target->is<AstExprLocal>());
    CHECK_EQ(push->opLocation, Location{{2, 10}, {2, 12}});
    REQUIRE_EQ(push->values.size, 2);
    CHECK(push->values.data[1]->is<AstExprCall>());

    // pop binds like `#`: the whole field is the operand
    AstStatLocal* popped = block->body.data[2]->as<AstStatLocal>();
    REQUIRE(popped);
    AstExprPop* pop = popped->values.data[0]->as<AstExprPop>();
    REQUIRE(pop);
    CHECK(pop->luwuOnly);
    CHECK(pop->expr->is<AstExprIndexName>());

    // between two operands, `<-` is still a comparison with a negation
    AstStatLocal* compared = block->body.data[3]->as<AstStatLocal>();
    REQUIRE(compared);
    AstExprBinary* comparison = compared->values.data[0]->as<AstExprBinary>();
    REQUIRE(comparison);
    CHECK_EQ(comparison->op, AstExprBinary::CompareLt);
    CHECK(comparison->right->is<AstExprUnary>());
}

TEST_CASE_FIXTURE(Fixture, "a_pop_after_less_than_is_not_explicit_type_arguments")
{
    ScopedFastFlag poperators{FFlag::DebugLuwuPoperators, true};

    AstStatBlock* block = parse(R"(
        local a = x < <-t
        local b = f< <number>>()
    )");

    REQUIRE_EQ(block->body.size, 2);

    AstStatLocal* compared = block->body.data[0]->as<AstStatLocal>();
    REQUIRE(compared);
    AstExprBinary* comparison = compared->values.data[0]->as<AstExprBinary>();
    REQUIRE(comparison);
    CHECK_EQ(comparison->op, AstExprBinary::CompareLt);
    CHECK(comparison->right->is<AstExprPop>());

    // `< <` with no `-` after it still opens type arguments
    AstStatLocal* instantiated = block->body.data[1]->as<AstStatLocal>();
    REQUIRE(instantiated);
    AstExprCall* call = instantiated->values.data[0]->as<AstExprCall>();
    REQUIRE(call);
    CHECK(call->func->is<AstExprInstantiate>());
}

TEST_CASE_FIXTURE(Fixture, "an_arrow_statement_suggests_push_or_pop")
{
    ScopedFastFlag poperators{FFlag::DebugLuwuPoperators, true};

    matchParseError("x <- y", "Did you mean 'x <+ y' to push, or 'x = <-y' to pop? A pop's '<-' goes before its container", Location{{0, 0}, {0, 6}});
    matchParseError("t.items <- y", "Did you mean '<+' to push, or '= <-' to pop? A pop's '<-' goes before its container");
}

TEST_CASE("mistaken_push_arrow_fixes")
{
    ScopedFastFlag luwuPoperators{FFlag::DebugLuwuPoperators, true};

    checkParseFix("Replace 'x <- y' with 'x <+ y'", "x <- y", "x <+ y");
}

TEST_CASE_FIXTURE(Fixture, "push_target_must_be_a_variable_or_a_field")
{
    ScopedFastFlag poperators{FFlag::DebugLuwuPoperators, true};

    matchParseError("(t) <+ 1", "'<+' can only push to a variable or a field");
    matchParseError("t() <+ 1", "'<+' can only push to a variable or a field", Location{{0, 0}, {0, 3}});

    // a field of a call's result is a target, like `t()[1] = x`
    parse("t()[1] <+ 1\nt().items <+ 1\n");
}

TEST_CASE_FIXTURE(Fixture, "push_and_pop_need_their_flag")
{
    ScopedFastFlag poperators{FFlag::DebugLuwuPoperators, false};

    matchParseError("t <+ 1", "attempt to use disabled Luwu feature push operator '<+'; enable via FFlag 'DebugLuwuPoperators'", Location{{0, 2}, {0, 4}});
    matchParseError("local x = <-t", "attempt to use disabled Luwu feature pop operator '<-'; enable via FFlag 'DebugLuwuPoperators'", Location{{0, 10}, {0, 12}});
}

TEST_CASE_FIXTURE(Fixture, "push_and_pop_are_errors_in_a_luau_module")
{
    ScopedFastFlag poperators{FFlag::DebugLuwuPoperators, true};

    ParseOptions luau;
    luau.language = Language::Luau;

    ParseResult push = tryParse("t <+ 1", luau);
    REQUIRE(!push.errors.empty());
    CHECK_EQ(push.errors[0].getMessage(), "attempt to use a Luwu-only feature in a Luau module: push operator '<+'");

    ParseResult pop = tryParse("local x = <-t", luau);
    REQUIRE(!pop.errors.empty());
    CHECK_EQ(pop.errors[0].getMessage(), "attempt to use a Luwu-only feature in a Luau module: pop operator '<-'");
}

// Luwu: a number literal in a Luwu file starts with a digit
static void checkLeadingZeroError(Fixture& fixture, const std::string& source, const std::string& suggestion, const Location& location)
{
    ParseResult result = fixture.tryParse(source);
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK(result.errors[0].getMessage().find("'" + suggestion + "'") != std::string::npos);
    CHECK_EQ(result.errors[0].getLocation(), location);
}

TEST_CASE_FIXTURE(Fixture, "luwu_decimals_need_a_leading_zero")
{
    ScopedFastFlag sff{FFlag::LuwuDecimalsNeedLeadingZero, true};

    checkLeadingZeroError(*this, "return .5", "0.5", Location{{0, 7}, {0, 9}});
    checkLeadingZeroError(*this, "return .5e3", "0.5e3", Location{{0, 7}, {0, 11}});
    checkLeadingZeroError(*this, "return -.5", "0.5", Location{{0, 8}, {0, 10}});
    checkLeadingZeroError(*this, "x = .25", "0.25", Location{{0, 4}, {0, 7}});
    checkLeadingZeroError(*this, "return .1_5", "0.1_5", Location{{0, 7}, {0, 11}});

    // The literal keeps its value, so nothing after it cascades
    ParseResult result = tryParse("return .5 + 1");
    REQUIRE_EQ(result.errors.size(), 1);
    REQUIRE(result.root);
    REQUIRE_EQ(result.root->body.size, 1);
    AstStatReturn* ret = result.root->body.data[0]->as<AstStatReturn>();
    REQUIRE(ret);
    REQUIRE_EQ(ret->list.size, 1);
    AstExprBinary* sum = ret->list.data[0]->as<AstExprBinary>();
    REQUIRE(sum);
    AstExprConstantNumber* half = sum->left->as<AstExprConstantNumber>();
    REQUIRE(half);
    CHECK_EQ(half->value, 0.5);
}

TEST_CASE_FIXTURE(Fixture, "luwu_decimals_with_a_leading_digit_and_dots_that_arent_numbers_parse")
{
    ScopedFastFlag sff{FFlag::LuwuDecimalsNeedLeadingZero, true};

    ParseResult result = tryParse(R"(
local t = { x = 0.5 }
local a, b = "a", "b"
local function f(...)
    return 0.5, 5., 1e3, t.x, a..b, 1 .. 2, ...
end
)");
    CHECK(result.errors.empty());
}

TEST_CASE("leading_dot_number_fix_adds_the_zero")
{
    ScopedFastFlag luwuDecimalsNeedLeadingZero{FFlag::LuwuDecimalsNeedLeadingZero, true};

    checkParseFix("Replace '.5' with '0.5'", "local x = .5", "local x = 0.5");
}

TEST_CASE_FIXTURE(Fixture, "luau_and_lua_modules_accept_decimals_without_a_leading_zero")
{
    ScopedFastFlag sff{FFlag::LuwuDecimalsNeedLeadingZero, true};

    for (Language language : {Language::Luau, Language::Lua})
    {
        ParseOptions options;
        options.language = language;

        ParseResult result = tryParse("x = .25\nreturn .5, .5e3, -.5", options);
        CHECK(result.errors.empty());
    }
}

TEST_CASE_FIXTURE(Fixture, "luwu_decimals_need_a_leading_zero_flag_off")
{
    ScopedFastFlag sff{FFlag::LuwuDecimalsNeedLeadingZero, false};

    ParseResult result = tryParse("x = .25\nreturn .5, .5e3, -.5");
    CHECK(result.errors.empty());
}

TEST_CASE_FIXTURE(BuiltinsFixture, "typing_decimals_needs_no_cascade")
{
    ScopedFastFlag sff{FFlag::LuwuDecimalsNeedLeadingZero, true};

    const char* const after = R"(
local unrelated = 1
print(unrelated + 1)
)";

    checkTypewriting(*this, "", "local x = 0.5", after);
    checkTypewriting(*this, "", "local y = 1 + 0.25 * 2", after);

    // `.5` gets only its parse error: no type errors or lints in the code after it
    const std::string source = std::string("local y = .5\nprint(y + 1)") + after;
    CheckResult result = check(source);
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(get<SyntaxError>(result.errors[0]));
    CHECK(lint(source).warnings.empty());
}

TEST_CASE_FIXTURE(Fixture, "parenthesized_value_list_is_one_error")
{
    ParseResult result = tryParse(R"(
local function foo(): (boolean, string)
    if true then
        return (false, "")
    end
    local pair = (1, 2)
    return true, ""
end
return foo
)");

    REQUIRE_EQ(result.errors.size(), 2);
    CHECK_EQ(result.errors[0].getMessage(), "Remove the parentheses to return several values");
    CHECK_EQ(result.errors[0].getLocation(), Location(Position(3, 15), Position(3, 26)));
    CHECK_EQ(result.errors[1].getMessage(), "Remove the parentheses to use several values, or write '{ ... }' to make a table");
    CHECK_EQ(result.errors[1].getLocation(), Location(Position(5, 17), Position(5, 23)));
}

TEST_CASE("parenthesized_value_list_fixes")
{
    checkParseFix("Replace '(1, 2)' with '1, 2'", "local function f() return (1, 2) end", "local function f() return 1, 2 end");
    checkParseFix("Replace '(1, 2)' with '1, 2'", "local a, b = (1, 2)", "local a, b = 1, 2");
    checkParseFix("Replace '(1, 2)' with '{1, 2}'", "local pair = (1, 2)", "local pair = {1, 2}");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "typing_a_parenthesized_return_list")
{
    const char* before = "local function foo(): (boolean, string)\n    if math.random() > 0.5 then\n        ";
    const char* after = "\n    end\n    return true, \"\"\nend\nprint(foo())\n";
    checkTypewriting(*this, before, "return (false, \"\")", after);
}

// Luwu Destructuring (rfcs/destructuring.md)

static AstStatLocal* destructuredLocal(AstStatBlock* block, size_t index)
{
    REQUIRE(index < block->body.size);
    AstStatLocal* local = block->body.data[index]->as<AstStatLocal>();
    REQUIRE(local);
    REQUIRE_EQ(local->vars.size, 1);
    REQUIRE_EQ(local->values.size, 1);
    return local;
}

// `local` of `name` whose value is `<object>.<key>`, with `object` the first var of `from`
static void checkFieldRead(AstStatLocal* local, const char* name, AstStatLocal* from, const char* key)
{
    CHECK_EQ(std::string(local->vars.data[0]->name.value), name);
    AstExprIndexName* read = local->values.data[0]->as<AstExprIndexName>();
    REQUIRE(read);
    CHECK_EQ(std::string(read->index.value), key);
    AstExprLocal* object = read->expr->as<AstExprLocal>();
    REQUIRE(object);
    CHECK_EQ(object->local, from->vars.data[0]);
}

TEST_CASE_FIXTURE(Fixture, "destructuring_desugars_to_one_local_per_binding")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    AstStatBlock* block = parse(R"(
        const fs.{readfile as rf, path} = require("@std/fs")
    )");

    REQUIRE_EQ(block->body.size, 3);

    AstStatLocal* whole = destructuredLocal(block, 0);
    CHECK_EQ(std::string(whole->vars.data[0]->name.value), "fs");
    CHECK(whole->values.data[0]->is<AstExprCall>());
    CHECK(whole->isConst);
    CHECK(whole->vars.data[0]->isConst);
    CHECK(whole->destructuredFrom == nullptr);

    AstStatLocal* rf = destructuredLocal(block, 1);
    checkFieldRead(rf, "rf", whole, "readfile");
    CHECK(rf->vars.data[0]->isConst);
    CHECK_EQ(rf->destructuredFrom, whole);

    AstStatLocal* path = destructuredLocal(block, 2);
    checkFieldRead(path, "path", whole, "path");
    CHECK_EQ(path->destructuredFrom, whole);
}

TEST_CASE_FIXTURE(Fixture, "destructuring_without_a_name_binds_the_value_to_a_hidden_local")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    AstStatBlock* block = parse(R"(
        local .{x, y} = t
    )");

    REQUIRE_EQ(block->body.size, 3);
    AstStatLocal* hidden = destructuredLocal(block, 0);
    CHECK_EQ(std::string(hidden->vars.data[0]->name.value), kDestructuredLocalName);
    CHECK(!hidden->isConst);
    checkFieldRead(destructuredLocal(block, 1), "x", hidden, "x");
    checkFieldRead(destructuredLocal(block, 2), "y", hidden, "y");
}

TEST_CASE_FIXTURE(Fixture, "destructuring_nests_depth_first_in_source_order")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    // `tar as .{...}` doesn't bind `tar`; `a.{...}` binds `a`
    AstStatBlock* block = parse(R"(
        const .{tar as .{gz as targz}, a.{b}, zip} = archive
    )");

    REQUIRE_EQ(block->body.size, 6);
    AstStatLocal* value = destructuredLocal(block, 0);
    AstStatLocal* tar = destructuredLocal(block, 1);
    checkFieldRead(tar, kDestructuredLocalName, value, "tar");
    checkFieldRead(destructuredLocal(block, 2), "targz", tar, "gz");
    AstStatLocal* a = destructuredLocal(block, 3);
    checkFieldRead(a, "a", value, "a");
    checkFieldRead(destructuredLocal(block, 4), "b", a, "b");
    checkFieldRead(destructuredLocal(block, 5), "zip", value, "zip");
    CHECK_EQ(destructuredLocal(block, 5)->destructuredFrom, value);
}

TEST_CASE_FIXTURE(Fixture, "destructuring_const_is_told_apart_from_indexing_a_global_named_const")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    AstStatBlock* block = parse(R"(
        const .{x} = t
        const.y = 1
    )");

    REQUIRE_EQ(block->body.size, 3);
    CHECK(destructuredLocal(block, 0)->isConst);
    checkFieldRead(destructuredLocal(block, 1), "x", destructuredLocal(block, 0), "x");
    CHECK(block->body.data[2]->is<AstStatAssign>());
}

TEST_CASE_FIXTURE(Fixture, "destructuring_annotation_types_the_whole_value")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    AstStatBlock* block = parse(R"(
        const fs.{path}: FsLib = require("@std/fs")
    )");

    REQUIRE_EQ(block->body.size, 2);
    CHECK(destructuredLocal(block, 0)->vars.data[0]->annotation != nullptr);
    CHECK(destructuredLocal(block, 1)->vars.data[0]->annotation == nullptr);
}

static std::string annotationOf(AstStatLocal* local)
{
    AstTypeReference* reference = local->vars.data[0]->annotation ? local->vars.data[0]->annotation->as<AstTypeReference>() : nullptr;
    return reference ? reference->name.value : "(none)";
}

TEST_CASE_FIXTURE(Fixture, "destructuring_annotation_follows_the_binding_it_types")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    // leaf, renamed leaf, a nested pattern's value, a pattern after `as`, the whole value
    AstStatBlock* block = parse(R"(
        local .{x: number, y as py: string, pos.{a}: Vec2, tar as .{gz}: Archive}: Whole = t
    )");

    REQUIRE_EQ(block->body.size, 7);
    CHECK_EQ(annotationOf(destructuredLocal(block, 0)), "Whole");
    CHECK_EQ(annotationOf(destructuredLocal(block, 1)), "number");
    CHECK_EQ(annotationOf(destructuredLocal(block, 2)), "string");
    CHECK_EQ(std::string(destructuredLocal(block, 2)->vars.data[0]->name.value), "py");
    CHECK_EQ(annotationOf(destructuredLocal(block, 3)), "Vec2");
    CHECK_EQ(annotationOf(destructuredLocal(block, 4)), "(none)");
    CHECK_EQ(annotationOf(destructuredLocal(block, 5)), "Archive");
    CHECK_EQ(std::string(destructuredLocal(block, 5)->vars.data[0]->name.value), kDestructuredLocalName);
    CHECK_EQ(annotationOf(destructuredLocal(block, 6)), "(none)");

    // a table type after `:` is still just a type
    AstStatBlock* tableTyped = parse("local .{i: {number}, am} = t");
    REQUIRE_EQ(tableTyped->body.size, 3);
    CHECK(destructuredLocal(tableTyped, 1)->vars.data[0]->annotation->is<AstTypeTable>());
}

TEST_CASE_FIXTURE(Fixture, "destructuring_trailing_semicolon_belongs_to_the_last_binding")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    AstStatBlock* block = parse(R"(
        local .{a, b} = t; print(a)
    )");

    REQUIRE_EQ(block->body.size, 4);
    CHECK(!block->body.data[0]->hasSemicolon);
    CHECK(block->body.data[2]->hasSemicolon);
    CHECK(block->body.data[3]->is<AstStatExpr>());
}

// Every mistake below gets exactly one error, naming a form that works
static void matchOnlyDestructuringError(Fixture& fixture, const std::string& source, const std::string& message)
{
    ParseResult result = fixture.tryParse(source);
    INFO(source);
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.errors[0].getMessage(), message);
}

TEST_CASE_FIXTURE(Fixture, "destructuring_parse_errors")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    matchOnlyDestructuringError(*this, "local .{} = t", "A destructuring pattern needs at least one field");
    matchOnlyDestructuringError(*this, "local .{x}", "Expected '=' and a value after the destructuring pattern");
    matchOnlyDestructuringError(*this, "local .{x} = a, b", "A destructuring declaration takes exactly one value");
    matchOnlyDestructuringError(*this, "local .{x as} = t", "Expected a name or '.{' after 'as', got '}'");
    matchOnlyDestructuringError(*this, "@deprecated local .{x} = t", "Attributes can't be applied to a destructuring declaration");
}

// Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md)
TEST_CASE_FIXTURE(Fixture, "positional_fields_give_each_field_its_position")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuNamelessFields, true},
    };

    AstStatBlock* stat = parse(R"(
class FileNotFound(position(none) context, position(2) reason)
    position(1) path = context
end
class NextNumber(previous: number)
    1 = previous + 1
end
class Name
    position(1) first
    2
    const position(3) middle
end
class Row(public 1: unknown, public 2: number) end
class Cat(name: string)
    static position(1) name = "Cat"
end
x.1 = 2
)");
    REQUIRE(stat);
    REQUIRE(stat->body.size == 6);

    auto positionsOf = [&](size_t i)
    {
        AstStatClass* cls = stat->body.data[i]->as<AstStatClass>();
        REQUIRE(cls);
        std::vector<std::string> names;
        for (const AstClassPosition& position : AstClassPositions(*cls).objects)
            names.push_back(position.name.value ? position.name.value : "");
        return names;
    };

    CHECK(positionsOf(0) == std::vector<std::string>{"path", "reason"});
    CHECK(positionsOf(1) == std::vector<std::string>{"1"});
    CHECK(positionsOf(2) == std::vector<std::string>{"first", "2", "middle"});
    CHECK(positionsOf(3) == std::vector<std::string>{"1", "2"});
    // the static member is separate from the parameter's object field
    CHECK(positionsOf(4) == std::vector<std::string>{"name"});
    CHECK(AstClassPositions(*stat->body.data[4]->as<AstStatClass>()).values.size() == 1);

    AstStatClass* fileNotFound = stat->body.data[0]->as<AstStatClass>();
    REQUIRE(fileNotFound->primaryConstructor);
    const AstClassPrimaryConstructorParamQualifiers& context = fileNotFound->primaryConstructor->argsQualifiers.data[0];
    REQUIRE(context.positionModifier);
    CHECK(!context.positionModifier->position);

    // a position is written like a field
    CHECK(stat->body.data[5]->is<AstStatAssign>());
}

TEST_CASE_FIXTURE(Fixture, "positional_fields_parse_errors")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuNamelessFields, true},
    };

    auto errorsOf = [&](const std::string& source)
    {
        ParseResult result = tryParse(source);
        std::vector<std::string> messages;
        for (const ParseError& error : result.errors)
            messages.push_back(error.getMessage());
        return messages;
    };

    CHECK(
        errorsOf("class Skipper position(1) first: string position(3) last: number end") ==
        std::vector<std::string>{"This class skips position 2", "This field 'last' with 'position(3)' skips position 2"}
    );
    CHECK(
        errorsOf("class SkippingMore 1: string 2 = 'hi' 10: number end") ==
        std::vector<std::string>{"This class skips positions 3 to 9", "This field '10' skips positions 3 to 9"}
    );
    CHECK(
        errorsOf("class P(position(none) a, b) end") ==
        std::vector<std::string>{
            "Add 'position(n)' or 'position(none)' to 'b': when one parameter has a position modifier, every parameter needs one"
        }
    );
    CHECK(
        errorsOf("trait Animal own 1 = 'Cat' 2 = 'Walrus' own 3 = 'Dog' end") ==
        std::vector<std::string>{"This trait skips its own position 2", "This field '3' skips position 2"}
    );
    CHECK(errorsOf("class C position(1) a position(1) b end") == std::vector<std::string>{"Field 'b' can't have position 1: field 'a' already has it"});
    CHECK(
        errorsOf("class Cat shared position(1) class_name: string position(1) cat_name: string end") ==
        std::vector<std::string>{"Field 'cat_name' can't have position 1: field 'class_name' already has it"}
    );
    CHECK(
        errorsOf("class MissingEdge position(1): string end") ==
        std::vector<std::string>{"Did you forget this field's name? To define a nameless field, use '1: string' syntax instead"}
    );
    CHECK(
        errorsOf("class M position(1) 1: string end") ==
        std::vector<std::string>{"Remove this 'position' modifier, the name of a positional-only field is just its position '1'"}
    );
    CHECK(
        errorsOf("class Confused position(3) 1: string end") ==
        std::vector<std::string>{"A numerical field's name is its position and may not be overridden by the 'position' modifier"}
    );
    CHECK(
        errorsOf("class Tasks 1_laundry: boolean end") ==
        std::vector<std::string>{"Expected identifier or valid numerical position when parsing class field name, got '1_laundry'"}
    );
    CHECK(errorsOf("class C position(1) function f(self) end end") == std::vector<std::string>{"Remove 'position(n)': functions can't have positions"});
    CHECK(
        errorsOf("class C position(0) a end") ==
        std::vector<std::string>{"Position 0 is a symbol's field; positions in a class or trait start at 1"}
    );
    CHECK(
        errorsOf("class Row(1: unknown) end") ==
        std::vector<std::string>{"Give the numerical field '1' an access specifier, 'public 1' or 'private 1', to make it a parameter"}
    );
    CHECK(errorsOf("const 1 = 2").size() > 0);
}

TEST_CASE("positional_field_error_fixes")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag luwuTraits{FFlag::LuwuTraits, true};
    ScopedFastFlag luwuNestedDeclarations{FFlag::DebugLuwuNestedDeclarations, true};
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};
    ScopedFastFlag luwuNamelessFields{FFlag::DebugLuwuNamelessFields, true};

    checkParseFix(
        "Remove 'position(1)'",
        R"(
        trait A(position(1) x: number)
        end
    )",
        R"(
        trait A(x: number)
        end
    )"
    );
    checkParseFix(
        "Remove 'position(1)'",
        R"(
        class A
            position(1) 1: number
        end
    )",
        R"(
        class A
            1: number
        end
    )"
    );
    checkParseFix(
        "Remove 'position(1)'",
        R"(
        class A
            position(1) type T = number
        end
    )",
        R"(
        class A
            type T = number
        end
    )"
    );
    checkParseFix(
        "Remove 'position(1)'",
        R"(
        class A
            position(1) function f() end
        end
    )",
        R"(
        class A
            function f() end
        end
    )"
    );
    checkParseFix(
        "Insert 'expect'",
        R"(
        trait A
            position(1) x: number
        end
    )",
        R"(
        trait A
            expect position(1) x: number
        end
    )"
    );
    checkParseFix(
        "Replace 'position(1)' with '1'",
        R"(
        class A
            position(1): string
            b: number
        end
    )",
        R"(
        class A
            1: string
            b: number
        end
    )"
    );
}

TEST_CASE_FIXTURE(Fixture, "numerical_fields_need_their_flag")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuNamelessFields, false},
    };

    // without the flag a number is no field name, as before
    ParseResult result = tryParse("class Edge 1: string end");
    REQUIRE(result.errors.size() >= 1);
    CHECK(result.errors[0].getMessage() == "Expected identifier when parsing class field name, got '1'");
}

TEST_CASE_FIXTURE(Fixture, "positional_fields_typewriting")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuNamelessFields, true},
    };

    checkTypewriting(*this, "class Cat\n    ", "public position(1) name: string", "\nend\n");
    checkTypewriting(*this, "class Edge\n    ", "1: string", "\nend\n");
    checkTypewriting(*this, "class FileNotFound(", "position(none) context: string", ")\nend\n");
    // the second parameter's modifier is reported missing until it's typed, as the only error
    checkTypewriting(*this, "class FileNotFound(position(none) context: string, ", "position(1) path: string", ")\nend\n");
}

TEST_CASE_FIXTURE(Fixture, "destructuring_pattern_ends_at_a_stray_closing_bracket")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    // Skipping a malformed field stops at a closer without consuming it, so a closer that isn't the pattern's ends it
    const char* sources[] = {
        "local {)",
        "local .{x] = t",
        "local t.(} = t",
        "local t.[x) = t",
        "local .{a.{)}} = t",
        "local .{a.(})} = t",
        "type T.{)} = x",
    };
    for (const char* source : sources)
    {
        INFO(source);
        ParseResult result = tryParse(source);
        CHECK(!result.errors.empty());
    }
}

TEST_CASE_FIXTURE(Fixture, "exported_destructuring_exports_every_name_it_binds")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuDestructuring, true}, {FFlag::LuauExportValueSyntax, true}};

    AstStatBlock* block = parse(R"(
        export .{x, y} = t
        export m.{z} = t
        export .{w} = t
    )");

    // The hidden local of an unnamed pattern isn't exported; every name the declaration binds is
    REQUIRE_EQ(block->body.size, 7);
    const bool exported[] = {false, true, true, true, true, false, true};
    for (size_t i = 0; i < 7; ++i)
    {
        AstStatLocal* local = destructuredLocal(block, i);
        INFO(i);
        CHECK(local->isExported);
        CHECK(local->isConst);
        CHECK_EQ(local->vars.data[0]->isExported, exported[i]);
    }

    // `export .{w} = t` is const, with no keyword after `export`
    CHECK(!destructuredLocal(block, 5)->keywordLocation);
}

// Luwu Tags (rfcs/tags.md): `x.0` reads a tag's field, which can't be changed
TEST_CASE_FIXTURE(Fixture, "a_tag_field_cant_be_assigned")
{
    ScopedFastFlag flags[2]{{FFlag::LuwuDestructuring, true}, {FFlag::DebugLuwuTags, true}};

    const std::string message = "Can't assign to '.0': a tag's field can't be changed";
    matchOnlyDestructuringError(*this, "x.0 = 1", message);
    matchOnlyDestructuringError(*this, "x.0 += 1", message);
    matchOnlyDestructuringError(*this, "local a\na, x.0 = 1, 2", message);
    CHECK(tryParse("local v = x.0").errors.empty());
}

TEST_CASE_FIXTURE(Fixture, "destructuring_mistakes_get_one_error_that_names_the_fix")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    // JavaScript habits
    matchOnlyDestructuringError(*this, "local {x, y} = t", "Destructuring needs a '.' before '{': 'local .{x, y} = t'");
    matchOnlyDestructuringError(*this, "local .{x: number as y} = t", "An annotation goes after the name it types: 'x as y: T'");
    matchOnlyDestructuringError(*this, "local .{...rest} = t", "Destructuring has no rest pattern; bind the value with a name to keep the rest: 'local t.{x} = ...'");
    matchOnlyDestructuringError(
        *this, "local .{x = 1, y} = t", "Destructured fields can't have default values: a missing field is nil, or whatever the value's '__index' gives"
    );

    // Keys other than names
    matchOnlyDestructuringError(*this, "local .{\"x\"} = t", "A string key goes in brackets: '[\"key\"] as name'");
    matchOnlyDestructuringError(*this, "local .{[1]} = t", "Bind a key in brackets to a name with 'as': '[key] as name'");
    matchOnlyDestructuringError(*this, "local .{1} = t", "Bind a position to a name with 'as': '5 as name'");
    matchOnlyDestructuringError(*this, "local .{0 as x} = t", "Positions start at 1");
    matchOnlyDestructuringError(*this, "local .{1.5 as x} = t", "A position is a whole number, like '5'");

    // Positions read with `x.1`
    matchOnlyDestructuringError(*this, "local v = x.0", "Positions start at 1");
    matchOnlyDestructuringError(*this, "local v = x.01", "Write the position without leading zeros");
    matchOnlyDestructuringError(*this, "local v = x.1e2", "A position is a whole number, like 'x.1'");
    matchOnlyDestructuringError(
        *this, "local v = x.300", "Positions past 255 can't be written this way; read a larger one from a bundle with '[300]'"
    );

    // A path instead of a nested pattern
    matchOnlyDestructuringError(
        *this, "local .{tar.gz} = t", "To take 'gz' out of 'tar', write 'tar.{gz}' to bind both, or 'tar as .{gz}' to bind only 'gz'"
    );
    matchOnlyDestructuringError(*this, "local .{.{x}} = t", "A nested pattern needs the field it destructures: 'field.{...}' or 'field as .{...}'");
    // Found by fuzzing: this recovery path used to leave the field with nothing to bind to
    matchOnlyDestructuringError(*this, "local .{fs as .x} = t", "To take 'x' out of 'fs', write 'fs.{x}' to bind both, or 'fs as .{x}' to bind only 'x'");

    // Punctuation
    matchOnlyDestructuringError(*this, "local .{x y} = t", "Expected ',' between destructured fields, got 'y'");
    matchOnlyDestructuringError(*this, "local .{x as (function() end)()} = t", "Expected a name or '.{' after 'as', got '('");

    // Missing keyword, and patterns where only names go
    matchOnlyDestructuringError(*this, ".{x} = t", "Destructuring declares new locals; start it with 'local' or 'const'");
    matchOnlyDestructuringError(*this, "fs.{path} = t", "Destructuring declares new locals; start it with 'local' or 'const'");
    matchOnlyDestructuringError(*this, "local a, .{b} = t", "A destructuring pattern has to be the only binding in its declaration");
    matchOnlyDestructuringError(
        *this, "local function f(.{x}) end", "Destructuring isn't supported in function parameters; destructure the parameter in the body"
    );
}

// Luwu Destructuring (rfcs/destructuring.md): `.{x, y = v}` builds `{x = x, y = v}`
TEST_CASE_FIXTURE(Fixture, "dot_tables_name_their_fields_after_bare_names")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    AstStatBlock* block = parse(R"(
local x = 1
return .{x, y = 2, z}
    )");
    REQUIRE(block);
    REQUIRE_EQ(block->body.size, 2);

    AstStatReturn* ret = block->body.data[1]->as<AstStatReturn>();
    REQUIRE(ret);
    REQUIRE_EQ(ret->list.size, 1);
    AstExprTable* table = ret->list.data[0]->as<AstExprTable>();
    REQUIRE(table);
    CHECK(table->luwuOnly);
    REQUIRE_EQ(table->items.size, 3);

    const char* keys[] = {"x", "y", "z"};
    for (size_t i = 0; i < 3; ++i)
    {
        const AstExprTable::Item& item = table->items.data[i];
        CHECK(item.kind == AstExprTable::Item::Kind::Record);
        AstExprConstantString* key = item.key->as<AstExprConstantString>();
        REQUIRE(key);
        CHECK_EQ(std::string(key->value.data, key->value.size), keys[i]);
    }

    // a bare name reads the local or global of that name
    CHECK(table->items.data[0].value->is<AstExprLocal>());
    CHECK(table->items.data[1].value->is<AstExprConstantNumber>());
    CHECK(table->items.data[2].value->is<AstExprGlobal>());
}

// Luwu Destructuring (rfcs/destructuring.md): `f.{x}` is a call like `f{x = x}`, except where a statement starting
// with it is a destructuring declaration missing its keyword
TEST_CASE_FIXTURE(Fixture, "dot_tables_are_call_arguments")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    AstStatBlock* block = parse(R"(
local c = Color .{r, g}
register.{name, handler}
obj:configure .{width}
local nested = make.{inner = wrap.{a}}
    )");
    REQUIRE(block);
    REQUIRE_EQ(block->body.size, 4);

    AstStatLocal* local = block->body.data[0]->as<AstStatLocal>();
    REQUIRE(local);
    REQUIRE_EQ(local->values.size, 1);
    AstExprCall* call = local->values.data[0]->as<AstExprCall>();
    REQUIRE(call);
    REQUIRE_EQ(call->args.size, 1);
    CHECK(call->args.data[0]->is<AstExprTable>());

    AstStatExpr* statement = block->body.data[1]->as<AstStatExpr>();
    REQUIRE(statement);
    CHECK(statement->expr->is<AstExprCall>());

    AstStatExpr* method = block->body.data[2]->as<AstStatExpr>();
    REQUIRE(method);
    AstExprCall* methodCall = method->expr->as<AstExprCall>();
    REQUIRE(methodCall);
    CHECK(methodCall->self);

    // `fs.{path} = t` is still a declaration missing 'local'
    matchOnlyDestructuringError(*this, "fs.{path} = t", "Destructuring declares new locals; start it with 'local' or 'const'");
    matchOnlyDestructuringError(*this, "fs.{path}: Fs = t", "Destructuring declares new locals; start it with 'local' or 'const'");
}

TEST_CASE_FIXTURE(Fixture, "dot_table_mistakes_get_one_error_that_names_the_fix")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    matchOnlyDestructuringError(
        *this, "local t = .{a as b}", "'as' renames only when destructuring; to build the field 'b' from 'a', write 'b = a'"
    );
    for (const char* source : {"local t = .{1}", "local t = .{self.x}", "local t = .{f()}", "local t = .{[k] = v}"})
        matchOnlyDestructuringError(*this, source, "Fields in '.{...}' are names or 'key = value'; use '{...}' for list items and '[key]' fields");
    matchOnlyDestructuringError(*this, "local t = .{a b}", "Expected ',' after table constructor element");
}

// Luwu Destructuring (rfcs/destructuring.md): a `.` with no `{` after it yet is one error, and the next line still parses
TEST_CASE_FIXTURE(Fixture, "a_bare_dot_is_a_dot_table_missing_its_brace")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    ParseResult result = tryParse(R"(
local cat = .
local unrelated = 1
)");
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.errors[0].getMessage(), "Expected '{' after '.': '.{x, y}' builds a table from the locals 'x' and 'y'");
    REQUIRE_EQ(result.root->body.size, 2);
}

// Luwu Destructuring (rfcs/destructuring.md): a `const` on the line after an unclosed `.{` ends the table, and the one
// error is the missing `}`. Read as the table's next field, it would be an error that consumes nothing, repeated until
// the parser runs out of memory.
TEST_CASE_FIXTURE(Fixture, "a_const_below_an_unclosed_dot_table_ends_it")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    ParseResult result = tryParse("const y = 2\nlocal t = .{\n    y\nconst x = 1\n");
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK(result.errors[0].getMessage().find("Expected '}'") == 0);
    REQUIRE_EQ(result.root->body.size, 3);
    CHECK(result.root->body.data[2]->is<AstStatLocal>());
}

TEST_CASE_FIXTURE(Fixture, "dot_tables_need_luwu_destructuring")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, false};

    ParseResult result = tryParse("local t = .{x}");
    REQUIRE_EQ(result.errors.size(), 1);
    CHECK_EQ(result.errors[0].getMessage(), "attempt to use disabled Luwu feature '.{...}' table constructors; enable via FFlag 'LuwuDestructuring'");
}

TEST_CASE_FIXTURE(Fixture, "destructuring_for_in_bindings_start_the_body_with_their_fields")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    AstStatBlock* block = parse(R"(
        for _, .{name, age as years} in people do
            print(name, years)
        end
        for i, entry.{kind} in entries do
            print(entry)
        end
    )");

    REQUIRE_EQ(block->body.size, 2);

    AstStatForIn* unnamed = block->body.data[0]->as<AstStatForIn>();
    REQUIRE(unnamed);
    CHECK(unnamed->luwuOnly);
    REQUIRE_EQ(unnamed->destructure.size, 2);
    CHECK(!unnamed->destructure.data[0]);
    REQUIRE(unnamed->destructure.data[1]);
    AstLocal* hidden = unnamed->vars.data[1];
    CHECK_EQ(std::string(hidden->name.value), kDestructuredLocalName);
    CHECK_EQ(unnamed->destructure.data[1]->local, hidden);

    // the body starts with the fields, read from the loop variable
    REQUIRE_EQ(unnamed->body->body.size, 3);
    AstStatLocal* name = unnamed->body->body.data[0]->as<AstStatLocal>();
    AstStatLocal* years = unnamed->body->body.data[1]->as<AstStatLocal>();
    REQUIRE(name);
    REQUIRE(years);
    CHECK(name->destructuredFromLoop);
    CHECK(name->isDesugaredField());
    CHECK(name->luwuOnly);
    CHECK_EQ(std::string(years->vars.data[0]->name.value), "years");
    AstExprIndexName* read = name->values.data[0]->as<AstExprIndexName>();
    REQUIRE(read);
    REQUIRE(read->expr->is<AstExprLocal>());
    CHECK_EQ(read->expr->as<AstExprLocal>()->local, hidden);

    AstStatForIn* named = block->body.data[1]->as<AstStatForIn>();
    REQUIRE(named);
    REQUIRE_EQ(named->vars.size, 2);
    CHECK_EQ(std::string(named->vars.data[1]->name.value), "entry");
    REQUIRE_EQ(named->body->body.size, 2);
    CHECK(named->body->body.data[0]->as<AstStatLocal>()->destructuredFromLoop);
}

TEST_CASE_FIXTURE(Fixture, "destructuring_a_numeric_for_variable_gets_one_error")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    matchOnlyDestructuringError(
        *this, "for .{x} = 1, 2 do end", "A numeric 'for' loop's variable is a number; only 'for ... in' bindings can be destructured"
    );
}

TEST_CASE_FIXTURE(Fixture, "type_destructuring_desugars_to_one_alias_per_type")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    AstStatBlock* block = parse(R"(
        type .{Metadata, Entry as FileEntry} = fs
        export type .{Box} = fs
    )");

    REQUIRE_EQ(block->body.size, 3);

    AstStatTypeAlias* first = block->body.data[0]->as<AstStatTypeAlias>();
    AstStatTypeAlias* renamed = block->body.data[1]->as<AstStatTypeAlias>();
    AstStatTypeAlias* exported = block->body.data[2]->as<AstStatTypeAlias>();
    REQUIRE(first);
    REQUIRE(renamed);
    REQUIRE(exported);

    // the first spans the declaration and holds its source form; the rest point back to it
    REQUIRE(first->destructure);
    CHECK_EQ(first->location, Location{{1, 8}, {1, 49}});
    CHECK_EQ(std::string(first->destructure->module.value), "fs");
    REQUIRE_EQ(first->destructure->fields.size, 2);
    CHECK(!first->destructure->fields.data[0].asLocation);
    CHECK(first->destructure->fields.data[1].asLocation);
    CHECK_EQ(first->destructure->fields.data[1].alias, renamed);
    CHECK_EQ(renamed->destructuredFrom, first);
    CHECK(first->luwuOnly);
    CHECK(renamed->luwuOnly);

    // `type FileEntry = fs.Entry`
    CHECK_EQ(std::string(renamed->name.value), "FileEntry");
    CHECK_EQ(renamed->generics.size, 0);
    AstTypeReference* reference = renamed->destructuredReference();
    REQUIRE(reference);
    REQUIRE(reference->prefix);
    CHECK_EQ(std::string(reference->prefix->value), "fs");
    CHECK_EQ(std::string(reference->name.value), "Entry");
    CHECK(!reference->hasParameterList);

    CHECK(exported->exported);
    CHECK_EQ(std::string(exported->name.value), "Box");
    CHECK(exported->destructure);
}

// `type .{Age} = hub.t` reads from a module `hub` exports: its alias's prefix is the whole path
TEST_CASE_FIXTURE(Fixture, "type_destructuring_reads_from_a_path_to_a_module")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    AstStatBlock* block = parse(R"(
        type .{Age} = hub.t
        type .{Name} = hub.a.b
    )");

    REQUIRE_EQ(block->body.size, 2);
    for (size_t i = 0; i < 2; ++i)
    {
        AstStatTypeAlias* alias = block->body.data[i]->as<AstStatTypeAlias>();
        REQUIRE(alias);
        AstTypeReference* reference = alias->destructuredReference();
        REQUIRE(reference);
        REQUIRE(reference->prefix);
        CHECK_EQ(std::string(reference->prefix->value), i == 0 ? "hub.t" : "hub.a.b");
        CHECK_EQ(std::string(alias->destructure->module.value), i == 0 ? "hub.t" : "hub.a.b");
    }
}

TEST_CASE_FIXTURE(Fixture, "type_destructuring_mistakes_get_one_error_that_names_the_fix")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    matchOnlyDestructuringError(*this, "type fs.{A} = fs", "A type destructuring declares only the types; drop 'fs' before '.{'");
    matchOnlyDestructuringError(*this, "type .{A} = fs<number>", "A type destructuring reads types from a required module: 'type .{A, B} = module'");
    matchOnlyDestructuringError(*this, "type .{A} = fs | other", "A type destructuring reads types from a required module: 'type .{A, B} = module'");
    matchOnlyDestructuringError(
        *this, "type .{A} = { x: number }", "A type destructuring reads types from a required module: 'type .{A, B} = module'"
    );
    matchOnlyDestructuringError(
        *this, "type .{inner.{A}} = fs", "A type destructuring can't nest; list the module's types directly: 'type .{A, B} = module'"
    );
    matchOnlyDestructuringError(*this, "type .{A: number} = fs", "A destructured type takes no annotation: 'type .{A, B} = module'");
    matchOnlyDestructuringError(*this, "type .{5 as A} = fs", "A type destructuring reads each type by its name: 'type .{A, B} = module'");
    matchOnlyDestructuringError(*this, "type .{[k] as A} = fs", "A type destructuring reads each type by its name: 'type .{A, B} = module'");
    matchOnlyDestructuringError(*this, "type .{A}", "Expected '=' and a module after the destructuring pattern: 'type .{A, B} = module'");
    matchOnlyDestructuringError(*this, "type .{} = fs", "A destructuring pattern needs at least one field");
}

// `local` of `name` whose value is element `position` of a positional pattern on the first var of `from`
static void checkElementRead(AstStatLocal* local, const char* name, AstStatLocal* from, double position)
{
    CHECK_EQ(std::string(local->vars.data[0]->name.value), name);
    AstExprIndexExpr* read = local->values.data[0]->as<AstExprIndexExpr>();
    REQUIRE(read);
    CHECK(read->positional);
    AstExprConstantNumber* index = read->index->as<AstExprConstantNumber>();
    REQUIRE(index);
    CHECK_EQ(index->value, position);
    AstExprLocal* object = read->expr->as<AstExprLocal>();
    REQUIRE(object);
    CHECK_EQ(object->local, from->vars.data[0]);
}

TEST_CASE_FIXTURE(Fixture, "long_position_chains_hit_the_recursion_limit")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};
    ScopedFastInt sfis{FInt::LuauRecursionLimit, 10};

    // the lexer reads `.1.1.1...` as one number
    std::string code = "local v = x";
    for (int i = 0; i < 20; i++)
        code += ".1";

    matchParseError(code, "Exceeded allowed recursion depth; simplify your expression to make the code compile");
}

TEST_CASE_FIXTURE(Fixture, "positional_destructuring_reads_each_element_by_position")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    AstStatBlock* block = parse(R"(
        const cat.(name, age) = Cat("Taz", 12)
    )");

    REQUIRE_EQ(block->body.size, 3);
    AstStatLocal* cat = destructuredLocal(block, 0);
    CHECK_EQ(std::string(cat->vars.data[0]->name.value), "cat");
    REQUIRE(cat->destructure);
    CHECK(cat->destructure->positional);
    checkElementRead(destructuredLocal(block, 1), "name", cat, 1);
    checkElementRead(destructuredLocal(block, 2), "age", cat, 2);
}

TEST_CASE_FIXTURE(Fixture, "positional_and_field_patterns_nest_in_each_other")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    AstStatBlock* block = parse(R"(
        local .(first, .(x, y), entry.{kind}) = t
        local .{pos as .(px, py)} = u
    )");

    REQUIRE_EQ(block->body.size, 11);
    AstStatLocal* value = destructuredLocal(block, 0);
    checkElementRead(destructuredLocal(block, 1), "first", value, 1);
    AstStatLocal* pair = destructuredLocal(block, 2);
    checkElementRead(pair, kDestructuredLocalName, value, 2);
    checkElementRead(destructuredLocal(block, 3), "x", pair, 1);
    checkElementRead(destructuredLocal(block, 4), "y", pair, 2);
    AstStatLocal* entry = destructuredLocal(block, 5);
    checkElementRead(entry, "entry", value, 3);
    checkFieldRead(destructuredLocal(block, 6), "kind", entry, "kind");

    AstStatLocal* pos = destructuredLocal(block, 8);
    checkFieldRead(pos, kDestructuredLocalName, destructuredLocal(block, 7), "pos");
    checkElementRead(destructuredLocal(block, 9), "px", pos, 1);
    checkElementRead(destructuredLocal(block, 10), "py", pos, 2);
}

TEST_CASE_FIXTURE(Fixture, "positional_destructuring_in_loop_bindings")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    AstStatBlock* block = parse(R"(
        for _, .(key, value) in pairs_list do end
    )");

    REQUIRE_EQ(block->body.size, 1);
    AstStatForIn* loop = block->body.data[0]->as<AstStatForIn>();
    REQUIRE(loop);
    REQUIRE_EQ(loop->destructure.size, 2);
    REQUIRE(loop->destructure.data[1]);
    CHECK(loop->destructure.data[1]->positional);
    REQUIRE_EQ(loop->body->body.size, 2);
}

TEST_CASE_FIXTURE(Fixture, "array_patterns_read_each_element_by_index")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    AstStatBlock* block = parse(R"(
        const list.[head, second] = t
    )");

    REQUIRE_EQ(block->body.size, 3);
    AstStatLocal* list = destructuredLocal(block, 0);
    REQUIRE(list->destructure);
    CHECK(list->destructure->array);
    CHECK(!list->destructure->positional);

    // an array element is an ordinary index, not a position
    for (size_t i = 1; i <= 2; ++i)
    {
        AstExprIndexExpr* read = destructuredLocal(block, i)->values.data[0]->as<AstExprIndexExpr>();
        REQUIRE(read);
        CHECK(!read->positional);
        AstExprConstantNumber* index = read->index->as<AstExprConstantNumber>();
        REQUIRE(index);
        CHECK_EQ(index->value, double(i));
    }
}

TEST_CASE_FIXTURE(Fixture, "destructuring_keys_in_brackets_and_positions")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    AstStatBlock* block = parse(R"(
        local .{["content-type"] as kind, [1] as head, 2 as age} = t
    )");

    REQUIRE_EQ(block->body.size, 4);
    AstStatLocal* value = destructuredLocal(block, 0);

    AstExprIndexExpr* kind = destructuredLocal(block, 1)->values.data[0]->as<AstExprIndexExpr>();
    REQUIRE(kind);
    CHECK(!kind->positional);
    CHECK(kind->index->is<AstExprConstantString>());

    AstExprIndexExpr* head = destructuredLocal(block, 2)->values.data[0]->as<AstExprIndexExpr>();
    REQUIRE(head);
    CHECK(!head->positional);

    checkElementRead(destructuredLocal(block, 3), "age", value, 2);
}

TEST_CASE_FIXTURE(Fixture, "positions_are_read_with_dot_numbers")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    AstStatBlock* block = parse(R"(
        local name = cat.1
        local nested = screen.1.2
        local spaced = t[1]
    )");

    REQUIRE_EQ(block->body.size, 3);
    AstExprIndexExpr* name = block->body.data[0]->as<AstStatLocal>()->values.data[0]->as<AstExprIndexExpr>();
    REQUIRE(name);
    CHECK(name->positional);

    // `.1.2` lexes as one number and reads two positions
    AstExprIndexExpr* outer = block->body.data[1]->as<AstStatLocal>()->values.data[0]->as<AstExprIndexExpr>();
    REQUIRE(outer);
    CHECK(outer->positional);
    CHECK_EQ(outer->index->as<AstExprConstantNumber>()->value, 2);
    AstExprIndexExpr* inner = outer->expr->as<AstExprIndexExpr>();
    REQUIRE(inner);
    CHECK(inner->positional);
    CHECK_EQ(inner->index->as<AstExprConstantNumber>()->value, 1);

    AstExprIndexExpr* spaced = block->body.data[2]->as<AstStatLocal>()->values.data[0]->as<AstExprIndexExpr>();
    REQUIRE(spaced);
    CHECK(!spaced->positional);
}

TEST_CASE_FIXTURE(Fixture, "patterns_after_is_refuse_a_glob")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuDestructuring, true}, {FFlag::DebugLuwuMatchExpressions, true}};
    std::string message = "Name the fields to read: a pattern after 'is' can't use '*'";

    matchOnlyDestructuringError(*this, "if p is P { * } then end", message);
    matchOnlyDestructuringError(*this, "if p is P { inner as .{ * } } then end", message);
    matchOnlyDestructuringError(*this, "match p case is P { * } then print(p) else print(1) end", message);

    std::string values = "Name the values to read: a pattern after 'is' can't use '*'";
    matchOnlyDestructuringError(*this, "if p is P(a, *) then end", values);
}

TEST_CASE_FIXTURE(Fixture, "array_pattern_mistakes_get_one_error_that_names_the_fix")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    matchOnlyDestructuringError(*this, "local .[] = t", "An array pattern needs at least one element");
    matchOnlyDestructuringError(
        *this, "local .[a as b] = t", "Remove 'as': array elements take the name written in their place, and 'as' only renames fields of '.{...}'"
    );
    matchOnlyDestructuringError(*this, "local .[a b] = t", "Expected ',' or ']' after an array element, got 'b'");
    matchOnlyDestructuringError(
        *this, "local .[a, ...] = t", "Destructuring has no rest pattern; bind the value with a name to keep the rest: 'local t.[x] = ...'"
    );
}

LUAU_FASTFLAG(DebugLuwuBundles)
LUAU_FASTFLAG(DebugLuwuBuiltinClasses)

// Luwu bundles: a value list in parentheses was usually meant as a bundle
TEST_CASE_FIXTURE(Fixture, "parenthesized_value_list_suggests_a_bundle")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuDestructuring, true}, {FFlag::DebugLuwuBundles, true}};

    checkParseFix("Insert '.'", "local pair = (1, 2)", "local pair = .(1, 2)");
    checkParseFix("Replace '(1, 2)' with '1, 2'", "local a, b = (1, 2)", "local a, b = 1, 2");

    ParseResult result = tryParse(R"(
local pair = (1, 2)
local function f(): (number, number)
    return (1, 2)
end
return pair, f
)");

    REQUIRE_EQ(result.errors.size(), 2);
    CHECK_EQ(result.errors[0].getMessage(), "Put a '.' before the parentheses to make a bundle, or remove them to use several values");
    CHECK_EQ(result.errors[1].getMessage(), "Remove the parentheses to return several values");
}

// Luwu bundles: `.(a, b)` where a value goes is `bundle.pack(a, b)`, and it takes 0 to 1024 values
TEST_CASE_FIXTURE(Fixture, "dot_positional_values_build_bundles")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuDestructuring, true}, {FFlag::DebugLuwuBundles, true}};

    AstStatBlock* block = parse("local t = .(1, 2, 3)");
    REQUIRE_EQ(block->body.size, 1);
    AstStatLocal* local = block->body.data[0]->as<AstStatLocal>();
    REQUIRE(local);
    AstExprCall* call = local->values.data[0]->as<AstExprCall>();
    REQUIRE(call);
    CHECK(call->fromDotPositional);
    CHECK_EQ(call->args.size, 3);
    AstExprIndexName* callee = call->func->as<AstExprIndexName>();
    REQUIRE(callee);
    CHECK_EQ(std::string(callee->index.value), "pack");
    AstExprGlobal* library = callee->expr->as<AstExprGlobal>();
    REQUIRE(library);
    CHECK_EQ(std::string(library->name.value), "bundle");

    AstStatBlock* five = parse("local t = .(1, 2, 3, 4, 5)");
    REQUIRE_EQ(five->body.size, 1);
    AstStatLocal* fiveLocal = five->body.data[0]->as<AstStatLocal>();
    REQUIRE(fiveLocal);
    AstExprCall* pack = fiveLocal->values.data[0]->as<AstExprCall>();
    REQUIRE(pack);
    AstExprIndexName* packCallee = pack->func->as<AstExprIndexName>();
    REQUIRE(packCallee);
    CHECK_EQ(std::string(packCallee->index.value), "pack");

    for (const char* source : {"local t = .()", "local t = .(nil)", "local t = .((f()))"})
    {
        INFO(source);
        ParseResult result = tryParse(source);
        CHECK(result.errors.empty());
        AstStatLocal* small = result.root->body.data[0]->as<AstStatLocal>();
        REQUIRE(small);
        AstExprCall* smallCall = small->values.data[0]->as<AstExprCall>();
        REQUIRE(smallCall);
        CHECK(smallCall->fromDotPositional);
    }

    std::string tooMany = "local t = .(";
    for (int i = 0; i < 1025; i++)
        tooMany += i == 0 ? "0" : ", 0";
    tooMany += ")";
    matchOnlyDestructuringError(
        *this,
        tooMany,
        "A '.(...)' bundle holds at most 1024 values; use a table for more"
    );
}

// Luwu bundles: a `.(...)` value takes suffixes like a parenthesized expression
TEST_CASE_FIXTURE(Fixture, "dot_positional_values_take_suffixes")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuDestructuring, true}, {FFlag::DebugLuwuBundles, true}};

    ParseResult result = tryParse("local x = .(1, 2, 3):sub(1, 2)\nlocal y = .(1, 2).2\nlocal z = .(f, 2)[1]");
    CHECK(result.errors.empty());
    REQUIRE_EQ(result.root->body.size, 3);

    AstStatLocal* method = result.root->body.data[0]->as<AstStatLocal>();
    REQUIRE(method);
    AstExprCall* sub = method->values.data[0]->as<AstExprCall>();
    REQUIRE(sub);
    CHECK(sub->self);
    AstExprIndexName* subName = sub->func->as<AstExprIndexName>();
    REQUIRE(subName);
    AstExprCall* bundle = subName->expr->as<AstExprCall>();
    REQUIRE(bundle);
    CHECK(bundle->fromDotPositional);

    AstStatLocal* position = result.root->body.data[1]->as<AstStatLocal>();
    REQUIRE(position);
    AstExprIndexExpr* read = position->values.data[0]->as<AstExprIndexExpr>();
    REQUIRE(read);
    CHECK(read->positional);
}

// Luwu bundles: a `.(...)` value whose last value is a call or `...` adds all of that call's values, so it's
// `bundle.pack` whatever the count
TEST_CASE_FIXTURE(Fixture, "dot_positional_values_spread_a_last_call")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuDestructuring, true}, {FFlag::DebugLuwuBundles, true}};

    const char* sources[] = {"local t = .(table.unpack(list))", "local t = .(1, f())", "local function g(...) return .(...) end"};
    for (const char* source : sources)
    {
        INFO(source);
        ParseResult result = tryParse(source);
        CHECK(result.errors.empty());
    }

    AstStatBlock* block = parse("local t = .(1, f())");
    AstStatLocal* local = block->body.data[0]->as<AstStatLocal>();
    REQUIRE(local);
    AstExprCall* call = local->values.data[0]->as<AstExprCall>();
    REQUIRE(call);
    AstExprIndexName* callee = call->func->as<AstExprIndexName>();
    REQUIRE(callee);
    CHECK_EQ(std::string(callee->index.value), "pack");

}

// Luwu bundles: `.(A, B)` where a type goes is the bundle class of that size, `bundle.Bundle2<A, B>`, from `Bundle0` for `.()`
// to `Bundle6`, then `BigBundle`
TEST_CASE_FIXTURE(Fixture, "dot_positional_types_name_bundle_classes")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuDestructuring, true}, {FFlag::DebugLuwuBundles, true}};

    AstStatBlock* block = parse("type T = .(number, string)\ntype U = .(a, b, c, d, e, f)\ntype E = .()\ntype B = .(a, b, c, d, e, f, g)");
    REQUIRE_EQ(block->body.size, 4);
    const char* expected[] = {"Bundle2", "Bundle6", "Bundle0", "BigBundle"};
    const size_t sizes[] = {2, 6, 0, 7};
    for (size_t i = 0; i < 4; i++)
    {
        AstStatTypeAlias* alias = block->body.data[i]->as<AstStatTypeAlias>();
        REQUIRE(alias);
        AstTypeReference* reference = alias->type->as<AstTypeReference>();
        REQUIRE(reference);
        CHECK(reference->fromDotPositional);
        REQUIRE(reference->prefix);
        CHECK_EQ(std::string(reference->prefix->value), "bundle");
        CHECK_EQ(std::string(reference->name.value), expected[i]);
        CHECK_EQ(reference->parameters.size, sizes[i]);
    }

    std::string tooMany = "type T = .(";
    for (int i = 0; i < 1025; i++)
        tooMany += i == 0 ? "a" : ", a";
    tooMany += ")";
    ParseResult tooManyResult = tryParse(tooMany);
    REQUIRE_EQ(tooManyResult.errors.size(), 1);
    CHECK_EQ(tooManyResult.errors[0].getMessage(), "A '.(...)' bundle type holds at most 1024 types");
}

// Luwu builtin classes: `x is bundle` and `x is vec` test what `typeof` gives, not `type`
TEST_CASE_FIXTURE(Fixture, "builtin_class_tags_test_typeof")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
    };

    for (const char* tag : {"bundle", "vec", "vecdeque", "orderedmap"})
    {
        INFO(tag);
        ParseResult result = tryParse(std::string("local b = x is ") + tag);
        REQUIRE(result.errors.empty());
        AstExprMatchPattern* pattern = result.root->body.data[0]->as<AstStatLocal>()->values.data[0]->as<AstExprMatchPattern>();
        REQUIRE(pattern);
        REQUIRE_EQ(pattern->alternatives.size, 1);
        CHECK(pattern->alternatives.data[0].tagIsTypeof);

        // what the type checker checks calls `typeof` too
        AstExprBinary* test = pattern->checked->as<AstExprBinary>();
        REQUIRE(test);
        AstExprCall* call = test->left->as<AstExprCall>();
        REQUIRE(call);
        AstExprGlobal* callee = call->func->as<AstExprGlobal>();
        REQUIRE(callee);
        CHECK_EQ(std::string(callee->name.value), "typeof");

        // without `is` it's an ordinary name, which the arm reads
        ParseResult bound = tryParse(std::string("local b = match x case ") + tag + " then " + tag);
        REQUIRE(bound.errors.empty());
        AstExprMatch* match = bound.root->body.data[0]->as<AstStatLocal>()->values.data[0]->as<AstExprMatch>();
        REQUIRE(match);
        AstExprLocal* value = match->arms.data[0].value->as<AstExprLocal>();
        REQUIRE(value);
        CHECK_EQ(value->local, match->arms.data[0].binding);
        CHECK(tryParse(std::string("local b = match x case Ok(") + tag + ") then " + tag + " else 1").errors.empty());
    }
}

// Luwu Text: `x is text` tests what `typeof` gives a Text, like `x is vec`, while the collections library has `Text`
TEST_CASE_FIXTURE(Fixture, "text_is_a_builtin_class_tag")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuIntegers, true},
        {FFlag::DebugLuwuUnicodeText, true},
    };

    auto alternativeOf = [](const ParseResult& result) -> const AstPatternAlternative*
    {
        AstStatLocal* local = result.root->body.data[result.root->body.size - 1]->as<AstStatLocal>();
        AstExprMatchPattern* pattern = local ? local->values.data[0]->as<AstExprMatchPattern>() : nullptr;
        return pattern && pattern->alternatives.size == 1 ? &pattern->alternatives.data[0] : nullptr;
    };

    // a local named `text` doesn't change what the tag means
    for (const char* source : {"local b = x is text", "local text = 1\nlocal b = x is text"})
    {
        INFO(source);
        ParseResult result = tryParse(source);
        REQUIRE(result.errors.empty());
        const AstPatternAlternative* alternative = alternativeOf(result);
        REQUIRE(alternative);
        CHECK_EQ(alternative->kind, AstPatternAlternative::Tag);
        CHECK(alternative->tagIsTypeof);
        CHECK_EQ(std::string(alternative->tag.value), "text");
    }
    CHECK(tryParse("local b = match x case Ok(text) then text else 1").errors.empty());

    // without the Unicode text functions there is no Text, and `text` is a value like any other name
    ScopedFastFlag noText{FFlag::DebugLuwuUnicodeText, false};
    ParseResult result = tryParse("local b = x is text");
    REQUIRE(result.errors.empty());
    const AstPatternAlternative* alternative = alternativeOf(result);
    REQUIRE(alternative);
    CHECK_NE(alternative->kind, AstPatternAlternative::Tag);
}

TEST_CASE_FIXTURE(Fixture, "positional_destructuring_mistakes_get_one_error_that_names_the_fix")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    matchOnlyDestructuringError(*this, "local .() = t", "A positional pattern needs at least one element");
    matchOnlyDestructuringError(
        *this, "local .(a as b) = t", "Remove 'as': positional elements take the name written in their place, and 'as' only renames fields of '.{...}'"
    );
    matchOnlyDestructuringError(
        *this, "local .(a = 1, b) = t", "Destructured elements can't have default values: a missing element is nil, or whatever the value's '__index' gives"
    );
    matchOnlyDestructuringError(
        *this, "local .(a, ...) = t", "Destructuring has no rest pattern; bind the value with a name to keep the rest: 'local t.(x) = ...'"
    );
    matchOnlyDestructuringError(*this, "local .(1) = t", "Expected a name or a pattern in the positional pattern, got '1'");
    matchOnlyDestructuringError(*this, "local .(a b) = t", "Expected ',' or ')' after a positional element, got 'b'");
    matchOnlyDestructuringError(*this, ".(x) = t", "Destructuring declares new locals; start it with 'local' or 'const'");
    matchOnlyDestructuringError(*this, "pair.(a, b) = t", "Destructuring declares new locals; start it with 'local' or 'const'");
    matchOnlyDestructuringError(*this, "local a, .(b) = t", "A destructuring pattern has to be the only binding in its declaration");
    matchOnlyDestructuringError(
        *this, "local function f(.(x)) end", "Destructuring isn't supported in function parameters; destructure the parameter in the body"
    );
}

TEST_CASE_FIXTURE(Fixture, "glob_destructuring_declares_a_hidden_local")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    AstStatBlock* block = parse("const foo.{ * } = require(\"chimera\")");

    REQUIRE_EQ(block->body.size, 2);
    const AstStatLocal* declaration = destructuredLocal(block, 0);
    REQUIRE(declaration->destructure);
    REQUIRE(declaration->destructure->glob);
    CHECK_EQ(declaration->destructure->fields.size, 0);

    const AstStatLocal* hidden = destructuredLocal(block, 1);
    CHECK_EQ(std::string(hidden->vars.data[0]->name.value), kDestructuredLocalName);
    REQUIRE_EQ(hidden->values.size, 1);
    const AstExprGlobDestructure* glob = hidden->values.data[0]->as<AstExprGlobDestructure>();
    REQUIRE(glob);
    CHECK_EQ(glob, declaration->destructure->glob);
    CHECK_EQ(glob->location, Location{{0, 9}, {0, 15}});
    CHECK_EQ(glob->starLocation, Location{{0, 12}, {0, 13}});
    CHECK(glob->value->is<AstExprLocal>());

    GlobSource source = decodeGlobSource(glob->source.data, glob->source.size);
    CHECK_EQ(source.subject, "require(\"chimera\")");
    CHECK_EQ(source.prefix, "foo");
    CHECK_EQ(source.before, "const foo");
    CHECK_EQ(source.after, " = require(\"chimera\")");
    CHECK(!source.inLoop);
    CHECK(!source.camelCase);
}

TEST_CASE_FIXTURE(Fixture, "glob_destructuring_finds_the_files_naming_style")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    auto usesCamelCase = [&](const std::string& code)
    {
        AstStatBlock* block = parse("local .{ * } = t\n" + code);
        const AstExprGlobDestructure* glob = destructuredLocal(block, 1)->values.data[0]->as<AstExprGlobDestructure>();
        REQUIRE(glob);
        return decodeGlobSource(glob->source.data, glob->source.size).camelCase;
    };

    CHECK(usesCamelCase("local firstName, last_name, middleName"));
    CHECK(usesCamelCase("local function getName() end"));
    CHECK(!usesCamelCase("local first_name, lastName, middle_name"));
    CHECK(!usesCamelCase("local name, x, Color"));
}

TEST_CASE_FIXTURE(Fixture, "glob_destructuring_mistakes_get_one_error")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    matchOnlyDestructuringError(*this, "local .{ *, * } = t", "A pattern can have only one '*'");
    matchOnlyDestructuringError(*this, "local .{ *, a, * } = t", "A pattern can have only one '*'");
    matchOnlyDestructuringError(*this, "local .(*, *) = t", "A pattern can have only one '*'");
    const char* last = "Move '*' to the end of the pattern: it stands for the values after the ones you name";
    matchOnlyDestructuringError(*this, "local .(*, a) = t", last);
    matchOnlyDestructuringError(*this, "local .[a, *, b] = t", last);
    matchOnlyDestructuringError(*this, "type .{ * } = module", "A type destructuring needs the names of the types to read: 'type .{A, B} = module'");
}

TEST_CASE("destructuring_error_fixes")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    checkParseFix("Insert 'local'", ".{x, y} = t", "local .{x, y} = t");
    checkParseFix("Insert '.'", "local {x, y} = t", "local .{x, y} = t");
    checkParseFix("Remove 'as b'", "local .(a as b, c) = f()", "local .(a, c) = f()");
    checkParseFix("Replace 'key.inner' with 'key.{inner}'", "local .{key.inner} = t", "local .{key.{inner}} = t");
    checkParseFix("Replace ': number as name' with 'as name: number'", "local .{key: number as name} = t", "local .{key as name: number} = t");
    checkParseFix("Replace '01' with '1'", "local .{01 as x} = t", "local .{1 as x} = t");
    checkParseFix("Replace '\"key\"' with '[\"key\"]'", "local .{\"key\" as k} = t", "local .{[\"key\"] as k} = t");
    checkParseFix("Replace ''my key'' with '['my key']'", "local .{'my key' as k, b} = t", "local .{['my key'] as k, b} = t");
    checkParseFix("Replace 'a as b' with 'b = a'", "local t = .{a as b, c}", "local t = .{b = a, c}");
}

TEST_CASE_FIXTURE(Fixture, "destructuring_is_luwu_only")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    AstStatBlock* block = parse(R"(
        const fs.{path, tar as .{gz}} = require("@std/fs")
        local plain = 1
    )");

    REQUIRE_EQ(block->body.size, 5);
    for (size_t i = 0; i < 4; ++i)
        CHECK(block->body.data[i]->luwuOnly);
    CHECK(!block->body.data[4]->luwuOnly);

    // The synthesized reads are ordinary syntax
    CHECK(!destructuredLocal(block, 1)->values.data[0]->luwuOnly);
}

TEST_CASE_FIXTURE(Fixture, "destructuring_without_the_flag_says_how_to_enable_it")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, false};

    matchParseError("local .{x} = t", "attempt to use disabled Luwu feature destructuring; enable via FFlag 'LuwuDestructuring'");
    matchParseError("const .{x} = t", "attempt to use disabled Luwu feature destructuring; enable via FFlag 'LuwuDestructuring'");
}

TEST_CASE_FIXTURE(Fixture, "destructuring_is_an_error_in_a_luau_module")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    ParseOptions luau;
    luau.language = Language::Luau;

    ParseResult result = tryParse("local .{x} = t", luau);
    REQUIRE(!result.errors.empty());
    CHECK_EQ(result.errors[0].getMessage(), "attempt to use a Luwu-only feature in a Luau module: destructuring");
}

TEST_CASE_FIXTURE(Fixture, "for_in_bindings_can_be_destructured")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDestructuring, true},
    };

    AstStatBlock* block = parse(R"(
        for _, .{name, age as years} in people when years > 1 do
            print(name)
        end
        for i, entry.{kind} in entries do
            print(entry)
        end
    )");

    REQUIRE_EQ(block->body.size, 2);

    AstStatForIn* unnamed = block->body.data[0]->as<AstStatForIn>();
    REQUIRE(unnamed);
    CHECK(unnamed->luwuOnly);
    REQUIRE_EQ(unnamed->destructure.size, 2);
    CHECK(!unnamed->destructure.data[0]);
    REQUIRE(unnamed->destructure.data[1]);
    AstLocal* hidden = unnamed->vars.data[1];
    CHECK_EQ(std::string(hidden->name.value), kDestructuredLocalName);
    CHECK_EQ(unnamed->destructure.data[1]->local, hidden);

    // the body starts with the fields, read from the loop variable, then the guard
    REQUIRE_EQ(unnamed->body->body.size, 3);
    AstStatLocal* name = unnamed->body->body.data[0]->as<AstStatLocal>();
    AstStatLocal* years = unnamed->body->body.data[1]->as<AstStatLocal>();
    REQUIRE(name);
    REQUIRE(years);
    CHECK(name->destructuredFromLoop);
    CHECK(name->isDesugaredField());
    CHECK_EQ(std::string(years->vars.data[0]->name.value), "years");
    CHECK_EQ(name->values.data[0]->as<AstExprIndexName>()->expr->as<AstExprLocal>()->local, hidden);
    REQUIRE(unnamed->whenGuard);
    CHECK_EQ(unnamed->body->body.data[2], unnamed->whenGuard);
    CHECK_EQ(unnamed->whenGuard->condition->as<AstExprBinary>()->left->as<AstExprLocal>()->local, years->vars.data[0]);
    CHECK_EQ(calledWithLocal(unnamed->whenGuard->thenbody->body.data[0])->local, name->vars.data[0]);

    AstStatForIn* named = block->body.data[1]->as<AstStatForIn>();
    REQUIRE(named);
    REQUIRE_EQ(named->vars.size, 2);
    CHECK_EQ(std::string(named->vars.data[1]->name.value), "entry");
    REQUIRE_EQ(named->body->body.size, 2);
    CHECK_EQ(calledWithLocal(named->body->body.data[1])->local, named->vars.data[1]);
}

TEST_CASE_FIXTURE(Fixture, "loop_when_and_destructuring_mistakes_get_one_error")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::LuwuTableComprehensions, true},
    };

    matchOnlyIfLocalError(
        *this,
        "for .{x} = 1, 2 do end",
        "A numeric 'for' loop's variable is a number; only 'for ... in' bindings can be destructured"
    );
    matchOnlyIfLocalError(
        *this,
        "local t = { for .{x} = 1, 2 give x }",
        "A numeric 'for' clause's variable is a number; only 'for ... in' bindings can be destructured"
    );
}

// `give .{x}` gives a dot table instead of reading a variable named `give`
TEST_CASE_FIXTURE(Fixture, "give_takes_a_dot_table")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::LuwuTableComprehensions, true},
    };

    AstStatBlock* block = parse(R"(
        local a = do local x = 1; give .{x}
        local b = do local x = 1; give.{x}
        local c = { for _, x in xs do print(x); give .{x} }
    )");
    REQUIRE_EQ(block->body.size, 3);

    auto givenBy = [](AstExpr* expr)
    {
        AstExprDo* body = expr->as<AstExprDo>();
        REQUIRE(body);
        AstStatGive* give = body->body->body.data[body->body->body.size - 1]->as<AstStatGive>();
        REQUIRE(give);
        return give->value;
    };

    for (size_t i = 0; i < 2; ++i)
    {
        AstStatLocal* local = block->body.data[i]->as<AstStatLocal>();
        REQUIRE(local);
        CHECK(givenBy(local->values.data[0])->is<AstExprTable>());
    }

    AstStatLocal* local = block->body.data[2]->as<AstStatLocal>();
    REQUIRE(local);
    AstExprTableComprehension* comprehension = local->values.data[0]->as<AstExprTableComprehension>();
    REQUIRE(comprehension);
    CHECK(givenBy(comprehension->item->value)->is<AstExprTable>());
}

TEST_CASE_FIXTURE(Fixture, "push_and_pop")
{
    ScopedFastFlag poperators{FFlag::DebugLuwuPoperators, true};

    AstStatBlock* block = parse(R"(
        const t = {}
        t <+ 1, f()
        local x = <-t.items
        local y = a<-b
    )");

    REQUIRE_EQ(block->body.size, 4);

    // a const variable can be pushed to: the push changes the table, not the variable
    AstStatPush* push = block->body.data[1]->as<AstStatPush>();
    REQUIRE(push);
    CHECK(push->luwuOnly);
    CHECK(push->target->is<AstExprLocal>());
    CHECK_EQ(push->opLocation, Location{{2, 10}, {2, 12}});
    REQUIRE_EQ(push->values.size, 2);
    CHECK(push->values.data[1]->is<AstExprCall>());

    // pop binds like `#`: the whole field is the operand
    AstStatLocal* popped = block->body.data[2]->as<AstStatLocal>();
    REQUIRE(popped);
    AstExprPop* pop = popped->values.data[0]->as<AstExprPop>();
    REQUIRE(pop);
    CHECK(pop->luwuOnly);
    CHECK(pop->expr->is<AstExprIndexName>());

    // between two operands, `<-` is still a comparison with a negation
    AstStatLocal* compared = block->body.data[3]->as<AstStatLocal>();
    REQUIRE(compared);
    AstExprBinary* comparison = compared->values.data[0]->as<AstExprBinary>();
    REQUIRE(comparison);
    CHECK_EQ(comparison->op, AstExprBinary::CompareLt);
    CHECK(comparison->right->is<AstExprUnary>());
}

TEST_CASE_FIXTURE(Fixture, "a_pop_after_less_than_is_not_explicit_type_arguments")
{
    ScopedFastFlag poperators{FFlag::DebugLuwuPoperators, true};

    AstStatBlock* block = parse(R"(
        local a = x < <-t
        local b = f< <number>>()
    )");

    REQUIRE_EQ(block->body.size, 2);

    AstStatLocal* compared = block->body.data[0]->as<AstStatLocal>();
    REQUIRE(compared);
    AstExprBinary* comparison = compared->values.data[0]->as<AstExprBinary>();
    REQUIRE(comparison);
    CHECK_EQ(comparison->op, AstExprBinary::CompareLt);
    CHECK(comparison->right->is<AstExprPop>());

    // `< <` with no `-` after it still opens type arguments
    AstStatLocal* instantiated = block->body.data[1]->as<AstStatLocal>();
    REQUIRE(instantiated);
    AstExprCall* call = instantiated->values.data[0]->as<AstExprCall>();
    REQUIRE(call);
    CHECK(call->func->is<AstExprInstantiate>());
}

TEST_CASE_FIXTURE(Fixture, "an_arrow_statement_suggests_push_or_pop")
{
    ScopedFastFlag poperators{FFlag::DebugLuwuPoperators, true};

    matchParseError("x <- y", "Did you mean 'x <+ y' to push, or 'x = <-y' to pop? A pop's '<-' goes before its container", Location{{0, 0}, {0, 6}});
    matchParseError("t.items <- y", "Did you mean '<+' to push, or '= <-' to pop? A pop's '<-' goes before its container");
}

TEST_CASE_FIXTURE(Fixture, "push_target_must_be_a_variable_or_a_field")
{
    ScopedFastFlag poperators{FFlag::DebugLuwuPoperators, true};

    matchParseError("(t) <+ 1", "'<+' can only push to a variable or a field");
}

TEST_CASE_FIXTURE(Fixture, "push_and_pop_need_their_flag")
{
    ScopedFastFlag poperators{FFlag::DebugLuwuPoperators, false};

    matchParseError("t <+ 1", "attempt to use disabled Luwu feature push operator '<+'; enable via FFlag 'DebugLuwuPoperators'", Location{{0, 2}, {0, 4}});
    matchParseError("local x = <-t", "attempt to use disabled Luwu feature pop operator '<-'; enable via FFlag 'DebugLuwuPoperators'", Location{{0, 10}, {0, 12}});
}

TEST_CASE_FIXTURE(Fixture, "push_and_pop_are_errors_in_a_luau_module")
{
    ScopedFastFlag poperators{FFlag::DebugLuwuPoperators, true};

    ParseOptions luau;
    luau.language = Language::Luau;

    ParseResult push = tryParse("t <+ 1", luau);
    REQUIRE(!push.errors.empty());
    CHECK_EQ(push.errors[0].getMessage(), "attempt to use a Luwu-only feature in a Luau module: push operator '<+'");

    ParseResult pop = tryParse("local x = <-t", luau);
    REQUIRE(!pop.errors.empty());
    CHECK_EQ(pop.errors[0].getMessage(), "attempt to use a Luwu-only feature in a Luau module: pop operator '<-'");
}

// TODO unit tests for various parse errors.
TEST_CASE_FIXTURE(Fixture, "type_negation_syntax")
{
    ScopedFastFlag sff{FFlag::DebugLuwuNegationTypes, true};

    AstStatBlock* block = parse("type T = ~number");
    REQUIRE(block->body.size == 1);

    AstStatTypeAlias* alias = block->body.data[0]->as<AstStatTypeAlias>();
    REQUIRE(alias);
    CHECK_EQ(alias->location, Location{{0, 0}, {0, 16}});

    AstTypeNegation* negation = alias->type->as<AstTypeNegation>();
    REQUIRE(negation);
    CHECK_EQ(negation->location, Location{{0, 9}, {0, 16}});

    AstTypeReference* inner = negation->inner->as<AstTypeReference>();
    REQUIRE(inner);
    CHECK_EQ(inner->name, "number");
}

TEST_CASE_FIXTURE(Fixture, "type_negation_applies_to_the_next_simple_type")
{
    ScopedFastFlag sff{FFlag::DebugLuwuNegationTypes, true};

    AstStatBlock* block = parse(R"(
        type A = ~string | number
        type B = ~string & ~number
        type C = ~string?
        type D = ~(string | number)
        type E = ~(string) -> number
    )");
    REQUIRE(block->body.size == 5);

    auto aliasType = [block](size_t index)
    {
        return block->body.data[index]->as<AstStatTypeAlias>()->type;
    };

    AstTypeUnion* a = aliasType(0)->as<AstTypeUnion>();
    REQUIRE(a);
    REQUIRE(a->types.size == 2);
    CHECK(a->types.data[0]->is<AstTypeNegation>());
    CHECK(a->types.data[1]->is<AstTypeReference>());

    AstTypeIntersection* b = aliasType(1)->as<AstTypeIntersection>();
    REQUIRE(b);
    REQUIRE(b->types.size == 2);
    CHECK(b->types.data[0]->is<AstTypeNegation>());
    CHECK(b->types.data[1]->is<AstTypeNegation>());

    AstTypeUnion* c = aliasType(2)->as<AstTypeUnion>();
    REQUIRE(c);
    REQUIRE(c->types.size == 2);
    CHECK(c->types.data[0]->is<AstTypeNegation>());
    CHECK(c->types.data[1]->is<AstTypeOptional>());

    AstTypeNegation* d = aliasType(3)->as<AstTypeNegation>();
    REQUIRE(d);
    CHECK(d->inner->is<AstTypeGroup>());

    AstTypeNegation* e = aliasType(4)->as<AstTypeNegation>();
    REQUIRE(e);
    CHECK(e->inner->is<AstTypeFunction>());
}

TEST_CASE_FIXTURE(Fixture, "type_negation_without_a_type_is_one_error")
{
    ScopedFastFlag sff{FFlag::DebugLuwuNegationTypes, true};

    for (
        const char* source : {
            "type T = ~",
            "type T = ~\nlocal x = 1",
            "local x: ~ = 1",
            "local x: ~= 1",
            "local function f(x: ~) end",
            "local function f(x: ~, y: number) end",
            "local function f(): ~ end",
            "type T = { x: ~ }",
            "type T = ~ | string",
            "type T = ~?",
        }
    )
    {
        INFO(std::string(source));
        ParseResult result = tryParse(source);
        CHECK(result.errors.size() == 1);
    }
}

TEST_CASE_FIXTURE(Fixture, "type_negation_nested_too_deep_is_an_error")
{
    ScopedFastFlag sff{FFlag::DebugLuwuNegationTypes, true};

    ParseResult result = tryParse("type T = " + std::string(5000, '~') + "string");
    REQUIRE(result.errors.size() == 1);
    CHECK(result.errors[0].getMessage().find("Exceeded allowed recursion depth") == 0);
}

TEST_CASE_FIXTURE(Fixture, "type_negation_needs_its_flag")
{
    ScopedFastFlag sff{FFlag::DebugLuwuNegationTypes, false};

    ParseResult result = tryParse("local x: ~string = 1");
    REQUIRE(result.errors.size() == 1);
    CHECK(result.errors[0].getMessage().find("DebugLuwuNegationTypes") != std::string::npos);
}

TEST_SUITE_END();

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md), Pattern Matching (rfcs/control-flow/pattern-matching.md):
// declarations stay top-level statements when they're written in a `do` expression or a `match` arm
TEST_CASE_FIXTURE(Fixture, "declarations_inside_control_flow_expressions_are_errors")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuauExportValueSyntax, true},
    };

    const char* kDisabled =
        "attempt to use disabled Luwu feature classes in blocks and functions; enable via FFlag 'DebugLuwuClassesInFunctions'";

    matchParseError(
        R"(
            local y = do
                class Q end
                give 1
        )",
        kDisabled
    );

    matchParseError(
        R"(
            local v = 1
            match v
            case is 1 then
                class Q end
            else
            end
        )",
        kDisabled
    );

    matchParseError(
        R"(
            local y = do
                trait T end
                give 1
        )",
        kDisabled
    );

    matchParseError(
        R"(
            local y = do
                export z = 1
                give 2
        )",
        "'export' may only be applied to top-level statements"
    );

    matchParseError(
        R"(
            class C
                public x = do
                    return 1
            end
        )",
        "A default value can't 'return': it runs before the function's body does"
    );
}

TEST_CASE_FIXTURE(Fixture, "parse_error_with_too_many_pattern_alternatives")
{
    ScopedFastFlag patterns{FFlag::DebugLuwuMatchExpressions, true};

    auto alternatives = [](int count, const char* first)
    {
        std::string pattern = first;
        for (int i = 1; i < count; ++i)
            pattern += std::string(" | ") + first;
        return pattern;
    };

    const char* error = "Exceeded allowed recursion depth; simplify your expression to make the code compile";
    matchParseError("local r = v is " + alternatives(100000, "\"a\""), error);
    matchParseError("local r = v is not " + alternatives(1001, "\"a\""), error);
    matchParseError("local r = match v\ncase is " + alternatives(1001, "1") + " then 1\nelse 0", error);

    // the limit applies to each expression separately
    std::string wide = alternatives(900, "\"a\"");
    parse("local r = v is " + wide + "\nlocal s = v is " + wide + "\nlocal t = match v\ncase is " + wide + " then 1\ncase is " + wide +
          " then 2\nelse 0");
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a pattern has one `is`, before its first alternative. A
// test or a name after `|` is one error, and the pattern keeps every alternative.
TEST_CASE_FIXTURE(Fixture, "a_test_after_a_pattern_s_pipe_is_one_error")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    const char* takesOneIs = "Remove the 'is' after '|'. A pattern takes one 'is' at most, before its first alternative";
    const char* takesOneImplements =
        "Remove the 'implements' after '|'. A pattern takes one 'implements' at most, before its first alternative";
    struct Case
    {
        const char* pattern;
        const char* message;
        // the pattern after its quick fix, or null when it has none
        const char* fixed;
    };

    for (const Case& c : {
             Case{"is A | is B", takesOneIs, "is A | B"},
             Case{"1 | is B", takesOneIs, "1 | B"},
             Case{"is A | B | is 1", takesOneIs, "is A | B | 1"},
             Case{"n is A | is B", takesOneIs, "n is A | B"},
             Case{"implements A | implements B", takesOneImplements, "implements A | B"},
             Case{"is A | is not B", "'is not' can't follow '|'. Write the 'is not' test in a separate 'case' or condition", nullptr},
             Case{"is not A | is B", "'is' can't follow '|'. Write the 'is' test in a separate 'case' or condition", nullptr},
             Case{"is A | implements B", "'implements' can't follow '|'. Write the 'implements' test in a separate 'case' or condition", nullptr},
             Case{"is A | n is B", "'n' can't bind after '|'. Write the name before the first alternative, like 'n is A | B'", nullptr},
             Case{"is A | const n is B", "'n' can't bind after '|'. Write the name before the first alternative, like 'n is A | B'", nullptr},
             Case{"is A | local n | B", "'n' can't bind after '|'. Write the name before the first alternative, like 'n is A | B'", nullptr},
             Case{"is A | n is not B", "'n' can't bind after '|'. Write the name before the first alternative, like 'n is A | B'", nullptr},
             // the name before the `|` is the mistake here
             Case{"n | is B", "Did you mean 'case is n | ...'? Without 'is', 'n' is a new variable that matches any value", "is n | is B"},
         })
    {
        std::string before = "local v = 1\nlocal r = match v\ncase ";
        std::string after = " then 1\nelse 0\nlocal last = r";
        std::string source = before + c.pattern + after;
        INFO(source);
        ParseResult result = tryParse(source);
        REQUIRE_EQ(result.errors.size(), 1);
        CHECK_EQ(result.errors[0].getMessage(), c.message);
        REQUIRE_EQ(result.root->body.size, 3);

        REQUIRE_EQ(result.errors[0].getFixes().size(), c.fixed ? 1 : 0);
        if (c.fixed)
        {
            const ParseError::Fix& fix = result.errors[0].getFixes()[0];
            REQUIRE_EQ(fix.range.begin.line, 2);
            std::string line = std::string("case ") + c.pattern;
            line.replace(fix.range.begin.column, fix.range.end.column - fix.range.begin.column, fix.replacement);
            CHECK_EQ(line, std::string("case ") + c.fixed);
        }
    }

    for (const Case& c : {
             Case{"x is A | is B", takesOneIs, "x is A | B"},
             Case{"x is A | is not B", "'is not' can't follow '|'. Join two tests with 'or', like 'x is A or x is not B'", nullptr},
             Case{"x is not A | is B", "'is' can't follow '|'. Join two tests with 'or', like 'x is not A or x is B'", nullptr},
             Case{"x is A | implements B", "'implements' can't follow '|'. Join two tests with 'or', like 'x is A or x implements B'", nullptr},
             Case{"x is A | y is B",
                  "Did you mean 'or'? '|' only joins the alternatives of one pattern. 'y is' starts another test",
                  "x is A or y is B"},
             Case{"x is A | const n is B", "'n' can't bind after '|'", nullptr},
         })
    {
        std::string line = std::string("if ") + c.pattern + " then";
        std::string source = "local x, y = 1, 2\n" + line + " print(x) end\nlocal last = y";
        INFO(source);
        ParseResult result = tryParse(source);
        REQUIRE_EQ(result.errors.size(), 1);
        CHECK_EQ(result.errors[0].getMessage(), c.message);
        REQUIRE_EQ(result.root->body.size, 3);

        REQUIRE_EQ(result.errors[0].getFixes().size(), c.fixed ? 1 : 0);
        if (c.fixed)
        {
            const ParseError::Fix& fix = result.errors[0].getFixes()[0];
            REQUIRE_EQ(fix.range.begin.line, 1);
            line.replace(fix.range.begin.column, fix.range.end.column - fix.range.begin.column, fix.replacement);
            CHECK_EQ(line, std::string("if ") + c.fixed + " then");
        }
    }

    ParseResult kept = tryParse("local x = 1\nlocal ok = x is 1 | is 2 | 3");
    REQUIRE_EQ(kept.errors.size(), 1);
    AstStatLocal* ok = kept.root->body.data[1]->as<AstStatLocal>();
    REQUIRE(ok);
    REQUIRE_EQ(ok->values.size, 1);
    AstExprMatchPattern* pattern = ok->values.data[0]->as<AstExprMatchPattern>();
    REQUIRE(pattern);
    CHECK_EQ(pattern->alternatives.size, 3);

    // a declaration on the next line isn't an alternative
    ParseResult unfinished = tryParse("local x = 1\nlocal ok = x is 1 |\nlocal last = ok");
    REQUIRE_EQ(unfinished.errors.size(), 1);
    CHECK_EQ(unfinished.errors[0].getMessage(), "Expected a pattern after '|'");
    CHECK_EQ(unfinished.root->body.size, 3);

    // a statement on the next line can use a variable named `is`
    CHECK_EQ(tryParse("local is, x, y = 1, 2, 3\nlocal ok = x is 1 | y\nis = 3").errors.size(), 0);

    // typing the alternatives never passes through a state that reports a repeated `is`
    checkTypewriting(*this, "local x = 1\n", "local ok = x is 1 | nil | 2", "\nreturn x\n");
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `is` goes only where a pattern can bind a name. No name can
// bind after a nested pattern's `|`.
TEST_CASE_FIXTURE(Fixture, "a_test_after_a_nested_pattern_s_pipe_is_one_error")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuClasses, true},
    };

    struct Case
    {
        const char* pattern;
        // the pattern after its quick fix, or null when it has none
        const char* fixed;
    };

    for (const Case& c : {
             Case{"Ok(is A | is B)", "Ok(is A | B)"},
             Case{"Ok(n is A | is B)", "Ok(n is A | B)"},
             Case{"Ok(is Some(n) | is None)", "Ok(is Some(n) | None)"},
             Case{"Ok {value as n is A | is B}", "Ok {value as n is A | B}"},
             Case{".(n is A | is B, _)", ".(n is A | B, _)"},
             Case{"Foo(a) | is Bar(a)", "Foo(a) | Bar(a)"},
             Case{"Ok(is A | n is B)", nullptr},
             Case{"Ok(is A | n is .(1, 2))", nullptr},
             Case{"Ok(is A | is not B)", nullptr},
             Case{"Ok(is A | implements B)", nullptr},
         })
    {
        for (std::string head : {"if v is ", "match v\ncase is ", "match v\ncase "})
        {
            std::string arm = head + c.pattern + " then\n    print(1)\nend";
            INFO(arm);
            ParseResult result = tryParse("local v = 1\n" + arm + "\nlocal last = v");
            REQUIRE_EQ(result.errors.size(), 1);
            CHECK_EQ(result.root->body.size, 3);

            REQUIRE_EQ(result.errors[0].getFixes().size(), c.fixed ? 1 : 0);
            if (!c.fixed)
                continue;

            const ParseError::Fix& fix = result.errors[0].getFixes()[0];
            REQUIRE_EQ(fix.range.begin.line, fix.range.end.line);
            size_t lineBegin = fix.range.begin.line == 1 ? 0 : arm.find('\n') + 1;
            arm.replace(lineBegin + fix.range.begin.column, fix.range.end.column - fix.range.begin.column, fix.replacement);
            CHECK_EQ(arm, head + c.fixed + " then\n    print(1)\nend");
            CHECK_EQ(tryParse("local v = 1\n" + arm + "\nlocal last = v").errors.size(), 0);
        }
    }

    for (const char* pattern : {"case obj is Foo(a) | Bar(a)", "case is A | B", "case Ok(is Some(n) | None)", "case Name(const n is string | nil)"})
    {
        INFO(pattern);
        CHECK_EQ(tryParse(std::string("local v = 1\nmatch v\n") + pattern + " then\n    print(1)\nend").errors.size(), 0);
    }

}

TEST_CASE_FIXTURE(Fixture, "parse_error_with_too_long_pattern_class_path")
{
    ScopedFastFlag patterns{FFlag::DebugLuwuMatchExpressions, true};

    auto path = [](int names)
    {
        std::string result = "a";
        for (int i = 1; i < names; ++i)
            result += ".a";
        return result;
    };

    const char* error = "Exceeded allowed recursion depth; simplify your expression to make the code compile";
    matchParseError("local r = v is " + path(100000), error);
    matchParseError("local r = v is not " + path(1002), error);
    matchParseError("local r = v is nil | " + path(1002), error);
    matchParseError("local r = v implements " + path(1002), error);
    matchParseError("local r = match v\ncase is " + path(1002) + " then 1\nelse 0", error);

    // the limit applies to each path separately
    std::string deep = path(900);
    parse("local r = v is " + deep + "\nlocal s = v is " + deep + "\nlocal t = v implements " + deep + " | " + deep);
}

TEST_CASE_FIXTURE(Fixture, "parse_error_with_too_long_dotted_name_in_a_class_declaration")
{
    ScopedFastFlag classes{FFlag::LuwuClasses, true};
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    auto path = [](int names)
    {
        std::string result = "a";
        for (int i = 1; i < names; ++i)
            result += ".a";
        return result;
    };

    const char* error = "Exceeded allowed recursion depth; simplify your expression to make the code compile";
    matchParseError("class K implements " + path(100000) + "\nend", error);
    matchParseError("trait T needs " + path(1002) + "\nend", error);
    matchParseError("class K extends " + path(1002) + "\nend", error);
    matchParseError("class K\n    function " + path(1002) + ".f(self) end\nend", error);

    // the limit applies to each name separately
    parse("local a\nclass K implements " + path(900) + ", " + path(900) + "\nend");
}
