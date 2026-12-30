// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/AstQuery.h"
#include "Luau/Autocomplete.h"
#include "Luau/AutocompleteTypes.h"
#include "Luau/BuiltinDefinitions.h"
#include "Luau/Common.h"
#include "Luau/Type.h"
#include "Luau/StringUtils.h"


#include "ClassFixture.h"
#include "Fixture.h"
#include "ScopedFlags.h"

#include "doctest.h"

#include <map>

LUAU_DYNAMIC_FASTINT(LuauSubtypingRecursionLimit)

LUAU_FASTINT(LuauTypeInferRecursionLimit)
LUAU_FASTFLAG(DebugLuwuMatchExpressions)
LUAU_FASTFLAG(LuwuGenericNominals)
LUAU_FASTFLAG(DebugLuwuNegationTypes)
LUAU_FASTFLAG(LuwuClasses)
LUAU_FASTFLAG(LuwuDestructuring)
LUAU_FASTFLAG(DebugLuwuTryExpressions)
LUAU_FASTFLAG(LuwuGenericNominals)
LUAU_FASTFLAG(DebugLuwuBuiltinClasses)
LUAU_FASTFLAG(DebugLuwuBundles)
LUAU_FASTFLAG(LuwuNonePrimitive)
LUAU_FASTFLAG(LuwuDeclareStatements)
LUAU_FASTFLAG(LuwuTraits)
LUAU_FASTFLAG(DebugLuwuLiteralTypes)
LUAU_FASTFLAG(LuwuDestructuring)
LUAU_FASTFLAG(LuwuIfLocal)
LUAU_FASTFLAG(LuwuTableComprehensions)
LUAU_FASTFLAG(LuwuDoExpr)
LUAU_FASTFLAG(DebugLuwuNestedDeclarations)
LUAU_FASTFLAG(DebugLuwuTags)
LUAU_FASTFLAG(LuwuAttributesEverywhere)
LUAU_FASTFLAG(LuwuDestructuring)
LUAU_FASTFLAG(LuwuNoinlineAttribute)
LUAU_FASTFLAG(DebugLuwuEncourageInline)
LUAU_FASTFLAG(LuwuStringExtensions)
LUAU_FASTFLAG(LuwuNoinlineAttribute)
LUAU_FASTFLAG(DebugLuwuEncourageInline)
LUAU_FASTFLAG(LuauExportValueSyntax)
LUAU_FASTFLAG(LuauExportValueTypecheck)
LUAU_FASTFLAG(LuwuTableDiscard)
LUAU_FASTFLAG(DebugLuwuMatchExpressions)

using namespace Luau;

static std::optional<AutocompleteEntryMap> nullCallback(std::string tag, std::optional<const ExternType*> ptr, std::optional<std::string> contents)
{
    return std::nullopt;
}

template<class BaseType>
struct ACFixtureImpl : BaseType
{
    ACFixtureImpl()
        : BaseType(true)
    {
    }

    AutocompleteResult autocomplete(unsigned row, unsigned column)
    {
        FrontendOptions opts;
        opts.forAutocomplete = true;
        opts.retainFullTypeGraphs = true;
        // NOTE: Autocomplete does *not* require strict checking, meaning we should
        // try to check all of these examples in `--!nocheck` mode.
        this->configResolver.defaultConfig.mode = Mode::NoCheck;
        this->getFrontend().check("MainModule", opts);

        return Luau::autocomplete(this->getFrontend(), "MainModule", Position{row, column}, nullCallback);
    }

    AutocompleteResult autocomplete(char marker, StringCompletionCallback callback = nullCallback)
    {
        FrontendOptions opts;
        opts.forAutocomplete = true;
        opts.retainFullTypeGraphs = true;
        // NOTE: Autocomplete does *not* require strict checking, meaning we should
        // try to check all of these examples in `--!nocheck` mode.
        this->configResolver.defaultConfig.mode = Mode::NoCheck;
        this->getFrontend().check("MainModule", opts);

        return Luau::autocomplete(this->getFrontend(), "MainModule", getPosition(marker), callback);
    }

    AutocompleteResult autocomplete(const ModuleName& name, Position pos, StringCompletionCallback callback = nullCallback)
    {
        FrontendOptions opts;
        opts.forAutocomplete = true;
        opts.retainFullTypeGraphs = true;
        // NOTE: Autocomplete does *not* require strict checking, meaning we should
        // try to check all of these examples in `--!nocheck` mode.
        this->configResolver.defaultConfig.mode = Mode::NoCheck;
        this->getFrontend().check(name, opts);

        return Luau::autocomplete(this->getFrontend(), name, pos, callback);
    }

    CheckResult check(const std::string& source)
    {
        this->getFrontend();
        markerPosition.clear();
        std::string filteredSource;
        filteredSource.reserve(source.size());

        Position curPos(0, 0);
        char prevChar{};
        for (char c : source)
        {
            if (prevChar == '@')
            {
                LUAU_ASSERT("Illegal marker character" && ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z')));
                LUAU_ASSERT("Duplicate marker found" && markerPosition.count(c) == 0);
                markerPosition.insert(std::pair{c, curPos});
            }
            else if (c == '@')
            {
                // skip the '@' character
                if (prevChar == '\\')
                {
                    // escaped @, prevent prevChar to be equal to '@' on next loop
                    c = '\0';
                    // replace escaping '\' with '@'
                    filteredSource.back() = '@';
                }
            }
            else
            {
                filteredSource.push_back(c);
                if (c == '\n')
                {
                    curPos.line++;
                    curPos.column = 0;
                }
                else
                {
                    curPos.column++;
                }
            }
            prevChar = c;
        }
        LUAU_ASSERT("Digit expected after @ symbol" && prevChar != '@');

        // NOTE: Autocomplete does *not* require strict checking, meaning we should
        // try to check all of these examples in `--!nocheck` mode.
        return BaseType::check(Mode::NoCheck, filteredSource, std::nullopt);
    }

    LoadDefinitionFileResult loadDefinition(const std::string& source)
    {
        GlobalTypes& globals = this->getFrontend().globalsForAutocomplete;
        unfreeze(globals.globalTypes);
        LoadDefinitionFileResult result = this->getFrontend().loadDefinitionFile(
            globals, globals.globalScope, source, "@test", /* captureComments */ false, /* typeCheckForAutocomplete */ true
        );
        freeze(globals.globalTypes);

        if (!FFlag::DebugLuauForceOldSolver)
        {
            GlobalTypes& globals = this->getFrontend().globals;
            unfreeze(globals.globalTypes);
            LoadDefinitionFileResult result = this->getFrontend().loadDefinitionFile(
                globals, globals.globalScope, source, "@test", /* captureComments */ false, /* typeCheckForAutocomplete */ true
            );
            freeze(globals.globalTypes);
        }

        REQUIRE_MESSAGE(result.success, "loadDefinition: unable to load definition file");
        return result;
    }

    const Position& getPosition(char marker) const
    {
        auto i = markerPosition.find(marker);
        LUAU_ASSERT(i != markerPosition.end());
        return i->second;
    }
    // Maps a marker character (0-9 inclusive) to a position in the source code.
    std::map<char, Position> markerPosition;
};

struct ACFixture : ACFixtureImpl<Fixture>
{
    ACFixture()
        : ACFixtureImpl<Fixture>()
    {
    }

    Frontend& getFrontend() override
    {
        if (frontend)
            return *frontend;

        Frontend& f = Fixture::getFrontend();
        // TODO - move this into its own consructor
        addGlobalBinding(f.globals, "table", Binding{getBuiltins()->anyType});
        addGlobalBinding(f.globals, "math", Binding{getBuiltins()->anyType});
        addGlobalBinding(f.globalsForAutocomplete, "table", Binding{getBuiltins()->anyType});
        addGlobalBinding(f.globalsForAutocomplete, "math", Binding{getBuiltins()->anyType});
        return *frontend;
    }
};

struct ACBuiltinsFixture : ACFixtureImpl<BuiltinsFixture>
{
};

struct ACExternTypeFixture : ACFixtureImpl<ExternTypeFixture>
{
};

TEST_SUITE_BEGIN("AutocompleteTest");

TEST_CASE_FIXTURE(ACFixture, "empty_program")
{
    check(" @1");

    auto ac = autocomplete('1');

    CHECK(!ac.entryMap.empty());
    CHECK(ac.entryMap.count("table"));
    CHECK(ac.entryMap.count("math"));
    CHECK_EQ(ac.context, AutocompleteContext::Statement);
}

// Luwu try expressions: `X | unknown` completes X's members
TEST_CASE_FIXTURE(ACFixture, "weakunknown_completes_the_rest_of_its_union")
{
    ScopedFastFlag sff{FFlag::DebugLuwuTryExpressions, true};

    check(R"(
        type NotFound = { kind: "NotFound", path: string }
        function handle(e: NotFound | unknown)
            e.  @1
        end
    )");

    auto ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.size(), 2);
    CHECK(ac.entryMap.count("kind"));
    CHECK(ac.entryMap.count("path"));
}

// Luwu try expressions: `error("` in a function with a `! E` hint completes the strings the hint names
TEST_CASE_FIXTURE(ACFixture, "error_completes_the_annotated_hint")
{
    ScopedFastFlag sff{FFlag::DebugLuwuTryExpressions, true};

    check(R"(
        local function count(n: number): true ! "NaN" | "negative"
            if n < 0 then
                error("@1")
            end
            return true
        end
    )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.count("NaN"));
    CHECK(ac.entryMap.count("negative"));
    CHECK_EQ(ac.context, AutocompleteContext::String);
}

TEST_CASE_FIXTURE(ACFixture, "local_initializer")
{
    check("local a = @1");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.count("table"));
    CHECK(ac.entryMap.count("math"));
    CHECK_EQ(ac.context, AutocompleteContext::Expression);
}

TEST_CASE_FIXTURE(ACFixture, "leave_numbers_alone")
{
    check("local a = 3.@11");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.empty());
    CHECK_EQ(ac.context, AutocompleteContext::Unknown);
}

TEST_CASE_FIXTURE(ACFixture, "user_defined_globals")
{
    check("local myLocal = 4; @1");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("myLocal"));
    CHECK(ac.entryMap.count("table"));
    CHECK(ac.entryMap.count("math"));
    CHECK_EQ(ac.context, AutocompleteContext::Statement);
}

TEST_CASE_FIXTURE(ACFixture, "dont_suggest_local_before_its_definition")
{
    check(R"(
        local myLocal = 4
        function abc()
@1            local myInnerLocal = 1
@2
        end
@3    )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.count("myLocal"));
    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "myInnerLocal");

    ac = autocomplete('2');
    CHECK(ac.entryMap.count("myLocal"));
    CHECK(ac.entryMap.count("myInnerLocal"));

    ac = autocomplete('3');
    CHECK(ac.entryMap.count("myLocal"));
    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "myInnerLocal");
}

TEST_CASE_FIXTURE(ACFixture, "recursive_function")
{
    check(R"(
        function foo()
@1        end
    )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.count("foo"));
    CHECK_EQ(ac.context, AutocompleteContext::Statement);
}

TEST_CASE_FIXTURE(ACFixture, "nested_recursive_function")
{
    check(R"(
        local function outer()
            local function inner()
@1            end
        end
    )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.count("inner"));
    CHECK(ac.entryMap.count("outer"));
}

TEST_CASE_FIXTURE(ACFixture, "user_defined_local_functions_in_own_definition")
{
    check(R"(
        local function abc()
@1
        end
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("abc"));
    CHECK(ac.entryMap.count("table"));
    CHECK(ac.entryMap.count("math"));

    check(R"(
        local abc = function()
@1
        end
    )");

    ac = autocomplete('1');

    CHECK(ac.entryMap.count("abc")); // FIXME: This is actually incorrect!
    CHECK(ac.entryMap.count("table"));
    CHECK(ac.entryMap.count("math"));
}

TEST_CASE_FIXTURE(ACFixture, "global_functions_are_not_scoped_lexically")
{
    check(R"(
        if true then
            function abc()

            end
        end
@1    )");

    auto ac = autocomplete('1');

    CHECK(!ac.entryMap.empty());
    CHECK(ac.entryMap.count("abc"));
    CHECK(ac.entryMap.count("table"));
    CHECK(ac.entryMap.count("math"));
}

TEST_CASE_FIXTURE(ACFixture, "local_functions_fall_out_of_scope")
{
    check(R"(
        if true then
            local function abc()

            end
        end
@1    )");

    auto ac = autocomplete('1');

    CHECK_NE(0, ac.entryMap.size());
    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "abc");
}

TEST_CASE_FIXTURE(ACFixture, "function_parameters")
{
    check(R"(
        function abc(test)

@1        end
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("test"));
}

TEST_CASE_FIXTURE(ACBuiltinsFixture, "get_member_completions")
{
    ScopedFastFlag tableDiscard{FFlag::LuwuTableDiscard, true};

    check(R"(
        local a = table.@1
    )");

    auto ac = autocomplete('1');

    CHECK_EQ(18, ac.entryMap.size());
    CHECK(ac.entryMap.count("find"));
    CHECK(ac.entryMap.count("discard"));
    CHECK(ac.entryMap.count("pack"));
    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "math");
    CHECK_EQ(ac.context, AutocompleteContext::Property);
}

TEST_CASE_FIXTURE(ACFixture, "nested_member_completions")
{
    check(R"(
        local tbl = { abc = { def = 1234, egh = false } }
        tbl.abc. @1
    )");

    auto ac = autocomplete('1');
    CHECK_EQ(2, ac.entryMap.size());
    CHECK(ac.entryMap.count("def"));
    CHECK(ac.entryMap.count("egh"));
    CHECK_EQ(ac.context, AutocompleteContext::Property);
}

TEST_CASE_FIXTURE(ACFixture, "unsealed_table")
{
    check(R"(
        local tbl = {}
        tbl.prop = 5
        tbl.@1
    )");

    auto ac = autocomplete('1');
    CHECK_EQ(1, ac.entryMap.size());
    CHECK(ac.entryMap.count("prop"));
    CHECK_EQ(ac.context, AutocompleteContext::Property);
}

TEST_CASE_FIXTURE(ACFixture, "unsealed_table_2")
{
    check(R"(
        local tbl = {}
        local inner = { prop = 5 }
        tbl.inner = inner
        tbl.inner. @1
    )");

    auto ac = autocomplete('1');
    CHECK_EQ(1, ac.entryMap.size());
    CHECK(ac.entryMap.count("prop"));
    CHECK_EQ(ac.context, AutocompleteContext::Property);
}

TEST_CASE_FIXTURE(ACFixture, "cyclic_table")
{
    check(R"(
        local abc = {}
        local def = { abc = abc }
        abc.def = def
        abc.def. @1
    )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.count("abc"));
    CHECK_EQ(ac.context, AutocompleteContext::Property);
}

TEST_CASE_FIXTURE(ACFixture, "table_union")
{
    check(R"(
        type t1 = { a1 : string, b2 : number }
        type t2 = { b2 : string, c3 : string }
        function func(abc : t1 | t2)
            abc.  @1
        end
    )");

    auto ac = autocomplete('1');
    CHECK_EQ(1, ac.entryMap.size());
    CHECK(ac.entryMap.count("b2"));
    CHECK_EQ(ac.context, AutocompleteContext::Property);
}

TEST_CASE_FIXTURE(ACFixture, "table_intersection")
{
    check(R"(
        type t1 = { a1 : string, b2 : number }
        type t2 = { b2 : number, c3 : string }
        function func(abc : t1 & t2)
            abc.  @1
        end
    )");

    auto ac = autocomplete('1');
    CHECK_EQ(3, ac.entryMap.size());
    CHECK(ac.entryMap.count("a1"));
    CHECK(ac.entryMap.count("b2"));
    CHECK(ac.entryMap.count("c3"));
    CHECK_EQ(ac.context, AutocompleteContext::Property);
}

TEST_CASE_FIXTURE(ACBuiltinsFixture, "get_string_completions")
{
    ScopedFastFlag tableDiscard{FFlag::LuwuTableDiscard, true};

    check(R"(
        local a = ("foo"):@1
    )");

    auto ac = autocomplete('1');

    // Luwu String Extensions (rfcs/string-extensions.md): 9 more methods (trim, trimstart, trimend, cutstart, cutend,
    // startswith, endswith, contains, replace)
    CHECK_EQ(FFlag::LuwuStringExtensions ? 26 : 17, ac.entryMap.size());
    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "discard");
    CHECK_EQ(ac.context, AutocompleteContext::Property);
}

TEST_CASE_FIXTURE(ACFixture, "get_suggestions_for_new_statement")
{
    check("@1");

    auto ac = autocomplete('1');

    CHECK_NE(0, ac.entryMap.size());

    CHECK(ac.entryMap.count("table"));
    CHECK_EQ(ac.context, AutocompleteContext::Statement);
}

TEST_CASE_FIXTURE(ACFixture, "get_suggestions_for_the_very_start_of_the_script")
{
    check(R"(@1

        function aaa() end
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("table"));
    CHECK_EQ(ac.context, AutocompleteContext::Statement);
}

TEST_CASE_FIXTURE(ACFixture, "method_call_inside_function_body")
{
    check(R"(
        local game = { GetService=function(s) return 'hello' end }

        function a()
            game:  @1
        end
    )");

    auto ac = autocomplete('1');

    CHECK_NE(0, ac.entryMap.size());

    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "math");
    CHECK_EQ(ac.context, AutocompleteContext::Property);
}

TEST_CASE_FIXTURE(ACBuiltinsFixture, "method_call_inside_if_conditional")
{
    check(R"(
        if table:  @1
    )");

    auto ac = autocomplete('1');

    CHECK_NE(0, ac.entryMap.size());
    CHECK(ac.entryMap.count("concat"));
    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "math");
    CHECK_EQ(ac.context, AutocompleteContext::Property);
}

TEST_CASE_FIXTURE(ACFixture, "statement_between_two_statements")
{
    check(R"(
        function getmyscripts() end

        g@1

        getmyscripts()
    )");

    auto ac = autocomplete('1');

    CHECK_NE(0, ac.entryMap.size());

    CHECK(ac.entryMap.count("getmyscripts"));

    CHECK_EQ(ac.context, AutocompleteContext::Statement);
}

TEST_CASE_FIXTURE(ACFixture, "bias_toward_inner_scope")
{
    check(R"(
        local A = {one=1}

        function B()
            local A = {two=2}

            A  @1
        end
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("A"));
    CHECK_EQ(ac.context, AutocompleteContext::Statement);

    TypeId t = follow(*ac.entryMap["A"].type);
    const TableType* tt = get<TableType>(t);
    REQUIRE(tt);

    CHECK(tt->props.count("two"));
}

TEST_CASE_FIXTURE(ACFixture, "recommend_statement_starting_keywords")
{
    check("@1");
    auto ac = autocomplete('1');
    CHECK(ac.entryMap.count("local"));
    CHECK_EQ(ac.context, AutocompleteContext::Statement);

    check("local i = @1");
    auto ac2 = autocomplete('1');
    CHECK(!ac2.entryMap.count("local"));
    CHECK_EQ(ac2.context, AutocompleteContext::Expression);
}

TEST_CASE_FIXTURE(ACFixture, "do_not_overwrite_context_sensitive_kws")
{
    check(R"(
        local function continue()
        end


@1    )");

    auto ac = autocomplete('1');

    AutocompleteEntry entry = ac.entryMap["continue"];
    CHECK(entry.kind == AutocompleteEntryKind::Binding);
    CHECK_EQ(ac.context, AutocompleteContext::Statement);
}

TEST_CASE_FIXTURE(ACFixture, "dont_offer_any_suggestions_from_within_a_comment")
{
    check(R"(
        --!strict
        local foo = {}
        function foo:bar() end

        --[[
            foo:@1
        ]]
    )");

    auto ac = autocomplete('1');

    CHECK_EQ(0, ac.entryMap.size());
    CHECK_EQ(ac.context, AutocompleteContext::Unknown);
}

TEST_CASE_FIXTURE(ACFixture, "dont_offer_any_suggestions_from_within_a_broken_comment")
{
    check(R"(
        --[[ @1
    )");

    auto ac = autocomplete('1');

    CHECK_EQ(0, ac.entryMap.size());
    CHECK_EQ(ac.context, AutocompleteContext::Unknown);
}

TEST_CASE_FIXTURE(ACFixture, "dont_offer_any_suggestions_from_within_a_broken_comment_at_the_very_end_of_the_file")
{
    check("--[[@1");

    auto ac = autocomplete('1');
    CHECK_EQ(0, ac.entryMap.size());
    CHECK_EQ(ac.context, AutocompleteContext::Unknown);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_for_middle_keywords")
{
    check(R"(
        for x @1=
    )");

    auto ac1 = autocomplete('1');
    CHECK_EQ(ac1.entryMap.count("do"), 0);
    CHECK_EQ(ac1.entryMap.count("end"), 0);
    CHECK_EQ(ac1.context, AutocompleteContext::Unknown);

    check(R"(
        for x =@1 1
    )");

    auto ac2 = autocomplete('1');
    CHECK_EQ(ac2.entryMap.count("do"), 0);
    CHECK_EQ(ac2.entryMap.count("end"), 0);
    CHECK_EQ(ac2.context, AutocompleteContext::Unknown);

    check(R"(
        for x = 1,@1 2
    )");

    auto ac3 = autocomplete('1');
    CHECK_EQ(1, ac3.entryMap.size());
    CHECK_EQ(ac3.entryMap.count("do"), 1);
    CHECK_EQ(ac3.context, AutocompleteContext::Keyword);

    check(R"(
        for x = 1, @12,
    )");

    auto ac4 = autocomplete('1');
    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): `do` also starts a value, so it's offered where one goes
    CHECK_EQ(ac4.entryMap.count("do"), FFlag::LuwuDoExpr ? 1 : 0);
    CHECK_EQ(ac4.entryMap.count("end"), 0);
    CHECK_EQ(ac4.context, AutocompleteContext::Expression);

    check(R"(
        for x = 1, 2, @15
    )");

    auto ac5 = autocomplete('1');
    CHECK_EQ(ac5.entryMap.count("math"), 1);
    CHECK_EQ(ac5.entryMap.count("do"), FFlag::LuwuDoExpr ? 1 : 0);
    CHECK_EQ(ac5.entryMap.count("end"), 0);
    CHECK_EQ(ac5.context, AutocompleteContext::Expression);

    check(R"(
        for x = 1, 2, 5 f@1
    )");

    auto ac6 = autocomplete('1');
    // Luwu If Local (rfcs/control-flow/if-local.md): a loop's header can also be followed by a `when` chain
    CHECK_EQ(ac6.entryMap.size(), FFlag::LuwuIfLocal ? 2 : 1);
    CHECK_EQ(ac6.entryMap.count("when"), FFlag::LuwuIfLocal ? 1 : 0);
    CHECK_EQ(ac6.entryMap.count("do"), 1);
    CHECK_EQ(ac6.context, AutocompleteContext::Keyword);

    check(R"(
        for x = 1, 2, 5 do      @1
    )");

    auto ac7 = autocomplete('1');
    CHECK_EQ(ac7.entryMap.count("end"), 1);
    CHECK_EQ(ac7.context, AutocompleteContext::Statement);

    check(R"(local Foo = 1
        for x = @11, @22, @35
    )");

    for (int i = 0; i < 3; ++i)
    {
        auto ac8 = autocomplete('1' + i);
        CHECK_EQ(ac8.entryMap.count("Foo"), 1);
        CHECK_EQ(ac8.entryMap.count("do"), FFlag::LuwuDoExpr ? 1 : 0);
    }

    check(R"(local Foo = 1
        for x = @11, @22
    )");

    for (int i = 0; i < 2; ++i)
    {
        auto ac9 = autocomplete('1' + i);
        CHECK_EQ(ac9.entryMap.count("Foo"), 1);
        CHECK_EQ(ac9.entryMap.count("do"), FFlag::LuwuDoExpr ? 1 : 0);
    }
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_for_in_middle_keywords")
{
    check(R"(
        for @1
    )");

    auto ac1 = autocomplete('1');
    CHECK_EQ(0, ac1.entryMap.size());
    CHECK_EQ(ac1.context, AutocompleteContext::Unknown);

    check(R"(
        for x@1 @2
    )");

    auto ac2 = autocomplete('1');
    CHECK_EQ(0, ac2.entryMap.size());
    CHECK_EQ(ac2.context, AutocompleteContext::Unknown);

    auto ac2a = autocomplete('2');
    CHECK_EQ(1, ac2a.entryMap.size());
    CHECK_EQ(1, ac2a.entryMap.count("in"));
    CHECK_EQ(ac2a.context, AutocompleteContext::Keyword);

    check(R"(
        for x in y@1
    )");

    auto ac3 = autocomplete('1');
    CHECK_EQ(ac3.entryMap.count("table"), 1);
    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): `do` also starts a value, so it's offered where one goes
    CHECK_EQ(ac3.entryMap.count("do"), FFlag::LuwuDoExpr ? 1 : 0);
    CHECK_EQ(ac3.context, AutocompleteContext::Expression);

    check(R"(
        for x in y @1
    )");

    auto ac4 = autocomplete('1');
    // Luwu If Local (rfcs/control-flow/if-local.md): a loop's header can also be followed by a `when` chain
    CHECK_EQ(ac4.entryMap.size(), FFlag::LuwuIfLocal ? 2 : 1);
    CHECK_EQ(ac4.entryMap.count("when"), FFlag::LuwuIfLocal ? 1 : 0);
    CHECK_EQ(ac4.entryMap.count("do"), 1);
    CHECK_EQ(ac4.context, AutocompleteContext::Keyword);

    check(R"(
        for x in f f@1
    )");

    auto ac5 = autocomplete('1');
    CHECK_EQ(ac5.entryMap.size(), FFlag::LuwuIfLocal ? 2 : 1);
    CHECK_EQ(ac5.entryMap.count("when"), FFlag::LuwuIfLocal ? 1 : 0);
    CHECK_EQ(ac5.entryMap.count("do"), 1);
    CHECK_EQ(ac5.context, AutocompleteContext::Keyword);

    check(R"(
        for x in y do  @1
    )");

    auto ac6 = autocomplete('1');
    CHECK_EQ(ac6.entryMap.count("in"), 0);
    CHECK_EQ(ac6.entryMap.count("table"), 1);
    CHECK_EQ(ac6.entryMap.count("end"), 1);
    CHECK_EQ(ac6.entryMap.count("function"), 1);
    CHECK_EQ(ac6.context, AutocompleteContext::Statement);

    check(R"(
        for x in y do e@1
    )");

    auto ac7 = autocomplete('1');
    CHECK_EQ(ac7.entryMap.count("in"), 0);
    CHECK_EQ(ac7.entryMap.count("table"), 1);
    CHECK_EQ(ac7.entryMap.count("end"), 1);
    CHECK_EQ(ac7.entryMap.count("function"), 1);
    CHECK_EQ(ac7.context, AutocompleteContext::Statement);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_while_middle_keywords")
{
    check(R"(
        while@1
    )");

    auto ac1 = autocomplete('1');
    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): `do` also starts a value, so it's offered where one goes
    CHECK_EQ(ac1.entryMap.count("do"), FFlag::LuwuDoExpr ? 1 : 0);
    CHECK_EQ(ac1.entryMap.count("end"), 0);
    CHECK_EQ(ac1.context, AutocompleteContext::Expression);

    check(R"(
        while true @1
    )");

    auto ac2 = autocomplete('1');
    // Luwu If Local (rfcs/control-flow/if-local.md): a loop's header can also be followed by a `when` chain
    CHECK_EQ(FFlag::LuwuIfLocal ? 4 : 3, ac2.entryMap.size());
    CHECK_EQ(ac2.entryMap.count("when"), FFlag::LuwuIfLocal ? 1 : 0);
    CHECK_EQ(ac2.entryMap.count("do"), 1);
    CHECK_EQ(ac2.entryMap.count("and"), 1);
    CHECK_EQ(ac2.entryMap.count("or"), 1);
    CHECK_EQ(ac2.context, AutocompleteContext::Keyword);

    check(R"(
        while true do  @1
    )");

    auto ac3 = autocomplete('1');
    CHECK_EQ(ac3.entryMap.count("end"), 1);
    CHECK_EQ(ac3.context, AutocompleteContext::Statement);

    check(R"(
        while true d@1
    )");

    auto ac4 = autocomplete('1');
    CHECK_EQ(FFlag::LuwuIfLocal ? 4 : 3, ac4.entryMap.size());
    CHECK_EQ(ac4.entryMap.count("when"), FFlag::LuwuIfLocal ? 1 : 0);
    CHECK_EQ(ac4.entryMap.count("do"), 1);
    CHECK_EQ(ac4.entryMap.count("and"), 1);
    CHECK_EQ(ac4.entryMap.count("or"), 1);
    CHECK_EQ(ac4.context, AutocompleteContext::Keyword);

    check(R"(
        while t@1
    )");

    auto ac5 = autocomplete('1');
    CHECK_EQ(ac5.entryMap.count("do"), FFlag::LuwuDoExpr ? 1 : 0);
    CHECK_EQ(ac5.entryMap.count("true"), 1);
    CHECK_EQ(ac5.entryMap.count("false"), 1);
}

// Luwu If Local (rfcs/control-flow/if-local.md)
TEST_CASE_FIXTURE(ACFixture, "autocomplete_if_local_keywords")
{
    ScopedFastFlag luwuIfLocal{FFlag::LuwuIfLocal, true};

    check(R"(
        if   @1
    )");

    auto ac1 = autocomplete('1');
    CHECK_EQ(ac1.entryMap.count("local"), 1);
    CHECK_EQ(ac1.entryMap.count("const"), 1);

    check(R"(
        if x t@1
    )");

    auto ac2 = autocomplete('1');
    CHECK_EQ(ac2.entryMap.count("then"), 1);
    CHECK_EQ(ac2.entryMap.count("when"), 1);

    // the cursor after a later clause is past the condition too, not inside it
    check(R"(
        if local a = f() when a > 1 t@1
    )");

    auto ac3 = autocomplete('1');
    CHECK_EQ(ac3.entryMap.count("then"), 1);
    CHECK_EQ(ac3.entryMap.count("when"), 1);
    CHECK_EQ(ac3.context, AutocompleteContext::Keyword);

    // a binding is visible to the clauses after it
    check(R"(
        local function f() return 1 end
        if local abc = f() when ab@1
    )");

    auto ac4 = autocomplete('1');
    CHECK_EQ(ac4.entryMap.count("abc"), 1);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_loop_when_keywords")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuTableComprehensions, true},
    };

    struct Case
    {
        const char* source;
        std::vector<const char*> expected;
    };

    const Case cases[] = {
        {"for i = 1, 10 @1", {"do", "when"}},
        {"for _, v in xs @1", {"do", "when"}},
        {"for _, v in xs when v > 1 @1", {"do", "when"}},
        {"for i = 1, 10 when local j = i @1", {"do", "when"}},
        {"while   @1", {"local", "const"}},
        {"while x @1", {"do", "when"}},
        {"while local x = f() @1", {"do", "when"}},
        {"while local x = f() when x > 1 @1", {"do", "when"}},
        {"local t = { for _, v in xs @1 }", {"give", "do", "when", "for"}},
        {"local t = { for _, v in xs when v > 1 @1 }", {"give", "do", "when", "for"}},
    };

    for (const Case& c : cases)
    {
        check(c.source);
        AutocompleteResult ac = autocomplete('1');
        INFO(std::string(c.source));

        for (const char* keyword : c.expected)
        {
            INFO(std::string(keyword));
            CHECK_EQ(ac.entryMap.count(keyword), 1);
        }
    }

    // a binding in a loop's chain is visible to the clauses after it and to the body
    check(R"(
        local function f() return 1 end
        while local abc = f() when ab@1
    )");
    CHECK_EQ(autocomplete('1').entryMap.count("abc"), 1);

    check(R"(
        local function f() return 1 end
        for i = 1, 2 when local abc = f() do
            print(ab@1)
        end
    )");
    CHECK_EQ(autocomplete('1').entryMap.count("abc"), 1);
}

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md)
TEST_CASE_FIXTURE(ACFixture, "autocomplete_give_inside_do_expressions")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    check(R"(
        local x = do
            local a = 1
            @1
    )");
    CHECK_EQ(autocomplete('1').entryMap.count("give"), 1);

    check(R"(
        local x = do
            local f = function()
                @1
            end
            give 1
    )");
    CHECK_EQ(autocomplete('1').entryMap.count("give"), 0);

    check(R"(
        local a = 1
        @1
    )");
    CHECK_EQ(autocomplete('1').entryMap.count("give"), 0);
}

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): `do` where a value goes, so typing it doesn't complete to a name
TEST_CASE_FIXTURE(ACFixture, "autocomplete_do_where_a_value_goes")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    check(R"(
        local DirectoryPath = 1
        const prefix = d@1
    )");
    CHECK_EQ(autocomplete('1').entryMap.count("do"), 1);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_if_middle_keywords")
{
    check(R"(
        if   @1
    )");

    auto ac1 = autocomplete('1');
    CHECK_EQ(ac1.entryMap.count("then"), 0);
    CHECK_EQ(
        ac1.entryMap.count("function"),
        1
    ); // FIXME: This is kind of dumb.  It is technically syntactically valid but you can never do anything interesting with this.
    CHECK_EQ(ac1.entryMap.count("table"), 1);
    CHECK_EQ(ac1.entryMap.count("else"), 0);
    CHECK_EQ(ac1.entryMap.count("elseif"), 0);
    CHECK_EQ(ac1.entryMap.count("end"), 0);
    CHECK_EQ(ac1.context, AutocompleteContext::Expression);

    check(R"(
        if x  @1
    )");

    auto ac2 = autocomplete('1');
    CHECK_EQ(ac2.entryMap.count("then"), 1);
    CHECK_EQ(ac2.entryMap.count("function"), 0);
    CHECK_EQ(ac2.entryMap.count("else"), 0);
    CHECK_EQ(ac2.entryMap.count("elseif"), 0);
    CHECK_EQ(ac2.entryMap.count("end"), 0);
    CHECK_EQ(ac2.context, AutocompleteContext::Keyword);

    check(R"(
        if x t@1
    )");

    auto ac3 = autocomplete('1');
    // Luwu If Local (rfcs/control-flow/if-local.md): `when` can also follow a condition
    CHECK_EQ(FFlag::LuwuIfLocal ? 4 : 3, ac3.entryMap.size());
    CHECK_EQ(ac3.entryMap.count("then"), 1);
    CHECK_EQ(ac3.entryMap.count("and"), 1);
    CHECK_EQ(ac3.entryMap.count("or"), 1);
    CHECK_EQ(ac3.entryMap.count("when"), FFlag::LuwuIfLocal ? 1 : 0);
    CHECK_EQ(ac3.context, AutocompleteContext::Keyword);

    check(R"(
        if x then
@1
        end
    )");

    auto ac4 = autocomplete('1');
    CHECK_EQ(ac4.entryMap.count("then"), 0);
    CHECK_EQ(ac4.entryMap.count("else"), 1);
    CHECK_EQ(ac4.entryMap.count("function"), 1);
    CHECK_EQ(ac4.entryMap.count("elseif"), 1);
    CHECK_EQ(ac4.entryMap.count("end"), 0);
    CHECK_EQ(ac4.context, AutocompleteContext::Statement);

    check(R"(
        if x then
            t@1
        end
    )");

    auto ac4a = autocomplete('1');
    CHECK_EQ(ac4a.entryMap.count("then"), 0);
    CHECK_EQ(ac4a.entryMap.count("table"), 1);
    CHECK_EQ(ac4a.entryMap.count("else"), 1);
    CHECK_EQ(ac4a.entryMap.count("elseif"), 1);
    CHECK_EQ(ac4a.context, AutocompleteContext::Statement);

    check(R"(
        if x then
@1
        elseif x then
        end
    )");

    auto ac5 = autocomplete('1');
    CHECK_EQ(ac5.entryMap.count("then"), 0);
    CHECK_EQ(ac5.entryMap.count("function"), 1);
    CHECK_EQ(ac5.entryMap.count("else"), 0);
    CHECK_EQ(ac5.entryMap.count("elseif"), 0);
    CHECK_EQ(ac5.entryMap.count("end"), 0);
    CHECK_EQ(ac5.context, AutocompleteContext::Statement);

    check(R"(
        if t@1
    )");

    auto ac6 = autocomplete('1');
    CHECK_EQ(ac6.entryMap.count("true"), 1);
    CHECK_EQ(ac6.entryMap.count("false"), 1);
    CHECK_EQ(ac6.entryMap.count("then"), 0);
    CHECK_EQ(ac6.entryMap.count("function"), 1);
    CHECK_EQ(ac6.entryMap.count("else"), 0);
    CHECK_EQ(ac6.entryMap.count("elseif"), 0);
    CHECK_EQ(ac6.entryMap.count("end"), 0);
    CHECK_EQ(ac6.context, AutocompleteContext::Expression);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_until_in_repeat")
{
    check(R"(
        repeat  @1
    )");

    auto ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("table"), 1);
    CHECK_EQ(ac.entryMap.count("until"), 1);
    CHECK_EQ(ac.context, AutocompleteContext::Statement);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_until_expression")
{
    check(R"(
        repeat
        until   @1
    )");

    auto ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("table"), 1);
    CHECK_EQ(ac.context, AutocompleteContext::Expression);
}

TEST_CASE_FIXTURE(ACFixture, "local_names")
{
    check(R"(
        local ab@1
    )");

    auto ac1 = autocomplete('1');
    CHECK_EQ(ac1.entryMap.size(), 1);
    CHECK_EQ(ac1.entryMap.count("function"), 1);
    CHECK_EQ(ac1.context, AutocompleteContext::Unknown);

    check(R"(
        local ab, cd@1
    )");

    auto ac2 = autocomplete('1');
    CHECK(ac2.entryMap.empty());
    CHECK_EQ(ac2.context, AutocompleteContext::Unknown);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_end_with_fn_exprs")
{
    check(R"(
        local function f()  @1
    )");

    auto ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("end"), 1);
    CHECK_EQ(ac.context, AutocompleteContext::Statement);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_end_with_lambda")
{
    check(R"(
        local a = function() local bar = foo en@1
    )");

    auto ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("end"), 1);
    CHECK_EQ(ac.context, AutocompleteContext::Statement);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_end_inside_class_method")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    check(R"(
        class Foo
            function bar(self)
                if true then  @1
            end
        end
    )");

    auto ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("end"), 1);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_class_member_position_offers_qualifiers")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    check(R"(
        class Foo
            @1
        end
    )");

    auto ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("public"), 1);
    CHECK_EQ(ac.entryMap.count("private"), 1);
    CHECK_EQ(ac.entryMap.count("function"), 1);
    CHECK_EQ(ac.entryMap.count("if"), 0);
    CHECK_EQ(ac.entryMap.count("local"), 0);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_offers_missing_trait_members")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
    };

    check(R"(
        trait HelpInfo
            expect public const name: string
            expect private help: string
        end
        trait ArgInProgress needs HelpInfo
            expect phrase: string
            expect function parse(self, s: string, ...: number): boolean
        end
        class Flag implements ArgInProgress
            phrase = "p"
            @1
        end
    )");

    auto ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("phrase"), 0);
    REQUIRE(ac.entryMap.count("parse"));
    CHECK_EQ(ac.entryMap["parse"].insertText, "function parse(self, s: string, ...: number): boolean\nend");
    REQUIRE(ac.entryMap.count("name"));
    CHECK_EQ(ac.entryMap["name"].insertText, "public const name: string");
    REQUIRE(ac.entryMap.count("help"));
    CHECK_EQ(ac.entryMap["help"].insertText, "private help: string");
    CHECK_EQ(ac.entryMap.count("public"), 1);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_offers_missing_functions_after_function")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
    };

    const std::string traits = R"(
        trait Named
            expect function name(self): string
            function greet(self): string
                return "hi"
            end
            final function id(self): number
                return 1
            end
        end
    )";

    // A trait's expected and overridable functions, as the rest of their declarations
    check(traits + R"(
        class Cat(public n: string) implements Named
            public function __tostring(self)
                return self.n
            end
            public function @1
        end
    )");

    auto ac = autocomplete('1');
    REQUIRE(ac.entryMap.count("name"));
    CHECK_EQ(ac.entryMap["name"].insertText, "name(self): string\nend");
    REQUIRE(ac.entryMap.count("greet"));
    CHECK_EQ(ac.entryMap["greet"].insertText, "greet(self): string\nend");
    CHECK_EQ(ac.entryMap.count("id"), 0);
    CHECK_EQ(ac.entryMap.count("__eq"), 0);

    // `__` adds the metamethods it doesn't define yet
    check(traits + R"(
        class Cat(public n: string) implements Named
            public function __tostring(self)
                return self.n
            end
            public function __@1
        end
    )");

    ac = autocomplete('1');
    REQUIRE(ac.entryMap.count("__eq"));
    CHECK_EQ(ac.entryMap["__eq"].insertText, "__eq(self, other): boolean\nend");
    CHECK_EQ(ac.entryMap.count("__tostring"), 0);
    CHECK_EQ(ac.entryMap.count("__init"), 0);
    CHECK(ac.entryMap.count("name"));

    // `__init` when the class has no constructor yet
    check(R"(
        class Point
            x: number
            function __@1
        end
    )");

    ac = autocomplete('1');
    REQUIRE(ac.entryMap.count("__init"));
    CHECK_EQ(ac.entryMap["__init"].insertText, "__init(self)\nend");
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_offers_metamethods_where_a_member_starts")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // The whole declaration, with `public` when the class writes its access
    check(R"(
        class Cat(public n: string)
            __@1
        end
    )");

    auto ac = autocomplete('1');
    REQUIRE(ac.entryMap.count("__len"));
    CHECK_EQ(ac.entryMap["__len"].insertText, "public function __len(self): number\nend");
    CHECK(ac.entryMap.count("public"));
}

// Luwu Traits (rfcs/classes/traits.md): where a member starts, its placement modifiers; `own` and `scoped` only in a
// trait
TEST_CASE_FIXTURE(ACFixture, "autocomplete_offers_member_placements")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
    };

    check(R"(
        class Cat
            @1
        end
        trait Pet
            @2
        end
    )");

    auto inClass = autocomplete('1');
    CHECK(inClass.entryMap.count("shared"));
    CHECK(inClass.entryMap.count("static"));
    CHECK(!inClass.entryMap.count("own"));
    CHECK(!inClass.entryMap.count("scoped"));

    auto inTrait = autocomplete('2');
    CHECK(inTrait.entryMap.count("shared"));
    CHECK(inTrait.entryMap.count("own"));
    CHECK(inTrait.entryMap.count("scoped"));
    CHECK(inTrait.entryMap.count("expect"));
}

// Luwu Tags (rfcs/tags.md): a `with` body is a trait whose name only the parser knows
TEST_CASE_FIXTURE(ACFixture, "autocomplete_in_and_around_tag_bodies")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::DebugLuwuTags, true},
    };

    check("tag Meters(value: number) with\n    function double(self): number\n        return self.@1\n    end\nend\nlocal m: @2 = @3\n");

    AutocompleteEntryMap members = autocomplete('1').entryMap;
    CHECK(members.count("value"));

    AutocompleteEntryMap types = autocomplete('2').entryMap;
    CHECK(types.count("Meters"));
    CHECK(!types.count("Meters with"));

    AutocompleteEntryMap values = autocomplete('3').entryMap;
    CHECK(values.count("Meters"));
    CHECK(!values.count("Meters with"));
}

// Luwu Tags (rfcs/tags.md): a tag can be declared in a body like a class
TEST_CASE_FIXTURE(ACFixture, "autocomplete_offers_nested_tags")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::DebugLuwuTags, true},
    };

    check("trait Status\n    as@1\n    associated t@2\n    associated tag Manager, Director\nend\n");
    AutocompleteEntryMap member = autocomplete('1').entryMap;
    CHECK(member.count("associated"));
    CHECK(member.count("associated tag"));
    CHECK(member.count("variant tag"));

    AutocompleteEntryMap word = autocomplete('2').entryMap;
    CHECK_EQ(word.size(), 4);
    CHECK(word.count("tag"));

    // the member below an unfinished trait list is a tag
    check("trait Status\n    enum Markers\n        trait Blocked end\n    end\n    variant enum Waiting needs Status.Markers.@1\n"
          "        associated tag Manager, Director, VP\n    end\nend\n");
    AutocompleteEntryMap traits = autocomplete('1').entryMap;
    CHECK_EQ(traits.size(), 1);
    CHECK(traits.count("Blocked"));
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): a trait or enum body offers `variant` and `associated`
TEST_CASE_FIXTURE(ACFixture, "autocomplete_offers_variant_and_associated")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::DebugLuwuTags, false},
    };

    check(R"(
        enum Erroring
            var@1
        end
        class Cat
            @2
        end
    )");

    auto inEnum = autocomplete('1');
    CHECK(inEnum.entryMap.count("variant"));
    CHECK(inEnum.entryMap.count("associated"));

    auto inClass = autocomplete('2');
    CHECK(!inClass.entryMap.count("variant"));
    CHECK(!inClass.entryMap.count("associated"));

    for (const char* keyword : {"class", "trait", "enum"})
    {
        CAPTURE(keyword);
        CHECK(inEnum.entryMap.count(std::string("associated ") + keyword));
        CHECK(inEnum.entryMap.count(std::string("variant ") + keyword));
        CHECK(inClass.entryMap.count(keyword));
        CHECK(!inClass.entryMap.count(std::string("associated ") + keyword));
    }

    // after either word, only what can follow it
    for (const char* body : {
             "associated @1",
             "variant @1",
             "associated c@1",
             "variant e@1",
             "associated @1\n    associated class Manager end",
             "associated t@1\n    class Manager end",
             "variant @1\n    class Manager end",
             "variant e@1\n    name: string = \"\"",
             "class Manager end\n    associated @1\n    function f(self) end",
         })
    {
        CAPTURE(std::string(body));
        check(std::string("trait Status\n    ") + body + "\nend\n");
        AutocompleteEntryMap words = autocomplete('1').entryMap;
        CHECK_EQ(words.size(), 3);
        CHECK(words.count("class"));
        CHECK(words.count("trait"));
        CHECK(words.count("enum"));
    }

    // the word belongs to a declaration above
    check("trait Status\n    associated class Manager end\n    @1\nend\n");
    CHECK(autocomplete('1').entryMap.count("associated"));
}

// Luwu Nested Declarations (rfcs/nested-declarations.md)
TEST_CASE_FIXTURE(ACFixture, "autocomplete_nested_declarations")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    auto completing = [&](const std::string& whom, const std::string& returned, const std::string& value, const std::string& after)
    {
        check(
            "trait Status\n    associated enum Waiting\n        class Manager end\n        type Whom = " + whom +
            "\n    end\n    associated class Done end\n    function f(self): " + returned + "\n        return " + value +
            "\n    end\nend\nlocal x: " + after + "\n"
        );
        return autocomplete('1').entryMap;
    };

    // names in scope: the body's and those of the bodies around it
    AutocompleteEntryMap inBody = completing("M@1", "unknown", "1", "number");
    CHECK(inBody.count("Manager"));
    CHECK(inBody.count("Waiting"));
    CHECK(inBody.count("Done"));

    // a path offers what its last name declares, not what its first name does
    for (const AutocompleteEntryMap& afterPath :
         {completing("Status.Waiting.@1", "unknown", "1", "number"),
          completing("Waiting.@1", "unknown", "1", "number"),
          completing("Manager", "Waiting.@1", "1", "number"),
          completing("Manager", "unknown", "1", "Status.Waiting.@1")})
    {
        CHECK(afterPath.count("Manager"));
        CHECK(!afterPath.count("Done"));
        CHECK(!afterPath.count("Waiting"));
    }

    AutocompleteEntryMap value = completing("Manager", "unknown", "D@1", "number");
    CHECK(value.count("Waiting"));
    CHECK(value.count("Done"));
    CHECK(!value.count("Manager"));
}

// Luwu Traits (rfcs/classes/traits.md): `needs` and `implements` lists offer traits and the declarations that hold traits
TEST_CASE_FIXTURE(ACFixture, "autocomplete_trait_lists")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    auto completing = [&](const std::string& declaration)
    {
        check(
            "trait Plain end\nclass NoTraits end\ntrait Status\n    associated enum Markers\n        trait NotReady end\n        trait Blocked end\n"
            "        type Whom = string\n    end\n    " +
            declaration + "\nend\n"
        );
        return autocomplete('1').entryMap;
    };

    // The next line's member must not be read as the name missing after the last dot
    for (const char* declaration : {
             "variant enum Waiting needs Status.Markers.@1\n        associated class Manager end\n    end",
             "variant enum Waiting needs Status.Markers.Blocked, Status.Markers.@1\n        associated class Manager end\n    end",
             "variant enum Waiting needs Status.Markers.@1\n    end",
             "variant enum Waiting needs Markers.@1\n    end",
             "variant enum Waiting needs Status.Markers.Bl@1\n        associated class Manager end\n    end",
             "variant class Done implements Status.Markers.@1\n        public name: string\n    end",
             "variant class Done implements Status.Markers.@1\n        name: string\n    end",
             "variant class Done implements Status.Markers.@1\n        function f(self) end\n    end",
             "variant class Done implements Status.Markers.@1 end",
         })
    {
        CAPTURE(declaration);
        AutocompleteEntryMap names = completing(declaration);
        CHECK(names.count("NotReady"));
        CHECK(names.count("Blocked"));
        CHECK_EQ(names.size(), 2);
    }

    AutocompleteEntryMap inStatus = completing("variant enum Waiting needs Status.@1\n        associated class Manager end\n    end");
    CHECK(inStatus.count("Markers"));
    CHECK(!inStatus.count("NotReady"));

    for (const char* declaration : {
             "variant enum Waiting needs Pl@1\n    end",
             "variant enum Waiting needs Status.Markers.Blocked, @1\n        associated class Manager end\n    end",
             "variant enum Waiting needs St@1.Markers.Blocked\n    end",
             "variant class Done implements Pl@1\n        public name: string\n    end",
         })
    {
        CAPTURE(declaration);
        AutocompleteEntryMap names = completing(declaration);
        CHECK(names.count("Plain"));
        CHECK(names.count("Status"));
        CHECK(names.count("Markers"));
        CHECK(!names.count("NoTraits"));
        CHECK(!names.count("Waiting"));
        CHECK(!names.count("string"));
        CHECK(!names.count("public"));
    }
}

// Luwu Traits (rfcs/classes/traits.md): `inherit` starts a member, and inside its parentheses the words it doesn't have yet
TEST_CASE_FIXTURE(ACFixture, "autocomplete_offers_inherit_pattern_words")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
    };

    check(R"(
        trait Pet
            @1
            inherit(own & @2
        end
        class Cat
            inherit(@3) x = 1
        end
    )");

    CHECK(autocomplete('1').entryMap.count("inherit"));

    auto inTrait = autocomplete('2');
    CHECK(!inTrait.entryMap.count("own"));
    CHECK(inTrait.entryMap.count("classes"));
    CHECK(inTrait.entryMap.count("objects"));
    CHECK(inTrait.entryMap.count("traits"));

    // a class has no traits needing it
    auto inClass = autocomplete('3');
    CHECK(inClass.entryMap.count("own"));
    CHECK(!inClass.entryMap.count("traits"));
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_offers_a_traits_special_functions")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
    };

    check(R"(
        trait Shape
            function __@1
        end
    )");

    auto ac = autocomplete('1');
    REQUIRE(ac.entryMap.count("__create"));
    CHECK_EQ(ac.entryMap["__create"].insertText, "__create(...)\nend");
    CHECK_EQ(ac.entryMap.count("__implemented"), 0);
    CHECK_EQ(ac.entryMap.count("__init"), 0);

    // `__implemented` is always final
    check(R"(
        trait Shape
            final function __@1
        end
    )");

    ac = autocomplete('1');
    REQUIRE(ac.entryMap.count("__implemented"));
    CHECK_EQ(ac.entryMap["__implemented"].insertText, "__implemented(cls)\nend");
    CHECK_EQ(ac.entryMap.count("__create"), 0);
    CHECK_EQ(ac.entryMap.count("__tostring"), 0);
}

// `__create` and `__implemented` belong to the trait, called through `Trait(...)` and when a class implements it. An
// object has neither.
TEST_CASE_FIXTURE(ACFixture, "autocomplete_hides_a_traits_special_functions_on_objects")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
    };

    check(R"(
        trait Path
            function __create(p: string)
                return Plain()
            end
            final function __implemented(cls) end
            function join(self) end
        end
        class Plain() implements Path end
        local plain = Plain()
        local path: Path = plain
        local a = plain:@1
        local b = plain.@2
        local c = path:@3
        local d = path.@4
    )");

    for (char marker : {'1', '2', '3', '4'})
    {
        INFO(marker);
        auto ac = autocomplete(marker);
        CHECK(ac.entryMap.count("join"));
        CHECK_EQ(ac.entryMap.count("__create"), 0);
        CHECK_EQ(ac.entryMap.count("__implemented"), 0);
    }
}

TEST_CASE_FIXTURE(ACBuiltinsFixture, "autocomplete_offers_private_class_members_only_inside_their_class")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuauExportValueSyntax, true},
        {FFlag::LuauExportValueTypecheck, true},
    };

    fileResolver.source["Module/A"] = R"(
export class Secret
    private key: string
    public id: number
    public function make(): Secret return Secret { key = "k", id = 1 } end
    public function peek(self) return self.key end
end
    )";

    getFrontend().check("Module/A");

    // The cursor is inside `Secret`'s line range in Module/A, but in another module.
    fileResolver.source["Module/B"] = R"(
local aaa = require(script.Parent.A)
local s = aaa.Secret.make()
local k = s.
    )";

    auto outside = autocomplete("Module/B", Position{3, 12});
    CHECK(outside.entryMap.count("id"));
    CHECK_FALSE(outside.entryMap.count("key"));

    auto inside = autocomplete("Module/A", Position{5, 43});
    CHECK(inside.entryMap.count("id"));
    CHECK(inside.entryMap.count("key"));
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_offers_primary_constructor_parameters_in_field_defaults")
{
    ScopedFastFlag sff{FFlag::LuwuClasses, true};

    check(R"(
local function clamp(n: number): number return n end
class Size(
    bytes: number
)
    private stored = clamp(byt@1)
    private copy = byt@2
    private function f(self) return byt@3 end
end
    )");

    CHECK(autocomplete('1').entryMap.count("bytes"));
    // a cursor right after the default's last character
    CHECK(autocomplete('2').entryMap.count("bytes"));
    // methods can't read the parameters
    CHECK_FALSE(autocomplete('3').entryMap.count("bytes"));
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_expected_type_of_an_overloaded_call_starts_at_its_first_argument")
{
    // An overloaded callee also resolves through its chosen overload; unlike a `__call`, nothing is
    // passed ahead of the written arguments.
    check(R"(
        local f: ((mode: "left" | "right") -> ()) & ((n: number) -> ()) = nil :: any
        f("@1left")
    )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.count("left"));
    CHECK(ac.entryMap.count("right"));
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_end_of_do_block")
{
    check("do @1");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("end"));

    check(R"(
        function f()
            do
                @1
        end
        @2
    )");

    ac = autocomplete('1');

    CHECK(ac.entryMap.count("end"));

    ac = autocomplete('2');

    CHECK(ac.entryMap.count("end"));
}

TEST_CASE_FIXTURE(ACFixture, "stop_at_first_stat_when_recommending_keywords")
{
    check(R"(
        repeat
            for x @1
    )");

    auto ac1 = autocomplete('1');
    CHECK_EQ(ac1.entryMap.count("in"), 1);
    CHECK_EQ(ac1.entryMap.count("until"), 0);
    CHECK_EQ(ac1.context, AutocompleteContext::Keyword);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_repeat_middle_keyword")
{
    check(R"(
        repeat @1
    )");

    auto ac1 = autocomplete('1');
    CHECK_EQ(ac1.entryMap.count("do"), 1);
    CHECK_EQ(ac1.entryMap.count("function"), 1);
    CHECK_EQ(ac1.entryMap.count("until"), 1);

    check(R"(
        repeat f f@1
    )");

    auto ac2 = autocomplete('1');
    CHECK_EQ(ac2.entryMap.count("function"), 1);
    CHECK_EQ(ac2.entryMap.count("until"), 1);

    check(R"(
        repeat
            u@1
        until
    )");

    auto ac3 = autocomplete('1');
    CHECK_EQ(ac3.entryMap.count("until"), 0);
}

TEST_CASE_FIXTURE(ACFixture, "local_function")
{
    check(R"(
        local f@1
    )");

    auto ac1 = autocomplete('1');
    CHECK_EQ(ac1.entryMap.size(), 1);
    CHECK_EQ(ac1.entryMap.count("function"), 1);

    check(R"(
        local f@1, cd
    )");

    auto ac2 = autocomplete('1');
    CHECK(ac2.entryMap.empty());
}

TEST_CASE_FIXTURE(ACFixture, "local_function")
{
    check(R"(
        local function @1
    )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.empty());

    check(R"(
        local function @1s@2
    )");

    ac = autocomplete('1');
    CHECK(ac.entryMap.empty());

    ac = autocomplete('2');
    CHECK(ac.entryMap.empty());

    check(R"(
        local function @1()@2
    )");

    ac = autocomplete('1');
    CHECK(ac.entryMap.empty());

    ac = autocomplete('2');
    CHECK(ac.entryMap.count("end"));

    check(R"(
        local function something@1
    )");

    ac = autocomplete('1');
    CHECK(ac.entryMap.empty());

    check(R"(
        local tbl = {}
        function tbl.something@1() end
    )");

    ac = autocomplete('1');
    CHECK(ac.entryMap.empty());
}

TEST_CASE_FIXTURE(ACFixture, "local_function_params")
{
    check(R"(
        local function @1a@2bc(@3d@4ef)@5 @6
    )");

    CHECK(autocomplete('1').entryMap.empty());
    CHECK(autocomplete('2').entryMap.empty());
    CHECK(autocomplete('3').entryMap.empty());
    CHECK(autocomplete('4').entryMap.empty());
    CHECK(!autocomplete('5').entryMap.empty());

    CHECK(!autocomplete('6').entryMap.empty());

    check(R"(
        local function abc(def)
@1        end
    )");

    for (unsigned int i = 23; i < 31; ++i)
    {
        CHECK(autocomplete(1, i).entryMap.empty());
    }
    CHECK(!autocomplete(1, 32).entryMap.empty());

    auto ac2 = autocomplete('1');
    CHECK_EQ(ac2.entryMap.count("abc"), 1);
    CHECK_EQ(ac2.entryMap.count("def"), 1);
    CHECK_EQ(ac2.context, AutocompleteContext::Statement);

    check(R"(
        local function abc(def, ghi@1)
        end
    )");

    auto ac3 = autocomplete('1');
    CHECK(ac3.entryMap.empty());
    CHECK_EQ(ac3.context, AutocompleteContext::Unknown);
}

TEST_CASE_FIXTURE(ACFixture, "global_function_params")
{
    check(R"(
        function abc(def)
    )");

    for (unsigned int i = 17; i < 25; ++i)
    {
        CHECK(autocomplete(1, i).entryMap.empty());
    }
    CHECK(!autocomplete(1, 26).entryMap.empty());

    check(R"(
        function abc(def)
        end
    )");

    for (unsigned int i = 17; i < 25; ++i)
    {
        CHECK(autocomplete(1, i).entryMap.empty());
    }
    CHECK(!autocomplete(1, 26).entryMap.empty());

    check(R"(
        function abc(def)
@1
        end
    )");

    auto ac2 = autocomplete('1');
    CHECK_EQ(ac2.entryMap.count("abc"), 1);
    CHECK_EQ(ac2.entryMap.count("def"), 1);
    CHECK_EQ(ac2.context, AutocompleteContext::Statement);

    check(R"(
        function abc(def, ghi@1)
        end
    )");

    auto ac3 = autocomplete('1');
    CHECK(ac3.entryMap.empty());
    CHECK_EQ(ac3.context, AutocompleteContext::Unknown);
}

TEST_CASE_FIXTURE(ACFixture, "arguments_to_global_lambda")
{
    check(R"(
        abc = function(def, ghi@1)
        end
    )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.empty());
}

TEST_CASE_FIXTURE(ACFixture, "function_expr_params")
{
    check(R"(
        abc = function(def) @1
    )");

    for (unsigned int i = 20; i < 27; ++i)
    {
        CHECK(autocomplete(1, i).entryMap.empty());
    }
    CHECK(!autocomplete('1').entryMap.empty());

    check(R"(
        abc = function(def) @1
        end
    )");

    for (unsigned int i = 20; i < 27; ++i)
    {
        CHECK(autocomplete(1, i).entryMap.empty());
    }
    CHECK(!autocomplete('1').entryMap.empty());

    check(R"(
        abc = function(def)
@1
        end
    )");

    auto ac2 = autocomplete('1');
    CHECK_EQ(ac2.entryMap.count("def"), 1);
    CHECK_EQ(ac2.context, AutocompleteContext::Statement);
}

TEST_CASE_FIXTURE(ACFixture, "local_initializer")
{
    check(R"(
        local a = t@1
    )");

    auto ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("table"), 1);
    CHECK_EQ(ac.entryMap.count("true"), 1);
}

TEST_CASE_FIXTURE(ACFixture, "local_initializer_2")
{
    check(R"(
        local a=@1
    )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.count("table"));
}

TEST_CASE_FIXTURE(ACFixture, "get_member_completions")
{
    check(R"(
        local a = 12.@13
    )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.empty());
}

TEST_CASE_FIXTURE(ACFixture, "sometimes_the_metatable_is_an_error")
{
    check(R"(
        local T = {}
        T.__index = T

        function T.new()
            return setmetatable({x=6}, X) -- oops!
        end
        local t = T.new()
        t.  @1
    )");

    autocomplete('1');
    // Don't crash!
}

TEST_CASE_FIXTURE(ACFixture, "local_types_builtin")
{
    check(R"(
local a: n@1
local b: string = "don't trip"
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("nil"));
    CHECK(ac.entryMap.count("number"));
    CHECK_EQ(ac.context, AutocompleteContext::Type);
}

TEST_CASE_FIXTURE(ACFixture, "private_types")
{
    check(R"(
do
    type num = number
    local a: n@1u
    local b: nu@2m
end
local a: nu@3
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("num"));
    CHECK(ac.entryMap.count("number"));

    ac = autocomplete('2');

    CHECK(ac.entryMap.count("num"));
    CHECK(ac.entryMap.count("number"));

    ac = autocomplete('3');

    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "num");
    CHECK(ac.entryMap.count("number"));
}

TEST_CASE_FIXTURE(ACFixture, "type_scoping_easy")
{
    check(R"(
type Table = { a: number, b: number }
do
    type Table = { x: string, y: string }
    local a: T@1
end
    )");

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count("Table"));
    REQUIRE(ac.entryMap["Table"].type);
    const TableType* tv = get<TableType>(follow(*ac.entryMap["Table"].type));
    REQUIRE(tv);
    CHECK(tv->props.count("x"));
}

TEST_CASE_FIXTURE(ACFixture, "modules_with_types")
{
    fileResolver.source["Module/A"] = R"(
export type A = { x: number, y: number }
export type B = { z: number, w: number }
return {}
    )";

    LUAU_REQUIRE_NO_ERRORS(getFrontend().check("Module/A"));

    fileResolver.source["Module/B"] = R"(
local aaa = require(script.Parent.A)
local a: aa
    )";

    getFrontend().check("Module/B");

    auto ac = autocomplete("Module/B", Position{2, 11});

    CHECK(ac.entryMap.count("aaa"));
    CHECK_EQ(ac.context, AutocompleteContext::Type);
}

TEST_CASE_FIXTURE(ACFixture, "module_type_members")
{
    fileResolver.source["Module/A"] = R"(
export type A = { x: number, y: number }
export type B = { z: number, w: number }
return {}
    )";

    LUAU_REQUIRE_NO_ERRORS(getFrontend().check("Module/A"));

    fileResolver.source["Module/B"] = R"(
local aaa = require(script.Parent.A)
local a: aaa.
    )";

    getFrontend().check("Module/B");

    auto ac = autocomplete("Module/B", Position{2, 13});

    CHECK_EQ(2, ac.entryMap.size());
    CHECK(ac.entryMap.count("A"));
    CHECK(ac.entryMap.count("B"));
    CHECK_EQ(ac.context, AutocompleteContext::Type);
}

TEST_CASE_FIXTURE(ACFixture, "argument_types")
{
    check(R"(
local function f(a: n@1
local b: string = "don't trip"
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("nil"));
    CHECK(ac.entryMap.count("number"));
    CHECK_EQ(ac.context, AutocompleteContext::Type);
}

TEST_CASE_FIXTURE(ACFixture, "return_types")
{
    check(R"(
local function f(a: number): n@1
local b: string = "don't trip"
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("nil"));
    CHECK(ac.entryMap.count("number"));
    CHECK_EQ(ac.context, AutocompleteContext::Type);
}

TEST_CASE_FIXTURE(ACFixture, "as_types")
{
    check(R"(
local a: any = 5
local b: number = (a :: n@1
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("nil"));
    CHECK(ac.entryMap.count("number"));
    CHECK_EQ(ac.context, AutocompleteContext::Type);
}

TEST_CASE_FIXTURE(ACFixture, "function_type_types")
{
    check(R"(
local a: (n@1
local b: (number, (n@2
local c: (number, (number) -> n@3
local d: (number, (number) -> (number, n@4
local e: (n: n@5
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("nil"));
    CHECK(ac.entryMap.count("number"));

    ac = autocomplete('2');

    CHECK(ac.entryMap.count("nil"));
    CHECK(ac.entryMap.count("number"));

    ac = autocomplete('3');

    CHECK(ac.entryMap.count("nil"));
    CHECK(ac.entryMap.count("number"));

    ac = autocomplete('4');

    CHECK(ac.entryMap.count("nil"));
    CHECK(ac.entryMap.count("number"));

    ac = autocomplete('5');

    CHECK(ac.entryMap.count("nil"));
    CHECK(ac.entryMap.count("number"));
}

TEST_CASE_FIXTURE(ACFixture, "generic_types")
{
    check(R"(
function f<Tee, Use>(a: T@1
local b: string = "don't trip"
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("Tee"));
    CHECK_EQ(ac.context, AutocompleteContext::Type);
}

TEST_CASE_FIXTURE(ACFixture, "type_correct_suggestion_in_argument")
{
    // local
    check(R"(
local function target(a: number, b: string) return a + #b end

local one = 4
local two = "hello"
return target(o@1
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("one"));
    CHECK(ac.entryMap["one"].typeCorrect == TypeCorrectKind::Correct);
    CHECK(ac.entryMap["two"].typeCorrect == TypeCorrectKind::None);

    check(R"(
local function target(a: number, b: string) return a + #b end

local one = 4
local two = "hello"
return target(one, t@1
    )");

    ac = autocomplete('1');

    CHECK(ac.entryMap.count("two"));
    CHECK(ac.entryMap["two"].typeCorrect == TypeCorrectKind::Correct);
    CHECK(ac.entryMap["one"].typeCorrect == TypeCorrectKind::None);

    // member
    check(R"(
local function target(a: number, b: string) return a + #b end

local a = { one = 4, two = "hello" }
return target(a.@1
    )");

    ac = autocomplete('1');

    CHECK(ac.entryMap.count("one"));
    CHECK(ac.entryMap["one"].typeCorrect == TypeCorrectKind::Correct);
    CHECK(ac.entryMap["two"].typeCorrect == TypeCorrectKind::None);

    check(R"(
local function target(a: number, b: string) return a + #b end

local a = { one = 4, two = "hello" }
return target(a.one, a.@1
    )");

    ac = autocomplete('1');

    CHECK(ac.entryMap.count("two"));
    CHECK(ac.entryMap["two"].typeCorrect == TypeCorrectKind::Correct);
    CHECK(ac.entryMap["one"].typeCorrect == TypeCorrectKind::None);

    // union match
    check(R"(
local function target(a: string?) return #b end

local a = { one = 4, two = "hello" }
return target(a.@1
    )");

    ac = autocomplete('1');

    CHECK(ac.entryMap.count("two"));
    CHECK(ac.entryMap["two"].typeCorrect == TypeCorrectKind::Correct);
    CHECK(ac.entryMap["one"].typeCorrect == TypeCorrectKind::None);
}

TEST_CASE_FIXTURE(ACFixture, "type_correct_suggestion_in_table")
{
    check(R"(
type Foo = { a: number, b: string }
local a = { one = 4, two = "hello" }
local b: Foo = { a = a.@1
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("one"));
    CHECK(ac.entryMap["one"].typeCorrect == TypeCorrectKind::Correct);
    CHECK(ac.entryMap["two"].typeCorrect == TypeCorrectKind::None);
    CHECK_EQ(ac.context, AutocompleteContext::Property);

    check(R"(
type Foo = { a: number, b: string }
local a = { one = 4, two = "hello" }
local b: Foo = { b = a.@1
    )");

    ac = autocomplete('1');

    CHECK(ac.entryMap.count("two"));
    CHECK(ac.entryMap["two"].typeCorrect == TypeCorrectKind::Correct);
    CHECK(ac.entryMap["one"].typeCorrect == TypeCorrectKind::None);
    CHECK_EQ(ac.context, AutocompleteContext::Property);
}

TEST_CASE_FIXTURE(ACFixture, "type_correct_function_return_types")
{
    check(R"(
local function target(a: number, b: string) return a + #b end
local function bar1(a: number) return -a end
local function bar2(a: string) return a .. 'x' end

return target(b@1
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("bar1"));
    CHECK(ac.entryMap["bar1"].typeCorrect == TypeCorrectKind::CorrectFunctionResult);
    CHECK(ac.entryMap["bar2"].typeCorrect == TypeCorrectKind::None);

    check(R"(
local function target(a: number, b: string) return a + #b end
local function bar1(a: number) return -a end
local function bar2(a: string) return a .. 'x' end

return target(bar1, b@1
    )");

    ac = autocomplete('1');

    CHECK(ac.entryMap.count("bar2"));
    CHECK(ac.entryMap["bar2"].typeCorrect == TypeCorrectKind::CorrectFunctionResult);
    CHECK(ac.entryMap["bar1"].typeCorrect == TypeCorrectKind::None);

    check(R"(
local function target(a: number, b: string) return a + #b end
local function bar1(a: number): (...number) return -a, a end
local function bar2(a: string) return a .. 'x' end

return target(b@1
    )");

    ac = autocomplete('1');

    CHECK(ac.entryMap.count("bar1"));
    CHECK(ac.entryMap["bar1"].typeCorrect == TypeCorrectKind::CorrectFunctionResult);
    CHECK(ac.entryMap["bar2"].typeCorrect == TypeCorrectKind::None);
}

TEST_CASE_FIXTURE(ACFixture, "type_correct_local_type_suggestion")
{
    check(R"(
local b: s@1 = "str"
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("string"));
    CHECK(ac.entryMap["string"].typeCorrect == TypeCorrectKind::Correct);

    check(R"(
local function f() return "str" end
local b: s@1 = f()
    )");

    ac = autocomplete('1');

    CHECK(ac.entryMap.count("string"));
    CHECK(ac.entryMap["string"].typeCorrect == TypeCorrectKind::Correct);

    check(R"(
local b: s@1, c: n@2 = "str", 2
    )");

    ac = autocomplete('1');

    CHECK(ac.entryMap.count("string"));
    CHECK(ac.entryMap["string"].typeCorrect == TypeCorrectKind::Correct);

    ac = autocomplete('2');

    CHECK(ac.entryMap.count("number"));
    CHECK(ac.entryMap["number"].typeCorrect == TypeCorrectKind::Correct);

    check(R"(
local function f() return 1, "str", 3 end
local a: b@1, b: n@2, c: s@3, d: n@4 = false, f()
    )");

    ac = autocomplete('1');

    CHECK(ac.entryMap.count("boolean"));
    CHECK(ac.entryMap["boolean"].typeCorrect == TypeCorrectKind::Correct);

    ac = autocomplete('2');

    CHECK(ac.entryMap.count("number"));
    CHECK(ac.entryMap["number"].typeCorrect == TypeCorrectKind::Correct);

    ac = autocomplete('3');

    CHECK(ac.entryMap.count("string"));
    CHECK(ac.entryMap["string"].typeCorrect == TypeCorrectKind::Correct);

    ac = autocomplete('4');

    CHECK(ac.entryMap.count("number"));
    CHECK(ac.entryMap["number"].typeCorrect == TypeCorrectKind::Correct);

    check(R"(
local function f(): ...number return 1, 2, 3 end
local a: boolean, b: n@1 = false, f()
    )");

    ac = autocomplete('1');

    CHECK(ac.entryMap.count("number"));
    CHECK(ac.entryMap["number"].typeCorrect == TypeCorrectKind::Correct);
}

TEST_CASE_FIXTURE(ACFixture, "type_correct_function_type_suggestion")
{
    check(R"(
local b: (n@1) -> number = function(a: number, b: string) return a + #b end
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("number"));
    CHECK(ac.entryMap["number"].typeCorrect == TypeCorrectKind::Correct);

    check(R"(
local b: (number, s@1 = function(a: number, b: string) return a + #b end
    )");

    ac = autocomplete('1');

    CHECK(ac.entryMap.count("string"));
    CHECK(ac.entryMap["string"].typeCorrect == TypeCorrectKind::Correct);

    check(R"(
local b: (number, string) -> b@1 = function(a: number, b: string): boolean return a + #b == 0 end
    )");

    ac = autocomplete('1');

    CHECK(ac.entryMap.count("boolean"));
    CHECK(ac.entryMap["boolean"].typeCorrect == TypeCorrectKind::Correct);

    check(R"(
local b: (number, ...s@1) = function(a: number, ...: string) return a end
    )");

    ac = autocomplete('1');

    CHECK(ac.entryMap.count("string"));
    CHECK(ac.entryMap["string"].typeCorrect == TypeCorrectKind::Correct);

    check(R"(
local b: (number) -> ...s@1 = function(a: number): ...string return "a", "b", "c" end
    )");

    ac = autocomplete('1');

    CHECK(ac.entryMap.count("string"));
    CHECK(ac.entryMap["string"].typeCorrect == TypeCorrectKind::Correct);
}

TEST_CASE_FIXTURE(ACFixture, "type_correct_full_type_suggestion")
{
    check(R"(
local b:@1 @2= "str"
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("string"));
    CHECK(ac.entryMap["string"].typeCorrect == TypeCorrectKind::Correct);

    ac = autocomplete('2');

    CHECK(ac.entryMap.count("string"));
    CHECK(ac.entryMap["string"].typeCorrect == TypeCorrectKind::Correct);

    check(R"(
local b: @1= function(a: number) return -a end
    )");

    ac = autocomplete('1');

    CHECK(ac.entryMap.count("(number) -> number"));
    CHECK(ac.entryMap["(number) -> number"].typeCorrect == TypeCorrectKind::Correct);
}

TEST_CASE_FIXTURE(ACFixture, "type_correct_argument_type_suggestion")
{
    check(R"(
local function target(a: number, b: string) return a + #b end

local function d(a: n@1, b)
    return target(a, b)
end
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("number"));
    CHECK(ac.entryMap["number"].typeCorrect == TypeCorrectKind::Correct);

    check(R"(
local function target(a: number, b: string) return a + #b end

local function d(a, b: s@1)
    return target(a, b)
end
    )");

    ac = autocomplete('1');

    CHECK(ac.entryMap.count("string"));
    CHECK(ac.entryMap["string"].typeCorrect == TypeCorrectKind::Correct);

    check(R"(
local function target(a: number, b: string) return a + #b end

local function d(a:@1 @2, b)
    return target(a, b)
end
    )");

    ac = autocomplete('1');

    CHECK(ac.entryMap.count("number"));
    CHECK(ac.entryMap["number"].typeCorrect == TypeCorrectKind::Correct);

    ac = autocomplete('2');

    CHECK(ac.entryMap.count("number"));
    CHECK(ac.entryMap["number"].typeCorrect == TypeCorrectKind::Correct);

    check(R"(
local function target(a: number, b: string) return a + #b end

local function d(a, b: @1)@2: number
    return target(a, b)
end
    )");

    ac = autocomplete('1');

    CHECK(ac.entryMap.count("string"));
    CHECK(ac.entryMap["string"].typeCorrect == TypeCorrectKind::Correct);

    ac = autocomplete('2');

    CHECK(ac.entryMap["string"].typeCorrect == TypeCorrectKind::None);
}

TEST_CASE_FIXTURE(ACFixture, "type_correct_expected_argument_type_suggestion")
{
    check(R"(
local function target(callback: (a: number, b: string) -> number) return callback(4, "hello") end

local x = target(function(a: @1
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("number"));
    CHECK(ac.entryMap["number"].typeCorrect == TypeCorrectKind::Correct);

    check(R"(
local function target(callback: (a: number, b: string) -> number) return callback(4, "hello") end

local x = target(function(a: n@1
    )");

    ac = autocomplete('1');

    CHECK(ac.entryMap.count("number"));
    CHECK(ac.entryMap["number"].typeCorrect == TypeCorrectKind::Correct);

    check(R"(
local function target(callback: (a: number, b: string) -> number) return callback(4, "hello") end

local x = target(function(a: n@1, b: @2)
    return a + #b
end)
    )");

    ac = autocomplete('1');

    CHECK(ac.entryMap.count("number"));
    CHECK(ac.entryMap["number"].typeCorrect == TypeCorrectKind::Correct);

    ac = autocomplete('2');

    CHECK(ac.entryMap.count("string"));
    CHECK(ac.entryMap["string"].typeCorrect == TypeCorrectKind::Correct);

    check(R"(
local function target(callback: (...number) -> number) return callback(1, 2, 3) end

local x = target(function(a: n@1)
    return a
end
    )");

    ac = autocomplete('1');

    CHECK(ac.entryMap.count("number"));
    CHECK(ac.entryMap["number"].typeCorrect == TypeCorrectKind::Correct);
}

TEST_CASE_FIXTURE(ACFixture, "type_correct_expected_argument_type_pack_suggestion")
{
    check(R"(
local function target(callback: (...number) -> number) return callback(1, 2, 3) end

local x = target(function(...:n@1)
    return a
end
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("number"));
    CHECK(ac.entryMap["number"].typeCorrect == TypeCorrectKind::Correct);

    check(R"(
local function target(callback: (...number) -> number) return callback(1, 2, 3) end

local x = target(function(a:number, b:number, ...:@1)
    return a + b
end
    )");

    ac = autocomplete('1');

    CHECK(ac.entryMap.count("number"));
    CHECK(ac.entryMap["number"].typeCorrect == TypeCorrectKind::Correct);
}

TEST_CASE_FIXTURE(ACFixture, "type_correct_expected_return_type_suggestion")
{
    check(R"(
local function target(callback: () -> number) return callback() end

local x = target(function(): n@1
    return 1
end
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("number"));
    CHECK(ac.entryMap["number"].typeCorrect == TypeCorrectKind::Correct);

    check(R"(
local function target(callback: () -> (number, number)) return callback() end

local x = target(function(): (number, n@1
    return 1, 2
end
    )");

    ac = autocomplete('1');

    CHECK(ac.entryMap.count("number"));
    CHECK(ac.entryMap["number"].typeCorrect == TypeCorrectKind::Correct);
}

TEST_CASE_FIXTURE(ACFixture, "type_correct_expected_return_type_pack_suggestion")
{
    check(R"(
local function target(callback: () -> ...number) return callback() end

local x = target(function(): ...n@1
    return 1, 2, 3
end
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("number"));
    CHECK(ac.entryMap["number"].typeCorrect == TypeCorrectKind::Correct);

    check(R"(
local function target(callback: () -> ...number) return callback() end

local x = target(function(): (number, number, ...n@1
    return 1, 2, 3
end
    )");

    ac = autocomplete('1');

    CHECK(ac.entryMap.count("number"));
    CHECK(ac.entryMap["number"].typeCorrect == TypeCorrectKind::Correct);
}

TEST_CASE_FIXTURE(ACFixture, "type_correct_expected_argument_type_suggestion_optional")
{
    check(R"(
local function target(callback: nil | (a: number, b: string) -> number) return callback(4, "hello") end

local x = target(function(a: @1
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("number"));
    CHECK(ac.entryMap["number"].typeCorrect == TypeCorrectKind::Correct);
}

TEST_CASE_FIXTURE(ACFixture, "type_correct_expected_argument_type_suggestion_self")
{
    check(R"(
local t = {}
t.x = 5
function t:target(callback: (a: number, b: string) -> number) return callback(self.x, "hello") end

local x = t:target(function(a: @1, b:@2 ) end)
local y = t.target(t, function(a: number, b: @3) end)
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("number"));
    CHECK(ac.entryMap["number"].typeCorrect == TypeCorrectKind::Correct);

    ac = autocomplete('2');

    CHECK(ac.entryMap.count("string"));
    CHECK(ac.entryMap["string"].typeCorrect == TypeCorrectKind::Correct);

    ac = autocomplete('3');

    CHECK(ac.entryMap.count("string"));
    CHECK(ac.entryMap["string"].typeCorrect == TypeCorrectKind::Correct);
}

TEST_CASE_FIXTURE(ACFixture, "do_not_suggest_internal_module_type")
{
    fileResolver.source["Module/A"] = R"(
type done = { x: number, y: number }
local function a(a: (done) -> number) return a({x=1, y=2}) end
local function b(a: ((done) -> number) -> number) return a(function(done) return 1 end) end
return {a = a, b = b}
    )";

    LUAU_REQUIRE_NO_ERRORS(getFrontend().check("Module/A"));

    fileResolver.source["Module/B"] = R"(
local ex = require(script.Parent.A)
ex.a(function(x:
    )";

    getFrontend().check("Module/B");

    auto ac = autocomplete("Module/B", Position{2, 16});

    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "done");

    fileResolver.source["Module/C"] = R"(
local ex = require(script.Parent.A)
ex.b(function(x:
    )";

    getFrontend().check("Module/C");

    ac = autocomplete("Module/C", Position{2, 16});

    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "(done) -> number");
}

TEST_CASE_FIXTURE(ACBuiltinsFixture, "suggest_external_module_type")
{
    fileResolver.source["Module/A"] = R"(
export type done = { x: number, y: number }
local function a(a: (done) -> number) return a({x=1, y=2}) end
local function b(a: ((done) -> number) -> number) return a(function(done) return 1 end) end
return {a = a, b = b}
    )";

    LUAU_REQUIRE_NO_ERRORS(getFrontend().check("Module/A"));

    fileResolver.source["Module/B"] = R"(
local ex = require(script.Parent.A)
ex.a(function(x:
    )";

    getFrontend().check("Module/B");

    auto ac = autocomplete("Module/B", Position{2, 16});

    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "done");
    CHECK(ac.entryMap.count("ex.done"));
    CHECK(ac.entryMap["ex.done"].typeCorrect == TypeCorrectKind::Correct);

    fileResolver.source["Module/C"] = R"(
local ex = require(script.Parent.A)
ex.b(function(x:
    )";

    getFrontend().check("Module/C");

    ac = autocomplete("Module/C", Position{2, 16});

    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "(done) -> number");
    CHECK(ac.entryMap.count("(ex.done) -> number"));
    CHECK(ac.entryMap["(ex.done) -> number"].typeCorrect == TypeCorrectKind::Correct);
}

TEST_CASE_FIXTURE(ACFixture, "do_not_suggest_synthetic_table_name")
{
    check(R"(
local foo = { a = 1, b = 2 }
local bar: @1= foo
    )");

    auto ac = autocomplete('1');

    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "foo");
}

TEST_CASE_FIXTURE(ACFixture, "type_correct_function_no_parenthesis")
{
    check(R"(
local function target(a: (number) -> number) return a(4) end
local function bar1(a: number) return -a end
local function bar2(a: string) return a .. 'x' end

return target(b@1
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("bar1"));
    CHECK(ac.entryMap["bar1"].typeCorrect == TypeCorrectKind::Correct);
    CHECK(ac.entryMap["bar1"].parens == ParenthesesRecommendation::None);
    CHECK(ac.entryMap["bar2"].typeCorrect == TypeCorrectKind::None);
}

TEST_CASE_FIXTURE(ACFixture, "function_in_assignment_has_parentheses")
{
    check(R"(
local function bar(a: number) return -a end
local abc = b@1
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("bar"));
    CHECK(ac.entryMap["bar"].parens == ParenthesesRecommendation::CursorInside);
}

TEST_CASE_FIXTURE(ACFixture, "function_result_passed_to_function_has_parentheses")
{
    check(R"(
local function foo() return 1 end
local function bar(a: number) return -a end
local abc = bar(@1)
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("foo"));
    CHECK(ac.entryMap["foo"].parens == ParenthesesRecommendation::CursorAfter);
}

TEST_CASE_FIXTURE(ACFixture, "type_correct_sealed_table")
{

    check(R"(
local function f(a: { x: number, y: number }) return a.x + a.y end
local fp: @1= f
    )");

    auto ac = autocomplete('1');

    if (!FFlag::DebugLuauForceOldSolver)
        REQUIRE_EQ("({ x: number, y: number }) -> number", toString(requireType("f")));
    else
    {
        // NOTE: All autocomplete tests occur under no-check mode.
        REQUIRE_EQ("({ x: number, y: number }) -> (...any)", toString(requireType("f")));
    }
    CHECK(ac.entryMap.count("({ x: number, y: number }) -> number"));
}

TEST_CASE_FIXTURE(ACFixture, "type_correct_keywords")
{
    check(R"(
local function a(x: boolean) end
local function b(x: number?) end
local function c(x: (number) -> string) end
local function d(x: ((number) -> string)?) end
local function e(x: ((number) -> string) & ((boolean) -> number)) end

local tru = {}
local ni = false

local ac = a(t@1)
local bc = b(n@2)
local cc = c(f@3)
local dc = d(f@4)
local ec = e(f@5)
    )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.count("tru"));
    CHECK(ac.entryMap["tru"].typeCorrect == TypeCorrectKind::None);
    CHECK(ac.entryMap["true"].typeCorrect == TypeCorrectKind::Correct);
    CHECK(ac.entryMap["false"].typeCorrect == TypeCorrectKind::Correct);

    ac = autocomplete('2');
    CHECK(ac.entryMap.count("ni"));
    CHECK(ac.entryMap["ni"].typeCorrect == TypeCorrectKind::None);
    CHECK(ac.entryMap["nil"].typeCorrect == TypeCorrectKind::Correct);

    ac = autocomplete('3');
    CHECK(ac.entryMap.count("false"));
    CHECK(ac.entryMap["false"].typeCorrect == TypeCorrectKind::None);
    CHECK(ac.entryMap["function"].typeCorrect == TypeCorrectKind::Correct);

    ac = autocomplete('4');
    CHECK(ac.entryMap["function"].typeCorrect == TypeCorrectKind::Correct);

    ac = autocomplete('5');
    CHECK(ac.entryMap["function"].typeCorrect == TypeCorrectKind::Correct);
}

TEST_CASE_FIXTURE(ACFixture, "type_correct_suggestion_for_overloads")
{
    if (!FFlag::DebugLuauForceOldSolver) // CLI-116814 Autocomplete needs to populate expected types for function arguments correctly
        return;                          // (overloads and singletons)
    check(R"(
local target: ((number) -> string) & ((string) -> number))

local one = 4
local two = "hello"
return target(o@1)
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("one"));
    CHECK(ac.entryMap["one"].typeCorrect == TypeCorrectKind::Correct);
    CHECK(ac.entryMap["two"].typeCorrect == TypeCorrectKind::Correct);

    check(R"(
local target: ((number) -> string) & ((number) -> number))

local one = 4
local two = "hello"
return target(o@1)
    )");

    ac = autocomplete('1');

    CHECK(ac.entryMap.count("one"));
    CHECK(ac.entryMap["one"].typeCorrect == TypeCorrectKind::Correct);
    CHECK(ac.entryMap["two"].typeCorrect == TypeCorrectKind::None);

    check(R"(
local target: ((number, number) -> string) & ((string) -> number))

local one = 4
local two = "hello"
return target(1, o@1)
    )");

    ac = autocomplete('1');

    CHECK(ac.entryMap.count("one"));
    CHECK(ac.entryMap["one"].typeCorrect == TypeCorrectKind::Correct);
    CHECK(ac.entryMap["two"].typeCorrect == TypeCorrectKind::None);
}

TEST_CASE_FIXTURE(ACFixture, "optional_members")
{
    check(R"(
local a = { x = 2, y = 3 }
type A = typeof(a)
local b: A? = a
return b.@1
    )");

    auto ac = autocomplete('1');

    CHECK_EQ(2, ac.entryMap.size());
    CHECK(ac.entryMap.count("x"));
    CHECK(ac.entryMap.count("y"));

    check(R"(
local a = { x = 2, y = 3 }
type A = typeof(a)
local b: nil | A = a
return b.@1
    )");

    ac = autocomplete('1');

    CHECK_EQ(2, ac.entryMap.size());
    CHECK(ac.entryMap.count("x"));
    CHECK(ac.entryMap.count("y"));

    check(R"(
local b: nil | nil
return b.@1
    )");

    ac = autocomplete('1');

    CHECK_EQ(0, ac.entryMap.size());
}

TEST_CASE_FIXTURE(ACFixture, "no_function_name_suggestions")
{
    check(R"(
function na@1
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.empty());

    check(R"(
local function @1
    )");

    ac = autocomplete('1');

    CHECK(ac.entryMap.empty());

    check(R"(
local function na@1
    )");

    ac = autocomplete('1');

    CHECK(ac.entryMap.empty());
}

TEST_CASE_FIXTURE(ACFixture, "skip_current_local")
{
    check(R"(
local other = 1
local name = na@1
    )");

    auto ac = autocomplete('1');

    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "name");
    CHECK(ac.entryMap.count("other"));

    check(R"(
local other = 1
local name, test = na@1
    )");

    ac = autocomplete('1');

    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "name");
    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "test");
    CHECK(ac.entryMap.count("other"));
}

TEST_CASE_FIXTURE(ACFixture, "keyword_members")
{
    check(R"(
local a = { done = 1, forever = 2 }
local b = a.do@1
local c = a.for@2
local d = a.@3
do
end
    )");

    auto ac = autocomplete('1');

    CHECK_EQ(2, ac.entryMap.size());
    CHECK(ac.entryMap.count("done"));
    CHECK(ac.entryMap.count("forever"));

    ac = autocomplete('2');

    CHECK_EQ(2, ac.entryMap.size());
    CHECK(ac.entryMap.count("done"));
    CHECK(ac.entryMap.count("forever"));

    ac = autocomplete('3');

    CHECK_EQ(2, ac.entryMap.size());
    CHECK(ac.entryMap.count("done"));
    CHECK(ac.entryMap.count("forever"));
}

TEST_CASE_FIXTURE(ACFixture, "keyword_methods")
{
    check(R"(
local a = {}
function a:done() end
local b = a:do@1
    )");

    auto ac = autocomplete('1');

    CHECK_EQ(1, ac.entryMap.size());
    CHECK(ac.entryMap.count("done"));
}

TEST_CASE_FIXTURE(ACFixture, "keyword_types")
{
    fileResolver.source["Module/A"] = R"(
export type done = { x: number, y: number }
export type other = { z: number, w: number }
return {}
    )";

    LUAU_REQUIRE_NO_ERRORS(getFrontend().check("Module/A"));

    fileResolver.source["Module/B"] = R"(
local aaa = require(script.Parent.A)
local a: aaa.do
    )";

    getFrontend().check("Module/B");

    auto ac = autocomplete("Module/B", Position{2, 15});

    CHECK_EQ(2, ac.entryMap.size());
    CHECK(ac.entryMap.count("done"));
    CHECK(ac.entryMap.count("other"));
}


TEST_CASE_FIXTURE(ACFixture, "comments")
{
    fileResolver.source["Comments"] = "--foo";

    auto ac = autocomplete("Comments", Position{0, 5});
    CHECK_EQ(0, ac.entryMap.size());
}

TEST_CASE_FIXTURE(ACBuiltinsFixture, "autocompleteProp_index_function_metamethod_is_variadic")
{
    fileResolver.source["Module/A"] = R"(
        type Foo = {x: number}
        local t = {}
        setmetatable(t, {
            __index = function(index: string): ...Foo
                return {x = 1}, {x = 2}
            end
        })

        local a = t. -- Line 9
        --          | Column 20
    )";

    auto ac = autocomplete("Module/A", Position{9, 20});
    REQUIRE_EQ(1, ac.entryMap.size());
    CHECK(ac.entryMap.count("x"));
}

TEST_CASE_FIXTURE(ACFixture, "if_then_else_full_keywords")
{
    check(R"(
local thenceforth = false
local elsewhere = false
local doover = false
local endurance = true

if 1 then@1
else@2
end

while false do@3
end

repeat@4
until
    )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.size() == 1);
    CHECK(ac.entryMap.count("then"));

    ac = autocomplete('2');
    CHECK(ac.entryMap.count("else"));
    CHECK(ac.entryMap.count("elseif"));

    ac = autocomplete('3');
    CHECK(ac.entryMap.count("do"));

    ac = autocomplete('4');
    CHECK(ac.entryMap.count("do"));

    // FIXME: ideally we want to handle start and end of all statements as well
}

TEST_CASE_FIXTURE(ACFixture, "if_then_else_elseif_completions")
{
    check(R"(
local elsewhere = false

if true then
    return 1
el@1
end
    )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.count("else"));
    CHECK(ac.entryMap.count("elseif"));
    CHECK(ac.entryMap.count("elsewhere") == 0);

    check(R"(
local elsewhere = false

if true then
    return 1
else
    return 2
el@1
end
    )");

    ac = autocomplete('1');
    CHECK(ac.entryMap.count("else") == 0);
    CHECK(ac.entryMap.count("elseif") == 0);
    CHECK(ac.entryMap.count("elsewhere"));

    check(R"(
local elsewhere = false

if true then
    print("1")
elif true then
    print("2")
el@1
end
    )");
    ac = autocomplete('1');
    CHECK(ac.entryMap.count("else"));
    CHECK(ac.entryMap.count("elseif"));
    CHECK(ac.entryMap.count("elsewhere"));
}

TEST_CASE_FIXTURE(ACFixture, "not_the_var_we_are_defining")
{
    fileResolver.source["Module/A"] = "abc,de";

    auto ac = autocomplete("Module/A", Position{0, 6});
    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "de");
}

TEST_CASE_FIXTURE(ACFixture, "recursive_function_global")
{
    fileResolver.source["global"] = R"(function abc()

end
)";

    auto ac = autocomplete("global", Position{1, 0});
    CHECK(ac.entryMap.count("abc"));
}



TEST_CASE_FIXTURE(ACFixture, "recursive_function_local")
{
    fileResolver.source["local"] = R"(local function abc()

end
)";

    auto ac = autocomplete("local", Position{1, 0});
    CHECK(ac.entryMap.count("abc"));
}

TEST_CASE_FIXTURE(ACFixture, "suggest_table_keys")
{
    if (!FFlag::DebugLuauForceOldSolver) // CLI-116812 AutocompleteTest.suggest_table_keys needs to populate expected types for nested
                                         // tables without an annotation
        return;

    check(R"(
type Test = { first: number, second: number }
local t: Test = { f@1 }
    )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.count("first"));
    CHECK(ac.entryMap.count("second"));
    CHECK_EQ(ac.context, AutocompleteContext::Property);

    // Intersection
    check(R"(
type Test = { first: number } & { second: number }
local t: Test = { f@1 }
    )");

    ac = autocomplete('1');
    CHECK(ac.entryMap.count("first"));
    CHECK(ac.entryMap.count("second"));
    CHECK_EQ(ac.context, AutocompleteContext::Property);

    // Union
    check(R"(
type Test = { first: number, second: number } | { second: number, third: number }
local t: Test = { s@1 }
    )");

    ac = autocomplete('1');
    CHECK(ac.entryMap.count("second"));
    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "first");
    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "third");
    CHECK_EQ(ac.context, AutocompleteContext::Property);

    // No parenthesis suggestion
    check(R"(
type Test = { first: (number) -> number, second: number }
local t: Test = { f@1 }
    )");

    ac = autocomplete('1');
    CHECK(ac.entryMap.count("first"));
    CHECK(ac.entryMap["first"].parens == ParenthesesRecommendation::None);
    CHECK_EQ(ac.context, AutocompleteContext::Property);

    // When key is changed
    check(R"(
type Test = { first: number, second: number }
local t: Test = { f@1 = 2 }
    )");

    ac = autocomplete('1');
    CHECK(ac.entryMap.count("first"));
    CHECK(ac.entryMap.count("second"));
    CHECK_EQ(ac.context, AutocompleteContext::Property);

    // Alternative key syntax
    check(R"(
type Test = { first: number, second: number }
local t: Test = { ["f@1"] }
    )");

    ac = autocomplete('1');
    CHECK(ac.entryMap.count("first"));
    CHECK(ac.entryMap.count("second"));
    CHECK_EQ(ac.context, AutocompleteContext::Property);

    // Not an alternative key syntax
    check(R"(
type Test = { first: number, second: number }
local t: Test = { "f@1" }
    )");

    ac = autocomplete('1');
    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "first");
    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "second");
    CHECK_EQ(ac.context, AutocompleteContext::String);

    // Skip keys that are already defined
    check(R"(
type Test = { first: number, second: number }
local t: Test = { first = 2, s@1 }
    )");

    ac = autocomplete('1');
    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "first");
    CHECK(ac.entryMap.count("second"));
    CHECK_EQ(ac.context, AutocompleteContext::Property);

    // Don't skip active key
    check(R"(
type Test = { first: number, second: number }
local t: Test = { first@1 }
    )");

    ac = autocomplete('1');
    CHECK(ac.entryMap.count("first"));
    CHECK(ac.entryMap.count("second"));
    CHECK_EQ(ac.context, AutocompleteContext::Property);

    // Inference after first key
    check(R"(
local t = {
    { first = 5, second = 10 },
    { f@1 }
}
    )");

    ac = autocomplete('1');
    CHECK(ac.entryMap.count("first"));
    CHECK(ac.entryMap.count("second"));
    CHECK_EQ(ac.context, AutocompleteContext::Property);

    check(R"(
local t = {
    [2] = { first = 5, second = 10 },
    [5] = { f@1 }
}
    )");

    ac = autocomplete('1');
    CHECK(ac.entryMap.count("first"));
    CHECK(ac.entryMap.count("second"));
    CHECK_EQ(ac.context, AutocompleteContext::Property);
}

TEST_CASE_FIXTURE(ACFixture, "suggest_table_keys_no_initial_character")
{
    check(R"(
type Test = { first: number, second: number }
local t: Test = { @1 }
    )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.count("first"));
    CHECK(ac.entryMap.count("second"));
    CHECK_EQ(ac.context, AutocompleteContext::Property);
}

TEST_CASE_FIXTURE(ACFixture, "suggest_table_keys_no_initial_character_2")
{
    check(R"(
type Test = { first: number, second: number }
local t: Test = { first = 1, @1 }
    )");

    auto ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("first"), 0);
    CHECK(ac.entryMap.count("second"));
    CHECK_EQ(ac.context, AutocompleteContext::Property);
}

TEST_CASE_FIXTURE(ACFixture, "suggest_table_keys_no_initial_character_3")
{
    check(R"(
type Properties = { TextScaled: boolean, Text: string }
local function create(props: Properties) end

create({ @1 })
    )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.size() > 0);
    CHECK(ac.entryMap.count("TextScaled"));
    CHECK(ac.entryMap.count("Text"));
    CHECK_EQ(ac.context, AutocompleteContext::Property);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_documentation_symbols")
{
    loadDefinition(R"(
        declare y: {
            x: number,
        }
    )");

    check(R"(
        local a = y.@1
    )");

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count("x"));
    CHECK_EQ(ac.entryMap["x"].documentationSymbol, "@test/global/y.x");
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_ifelse_expressions")
{
    check(R"(
local temp = false
local even = true;
local a = true
a = if t@1emp then t
a = if temp t@2
a = if temp then e@3
a = if temp then even e@4
a = if temp then even elseif t@5
a = if temp then even elseif true t@6
a = if temp then even elseif true then t@7
a = if temp then even elseif true then temp e@8
a = if temp then even elseif true then temp else e@9
        )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.count("temp"));
    CHECK(ac.entryMap.count("true"));
    CHECK(ac.entryMap.count("then") == 0);
    CHECK(ac.entryMap.count("else") == 0);
    CHECK(ac.entryMap.count("elseif") == 0);
    CHECK_EQ(ac.context, AutocompleteContext::Expression);

    ac = autocomplete('2');
    CHECK(ac.entryMap.count("temp") == 0);
    CHECK(ac.entryMap.count("true") == 0);
    CHECK(ac.entryMap.count("then"));
    CHECK(ac.entryMap.count("else") == 0);
    CHECK(ac.entryMap.count("elseif") == 0);
    CHECK_EQ(ac.context, AutocompleteContext::Keyword);

    ac = autocomplete('3');
    CHECK(ac.entryMap.count("even"));
    CHECK(ac.entryMap.count("then") == 0);
    CHECK(ac.entryMap.count("else") == 0);
    CHECK(ac.entryMap.count("elseif") == 0);
    CHECK_EQ(ac.context, AutocompleteContext::Expression);

    ac = autocomplete('4');
    CHECK(ac.entryMap.count("even") == 0);
    CHECK(ac.entryMap.count("then") == 0);
    CHECK(ac.entryMap.count("else"));
    CHECK(ac.entryMap.count("elseif"));
    CHECK_EQ(ac.context, AutocompleteContext::Keyword);

    ac = autocomplete('5');
    CHECK(ac.entryMap.count("temp"));
    CHECK(ac.entryMap.count("true"));
    CHECK(ac.entryMap.count("then") == 0);
    CHECK(ac.entryMap.count("else") == 0);
    CHECK(ac.entryMap.count("elseif") == 0);
    CHECK_EQ(ac.context, AutocompleteContext::Expression);

    ac = autocomplete('6');
    CHECK(ac.entryMap.count("temp") == 0);
    CHECK(ac.entryMap.count("true") == 0);
    CHECK(ac.entryMap.count("then"));
    CHECK(ac.entryMap.count("else") == 0);
    CHECK(ac.entryMap.count("elseif") == 0);
    CHECK_EQ(ac.context, AutocompleteContext::Keyword);

    ac = autocomplete('7');
    CHECK(ac.entryMap.count("temp"));
    CHECK(ac.entryMap.count("true"));
    CHECK(ac.entryMap.count("then") == 0);
    CHECK(ac.entryMap.count("else") == 0);
    CHECK(ac.entryMap.count("elseif") == 0);
    CHECK_EQ(ac.context, AutocompleteContext::Expression);

    ac = autocomplete('8');
    CHECK(ac.entryMap.count("even") == 0);
    CHECK(ac.entryMap.count("then") == 0);
    CHECK(ac.entryMap.count("else"));
    CHECK(ac.entryMap.count("elseif"));
    CHECK_EQ(ac.context, AutocompleteContext::Keyword);

    ac = autocomplete('9');
    CHECK(ac.entryMap.count("then") == 0);
    CHECK(ac.entryMap.count("else") == 0);
    CHECK(ac.entryMap.count("elseif") == 0);
    CHECK_EQ(ac.context, AutocompleteContext::Expression);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_if_else_regression")
{
    check(R"(
local abcdef = 0;
local temp = false
local even = true;
local a
a = if temp then even else@1
a = if temp then even else @2
a = if temp then even else abc@3
        )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.count("else") == 0);
    ac = autocomplete('2');
    CHECK(ac.entryMap.count("else") == 0);
    ac = autocomplete('3');
    CHECK(ac.entryMap.count("abcdef"));
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_interpolated_string_constant")
{
    check(R"(f(`@1`))");
    auto ac = autocomplete('1');
    CHECK(ac.entryMap.empty());
    CHECK_EQ(ac.context, AutocompleteContext::String);

    check(R"(f(`@1 {"a"}`))");
    ac = autocomplete('1');
    CHECK(ac.entryMap.empty());
    CHECK_EQ(ac.context, AutocompleteContext::String);

    check(R"(f(`{"a"} @1`))");
    ac = autocomplete('1');
    CHECK(ac.entryMap.empty());
    CHECK_EQ(ac.context, AutocompleteContext::String);

    check(R"(f(`{"a"} @1 {"b"}`))");
    ac = autocomplete('1');
    CHECK(ac.entryMap.empty());
    CHECK_EQ(ac.context, AutocompleteContext::String);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_interpolated_string_expression")
{
    check(R"(f(`expression = {@1}`))");
    auto ac = autocomplete('1');
    CHECK(ac.entryMap.count("table"));
    CHECK_EQ(ac.context, AutocompleteContext::Expression);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_interpolated_string_expression_with_comments")
{
    check(R"(f(`expression = {--[[ bla bla bla ]]@1`))");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.count("table"));
    CHECK_EQ(ac.context, AutocompleteContext::Expression);

    check(R"(f(`expression = {@1 --[[ bla bla bla ]]`))");
    ac = autocomplete('1');
    CHECK(!ac.entryMap.empty());
    CHECK(ac.entryMap.count("table"));
    CHECK_EQ(ac.context, AutocompleteContext::Expression);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_interpolated_string_as_singleton")
{
    check(R"(
        --!strict
        local function f(a: "cat" | "dog") end

        f(`@1`)
        f(`uhhh{'try'}@2`)
    )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.count("cat"));
    CHECK_EQ(ac.context, AutocompleteContext::String);

    ac = autocomplete('2');
    CHECK(ac.entryMap.empty());
    CHECK_EQ(ac.context, AutocompleteContext::String);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_explicit_type_pack")
{
    check(R"(
type A<T...> = () -> T...
local a: A<(number, s@1>
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("number"));
    CHECK(ac.entryMap.count("string"));
    CHECK_EQ(ac.context, AutocompleteContext::Type);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_first_function_arg_expected_type")
{
    check(R"(
local function foo1() return 1 end
local function foo2() return "1" end

local function bar0() return "got" .. a end
local function bar1(a: number) return "got " .. a end
local function bar2(a: number, b: string) return "got " .. a .. b end

local t = {}
function t:bar1(a: number) return "got " .. a end

local r1 = bar0(@1)
local r2 = bar1(@2)
local r3 = bar2(@3)
local r4 = t:bar1(@4)
    )");

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count("foo1"));
    CHECK(ac.entryMap["foo1"].typeCorrect == TypeCorrectKind::None);
    REQUIRE(ac.entryMap.count("foo2"));
    CHECK(ac.entryMap["foo2"].typeCorrect == TypeCorrectKind::None);

    ac = autocomplete('2');

    REQUIRE(ac.entryMap.count("foo1"));
    CHECK(ac.entryMap["foo1"].typeCorrect == TypeCorrectKind::CorrectFunctionResult);
    REQUIRE(ac.entryMap.count("foo2"));
    CHECK(ac.entryMap["foo2"].typeCorrect == TypeCorrectKind::None);

    ac = autocomplete('3');

    REQUIRE(ac.entryMap.count("foo1"));
    CHECK(ac.entryMap["foo1"].typeCorrect == TypeCorrectKind::CorrectFunctionResult);
    REQUIRE(ac.entryMap.count("foo2"));
    CHECK(ac.entryMap["foo2"].typeCorrect == TypeCorrectKind::None);

    ac = autocomplete('4');

    REQUIRE(ac.entryMap.count("foo1"));
    CHECK(ac.entryMap["foo1"].typeCorrect == TypeCorrectKind::CorrectFunctionResult);
    REQUIRE(ac.entryMap.count("foo2"));
    CHECK(ac.entryMap["foo2"].typeCorrect == TypeCorrectKind::None);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_default_type_parameters")
{
    check(R"(
type A<T = @1> = () -> T
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("number"));
    CHECK(ac.entryMap.count("string"));
    CHECK_EQ(ac.context, AutocompleteContext::Type);
}

// Luwu literal types: `literal` is resolved by name rather than bound in a scope, so it is offered on its own
TEST_CASE_FIXTURE(ACFixture, "autocomplete_offers_literal_in_types")
{
    ScopedFastFlag literalTypes{FFlag::DebugLuwuLiteralTypes, true};

    check(R"(
local function f(name: @1) end
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("literal"));
    CHECK(ac.entryMap.count("string"));
    CHECK_EQ(ac.context, AutocompleteContext::Type);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_default_type_pack_parameters")
{
    check(R"(
type A<T... = ...@1> = () -> T
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("number"));
    CHECK(ac.entryMap.count("string"));
    CHECK_EQ(ac.context, AutocompleteContext::Type);
}

TEST_CASE_FIXTURE(ACBuiltinsFixture, "autocomplete_oop_implicit_self")
{
    check(R"(
--!strict
local Class = {}
Class.__index = Class
type Class = typeof(setmetatable({} :: { x: number }, Class))
function Class.new(x: number): Class
    return setmetatable({x = x}, Class)
end
function Class.getx(self: Class)
    return self.x
end
function test()
    local c = Class.new(42)
    local n = c:@1
    print(n)
end
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("getx"));
}

TEST_CASE_FIXTURE(ACBuiltinsFixture, "autocomplete_on_string_singletons")
{
    check(R"(
        --!strict
        local foo: "hello" | "bye" = "hello"
        foo:@1
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("format"));
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_string_singletons_in_literal")
{
    // Upstream returns early here under the new solver (CLI-116814: the expected type isn't applied to
    // `tag`, because the union isn't broken apart). Luwu's ExpectedTypeVisitor expects each field of a
    // literal that matches no member yet to be whatever some member allows for it, so this runs under
    // both solvers.
    check(R"(
        type tagged = {tag:"cat", fieldx:number} | {tag:"dog", fieldy:number}
        local x: tagged = {tag="@1"}
        local y: tagged? = {tag="@2"}
        local z: { pet: tagged } = { pet = {tag="@3"} }
    )");

    for (char marker : {'1', '2', '3'})
    {
        CAPTURE(marker);
        auto ac = autocomplete(marker);

        CHECK(ac.entryMap.count("cat"));
        CHECK(ac.entryMap.count("dog"));
        CHECK_EQ(ac.context, AutocompleteContext::String);
    }
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_string_singletons")
{
    check(R"(
        type tag = "cat" | "dog"
        local function f(a: tag) end
        f("@1")
        f(@2)
        local x: tag = "@3"
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("cat"));
    CHECK(ac.entryMap.count("dog"));
    CHECK_EQ(ac.context, AutocompleteContext::String);

    ac = autocomplete('2');

    CHECK(ac.entryMap.count("\"cat\""));
    CHECK(ac.entryMap.count("\"dog\""));
    CHECK_EQ(ac.context, AutocompleteContext::Expression);

    ac = autocomplete('3');

    CHECK(ac.entryMap.count("cat"));
    CHECK(ac.entryMap.count("dog"));
    CHECK_EQ(ac.context, AutocompleteContext::String);
}

// Luwu collections: `concat` and `buffer` are marked as the wrong kind of member on a container whose elements aren't
// strings or numbers, since a declaration limits their `self`
TEST_CASE_FIXTURE(ACBuiltinsFixture, "autocomplete_marks_methods_whose_self_rejects_the_receiver")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    check(R"(
        local words = collections.Vec<<string>>()
        local flags = collections.Vec<<boolean>>()
        local a = words:@1
        local b = flags:@2
    )");

    auto words = autocomplete('1');
    REQUIRE(words.entryMap.count("concat"));
    CHECK_FALSE(words.entryMap["concat"].wrongIndexType);
    CHECK_FALSE(words.entryMap["buffer"].wrongIndexType);

    auto flags = autocomplete('2');
    REQUIRE(flags.entryMap.count("concat"));
    CHECK(flags.entryMap["concat"].wrongIndexType);
    CHECK(flags.entryMap["buffer"].wrongIndexType);
    CHECK_FALSE(flags.entryMap["push"].wrongIndexType);
}

// Luwu bundles: a string in a bundle literal completes the singletons its position's expected type allows
TEST_CASE_FIXTURE(ACBuiltinsFixture, "autocomplete_string_singletons_in_bundle_literals")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    check(R"(
        type ItemId = "torch" | "coal"
        local one: bundle.Bundle2<ItemId, number> = bundle.pack("@1", 1)
        local listed: { bundle.Bundle2<ItemId, number> } = { bundle.pack("@2", 1) }
    )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.count("torch"));
    CHECK(ac.entryMap.count("coal"));
    CHECK_EQ(ac.context, AutocompleteContext::String);

    ac = autocomplete('2');
    CHECK(ac.entryMap.count("torch"));
    CHECK(ac.entryMap.count("coal"));
}

// Luwu bundles: a literal where a union of bundles goes completes the singletons of the bundles its other values fit
TEST_CASE_FIXTURE(ACBuiltinsFixture, "autocomplete_bundle_literals_against_unions_of_bundles")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    check(R"(
        type Event = bundle.Bundle2<"join", number> | bundle.Bundle2<"leave", string> | bundle.Bundle2<"kick", string>
        local any: Event = bundle.pack("@1", 1)
        local named: Event = bundle.pack("@2", "spam")
    )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.count("join"));
    CHECK(ac.entryMap.count("leave"));
    CHECK(ac.entryMap.count("kick"));

    ac = autocomplete('2');
    CHECK(ac.entryMap.count("leave"));
    CHECK(ac.entryMap.count("kick"));
    CHECK(!ac.entryMap.count("join"));
}

// Luwu bundles: comparing a bundle's position with a string completes the singletons the position can be, which a
// function's multiple returns put there
TEST_CASE_FIXTURE(ACBuiltinsFixture, "autocomplete_string_singletons_compared_with_bundle_positions")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuDestructuring, true},
    };

    check(R"(
        type Status = "ok" | "err"
        local function status(): (Status, number)
            return "ok", 1
        end
        local r = .(status())
        if r.1 == "@1" then
        end
        local label = if r.1 == "@2" then 1 else 2
    )");

    for (char marker : {'1', '2'})
    {
        auto ac = autocomplete(marker);
        CHECK(ac.entryMap.count("ok"));
        CHECK(ac.entryMap.count("err"));
        CHECK_EQ(ac.context, AutocompleteContext::String);
    }
}

// Luwu bundles: a `.(...)` literal where a union of bundles goes completes their strings, and marks their booleans as
// fitting
TEST_CASE_FIXTURE(ACBuiltinsFixture, "autocomplete_dot_positional_literals_against_unions_of_bundles")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuDestructuring, true},
    };

    check(R"(
        type Event = .("join", number) | .("leave", string) | .("kick", string)
        local any: Event = .("@1", 1)
        local named: Event = .("@2", "spam")
        local flagged: .(true, number) | .(false, string) = .(@3)
    )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.count("join"));
    CHECK(ac.entryMap.count("leave"));
    CHECK(ac.entryMap.count("kick"));

    ac = autocomplete('2');
    CHECK(ac.entryMap.count("leave"));
    CHECK(ac.entryMap.count("kick"));
    CHECK(!ac.entryMap.count("join"));

    ac = autocomplete('3');
    REQUIRE(ac.entryMap.count("true"));
    REQUIRE(ac.entryMap.count("false"));
    CHECK_EQ(ac.entryMap["true"].typeCorrect, TypeCorrectKind::Correct);
    CHECK_EQ(ac.entryMap["false"].typeCorrect, TypeCorrectKind::Correct);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_string_singletons_in_trait_arguments")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag luwuTraits{FFlag::LuwuTraits, true};

    check(R"(
        trait Item(category: "Weapon" | "Tool" | "Currency", max = 10)
        end
        class Sword implements Item("@1")
        end
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("Weapon"));
    CHECK(ac.entryMap.count("Tool"));
    CHECK(ac.entryMap.count("Currency"));
    CHECK_EQ(ac.context, AutocompleteContext::String);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_implements_and_needs_on_the_declaration_line")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag luwuTraits{FFlag::LuwuTraits, true};

    check(R"(
        trait T @1
        end
        class C(x: number) @2
            @3
        end
    )");

    CHECK_EQ(autocomplete('1').entryMap.count("needs"), 1);
    CHECK_EQ(autocomplete('1').entryMap.count("implements"), 0);
    CHECK_EQ(autocomplete('2').entryMap.count("implements"), 1);
    CHECK_EQ(autocomplete('2').entryMap.count("needs"), 0);
    // a member's position, on its own line
    CHECK_EQ(autocomplete('3').entryMap.count("implements"), 0);
}

TEST_CASE_FIXTURE(ACFixture, "string_singleton_as_table_key_iso")
{
    check(R"(
        type Direction = "up" | "down"
        local b: {[Direction]: boolean} = {["@2"] = true}
    )");

    auto ac = autocomplete('2');

    CHECK(ac.entryMap.count("up"));
    CHECK(ac.entryMap.count("down"));
}

TEST_CASE_FIXTURE(ACFixture, "string_singleton_as_table_key")
{
    check(R"(
        type Direction = "up" | "down"

        local a: {[Direction]: boolean} = {[@1] = true}
        local b: {[Direction]: boolean} = {["@2"] = true}
        local c: {[Direction]: boolean} = {u@3 = true}
        local d: {[Direction]: boolean} = {[u@4] = true}

        local e: {[Direction]: boolean} = {[@5]}
        local f: {[Direction]: boolean} = {["@6"]}
        local g: {[Direction]: boolean} = {u@7}
        local h: {[Direction]: boolean} = {[u@8]}
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("\"up\""));
    CHECK(ac.entryMap.count("\"down\""));

    ac = autocomplete('2');

    CHECK(ac.entryMap.count("up"));
    CHECK(ac.entryMap.count("down"));

    ac = autocomplete('3');

    CHECK(ac.entryMap.count("up"));
    CHECK(ac.entryMap.count("down"));

    ac = autocomplete('4');

    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "up");
    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "down");

    CHECK(ac.entryMap.count("\"up\""));
    CHECK(ac.entryMap.count("\"down\""));

    ac = autocomplete('5');

    CHECK(ac.entryMap.count("\"up\""));
    CHECK(ac.entryMap.count("\"down\""));

    ac = autocomplete('6');

    CHECK(ac.entryMap.count("up"));
    CHECK(ac.entryMap.count("down"));

    ac = autocomplete('7');

    CHECK(ac.entryMap.count("up"));
    CHECK(ac.entryMap.count("down"));

    ac = autocomplete('8');

    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "up");
    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "down");

    CHECK(ac.entryMap.count("\"up\""));
    CHECK(ac.entryMap.count("\"down\""));
}

// https://github.com/Roblox/luau/issues/858
TEST_CASE_FIXTURE(ACFixture, "string_singleton_in_if_statement")
{
    ScopedFastFlag sff[]{
        {FFlag::DebugLuauForceOldSolver, false},
    };

    check(R"(
        --!strict

        type Direction = "left" | "right"

        local dir: Direction = "left"

        if dir == @1"@2"@3 then end
        local a: {[Direction]: boolean} = {[@4"@5"@6]}

        if dir == @7`@8`@9 then end
        local a: {[Direction]: boolean} = {[@A`@B`@C]}
    )");

    Luau::AutocompleteResult ac;

    ac = autocomplete('1');

    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "left");
    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "right");

    ac = autocomplete('2');

    LUAU_CHECK_HAS_KEY(ac.entryMap, "left");
    LUAU_CHECK_HAS_KEY(ac.entryMap, "right");

    ac = autocomplete('3');

    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "left");
    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "right");

    ac = autocomplete('4');

    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "left");
    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "right");

    ac = autocomplete('5');

    LUAU_CHECK_HAS_KEY(ac.entryMap, "left");
    LUAU_CHECK_HAS_KEY(ac.entryMap, "right");

    ac = autocomplete('6');

    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "left");
    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "right");

    ac = autocomplete('7');

    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "left");
    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "right");

    ac = autocomplete('8');

    LUAU_CHECK_HAS_KEY(ac.entryMap, "left");
    LUAU_CHECK_HAS_KEY(ac.entryMap, "right");

    ac = autocomplete('9');

    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "left");
    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "right");

    ac = autocomplete('A');

    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "left");
    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "right");

    ac = autocomplete('B');

    LUAU_CHECK_HAS_KEY(ac.entryMap, "left");
    LUAU_CHECK_HAS_KEY(ac.entryMap, "right");

    ac = autocomplete('C');

    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "left");
    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "right");
}

// https://github.com/Roblox/luau/issues/858
TEST_CASE_FIXTURE(ACFixture, "string_singleton_in_if_statement2")
{
    // don't run this when the DCR flag isn't set
    if (FFlag::DebugLuauForceOldSolver)
        return;

    check(R"(
        --!strict

        type Direction = "left" | "right"

        local dir: Direction
        -- typestate here means dir is actually typed as `"left"`
        dir = "left"

        if dir == @1"@2"@3 then end
        local a: {[Direction]: boolean} = {[@4"@5"@6]}

        if dir == @7`@8`@9 then end
        local a: {[Direction]: boolean} = {[@A`@B`@C]}
    )");

    Luau::AutocompleteResult ac;

    ac = autocomplete('1');

    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "left");
    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "right");

    ac = autocomplete('2');

    LUAU_CHECK_HAS_KEY(ac.entryMap, "left");
    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "right");

    ac = autocomplete('3');

    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "left");
    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "right");

    ac = autocomplete('4');

    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "left");
    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "right");

    ac = autocomplete('5');

    LUAU_CHECK_HAS_KEY(ac.entryMap, "left");
    LUAU_CHECK_HAS_KEY(ac.entryMap, "right");

    ac = autocomplete('6');

    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "left");
    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "right");

    ac = autocomplete('7');

    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "left");
    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "right");

    ac = autocomplete('8');

    LUAU_CHECK_HAS_KEY(ac.entryMap, "left");
    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "right");

    ac = autocomplete('9');

    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "left");
    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "right");

    ac = autocomplete('A');

    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "left");
    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "right");

    ac = autocomplete('B');

    LUAU_CHECK_HAS_KEY(ac.entryMap, "left");
    LUAU_CHECK_HAS_KEY(ac.entryMap, "right");

    ac = autocomplete('C');

    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "left");
    LUAU_CHECK_HAS_NO_KEY(ac.entryMap, "right");
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_string_singleton_equality")
{
    check(R"(
        type tagged = {tag:"cat", fieldx:number} | {tag:"dog", fieldy:number}
        local x: tagged = {tag="cat", fieldx=2}
        if x.tag == "@1" or "@2" ~= x.tag then end
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("cat"));
    CHECK(ac.entryMap.count("dog"));

    ac = autocomplete('2');

    CHECK(ac.entryMap.count("cat"));
    CHECK(ac.entryMap.count("dog"));

    // CLI-48823: assignment to x.tag should also autocomplete, but union l-values are not supported yet
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_boolean_singleton")
{
    check(R"(
local function f(x: true) end
f(@1)
    )");

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count("true"));
    CHECK(ac.entryMap["true"].typeCorrect == TypeCorrectKind::Correct);
    REQUIRE(ac.entryMap.count("false"));
    CHECK(ac.entryMap["false"].typeCorrect == TypeCorrectKind::None);
    CHECK_EQ(ac.context, AutocompleteContext::Expression);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_string_singleton_escape")
{
    check(R"(
        type tag = "strange\t\"cat\"" | 'nice\t"dog"'
        local function f(x: tag) end
        f(@1)
        f("@2")
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("\"strange\\t\\\"cat\\\"\""));
    CHECK(ac.entryMap.count("\"nice\\t\\\"dog\\\"\""));

    ac = autocomplete('2');

    CHECK(ac.entryMap.count("strange\\t\\\"cat\\\""));
    CHECK(ac.entryMap.count("nice\\t\\\"dog\\\""));
}

TEST_CASE_FIXTURE(ACFixture, "function_in_assignment_has_parentheses_2")
{
    check(R"(
local bar: ((number) -> number) & (number, number) -> number)
local abc = b@1
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("bar"));
    CHECK(ac.entryMap["bar"].parens == ParenthesesRecommendation::CursorInside);
}

TEST_CASE_FIXTURE(ACFixture, "no_incompatible_self_calls_on_class")
{
    loadDefinition(R"(
declare extern type Foo with
    function one(self): number
    two: () -> number
end
    )");

    {
        check(R"(
local function f(t: Foo)
    t:@1
end
        )");

        auto ac = autocomplete('1');

        REQUIRE(ac.entryMap.count("one"));
        REQUIRE(ac.entryMap.count("two"));
        CHECK(!ac.entryMap["one"].wrongIndexType);
        CHECK(ac.entryMap["two"].wrongIndexType);
        CHECK(ac.entryMap["one"].indexedWithSelf);
        CHECK(ac.entryMap["two"].indexedWithSelf);
    }

    {
        check(R"(
local function f(t: Foo)
    t.@1
end
        )");

        auto ac = autocomplete('1');

        REQUIRE(ac.entryMap.count("one"));
        REQUIRE(ac.entryMap.count("two"));
        CHECK(ac.entryMap["one"].wrongIndexType);
        CHECK(!ac.entryMap["two"].wrongIndexType);
        CHECK(!ac.entryMap["one"].indexedWithSelf);
        CHECK(!ac.entryMap["two"].indexedWithSelf);
    }
}

TEST_CASE_FIXTURE(ACFixture, "simple")
{
    check(R"(
local t = {}
function t:m() end
t:m()
    )");

    // auto ac = autocomplete('1');

    //  REQUIRE(ac.entryMap.count("m"));
    // CHECK(!ac.entryMap["m"].wrongIndexType);
}

TEST_CASE_FIXTURE(ACFixture, "do_compatible_self_calls")
{
    check(R"(
local t = {}
function t:m() end
t:@1
    )");

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count("m"));
    CHECK(!ac.entryMap["m"].wrongIndexType);
    CHECK(ac.entryMap["m"].indexedWithSelf);
}

TEST_CASE_FIXTURE(ACFixture, "no_incompatible_self_calls")
{
    check(R"(
local t = {}
function t.m() end
t:@1
    )");

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count("m"));
    CHECK(ac.entryMap["m"].wrongIndexType);
    CHECK(ac.entryMap["m"].indexedWithSelf);
}

TEST_CASE_FIXTURE(ACFixture, "no_incompatible_self_calls_2")
{
    check(R"(
local f: (() -> number) & ((number) -> number) = function(x: number?) return 2 end
local t = {}
t.f = f
t:@1
    )");

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count("f"));
    CHECK(ac.entryMap["f"].wrongIndexType);
    CHECK(ac.entryMap["f"].indexedWithSelf);
}

TEST_CASE_FIXTURE(ACFixture, "do_wrong_compatible_self_calls")
{
    check(R"(
local t = {}
function t.m(x: typeof(t)) end
t:@1
    )");

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count("m"));
    // We can make changes to mark this as a wrong way to call even though it's compatible
    CHECK(!ac.entryMap["m"].wrongIndexType);
    CHECK(ac.entryMap["m"].indexedWithSelf);
}

TEST_CASE_FIXTURE(ACFixture, "do_wrong_compatible_nonself_calls")
{
    check(R"(
local t = {}
function t:m(x: string) end
t.@1
    )");

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count("m"));

    if (!FFlag::DebugLuauForceOldSolver)
        CHECK(ac.entryMap["m"].wrongIndexType);
    else
        CHECK(!ac.entryMap["m"].wrongIndexType);
    CHECK(!ac.entryMap["m"].indexedWithSelf);
}

TEST_CASE_FIXTURE(ACFixture, "no_wrong_compatible_self_calls_with_generics")
{
    check(R"(
local t = {}
function t.m<T>(a: T) end
t:@1
    )");

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count("m"));
    // While this call is compatible with the type, this requires instantiation of a generic type which we don't perform
    CHECK(ac.entryMap["m"].wrongIndexType);
    CHECK(ac.entryMap["m"].indexedWithSelf);
}

TEST_CASE_FIXTURE(ACFixture, "string_prim_self_calls_are_fine")
{
    check(R"(
local s = "hello"
s:@1
    )");

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count("byte"));
    CHECK(ac.entryMap["byte"].wrongIndexType == false);
    CHECK(ac.entryMap["byte"].indexedWithSelf);
    REQUIRE(ac.entryMap.count("char"));
    CHECK(ac.entryMap["char"].wrongIndexType == true);
    CHECK(ac.entryMap["char"].indexedWithSelf);
    REQUIRE(ac.entryMap.count("sub"));
    CHECK(ac.entryMap["sub"].wrongIndexType == false);
    CHECK(ac.entryMap["sub"].indexedWithSelf);
}

TEST_CASE_FIXTURE(ACFixture, "luwu_string_extensions_are_methods")
{
    ScopedFastFlag stringExtensions{FFlag::LuwuStringExtensions, true};

    check(R"(
local s = "hello"
s:@1
    )");

    auto ac = autocomplete('1');

    for (const char* name : {"trim", "trimstart", "trimend", "cutstart", "cutend", "startswith", "endswith", "contains", "replace"})
    {
        REQUIRE_MESSAGE(ac.entryMap.count(name), name);
        CHECK_MESSAGE(ac.entryMap[name].wrongIndexType == false, name);
        CHECK_MESSAGE(ac.entryMap[name].indexedWithSelf, name);
    }
}

TEST_CASE_FIXTURE(ACFixture, "string_prim_non_self_calls_are_avoided")
{
    check(R"(
local s = "hello"
s.@1
    )");

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count("char"));
    CHECK(ac.entryMap["char"].wrongIndexType == false);
    CHECK(!ac.entryMap["char"].indexedWithSelf);
    REQUIRE(ac.entryMap.count("sub"));
    CHECK(ac.entryMap["sub"].wrongIndexType == true);
    CHECK(!ac.entryMap["sub"].indexedWithSelf);
}

TEST_CASE_FIXTURE(ACBuiltinsFixture, "library_non_self_calls_are_fine")
{
    check(R"(
string.@1
    )");

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count("byte"));
    CHECK(ac.entryMap["byte"].wrongIndexType == false);
    CHECK(!ac.entryMap["byte"].indexedWithSelf);
    REQUIRE(ac.entryMap.count("char"));
    CHECK(ac.entryMap["char"].wrongIndexType == false);
    CHECK(!ac.entryMap["char"].indexedWithSelf);
    REQUIRE(ac.entryMap.count("sub"));
    CHECK(ac.entryMap["sub"].wrongIndexType == false);
    CHECK(!ac.entryMap["sub"].indexedWithSelf);

    check(R"(
table.@1
    )");

    ac = autocomplete('1');

    REQUIRE(ac.entryMap.count("remove"));
    CHECK(ac.entryMap["remove"].wrongIndexType == false);
    CHECK(!ac.entryMap["remove"].indexedWithSelf);
    REQUIRE(ac.entryMap.count("getn"));
    CHECK(ac.entryMap["getn"].wrongIndexType == false);
    CHECK(!ac.entryMap["getn"].indexedWithSelf);
    REQUIRE(ac.entryMap.count("insert"));
    CHECK(ac.entryMap["insert"].wrongIndexType == false);
    CHECK(!ac.entryMap["insert"].indexedWithSelf);
}

TEST_CASE_FIXTURE(ACBuiltinsFixture, "library_self_calls_are_invalid")
{
    check(R"(
string:@1
    )");

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count("byte"));
    CHECK(ac.entryMap["byte"].wrongIndexType == true);
    CHECK(ac.entryMap["byte"].indexedWithSelf);
    REQUIRE(ac.entryMap.count("char"));
    CHECK(ac.entryMap["char"].wrongIndexType == true);
    CHECK(ac.entryMap["char"].indexedWithSelf);

    // We want the next test to evaluate to 'true', but we have to allow function defined with 'self' to be callable with ':'
    // We may change the definition of the string metatable to not use 'self' types in the future (like byte/char/pack/unpack)
    REQUIRE(ac.entryMap.count("sub"));
    CHECK(ac.entryMap["sub"].wrongIndexType == false);
    CHECK(ac.entryMap["sub"].indexedWithSelf);
}

TEST_CASE_FIXTURE(ACFixture, "source_module_preservation_and_invalidation")
{
    check(R"(
local a = { x = 2, y = 4 }
a.@1
    )");

    getFrontend().clear();

    auto ac = autocomplete('1');

    CHECK(2 == ac.entryMap.size());

    CHECK(ac.entryMap.count("x"));
    CHECK(ac.entryMap.count("y"));

    getFrontend().check("MainModule", {});

    ac = autocomplete('1');

    CHECK(ac.entryMap.count("x"));
    CHECK(ac.entryMap.count("y"));

    getFrontend().markDirty("MainModule", nullptr);

    ac = autocomplete('1');

    CHECK(ac.entryMap.count("x"));
    CHECK(ac.entryMap.count("y"));

    getFrontend().check("MainModule", {});

    ac = autocomplete('1');

    CHECK(ac.entryMap.count("x"));
    CHECK(ac.entryMap.count("y"));
}

TEST_CASE_FIXTURE(ACFixture, "globals_are_order_independent")
{
    check(R"(
        local myLocal = 4
        function abc0()
            local myInnerLocal = 1
@1
        end

        function abc1()
            local myInnerLocal = 1
        end
    )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.count("myLocal"));
    CHECK(ac.entryMap.count("myInnerLocal"));
    CHECK(ac.entryMap.count("abc0"));
    CHECK(ac.entryMap.count("abc1"));
}

TEST_CASE_FIXTURE(ACFixture, "string_contents_is_available_to_callback")
{
    loadDefinition(R"(
        declare function require(path: string): any
    )");

    GlobalTypes& globals = !FFlag::DebugLuauForceOldSolver ? getFrontend().globals : getFrontend().globalsForAutocomplete;

    std::optional<Binding> require = globals.globalScope->linearSearchForBinding("require");
    REQUIRE(require);
    Luau::unfreeze(globals.globalTypes);
    attachTag(require->typeId, "RequireCall");
    Luau::freeze(globals.globalTypes);

    check(R"(
        local x = require("testing/@1")
    )");

    bool isCorrect = false;
    auto ac1 = autocomplete(
        '1',
        [&isCorrect](std::string, std::optional<const ExternType*>, std::optional<std::string> contents) -> std::optional<AutocompleteEntryMap>
        {
            isCorrect = contents && *contents == "testing/";
            return std::nullopt;
        }
    );

    CHECK(isCorrect);
}

TEST_CASE_FIXTURE(ACBuiltinsFixture, "require_by_string")
{
    fileResolver.source["MainModule"] = R"(
        local info = "MainModule serves as the root directory"
    )";

    fileResolver.source["MainModule/Folder"] = R"(
        local info = "MainModule/Folder serves as a subdirectory"
    )";

    fileResolver.source["MainModule/Folder/Requirer"] = R"(
        local res0 = require("@")

        local res1 = require(".")
        local res2 = require("./")
        local res3 = require("./Sib")

        local res4 = require("..")
        local res5 = require("../")
        local res6 = require("../Sib")
    )";

    fileResolver.source["MainModule/Folder/SiblingDependency"] = R"(
        return {"result"}
    )";

    fileResolver.source["MainModule/ParentDependency"] = R"(
        return {"result"}
    )";

    struct RequireCompletion
    {
        std::string label;
        std::string insertText;
    };

    auto checkEntries = [](const AutocompleteEntryMap& entryMap, const std::vector<RequireCompletion>& completions)
    {
        CHECK(completions.size() == entryMap.size());
        for (const auto& completion : completions)
        {
            CHECK(entryMap.count(completion.label));
            CHECK(entryMap.at(completion.label).insertText == completion.insertText);
        }
    };

    AutocompleteResult acResult;
    acResult = autocomplete("MainModule/Folder/Requirer", Position{1, 31});
    checkEntries(acResult.entryMap, {{"@defaultalias", "@defaultalias"}, {"./", "./"}, {"../", "../"}});

    acResult = autocomplete("MainModule/Folder/Requirer", Position{3, 31});
    checkEntries(acResult.entryMap, {{"@defaultalias", "@defaultalias"}, {"./", "./"}, {"../", "../"}});
    acResult = autocomplete("MainModule/Folder/Requirer", Position{4, 32});
    checkEntries(acResult.entryMap, {{"..", "."}, {"Requirer", "./Requirer"}, {"SiblingDependency", "./SiblingDependency"}});
    acResult = autocomplete("MainModule/Folder/Requirer", Position{5, 35});
    checkEntries(acResult.entryMap, {{"..", "."}, {"Requirer", "./Requirer"}, {"SiblingDependency", "./SiblingDependency"}});

    acResult = autocomplete("MainModule/Folder/Requirer", Position{7, 32});
    checkEntries(acResult.entryMap, {{"@defaultalias", "@defaultalias"}, {"./", "./"}, {"../", "../"}});
    acResult = autocomplete("MainModule/Folder/Requirer", Position{8, 33});
    checkEntries(acResult.entryMap, {{"..", "../.."}, {"Folder", "../Folder"}, {"ParentDependency", "../ParentDependency"}});
    acResult = autocomplete("MainModule/Folder/Requirer", Position{9, 36});
    checkEntries(acResult.entryMap, {{"..", "../.."}, {"Folder", "../Folder"}, {"ParentDependency", "../ParentDependency"}});
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_response_perf1" * doctest::timeout(0.5))
{
    if (!FFlag::DebugLuauForceOldSolver)
        return; // FIXME: This test is just barely at the threshhold which makes it very flaky under the new solver

    // Build a function type with a large overload set
    const int parts = 100;
    std::string source;

    for (int i = 0; i < parts; i++)
        formatAppend(source, "type T%d = { f%d: number }\n", i, i);

    source += "type Instance = { new: (('s0', extra: Instance?) -> T0)";

    for (int i = 1; i < parts; i++)
        formatAppend(source, " & (('s%d', extra: Instance?) -> T%d)", i, i);

    source += " }\n";

    source += "local Instance: Instance = {} :: any\n";
    source += "local function c(): boolean return t@1 end\n";

    check(source);

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("true"));
    CHECK(ac.entryMap.count("Instance"));
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_subtyping_recursion_limit")
{
    // TODO: in old solver, type resolve can't handle the type in this test without a stack overflow
    if (FFlag::DebugLuauForceOldSolver)
        return;

    ScopedFastInt luauTypeInferRecursionLimit{FInt::LuauTypeInferRecursionLimit, 10};
    ScopedFastInt luauSubtypingRecursionLimit{DFInt::LuauSubtypingRecursionLimit, 10};

    const int parts = 100;
    std::string source;

    source += "function f()\n";

    std::string prefix;
    for (int i = 0; i < parts; i++)
        formatAppend(prefix, "(nil|({a%d:number}&", i);
    formatAppend(prefix, "(nil|{a%d:number})", parts);
    for (int i = 0; i < parts; i++)
        formatAppend(prefix, "))");

    source += "local x1 : " + prefix + "\n";
    source += "local y : {a1:number} = x@1\n";

    source += "end\n";

    check(source);

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("true"));
    CHECK(ac.entryMap.count("x1"));
}

TEST_CASE_FIXTURE(ACFixture, "strict_mode_force")
{
    check(R"(
--!nonstrict
local a: {x: number} = {x=1}
local b = a
local c = b.@1
    )");

    auto ac = autocomplete('1');

    CHECK_EQ(1, ac.entryMap.size());
    CHECK(ac.entryMap.count("x"));
}

TEST_CASE_FIXTURE(ACFixture, "suggest_exported_types")
{
    check(R"(
export type Type = {a: number}
local a: T@1
    )");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("Type"));
    CHECK_EQ(ac.context, AutocompleteContext::Type);
}

TEST_CASE_FIXTURE(ACFixture, "getFrontend().use_correct_global_scope")
{
    loadDefinition(R"(
        declare extern type Instance with
            Name: string
        end
    )");

    CheckResult result = check(R"(
        local a: unknown = nil
        if typeof(a) == "Instance" then
            local b = a.@1
        end
    )");
    auto ac = autocomplete('1');

    CHECK_EQ(1, ac.entryMap.size());
    CHECK(ac.entryMap.count("Name"));
}

TEST_CASE_FIXTURE(ACFixture, "string_completion_outside_quotes")
{
    loadDefinition(R"(
        declare function require(path: string): any
    )");

    GlobalTypes& globals = !FFlag::DebugLuauForceOldSolver ? getFrontend().globals : getFrontend().globalsForAutocomplete;

    std::optional<Binding> require = globals.globalScope->linearSearchForBinding("require");
    REQUIRE(require);
    Luau::unfreeze(globals.globalTypes);
    attachTag(require->typeId, "RequireCall");
    Luau::freeze(globals.globalTypes);

    check(R"(
        local x = require(@1"@2"@3)
    )");

    StringCompletionCallback callback =
        [](std::string, std::optional<const ExternType*>, std::optional<std::string> contents) -> std::optional<AutocompleteEntryMap>
    {
        Luau::AutocompleteEntryMap results = {{"test", Luau::AutocompleteEntry{Luau::AutocompleteEntryKind::String, std::nullopt, false, false}}};
        return results;
    };

    auto ac = autocomplete('2', callback);

    CHECK_EQ(1, ac.entryMap.size());
    CHECK(ac.entryMap.count("test"));

    ac = autocomplete('1', callback);

    CHECK_EQ(0, ac.entryMap.size());

    ac = autocomplete('3', callback);

    CHECK_EQ(0, ac.entryMap.size());
}

TEST_CASE_FIXTURE(ACFixture, "anonymous_autofilled_empty")
{
    check(R"(
local function foo(a: () -> ())
    a()
end

foo(@1)
    )");

    const std::optional<std::string> EXPECTED_INSERT = "function()  end";

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count(kGeneratedAnonymousFunctionEntryName) == 1);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].kind == Luau::AutocompleteEntryKind::GeneratedFunction);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].typeCorrect == Luau::TypeCorrectKind::Correct);
    REQUIRE(ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
    CHECK_EQ(EXPECTED_INSERT, *ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
}

TEST_CASE_FIXTURE(ACFixture, "anonymous_autofilled_args")
{
    check(R"(
local function foo(a: (number, string) -> ())
    a()
end

foo(@1)
    )");

    const std::optional<std::string> EXPECTED_INSERT = "function(a0: number, a1: string)  end";

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count(kGeneratedAnonymousFunctionEntryName) == 1);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].kind == Luau::AutocompleteEntryKind::GeneratedFunction);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].typeCorrect == Luau::TypeCorrectKind::Correct);
    REQUIRE(ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
    CHECK_EQ(EXPECTED_INSERT, *ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
}

TEST_CASE_FIXTURE(ACFixture, "anonymous_autofilled_args_single_return")
{
    check(R"(
local function foo(a: (number, string) -> (string))
    a()
end

foo(@1)
    )");

    const std::optional<std::string> EXPECTED_INSERT = "function(a0: number, a1: string): string  end";

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count(kGeneratedAnonymousFunctionEntryName) == 1);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].kind == Luau::AutocompleteEntryKind::GeneratedFunction);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].typeCorrect == Luau::TypeCorrectKind::Correct);
    REQUIRE(ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
    CHECK_EQ(EXPECTED_INSERT, *ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
}

TEST_CASE_FIXTURE(ACFixture, "anonymous_autofilled_args_multi_return")
{
    check(R"(
local function foo(a: (number, string) -> (string, number))
    a()
end

foo(@1)
    )");

    const std::optional<std::string> EXPECTED_INSERT = "function(a0: number, a1: string): (string, number)  end";

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count(kGeneratedAnonymousFunctionEntryName) == 1);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].kind == Luau::AutocompleteEntryKind::GeneratedFunction);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].typeCorrect == Luau::TypeCorrectKind::Correct);
    REQUIRE(ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
    CHECK_EQ(EXPECTED_INSERT, *ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
}

TEST_CASE_FIXTURE(ACFixture, "anonymous_autofilled__noargs_multi_return")
{
    check(R"(
local function foo(a: () -> (string, number))
    a()
end

foo(@1)
    )");

    const std::optional<std::string> EXPECTED_INSERT = "function(): (string, number)  end";

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count(kGeneratedAnonymousFunctionEntryName) == 1);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].kind == Luau::AutocompleteEntryKind::GeneratedFunction);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].typeCorrect == Luau::TypeCorrectKind::Correct);
    REQUIRE(ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
    CHECK_EQ(EXPECTED_INSERT, *ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
}

TEST_CASE_FIXTURE(ACFixture, "anonymous_autofilled__varargs_multi_return")
{
    check(R"(
local function foo(a: (...number) -> (string, number))
    a()
end

foo(@1)
    )");

    const std::optional<std::string> EXPECTED_INSERT = "function(...: number): (string, number)  end";

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count(kGeneratedAnonymousFunctionEntryName) == 1);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].kind == Luau::AutocompleteEntryKind::GeneratedFunction);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].typeCorrect == Luau::TypeCorrectKind::Correct);
    REQUIRE(ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
    CHECK_EQ(EXPECTED_INSERT, *ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
}

TEST_CASE_FIXTURE(ACFixture, "anonymous_autofilled_multi_varargs_multi_return")
{
    check(R"(
local function foo(a: (string, ...number) -> (string, number))
    a()
end

foo(@1)
    )");

    const std::optional<std::string> EXPECTED_INSERT = "function(a0: string, ...: number): (string, number)  end";

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count(kGeneratedAnonymousFunctionEntryName) == 1);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].kind == Luau::AutocompleteEntryKind::GeneratedFunction);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].typeCorrect == Luau::TypeCorrectKind::Correct);
    REQUIRE(ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
    CHECK_EQ(EXPECTED_INSERT, *ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
}

TEST_CASE_FIXTURE(ACFixture, "anonymous_autofilled_multi_varargs_varargs_return")
{
    check(R"(
local function foo(a: (string, ...number) -> ...number)
    a()
end

foo(@1)
    )");

    const std::optional<std::string> EXPECTED_INSERT = "function(a0: string, ...: number): ...number  end";

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count(kGeneratedAnonymousFunctionEntryName) == 1);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].kind == Luau::AutocompleteEntryKind::GeneratedFunction);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].typeCorrect == Luau::TypeCorrectKind::Correct);
    REQUIRE(ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
    CHECK_EQ(EXPECTED_INSERT, *ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
}

TEST_CASE_FIXTURE(ACFixture, "anonymous_autofilled_multi_varargs_multi_varargs_return")
{
    check(R"(
local function foo(a: (string, ...number) -> (boolean, ...number))
    a()
end

foo(@1)
    )");

    const std::optional<std::string> EXPECTED_INSERT = "function(a0: string, ...: number): (boolean, ...number)  end";

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count(kGeneratedAnonymousFunctionEntryName) == 1);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].kind == Luau::AutocompleteEntryKind::GeneratedFunction);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].typeCorrect == Luau::TypeCorrectKind::Correct);
    REQUIRE(ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
    CHECK_EQ(EXPECTED_INSERT, *ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
}

TEST_CASE_FIXTURE(ACFixture, "anonymous_autofilled_named_args")
{
    check(R"(
local function foo(a: (foo: number, bar: string) -> (string, number))
    a()
end

foo(@1)
    )");

    const std::optional<std::string> EXPECTED_INSERT = "function(foo: number, bar: string): (string, number)  end";

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count(kGeneratedAnonymousFunctionEntryName) == 1);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].kind == Luau::AutocompleteEntryKind::GeneratedFunction);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].typeCorrect == Luau::TypeCorrectKind::Correct);
    REQUIRE(ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
    CHECK_EQ(EXPECTED_INSERT, *ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
}

TEST_CASE_FIXTURE(ACFixture, "anonymous_autofilled_partially_args")
{
    check(R"(
local function foo(a: (number, bar: string) -> (string, number))
    a()
end

foo(@1)
    )");

    const std::optional<std::string> EXPECTED_INSERT = "function(a0: number, bar: string): (string, number)  end";

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count(kGeneratedAnonymousFunctionEntryName) == 1);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].kind == Luau::AutocompleteEntryKind::GeneratedFunction);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].typeCorrect == Luau::TypeCorrectKind::Correct);
    REQUIRE(ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
    CHECK_EQ(EXPECTED_INSERT, *ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
}

TEST_CASE_FIXTURE(ACFixture, "anonymous_autofilled_partially_args_last")
{
    check(R"(
local function foo(a: (foo: number, string) -> (string, number))
    a()
end

foo(@1)
    )");

    const std::optional<std::string> EXPECTED_INSERT = "function(foo: number, a1: string): (string, number)  end";

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count(kGeneratedAnonymousFunctionEntryName) == 1);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].kind == Luau::AutocompleteEntryKind::GeneratedFunction);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].typeCorrect == Luau::TypeCorrectKind::Correct);
    REQUIRE(ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
    CHECK_EQ(EXPECTED_INSERT, *ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
}

TEST_CASE_FIXTURE(ACFixture, "anonymous_autofilled_typeof_args")
{
    check(R"(
local t = { a = 1, b = 2 }

local function foo(a: (foo: typeof(t)) -> ())
    a()
end

foo(@1)
    )");

    const std::optional<std::string> EXPECTED_INSERT = "function(foo)  end"; // Cannot utter this type.

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count(kGeneratedAnonymousFunctionEntryName) == 1);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].kind == Luau::AutocompleteEntryKind::GeneratedFunction);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].typeCorrect == Luau::TypeCorrectKind::Correct);
    REQUIRE(ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
    CHECK_EQ(EXPECTED_INSERT, *ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
}

TEST_CASE_FIXTURE(ACFixture, "anonymous_autofilled_table_literal_args")
{
    check(R"(
local function foo(a: (tbl: { x: number, y: number }) -> number) return a({x=2, y = 3}) end
foo(@1)
    )");

    const std::optional<std::string> EXPECTED_INSERT = "function(tbl: { x: number, y: number }): number  end";

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count(kGeneratedAnonymousFunctionEntryName) == 1);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].kind == Luau::AutocompleteEntryKind::GeneratedFunction);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].typeCorrect == Luau::TypeCorrectKind::Correct);
    REQUIRE(ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
    CHECK_EQ(EXPECTED_INSERT, *ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
}

TEST_CASE_FIXTURE(ACFixture, "anonymous_autofilled_typeof_returns")
{
    check(R"(
local t = { a = 1, b = 2 }

local function foo(a: () -> typeof(t))
    a()
end

foo(@1)
    )");

    const std::optional<std::string> EXPECTED_INSERT = "function()  end"; // Cannot utter this type.

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count(kGeneratedAnonymousFunctionEntryName) == 1);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].kind == Luau::AutocompleteEntryKind::GeneratedFunction);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].typeCorrect == Luau::TypeCorrectKind::Correct);
    REQUIRE(ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
    CHECK_EQ(EXPECTED_INSERT, *ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
}

TEST_CASE_FIXTURE(ACFixture, "anonymous_autofilled_table_literal_args")
{
    check(R"(
local function foo(a: () -> { x: number, y: number }) return {x=2, y = 3} end
foo(@1)
    )");

    const std::optional<std::string> EXPECTED_INSERT = "function(): { x: number, y: number }  end";

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count(kGeneratedAnonymousFunctionEntryName) == 1);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].kind == Luau::AutocompleteEntryKind::GeneratedFunction);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].typeCorrect == Luau::TypeCorrectKind::Correct);
    REQUIRE(ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
    CHECK_EQ(EXPECTED_INSERT, *ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
}

TEST_CASE_FIXTURE(ACFixture, "anonymous_autofilled_typeof_vararg")
{
    check(R"(
local t = { a = 1, b = 2 }

local function foo(a: (...typeof(t)) -> ())
    a()
end

foo(@1)
    )");

    const std::optional<std::string> EXPECTED_INSERT = "function(...)  end"; // Cannot utter this type.

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count(kGeneratedAnonymousFunctionEntryName) == 1);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].kind == Luau::AutocompleteEntryKind::GeneratedFunction);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].typeCorrect == Luau::TypeCorrectKind::Correct);
    REQUIRE(ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
    CHECK_EQ(EXPECTED_INSERT, *ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
}

TEST_CASE_FIXTURE(ACFixture, "anonymous_autofilled_generic_type_pack_vararg")
{
    check(R"(
local function foo<A>(a: (...A) -> number, ...: A)
	return a(...)
end

foo(@1)
    )");

    const std::optional<std::string> EXPECTED_INSERT = "function(...): number  end";

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count(kGeneratedAnonymousFunctionEntryName) == 1);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].kind == Luau::AutocompleteEntryKind::GeneratedFunction);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].typeCorrect == Luau::TypeCorrectKind::Correct);
    REQUIRE(ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
    CHECK_EQ(EXPECTED_INSERT, *ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
}

TEST_CASE_FIXTURE(ACFixture, "anonymous_autofilled_generic_named_arg")
{
    check(R"(
local function foo<A>(f: (a: A) -> number, a: A)
	return f(a)
end

foo(@1)
    )");

    const std::optional<std::string> EXPECTED_INSERT = "function(a): number  end";

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count(kGeneratedAnonymousFunctionEntryName) == 1);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].kind == Luau::AutocompleteEntryKind::GeneratedFunction);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].typeCorrect == Luau::TypeCorrectKind::Correct);
    REQUIRE(ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
    CHECK_EQ(EXPECTED_INSERT, *ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
}

TEST_CASE_FIXTURE(ACFixture, "anonymous_autofilled_generic_return_type")
{
    check(R"(
local function foo<A>(f: () -> A)
	return f()
end

foo(@1)
    )");

    const std::optional<std::string> EXPECTED_INSERT = "function()  end";

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count(kGeneratedAnonymousFunctionEntryName) == 1);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].kind == Luau::AutocompleteEntryKind::GeneratedFunction);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].typeCorrect == Luau::TypeCorrectKind::Correct);
    REQUIRE(ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
    CHECK_EQ(EXPECTED_INSERT, *ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
}

TEST_CASE_FIXTURE(ACFixture, "anonymous_autofilled_generic_on_argument_type_pack_vararg")
{
    // Caveat lector!  This is actually invalid syntax!
    // The correct syntax would be as follows:
    //
    // local function foo(a: <T...>(T...) -> number)
    //
    // We leave it as-written here because we still expect autocomplete to
    // handle this code sensibly.
    CheckResult result = check(R"(
        local function foo(a: <T...>(...: T...) -> number)
            return a(4, 5, 6)
        end

        foo(@1)
    )");

    const std::optional<std::string> EXPECTED_INSERT =
        !FFlag::DebugLuauForceOldSolver ? "function(...: number): number  end" : "function(...): number  end";

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count(kGeneratedAnonymousFunctionEntryName) == 1);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].kind == Luau::AutocompleteEntryKind::GeneratedFunction);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].typeCorrect == Luau::TypeCorrectKind::Correct);
    REQUIRE(ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
    CHECK_EQ(EXPECTED_INSERT, *ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
}

// When the user has already typed "function(" (cursor is inside the arg list), the suggestion
// should only insert the argument parameter list, not the full "function(...) end" expression.

TEST_CASE_FIXTURE(ACFixture, "anonymous_autofilled_cursor_after_function_keyword")
{
    // Cursor is right after the "function" keyword but before any "(" — the arg list has not been
    // opened yet. The suggestion must expand the full "function(...) end" expression, not just the
    // parameter list (which would replace the word "function" with bare argument names).

    check(R"(
local function foo(a: (number, string) -> ())
    a()
end

foo(function@1)
    )");

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count(kGeneratedAnonymousFunctionEntryName) == 1);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].kind == Luau::AutocompleteEntryKind::GeneratedFunction);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].typeCorrect == Luau::TypeCorrectKind::Correct);
    REQUIRE(ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
    CHECK_EQ("function(a0: number, a1: string)  end", *ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
}

TEST_CASE_FIXTURE(ACFixture, "anonymous_autofilled_cursor_in_arglist_empty")
{
    check(R"(
local function foo(a: () -> ())
    a()
end

foo(function(@1))
    )");

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count(kGeneratedAnonymousFunctionEntryName) == 1);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].kind == Luau::AutocompleteEntryKind::GeneratedFunction);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].typeCorrect == Luau::TypeCorrectKind::Correct);
    REQUIRE(ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
    CHECK_EQ("", *ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
}

TEST_CASE_FIXTURE(ACFixture, "anonymous_autofilled_cursor_in_arglist_args")
{
    check(R"(
local function foo(a: (number, string) -> ())
    a()
end

foo(function(@1))
    )");

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count(kGeneratedAnonymousFunctionEntryName) == 1);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].kind == Luau::AutocompleteEntryKind::GeneratedFunction);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].typeCorrect == Luau::TypeCorrectKind::Correct);
    REQUIRE(ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
    CHECK_EQ("a0: number, a1: string", *ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
}

TEST_CASE_FIXTURE(ACFixture, "anonymous_autofilled_cursor_in_arglist_with_return")
{
    check(R"(
local function foo(a: (number, string) -> string)
    return a(1, "x")
end

foo(function(@1))
    )");

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count(kGeneratedAnonymousFunctionEntryName) == 1);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].kind == Luau::AutocompleteEntryKind::GeneratedFunction);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].typeCorrect == Luau::TypeCorrectKind::Correct);
    REQUIRE(ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
    CHECK_EQ("a0: number, a1: string", *ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
}

TEST_CASE_FIXTURE(ACFixture, "anonymous_autofilled_cursor_in_arglist_named_args")
{
    check(R"(
local function foo(a: (foo: number, bar: string) -> ())
    a()
end

foo(function(@1))
    )");

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count(kGeneratedAnonymousFunctionEntryName) == 1);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].kind == Luau::AutocompleteEntryKind::GeneratedFunction);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].typeCorrect == Luau::TypeCorrectKind::Correct);
    REQUIRE(ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
    CHECK_EQ("foo: number, bar: string", *ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
}

TEST_CASE_FIXTURE(ACFixture, "anonymous_autofilled_cursor_in_arglist_varargs")
{
    check(R"(
local function foo(a: (...number) -> ())
    a()
end

foo(function(@1))
    )");

    auto ac = autocomplete('1');

    REQUIRE(ac.entryMap.count(kGeneratedAnonymousFunctionEntryName) == 1);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].kind == Luau::AutocompleteEntryKind::GeneratedFunction);
    CHECK(ac.entryMap[kGeneratedAnonymousFunctionEntryName].typeCorrect == Luau::TypeCorrectKind::Correct);
    REQUIRE(ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
    CHECK_EQ("...: number", *ac.entryMap[kGeneratedAnonymousFunctionEntryName].insertText);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_at_end_of_stmt_should_continue_as_part_of_stmt")
{
    check(R"(
local data = { x = 1 }
local var = data.@1
    )");
    auto ac = autocomplete('1');
    CHECK(!ac.entryMap.empty());
    CHECK(ac.entryMap.count("x"));
    CHECK_EQ(ac.context, AutocompleteContext::Property);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_after_semicolon_should_complete_a_new_statement")
{
    check(R"(
local data = { x = 1 }
local var = data;@1
    )");
    auto ac = autocomplete('1');
    CHECK(!ac.entryMap.empty());
    CHECK(ac.entryMap.count("table"));
    CHECK(ac.entryMap.count("math"));
    CHECK_EQ(ac.context, AutocompleteContext::Statement);
}

TEST_CASE_FIXTURE(ACBuiltinsFixture, "require_tracing")
{
    fileResolver.source["Module/A"] = R"(
return { x = 0 }
    )";

    fileResolver.source["Module/B"] = R"(
local result = require(script.Parent.A)
local x = 1 + result.
    )";

    auto ac = autocomplete("Module/B", Position{2, 21});

    CHECK(ac.entryMap.size() == 1);
    CHECK(ac.entryMap.count("x"));
}

TEST_CASE_FIXTURE(ACExternTypeFixture, "ac_dont_overflow_on_recursive_union")
{
    check(R"(
        local table1: {ChildClass} = {}
        local table2 = {}

        for index, value in table2[1] do
            table.insert(table1, value)
            value.@1
        end
    )");

    auto ac = autocomplete('1');

    if (!FFlag::DebugLuauForceOldSolver)
    {
        CHECK(ac.entryMap.count("BaseMethod") > 0);
        CHECK(ac.entryMap.count("Method") > 0);
    }
    else
    {
        // Otherwise, we don't infer anything for `value`, which is _fine_.
        CHECK(ac.entryMap.empty());
    }
}

TEST_CASE_FIXTURE(ACBuiltinsFixture, "type_function_has_types_definitions")
{
    ScopedFastFlag newSolver{FFlag::DebugLuauForceOldSolver, false};

    check(R"(
type function foo()
    types.@1
end
    )");

    auto ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("singleton"), 1);
}

TEST_CASE_FIXTURE(ACBuiltinsFixture, "type_function_private_scope")
{
    ScopedFastFlag newSolver{FFlag::DebugLuauForceOldSolver, false};

    // Global scope polution by the embedder has no effect
    addGlobalBinding(getFrontend().globals, "thisAlsoShouldNotBeThere", Binding{getBuiltins()->anyType});
    addGlobalBinding(getFrontend().globalsForAutocomplete, "thisAlsoShouldNotBeThere", Binding{getBuiltins()->anyType});

    check(R"(
local function thisShouldNotBeThere() end

type function thisShouldBeThere() end

type function foo()
    this@1
end

this@2
    )");

    auto ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("thisShouldNotBeThere"), 0);
    CHECK_EQ(ac.entryMap.count("thisAlsoShouldNotBeThere"), 0);
    CHECK_EQ(ac.entryMap.count("thisShouldBeThere"), 1);

    ac = autocomplete('2');
    CHECK_EQ(ac.entryMap.count("thisShouldNotBeThere"), 1);
    CHECK_EQ(ac.entryMap.count("thisAlsoShouldNotBeThere"), 1);
    CHECK_EQ(ac.entryMap.count("thisShouldBeThere"), 0);
}

TEST_CASE_FIXTURE(ACBuiltinsFixture, "type_function_eval_in_autocomplete")
{
    ScopedFastFlag newSolver{FFlag::DebugLuauForceOldSolver, false};

    check(R"(
type function foo(x)
    local tbl = types.newtable(nil, nil, nil)
    tbl:setproperty(types.singleton("boolean"), x)
    tbl:setproperty(types.singleton("number"), types.number)
    return tbl
end

local function test(a: foo<string>)
    return a.@1
end
    )");

    auto ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("boolean"), 1);
    CHECK_EQ(ac.entryMap.count("number"), 1);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_for_assignment")
{
    check(R"(
        local function foobar(tbl: { tag: "left" | "right" })
            tbl.tag = "@1"
        end
    )");

    auto ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("left"), 1);
    CHECK_EQ(ac.entryMap.count("right"), 1);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_in_local_table")
{
    check(R"(
        type Entry = { field: number, prop: string }
        local x : {Entry} = {}
        x[1] = {
           f@1,
           p@2,
        }

        local t : { key1: boolean, thing2: CFrame, aaa3: vector } = {
            k@3,
            th@4,
        }
    )");

    auto ac1 = autocomplete('1');
    CHECK_EQ(ac1.entryMap.count("field"), 1);
    auto ac2 = autocomplete('2');
    CHECK_EQ(ac2.entryMap.count("prop"), 1);
    auto ac3 = autocomplete('3');
    CHECK_EQ(ac3.entryMap.count("key1"), 1);
    auto ac4 = autocomplete('4');
    CHECK_EQ(ac4.entryMap.count("thing2"), 1);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_in_type_assertion")
{
    check(R"(
        type Entry = { field: number, prop: string }
        return ( { f@1, p@2 } :: Entry )
    )");

    auto ac1 = autocomplete('1');
    CHECK_EQ(ac1.entryMap.count("field"), 1);
    auto ac2 = autocomplete('2');
    CHECK_EQ(ac2.entryMap.count("prop"), 1);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_implicit_named_index_index_expr")
{
    // Somewhat surprisingly, the old solver didn't cover this case.
    ScopedFastFlag sff{FFlag::DebugLuauForceOldSolver, false};

    check(R"(
        type Constraint = "A" | "B" | "C"
        local foo : { [Constraint]: string } = {
            A = "Value for A",
            B = "Value for B",
            C = "Value for C",
        }
        foo["@1"]
    )");

    auto ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("A"), 1);
    CHECK_EQ(ac.entryMap["A"].kind, AutocompleteEntryKind::String);
    CHECK_EQ(ac.entryMap.count("B"), 1);
    CHECK_EQ(ac.entryMap["B"].kind, AutocompleteEntryKind::String);
    CHECK_EQ(ac.entryMap.count("C"), 1);
    CHECK_EQ(ac.entryMap["C"].kind, AutocompleteEntryKind::String);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_implicit_named_index_index_expr_without_annotation")
{
    ScopedFastFlag sffs{FFlag::DebugLuauForceOldSolver, false};

    check(R"(
        local foo = {
            ["Item/Foo"] = 42,
            ["Item/Bar"] = "it's true",
            ["Item/Baz"] = true,
        }
        foo["@1"]
    )");

    auto ac = autocomplete('1');

    auto checkEntry = [&](auto key, auto type)
    {
        REQUIRE_EQ(ac.entryMap.count(key), 1);
        auto entry = ac.entryMap.at(key);
        CHECK_EQ(entry.kind, AutocompleteEntryKind::Property);
        REQUIRE(entry.type);
        CHECK_EQ(type, toString(*entry.type));
    };

    checkEntry("Item/Foo", "number");
    checkEntry("Item/Bar", "string");
    checkEntry("Item/Baz", "boolean");
}

TEST_CASE_FIXTURE(ACFixture, "bidirectional_autocomplete_in_function_call")
{
    ScopedFastFlag _{FFlag::DebugLuauForceOldSolver, false};

    check(R"(
        local function take(_: { choice: "left" | "right" }) end

        take({ choice = "@1" })
    )");

    auto ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("left"), 1);
    CHECK_EQ(ac.entryMap.count("right"), 1);
}

TEST_CASE_FIXTURE(ACBuiltinsFixture, "autocomplete_via_bidirectional_self")
{
    ScopedFastFlag sff{FFlag::DebugLuauForceOldSolver, false};

    check(R"(
        type IAccount = {
            __index: IAccount,
            new : (string, number) -> Account,
            report: (self: Account) -> (),
        }

        export type Account = setmetatable<{
            name: string,
            balance: number
        }, IAccount>;

        local Account = {} :: IAccount
        Account.__index = Account

        function Account.new(name, balance): Account
            local self = {}
            self.name = name
            self.balance = balance
            return setmetatable(self, Account)
        end

        function Account:report()
            print("My balance is: " .. self.@1)
        end
    )");

    auto ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("name"), 1);
    CHECK_EQ(ac.entryMap.count("balance"), 1);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_include_break_continue_in_loop")
{
    check(R"(for x in y do
        @1
        if true then
            @2
        end
    end)");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("break") > 0);
    CHECK(ac.entryMap.count("continue") > 0);

    ac = autocomplete('2');

    CHECK(ac.entryMap.count("break") > 0);
    CHECK(ac.entryMap.count("continue") > 0);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_exclude_break_continue_outside_loop")
{
    check(R"(@1if true then
        @2
    end)");

    auto ac = autocomplete('1');

    CHECK_EQ(ac.entryMap.count("break"), 0);
    CHECK_EQ(ac.entryMap.count("continue"), 0);

    ac = autocomplete('2');
    CHECK_EQ(ac.entryMap.count("break"), 0);
    CHECK_EQ(ac.entryMap.count("continue"), 0);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_exclude_break_continue_function_boundary")
{
    check(R"(for i = 1, 10 do
    local function helper()
        @1
    end
    end)");

    auto ac = autocomplete('1');

    CHECK_EQ(ac.entryMap.count("break"), 0);
    CHECK_EQ(ac.entryMap.count("continue"), 0);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_exclude_break_continue_in_param")
{
    check(R"(while @1 do
        end)");

    auto ac = autocomplete('1');

    CHECK_EQ(ac.entryMap.count("break"), 0);
    CHECK_EQ(ac.entryMap.count("continue"), 0);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_exclude_break_continue_incomplete_while")
{
    check("while @1");

    auto ac = autocomplete('1');

    CHECK_EQ(ac.entryMap.count("break"), 0);
    CHECK_EQ(ac.entryMap.count("continue"), 0);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_exclude_break_continue_incomplete_for")
{
    check("for @1 in @2 do");

    auto ac = autocomplete('1');

    ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("break"), 0);
    CHECK_EQ(ac.entryMap.count("continue"), 0);

    ac = autocomplete('2');
    CHECK_EQ(ac.entryMap.count("break"), 0);
    CHECK_EQ(ac.entryMap.count("continue"), 0);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_exclude_break_continue_expr_func")
{
    check(R"(while true do
        local _ = function ()
        @1
        end
    end)");

    auto ac = autocomplete('1');

    CHECK_EQ(ac.entryMap.count("break"), 0);
    CHECK_EQ(ac.entryMap.count("continue"), 0);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_include_break_continue_in_repeat")
{
    check(R"(repeat
        @1
    until foo())");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("break") > 0);
    CHECK(ac.entryMap.count("continue") > 0);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_include_break_continue_in_nests")
{
    check(R"(while ((function ()
        while true do
            @1
        end
        end)()) do
    end)");

    auto ac = autocomplete('1');

    CHECK(ac.entryMap.count("break") > 0);
    CHECK(ac.entryMap.count("continue") > 0);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_exclude_break_continue_in_incomplete_loop")
{
    check(R"(while foo() do
        @1)");

    auto ac = autocomplete('1');

    // We'd like to include break/continue here but the incomplete loop ends immediately.
    CHECK_EQ(ac.entryMap.count("break"), 0);
    CHECK_EQ(ac.entryMap.count("continue"), 0);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_suggest_hot_comments")
{
    check("--!@1");

    auto ac = autocomplete('1');

    CHECK(!ac.entryMap.empty());
    CHECK(ac.entryMap.count("strict"));
    CHECK(ac.entryMap.count("nonstrict"));
    CHECK(ac.entryMap.count("nocheck"));
    CHECK(ac.entryMap.count("native"));
    CHECK(ac.entryMap.count("nolint"));
    CHECK(ac.entryMap.count("optimize"));
    // Luwu: every directive the linter knows
    CHECK(ac.entryMap.count("lint"));
    CHECK(ac.entryMap.count("trust"));
}

// Luwu: after `--!nolint` or `--!lint`, the lint names, without the ones the directive already lists
TEST_CASE_FIXTURE(ACFixture, "autocomplete_lint_names_in_comment_directives")
{
    check("--!nolint @1");
    auto ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("LocalUnused"), 1);
    CHECK_EQ(ac.entryMap.count("All"), 1);
    CHECK_EQ(ac.entryMap.count("strict"), 0);
    CHECK_EQ(ac.context, AutocompleteContext::HotComment);

    check("--!nolint LocalUnused Loc@1");
    ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("LocalUnused"), 0);
    CHECK_EQ(ac.entryMap.count("LocalShadow"), 1);

    check("--!lint @1");
    ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("LocalUnused"), 1);
    CHECK_EQ(ac.entryMap.count("All"), 0);

    check("--!optimize @1");
    ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.size(), 3);
    CHECK_EQ(ac.entryMap.count("2"), 1);

    check("--!strict @1");
    ac = autocomplete('1');
    CHECK(ac.entryMap.empty());
}

// Luwu: a Luau or Lua module isn't offered what Luwu adds to a library (the LuwuOnlyApi lint's members)
// Luwu String Extensions (rfcs/string-extensions.md): nor its string extensions, as methods or library functions
TEST_CASE_FIXTURE(ACBuiltinsFixture, "autocomplete_leaves_string_extensions_out_of_luau_modules")
{
    ScopedFastFlag stringExtensions{FFlag::LuwuStringExtensions, true};

    check("local s = \"a\"\nlocal t = s:@1");
    auto ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("startswith"), 1);

    configResolver.defaultConfig.language = Language::Luau;
    check("local s = \"a\"\nlocal t = s:@1");
    ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("startswith"), 0);
    CHECK_EQ(ac.entryMap.count("trim"), 0);
    CHECK_EQ(ac.entryMap.count("upper"), 1);

    check("local t = string.@1");
    ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("contains"), 0);
    CHECK_EQ(ac.entryMap.count("sub"), 1);
}

TEST_CASE_FIXTURE(ACBuiltinsFixture, "autocomplete_leaves_luwu_only_members_out_of_luau_modules")
{
    ScopedFastFlag tableDiscard{FFlag::LuwuTableDiscard, true};

    check("local t = table.@1");
    auto ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("discard"), 1);

    configResolver.defaultConfig.language = Language::Luau;
    check("local t = table.@1");
    ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("discard"), 0);
    CHECK_EQ(ac.entryMap.count("insert"), 1);
}

// Luwu: inside `--@[nolint(...)]`, the comment form Luau and Lua files can write, the lint names not listed yet
TEST_CASE_FIXTURE(ACFixture, "autocomplete_lint_names_in_attribute_comments")
{
    check("--\\@[nolint(LocalShadow, @1");
    auto ac = autocomplete('1');
    CHECK_EQ(ac.context, AutocompleteContext::HotComment);
    CHECK_EQ(ac.entryMap.count("LocalUnused"), 1);
    CHECK_EQ(ac.entryMap.count("LocalShadow"), 0);
    // directive names belong after `--!`, not here
    CHECK_EQ(ac.entryMap.count("strict"), 0);
}

// Luwu: a Luau or Lua module isn't offered a global only Luwu has, but a local of that name is still offered
TEST_CASE_FIXTURE(ACBuiltinsFixture, "autocomplete_leaves_luwu_only_globals_out_of_luau_modules")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    check("local m = coll@1");
    auto ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("collections"), 1);

    configResolver.defaultConfig.language = Language::Luau;
    check("local m = coll@1");
    ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("collections"), 0);
    CHECK_EQ(ac.entryMap.count("table"), 1);

    check(R"(
        local collections = {}
        local m = coll@1
    )");
    ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("collections"), 1);
}

// Luwu: inside `@[nolint(...)]` and `@[lint(...)]`, the lint names, without the ones the attribute already lists
TEST_CASE_FIXTURE(ACFixture, "autocomplete_lint_names_in_lint_attributes")
{
    check(R"(
        \@[nolint(@1)]
        local function f() end
    )");
    auto ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("LocalUnused"), 1);
    CHECK_EQ(ac.entryMap.count("local"), 0);
    CHECK_EQ(ac.context, AutocompleteContext::Keyword);

    check(R"(
        \@[lint(LocalUnused, Loc@1)]
        local function f() end
    )");
    ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("LocalUnused"), 0);
    CHECK_EQ(ac.entryMap.count("LocalShadow"), 1);

    check(R"(
        \@[nolint(LocalShadow, @1)]
        function g() end
    )");
    ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("LocalShadow"), 0);
    CHECK_EQ(ac.entryMap.count("LocalUnused"), 1);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_method_in_unfinished_repeat_body_eof")
{
    check(R"(local t = {}
        function t:Foo() end
        repeat
        t:@1)");

    auto ac = autocomplete('1');

    CHECK(!ac.entryMap.empty());
    CHECK(ac.entryMap.count("Foo"));
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_method_in_unfinished_repeat_body_not_eof")
{
    check(R"(local t = {}
        function t:Foo() end
        repeat
        t:@1
        )");

    auto ac = autocomplete('1');

    CHECK(!ac.entryMap.empty());
    CHECK(ac.entryMap.count("Foo"));
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_method_in_unfinished_while_body")
{
    check(R"(local t = {}
        function t:Foo() end
        while true do
        t:@1)");

    auto ac = autocomplete('1');

    CHECK(!ac.entryMap.empty());
    CHECK(ac.entryMap.count("Foo"));
}

TEST_CASE_FIXTURE(ACBuiltinsFixture, "autocomplete_empty_attribute")
{
    check(R"(
        \@@1
        function foo() return 42 end
    )");

    auto ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("deprecated"), 1);
    CHECK_EQ(ac.entryMap.count("checked"), 1);
    CHECK_EQ(ac.entryMap.count("native"), 1);
}

TEST_CASE_FIXTURE(ACBuiltinsFixture, "autocomplete_deprecated_attribute")
{
    check(R"(
        \@dep@1
        function foo() return 42 end
    )");

    auto ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("deprecated"), 1);
    CHECK_EQ(ac.entryMap.count("checked"), 1);
    CHECK_EQ(ac.entryMap.count("native"), 1);
}

TEST_CASE_FIXTURE(ACBuiltinsFixture, "autocomplete_attribute_beyond_functions")
{
    ScopedFastFlag betterAttributes{FFlag::LuwuAttributesEverywhere, true};

    // A local: only the attributes that allow this position are offered, so the function-only ones
    // are absent rather than suggested and then rejected by the parser.
    check(R"(
        \@dep@1
        local x = 1
    )");

    auto ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("deprecated"), 1);
    CHECK_EQ(ac.entryMap.count("native"), 0);
    CHECK_EQ(ac.entryMap.count("checked"), 0);

    // A type alias.
    check(R"(
        \@dep@1
        type X = number
    )");

    ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("deprecated"), 1);
    CHECK_EQ(ac.entryMap.count("native"), 0);

    // A field of a table type.
    check(R"(
        type X = {
            \@dep@1 foo: number,
        }
    )");

    ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("deprecated"), 1);
    CHECK_EQ(ac.entryMap.count("native"), 0);

    // An entry of a table constructor.
    check(R"(
        local t = {
            \@dep@1 foo = 1,
        }
    )");

    ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("deprecated"), 1);

    // A function parameter.
    check(R"(
        local function f(\@dep@1 a) return a end
    )");

    ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("deprecated"), 1);
    CHECK_EQ(ac.entryMap.count("native"), 0);

    // A function still offers the function-only attributes.
    check(R"(
        \@dep@1
        local function f() end
    )");

    ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("deprecated"), 1);
    CHECK_EQ(ac.entryMap.count("native"), 1);
    CHECK_EQ(ac.entryMap.count("checked"), 1);
}

TEST_CASE_FIXTURE(ACBuiltinsFixture, "autocomplete_attribute_argument_fields")
{
    // Inside the braces, the fields @deprecated takes.
    check(R"(
        \@[deprecated { @1 }]
        function foo() end
    )");

    auto ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("use"), 1);
    CHECK_EQ(ac.entryMap.count("reason"), 1);
    CHECK_EQ(ac.entryMap.count("local"), 0);
    CHECK_EQ(ac.context, AutocompleteContext::Property);

    // A field name part of the way written.
    check(R"(
        \@[deprecated { us@1 }]
        function foo() end
    )");

    ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("use"), 1);
    CHECK_EQ(ac.entryMap.count("reason"), 1);

    // A field already written is not offered again.
    check(R"(
        \@[deprecated { use = "bar", @1 }]
        function foo() end
    )");

    ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("use"), 0);
    CHECK_EQ(ac.entryMap.count("reason"), 1);

    // Inside a field's value there is nothing to offer, rather than the statement completions of the
    // function the attribute is on.
    check(R"(
        \@[deprecated { use = "ba@1" }]
        function foo() end
    )");

    ac = autocomplete('1');
    CHECK(ac.entryMap.empty());
}

TEST_CASE_FIXTURE(ACBuiltinsFixture, "autocomplete_attribute_argument_fields_beyond_functions")
{
    ScopedFastFlag attributesEverywhere{FFlag::LuwuAttributesEverywhere, true};

    check(R"(
        \@[deprecated { @1 }]
        local x = 1
    )");

    auto ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("use"), 1);
    CHECK_EQ(ac.entryMap.count("reason"), 1);

    check(R"(
        local t = {
            \@[deprecated { @1 }] foo = 1,
        }
    )");

    ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("use"), 1);
    CHECK_EQ(ac.entryMap.count("reason"), 1);
}

TEST_CASE_FIXTURE(ACBuiltinsFixture, "autocomplete_offers_noinline_on_functions_the_compiler_can_inline")
{
    ScopedFastFlag noinline{FFlag::LuwuNoinlineAttribute, true};
    ScopedFastFlag classes{FFlag::LuwuClasses, true};

    check(R"(
        \@[no@1]
        local function f() end
    )");

    auto ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("noinline"), 1);
    CHECK_EQ(ac.entryMap.count("native"), 1);

    check(R"(
        local f = \@[no@1] function() end
    )");

    ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("noinline"), 1);

    check(R"(
        class Size
            \@[no@1]
            function grow(self) end
        end
    )");

    ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("noinline"), 1);

    // A global function is never resolved at its calls, so it can't be inlined
    check(R"(
        \@[no@1]
        function f() end
    )");

    ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("noinline"), 0);
    CHECK_EQ(ac.entryMap.count("native"), 1);
}

TEST_CASE_FIXTURE(ACBuiltinsFixture, "autocomplete_attribute_without_required_arguments_inserts_its_name")
{
    check(R"(
        \@dep@1
        function foo() end
    )");

    auto ac = autocomplete('1');
    REQUIRE(ac.entryMap.count("deprecated"));
    CHECK(!ac.entryMap["deprecated"].insertText);
}

TEST_CASE_FIXTURE(ACBuiltinsFixture, "autocomplete_attribute_inserts_its_required_arguments")
{
    // `@[lint]` has to name the lints it turns on, and a `@[nolint]` that names none is linted against
    check(R"(
        \@[li@1]
        function foo() end
    )");

    auto ac = autocomplete('1');
    REQUIRE(ac.entryMap.count("lint"));
    CHECK_EQ(ac.entryMap["lint"].insertText, "lint()");
    REQUIRE(ac.entryMap.count("nolint"));
    CHECK_EQ(ac.entryMap["nolint"].insertText, "nolint()");
    REQUIRE(ac.entryMap.count("native"));
    CHECK(!ac.entryMap["native"].insertText);

    // Only a `@[...]` list takes arguments
    check(R"(
        \@li@1
        function foo() end
    )");

    ac = autocomplete('1');
    REQUIRE(ac.entryMap.count("lint"));
    CHECK_EQ(ac.entryMap["lint"].insertText, "[lint()]");
}

TEST_CASE_FIXTURE(ACBuiltinsFixture, "autocomplete_inline_attribute_inserts_its_reason")
{
    ScopedFastFlag encourageInline{FFlag::DebugLuwuEncourageInline, true};

    check(R"(
        \@[inl@1]
        local function f() end
    )");

    auto ac = autocomplete('1');
    REQUIRE(ac.entryMap.count("inline"));
    CHECK_EQ(ac.entryMap["inline"].insertText, "inline(\"why this function should be inlined\")");

    check(R"(
        \@inl@1
        local function f() end
    )");

    ac = autocomplete('1');
    REQUIRE(ac.entryMap.count("inline"));
    CHECK_EQ(ac.entryMap["inline"].insertText, "[inline(\"why this function should be inlined\")]");
}

TEST_CASE_FIXTURE(ACBuiltinsFixture, "autocomplete_empty_braced_attribute")
{
    check(R"(
        \@[@1]
        function foo() return 42 end
    )");

    auto ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("deprecated"), 1);
    CHECK_EQ(ac.entryMap.count("checked"), 1);
    CHECK_EQ(ac.entryMap.count("native"), 1);
}

TEST_CASE_FIXTURE(ACBuiltinsFixture, "autocomplete_deprecated_braced_attribute")
{
    check(R"(
        \@[dep@1]
        function foo() return 42 end
    )");

    auto ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("deprecated"), 1);
    CHECK_EQ(ac.entryMap.count("checked"), 1);
    CHECK_EQ(ac.entryMap.count("native"), 1);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_using_indexer_with_singleton_keys")
{
    check(R"(
        type List = "Val1" | "Val2" | "Val3"
        local Table: { [List]: boolean }
        local _ = Table.@1
    )");

    auto ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("Val1"), 1);
    CHECK_EQ(ac.entryMap.count("Val2"), 1);
    CHECK_EQ(ac.entryMap.count("Val3"), 1);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_deprecated_on_function")
{
    check(R"(
        \@deprecated
        function foo()
        end

        @1
    )");

    auto ac = autocomplete('1');
    REQUIRE_EQ(ac.entryMap.count("foo"), 1);

    auto entry = ac.entryMap["foo"];
    CHECK(entry.deprecated);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_deprecated_on_local_function")
{
    check(R"(
        \@deprecated
        local function foo()
        end

        @1
    )");

    auto ac = autocomplete('1');
    REQUIRE_EQ(ac.entryMap.count("foo"), 1);

    auto entry = ac.entryMap["foo"];
    CHECK(entry.deprecated);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_deprecated_on_anonymous_function")
{
    check(R"(
        local foo = \@deprecated function()
        end

        @1
    )");

    auto ac = autocomplete('1');
    REQUIRE_EQ(ac.entryMap.count("foo"), 1);

    auto entry = ac.entryMap["foo"];
    CHECK(entry.deprecated);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_deprecated_on_function_in_table")
{
    check(R"(
        local t = {}

        \@deprecated
        function t.foo()
        end

        t.@1
    )");

    auto ac = autocomplete('1');
    REQUIRE_EQ(ac.entryMap.count("foo"), 1);

    auto entry = ac.entryMap["foo"];
    CHECK(entry.deprecated);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_deprecated_on_global_function")
{
    loadDefinition(R"(
        @deprecated
        declare function foo(): ()
    )");

    check(R"(
        @1
    )");

    auto ac = autocomplete('1');
    REQUIRE_EQ(ac.entryMap.count("foo"), 1);

    auto entry = ac.entryMap["foo"];
    CHECK(entry.deprecated);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_deprecated_on_extern_member_function")
{
    loadDefinition(R"(
        declare extern type MyClass with
            @deprecated
            function foo(self): ()
        end
    )");

    check(R"(
        local x: MyClass
        x.@1
    )");

    auto ac = autocomplete('1');
    REQUIRE_EQ(ac.entryMap.count("foo"), 1);

    auto entry = ac.entryMap["foo"];
    CHECK(entry.deprecated);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_deprecated_on_overloaded_extern_member_function")
{
    loadDefinition(R"(
        declare extern type MyClass with
            @deprecated
            function foo(self, val: string): ()
            @deprecated
            function foo(self, val: number): ()
        end
    )");

    check(R"(
        local x: MyClass
        x.@1
    )");

    auto ac = autocomplete('1');
    REQUIRE_EQ(ac.entryMap.count("foo"), 1);

    auto entry = ac.entryMap["foo"];
    CHECK(entry.deprecated);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_not_deprecated_on_overloaded_extern_member_function")
{
    loadDefinition(R"(
        declare extern type MyClass with
            function foo(self, val: string): ()
            @deprecated
            function foo(self, val: number): ()
        end
    )");

    check(R"(
        local x: MyClass
        x.@1
    )");

    auto ac = autocomplete('1');
    REQUIRE_EQ(ac.entryMap.count("foo"), 1);

    auto entry = ac.entryMap["foo"];
    CHECK_FALSE(entry.deprecated);
}

TEST_CASE_FIXTURE(ACFixture, "we_know_the_fields_of_a_class_instance")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuauForceOldSolver, false},
        {FFlag::LuwuClasses, true},
    };

    check(R"(
        class Point2d
            public x: number
            public y: number
        end

        local p = Point2d { x=3, y=4 }

        local q = p.@1
    )");

    auto ac = autocomplete('1');
    CHECK(1 == ac.entryMap.count("x"));
    CHECK(1 == ac.entryMap.count("y"));
    CHECK(0 == ac.entryMap.count("z"));
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_using_function_with_singleton_arg")
{
    check(R"(
        local function foo(...: "Val1") end
        foo(@1)
    )");

    auto ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("\"Val1\""), 1);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_using_function_with_singleton_union_arg")
{
    check(R"(
        local function foo(...: "Val1" | "Val2") end
        foo(@1)
    )");

    auto ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("\"Val1\""), 1);
    CHECK_EQ(ac.entryMap.count("\"Val2\""), 1);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_using_function_with_singleton_intersection_arg")
{
    check(R"(
        local function foo(_: "Val1"&"Val1") end
        foo(@1)
    )");

    auto ac = autocomplete('1');
    CHECK_EQ(ac.entryMap.count("\"Val1\""), 1);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_string_singleton_intersection_variable")
{
    check(R"(
        local _: "cat"&"cat" = "@1"
    )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.count("cat"));
    CHECK_EQ(ac.context, AutocompleteContext::String);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_string_singleton_intersection_multiple")
{
    check(R"(
        local function C(_: "Example"&"Example") end
        C("@1")
        C(@2)
        local x: "Example"&"Example" = "@3"
    )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.count("Example"));
    CHECK_EQ(ac.context, AutocompleteContext::String);

    ac = autocomplete('2');
    CHECK(ac.entryMap.count("\"Example\""));
    CHECK_EQ(ac.context, AutocompleteContext::Expression);

    ac = autocomplete('3');
    CHECK(ac.entryMap.count("Example"));
    CHECK_EQ(ac.context, AutocompleteContext::String);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_string_singletons_in_intersection")
{
    ScopedFastFlag sff = {FFlag::DebugLuauForceOldSolver, false};

    check(R"(
        local _: "foo"&"baz" = "@1"
    )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.count("foo"));
    CHECK(ac.entryMap.count("baz"));
    CHECK_EQ(ac.context, AutocompleteContext::String);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_string_singleton_disjoint_intersection_arg")
{
    ScopedFastFlag sff = {FFlag::DebugLuauForceOldSolver, false};

    check(R"(
        local function f(_: "foo"&"baz") end
        f("@1")
        f(@2)
    )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.count("foo"));
    CHECK(ac.entryMap.count("baz"));
    CHECK_EQ(ac.context, AutocompleteContext::String);

    ac = autocomplete('2');
    CHECK(ac.entryMap.count("\"foo\""));
    CHECK(ac.entryMap.count("\"baz\""));
    CHECK_EQ(ac.context, AutocompleteContext::Expression);
}

TEST_CASE_FIXTURE(ACBuiltinsFixture, "autocomplete_string_singleton_keyof_intersection")
{
    ScopedFastFlag sff = {FFlag::DebugLuauForceOldSolver, false};

    check(R"(
        local foo = {
            Element1 = "Value1",
            Element2 = "Value2",
        }
        local function bar<T>(key: keyof<typeof(foo)>&T) end
        bar("@1")
    )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.count("Element1") > 0);
    CHECK(ac.entryMap.count("Element2") > 0);
    CHECK_EQ(ac.context, AutocompleteContext::String);
}

TEST_CASE_FIXTURE(ACBuiltinsFixture, "autocomplete_metatable_fill_writeonly_prop_no_crash")
{
    // Due to how memory is allocated and cleaned up on the stack in noopt builds, this will not crash on certain platforms.
    // This can crash in optimized builds, but the test is mostly here to exercise that the branch in question gets hit
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuauForceOldSolver, false},
    };
    check(R"(

local t0 = { thing = 5 }

type function evil(x)
    local tbl = types.newtable(nil, nil, nil)
    tbl:setwriteproperty(types.singleton("__index"), types.any)
    return tbl
end

type BadMTType = evil<{ thing : number}>
local function foo(t : BadMTType)
        local t2 = setmetatable({}, t)
        return t2
end

local x = foo(nil :: any)
x.@1
    )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.empty());
}

TEST_CASE_FIXTURE(ACBuiltinsFixture, "autocomplete_props_through_metatable_typed_metatable")
{
    check(R"(
        local Base = { baseProp = 5 }
        local Meta = setmetatable({ __index = Base }, {})
        local obj = setmetatable({}, Meta)
        obj.@1
    )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.count("baseProp"));
}

TEST_CASE_FIXTURE(ACBuiltinsFixture, "autocomplete_table_insert")
{
    ScopedFastFlag _{FFlag::DebugLuauForceOldSolver, false};

    check(R"(
        local function addToTable(t: {{ foobar: number }})
            table.insert(t, { f@1 })
        end
    )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.count("foobar") > 0);
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_react")
{
    ScopedFastFlag _{FFlag::DebugLuauForceOldSolver, false};

    check(R"(
        type React_Node = any
        type ReactElement<P, T> = any

        type React_StatelessFunctionalComponent<Props> = (props: Props, context: any) -> React_Node
        type React_Component<Props, State = nil> = {}
        type createElementFn = <P, T>(
            type_:
              | React_StatelessFunctionalComponent<P>
              | React_Component<P>
              | string,
            props: P?,
            ...(React_Node | (...any) -> React_Node)
        ) -> ReactElement<P, T>

        local createElement: createElementFn = nil :: any

        local function MyComponent(props: { foobar: string, barbaz: { bazquxx: string } })
        	return nil
        end

        createElement(MyComponent, { f@1 })
        createElement(MyComponent, { barbaz = { b@2 } })
        createElement(MyComponent, { foobar = {}, b@3 })
    )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.count("foobar") > 0);

    ac = autocomplete('2');
    CHECK(ac.entryMap.count("bazquxx") > 0);

    ac = autocomplete('3');
    CHECK(ac.entryMap.count("barbaz") > 0);
}

TEST_CASE_FIXTURE(ACBuiltinsFixture, "cli_197197_autocomplete_generic_keyof")
{
    ScopedFastFlag _{FFlag::DebugLuauForceOldSolver, false};

    check(R"(
        local function ToggleButton<T>(Table: T, Key: keyof<T>)
            -- don't need to do anything here.
        end

        local tbl: { Changed: bool, RemoveTag: bool } = nil :: any

        ToggleButton(tbl, "@1")
    )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.count("Changed") > 0);
    CHECK(ac.entryMap.count("RemoveTag") > 0);
}

TEST_CASE_FIXTURE(ACFixture, "ac_static_method_autocomplete")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuauForceOldSolver, false},
        {FFlag::LuwuClasses, true},
    };

    check(R"(
        class Bar
            public value: number
            function new()
                return Bar { value = 0 }
            end
        end

        Bar.@1
    )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.count("new") > 0);
}

TEST_CASE_FIXTURE(ACFixture, "class_autocomplete_classname_inside_method")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuauForceOldSolver, false},
        {FFlag::LuwuClasses, true},
    };

    check(R"(
        class Bar
            function new()
                return Bar {}
            end
            function hmm(self)
                self:h@2
            end
        end

        class Bar
            function make()
                return Bar {}
            end
            function huh(self)
                self:h@3
            end
        end

        Bar.@1
    )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.count("new") > 0);
    CHECK(ac.entryMap.count("make") == 0);

    ac = autocomplete('2');
    CHECK(ac.entryMap.count("hmm") > 0);
    CHECK(ac.entryMap.count("huh") == 0);

    ac = autocomplete('3');

    // FIXME CLI-204201: It would be a nice-to-have if autocomplete inside
    // erroneous classes still worked as expected.
    CHECK(ac.entryMap.count("huh") == 0);
    CHECK(ac.entryMap.count("hmm") == 0);
}

TEST_CASE_FIXTURE(ACFixture, "class_autocomplete_classname_inside_method")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuauForceOldSolver, false},
        {FFlag::LuwuClasses, true},
    };

    check(R"(
        class Bar
            public value: number
            function new()
                return B@1
            end
        end
    )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.count("Bar"));
}

TEST_CASE_FIXTURE(ACFixture, "autocomplete_on_nonexistent_table")
{
    check(R"(
        local mygame = {}

        local char = (nil :: any) :: {
            Humanoid: {
                Animator: number
            }
        } & typeof(mygame.interesting)

        char.Humanoid.@1
    )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.count("Animator"));
}

TEST_CASE_FIXTURE(ACFixture, "destructuring_keys_complete_the_properties_of_the_value")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    check(R"(
        local value = { alpha = 1, beta = "b", inner = { deep = true } }
        local .{@1} = value
        local .{alpha, @2} = value
        local .{inner as .{@3}} = value
        local .{@4}: { annotated: number } = value
        local .{alpha as @5} = value
        local .{@6}
    )");

    // An empty slot: the value's properties, and nothing else
    AutocompleteResult ac = autocomplete('1');
    CHECK_EQ(ac.context, AutocompleteContext::Property);
    CHECK(ac.entryMap.count("alpha"));
    CHECK(ac.entryMap.count("beta"));
    CHECK(ac.entryMap.count("inner"));
    CHECK(!ac.entryMap.count("value"));
    CHECK(!ac.entryMap.count("local"));

    // Keys already written aren't offered again
    ac = autocomplete('2');
    CHECK_EQ(ac.context, AutocompleteContext::Property);
    CHECK(!ac.entryMap.count("alpha"));
    CHECK(ac.entryMap.count("beta"));

    // A nested pattern completes the field it destructures
    ac = autocomplete('3');
    CHECK_EQ(ac.context, AutocompleteContext::Property);
    CHECK(ac.entryMap.count("deep"));
    CHECK(!ac.entryMap.count("alpha"));

    // An annotated value completes from the annotation
    ac = autocomplete('4');
    CHECK(ac.entryMap.count("annotated"));

    // The name after `as` declares a local
    ac = autocomplete('5');
    CHECK(ac.entryMap.empty());
    CHECK_EQ(ac.context, AutocompleteContext::Unknown);

    // With no value yet there is nothing to offer, and still no locals or keywords
    ac = autocomplete('6');
    CHECK(ac.entryMap.empty());
    CHECK_EQ(ac.context, AutocompleteContext::Property);
}

// Luwu Destructuring (rfcs/destructuring.md): every element of a positional pattern declares a local, and a field pattern
// nested in one completes the element it destructures
TEST_CASE_FIXTURE(ACFixture, "positional_patterns_complete_only_nested_keys")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    check(R"(
        local points = { { x = 1, y = 2 } }
        local .(@1) = points
        local .(first, @2) = points
        local .[p.{@3}] = points
        local .{inner as .(@4)} = { inner = points }
        for _, .(@5) in { points } do end
    )");

    for (char marker : {'1', '2', '4', '5'})
    {
        INFO(marker);
        AutocompleteResult ac = autocomplete(marker);
        CHECK(ac.entryMap.empty());
        CHECK_EQ(ac.context, AutocompleteContext::Unknown);
    }

    AutocompleteResult ac = autocomplete('3');
    CHECK_EQ(ac.context, AutocompleteContext::Property);
    CHECK(ac.entryMap.count("x"));
    CHECK(ac.entryMap.count("y"));
    CHECK(!ac.entryMap.count("points"));
}

TEST_CASE_FIXTURE(ACFixture, "destructuring_keys_complete_next_to_a_field_without_a_name")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    check(R"(
        local value = { alpha = 1, beta = "b" }
        local .{@1alpha, ["beta"] as first} = value
        local .{@2alpha, 1 as second} = value
    )");

    CHECK(autocomplete('1').entryMap.count("alpha"));
    CHECK(autocomplete('2').entryMap.count("alpha"));
}

TEST_CASE_FIXTURE(ACFixture, "destructuring_keys_in_loop_bindings_complete_the_elements_properties")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    check(R"(
        local people = { { name = "a", age = 1, pos = { x = 1 } } }
        for _, .{@1} in people do end
        for _, p.{name, @2} in people do end
        for _, .{pos as .{@3}} in people do end
    )");

    AutocompleteResult ac = autocomplete('1');
    CHECK_EQ(ac.context, AutocompleteContext::Property);
    CHECK(ac.entryMap.count("name"));
    CHECK(ac.entryMap.count("age"));
    CHECK(!ac.entryMap.count("people"));

    ac = autocomplete('2');
    CHECK_EQ(ac.context, AutocompleteContext::Property);
    CHECK(!ac.entryMap.count("name"));
    CHECK(ac.entryMap.count("age"));

    ac = autocomplete('3');
    CHECK_EQ(ac.context, AutocompleteContext::Property);
    CHECK(ac.entryMap.count("x"));
    CHECK(!ac.entryMap.count("name"));
}

// The value is a call, so its type is a pack (astTypePacks), not a single type
TEST_CASE_FIXTURE(ACBuiltinsFixture, "destructuring_keys_complete_a_required_modules_exports")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuDestructuring, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuauExportValueSyntax, true},
        {FFlag::LuauExportValueTypecheck, true},
    };

    fileResolver.source["Module/A"] = R"(
export trait Path end
export class FilePath implements Path end
export const PathSeparator = "/"
)";
    getFrontend().check("Module/A");

    fileResolver.source["Module/B"] = R"(
local .{Pa} = require(script.Parent.A)
local .{} = require(script.Parent.A)
)";

    // after `Pa`, and in the empty pattern
    for (Position position : {Position{1, 10}, Position{2, 8}})
    {
        AutocompleteResult ac = autocomplete("Module/B", position);
        CHECK_EQ(ac.context, AutocompleteContext::Property);
        CHECK(ac.entryMap.count("Path"));
        CHECK(ac.entryMap.count("FilePath"));
        CHECK(ac.entryMap.count("PathSeparator"));
    }
}

TEST_CASE_FIXTURE(ACFixture, "type_destructuring_keys_complete_the_modules_exported_types")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    fileResolver.source["Module/A"] = R"(
export type Point = { x: number }
export type Size = number
return {}
    )";
    getFrontend().check("Module/A");

    fileResolver.source["Module/B"] = R"(
local A = require(script.Parent.A)
type .{} = A
type .{Point, } = A
type .{Point as } = A
    )";

    AutocompleteResult ac = autocomplete("Module/B", Position{2, 7});
    CHECK_EQ(ac.context, AutocompleteContext::Type);
    CHECK(ac.entryMap.count("Point"));
    CHECK(ac.entryMap.count("Size"));
    CHECK(!ac.entryMap.count("A"));

    ac = autocomplete("Module/B", Position{3, 14});
    CHECK(!ac.entryMap.count("Point"));
    CHECK(ac.entryMap.count("Size"));

    // a name after `as` declares a type
    ac = autocomplete("Module/B", Position{4, 16});
    CHECK_EQ(ac.context, AutocompleteContext::Unknown);
    CHECK(ac.entryMap.empty());
}

TEST_CASE_FIXTURE(ACFixture, "destructuring_hidden_local_is_not_suggested")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    check(R"(
        local .{alpha} = { alpha = 1 }
        local _ = @1
    )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.count("alpha"));
    CHECK(!ac.entryMap.count(kDestructuredLocalName));
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the `.{...}` after a type test completes the fields of the class it tests for, in a
// condition and in a `case` pattern
TEST_CASE_FIXTURE(ACFixture, "type_test_pattern_keys_complete_the_class_fields")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    check(R"(
        class Point
            x: number
            y: number
        end
        class Segment
            start: Point
            label: string
        end
        local function f(p: Point | string, s: Segment | number)
            if p is Point {@1} then end
            if p is Point {x, @2} then end
            if s is Segment {start as .{@3}} then end
            local _ = match p
                case is Point {@4} then 1
                else 2
        end
    )");

    AutocompleteResult ac = autocomplete('1');
    CHECK_EQ(ac.context, AutocompleteContext::Property);
    CHECK(ac.entryMap.count("x"));
    CHECK(ac.entryMap.count("y"));
    CHECK(!ac.entryMap.count("p"));

    ac = autocomplete('2');
    CHECK(!ac.entryMap.count("x"));
    CHECK(ac.entryMap.count("y"));

    ac = autocomplete('3');
    CHECK(ac.entryMap.count("x"));
    CHECK(!ac.entryMap.count("label"));

    ac = autocomplete('4');
    CHECK_EQ(ac.context, AutocompleteContext::Property);
    CHECK(ac.entryMap.count("x"));
    CHECK(ac.entryMap.count("y"));
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a table pattern completes the keys of the tested value
TEST_CASE_FIXTURE(ACFixture, "table_pattern_autocomplete_offers_keys")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    check(R"(
        type Event = { kind: string, pos: { x: number, y: number } }
        local function f(event: Event)
            if event is {@1} then end
            if event is { kind, @2} then end
            if event is { pos.{@3} } then end
            local _ = match event
                case {@4} then 1
                else 2
        end
    )");

    for (char marker : {'1', '4'})
    {
        CAPTURE(marker);
        AutocompleteResult ac = autocomplete(marker);
        CHECK_EQ(ac.context, AutocompleteContext::Property);
        CHECK(ac.entryMap.count("kind"));
        CHECK(ac.entryMap.count("pos"));
        CHECK(!ac.entryMap.count("event"));
    }

    AutocompleteResult ac = autocomplete('2');
    CHECK(!ac.entryMap.count("kind"));
    CHECK(ac.entryMap.count("pos"));

    ac = autocomplete('3');
    CHECK(ac.entryMap.count("x"));
    CHECK(!ac.entryMap.count("kind"));
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): an element of a type test's `.(...)` declares a local, so nothing is offered there, and a
// `.{...}` nested in one completes the field it destructures
TEST_CASE_FIXTURE(ACFixture, "type_test_positional_pattern_elements_complete_nothing")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    check(R"(
        class Point(x: number, y: number) end
        class Segment(start: Point, label: string) end
        local function f(p: Point | string, s: Segment | number)
            if p is Point(@1) then end
            if p is Point(x, @2) then end
            if s is Segment(start.{@3}) then end
            local _ = match p
                case is Point(@4) then 1
                else 2
        end
    )");

    for (char marker : {'1', '2', '4'})
    {
        INFO(marker);
        AutocompleteResult ac = autocomplete(marker);
        CHECK(ac.entryMap.empty());
        CHECK_EQ(ac.context, AutocompleteContext::Unknown);
    }

    AutocompleteResult ac = autocomplete('3');
    CHECK_EQ(ac.context, AutocompleteContext::Property);
    CHECK(ac.entryMap.count("x"));
    CHECK(ac.entryMap.count("y"));
    CHECK(!ac.entryMap.count("label"));
}

// Luwu Destructuring (rfcs/destructuring.md): a `.` alone where an expression goes starts a `.{...}` table, so nothing
// is offered after it, not every global
TEST_CASE_FIXTURE(ACFixture, "a_bare_dot_in_an_expression_completes_nothing")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    check(R"(
        local alpha = 1
        local cat = .@1
        local unrelated = 2
    )");

    auto ac = autocomplete('1');
    CHECK(ac.entryMap.empty());

    // inside the braces, names are offered again
    check(R"(
        local alpha = 1
        local cat = .{@1}
    )");

    ac = autocomplete('1');
    CHECK(ac.entryMap.count("alpha"));
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a string in a pattern completes the singletons of the
// value the pattern tests: the match's subject in a `case` arm, the value before `is` elsewhere
TEST_CASE_FIXTURE(ACFixture, "pattern_strings_complete_the_tested_singletons")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    check(R"(
        type Unit = "KiB" | "MiB"
        local function f(unit: Unit)
            local s = match unit
                case is "@1"
            local ok = unit is "@2"
            match unit
            case is "KiB" | "@3" then
                print(s, ok)
            end
        end
    )");

    for (char marker : {'1', '2', '3'})
    {
        INFO("marker " << marker);
        auto ac = autocomplete(marker);
        CHECK_EQ(ac.context, AutocompleteContext::String);
        CHECK(ac.entryMap.count("KiB"));
        CHECK(ac.entryMap.count("MiB"));
    }

    // an arm still being typed, with the code after the match on the next line
    check(R"(
        type Unit = "KiB" | "MiB"
        local function f(unit: Unit): string
            const stringified = match unit
                case is "@4"
            const v = "x" .. unit
            return v
        end
    )");

    auto ac = autocomplete('4');
    CHECK_EQ(ac.context, AutocompleteContext::String);
    CHECK(ac.entryMap.count("KiB"));
    CHECK(ac.entryMap.count("MiB"));
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a match arm's `then` completes as the keyword, like an
// `if`'s, so accepting a completion there doesn't replace it with a name
TEST_CASE_FIXTURE(ACFixture, "match_arm_then_completes_the_keyword")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    check(R"(
        local thenable = 1
        local function f(res: string)
            match res
            case is "a" then@1
                print(thenable)
            case is "b" @2
            end
        end
    )");

    auto ac = autocomplete('1');
    CHECK_EQ(ac.context, AutocompleteContext::Keyword);
    CHECK(ac.entryMap.count("then"));
    CHECK(!ac.entryMap.count("thenable"));

    ac = autocomplete('2');
    CHECK_EQ(ac.context, AutocompleteContext::Keyword);
    CHECK(ac.entryMap.count("then"));
    CHECK(ac.entryMap.count("when"));
}

// Luwu try expressions: the `then` of a `catch` arm and of `try const x = e` completes as the keyword too
TEST_CASE_FIXTURE(ACFixture, "try_arm_then_completes_the_keyword")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    check(R"(
        local thenable = 1
        local function load(): number
            return thenable
        end
        try load()
        catch is string then@1
            print(thenable)
        catch err @2
        end
        try const loaded = load() then@3
            print(loaded)
        catch err then
            print(err)
        end
    )");

    for (char marker : {'1', '2', '3'})
    {
        CAPTURE(marker);
        auto ac = autocomplete(marker);
        CHECK_EQ(ac.context, AutocompleteContext::Keyword);
        CHECK(ac.entryMap.count("then"));
        CHECK(!ac.entryMap.count("thenable"));
    }
    CHECK(autocomplete('2').entryMap.count("when"));
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): every query an editor's hover, docs and autocomplete
// make answers at every position of a `match` or a `try` with arms, finished or still being typed, without crashing
TEST_CASE_FIXTURE(ACFixture, "every_query_at_every_position_of_a_match")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
    };

    const char* sources[] = {
        R"(local function roll(): number
    return 4
end
local function f(v: number | string | nil): number
    const label = match const n = roll()
        case is 1 then "one"
        case m is number when m > 10 when const half = m / 2 then tostring(half)
        when n < 0 then
            return 0
        else "other"
    match v
        case is nil then
            return 0
        case s is string then
            print(s, label)
        when v == 3 then
            print("three")
    end
    match v
        case is 1 then print(1)
        else
            print(v)
    end
    return 1
end
print(f(1))
)",
        "local x = 1\nmatch x\n    case is 1 then\n        print(x)\n",
        "local x = 1\nmatch const n = x\n    when n\n",
        "local x = 1\nlocal y = match x\n    case is\n",
        "local x = 1\nlocal y = match x\n    case is 1 then\n",
        "match\n",
        "local x = 1\nmatch x\nend\n",
        R"(local function load(): number
    return 4
end
const label = try const n = load() when n > 2 then "big" else "small" catch is string then "raised" catch err then "failed"
try load()
catch err is string when err ~= "" then
    print(err, label)
catch other then
    print(other)
end
try const n = load()
catch err implements Error then
    print(err)
end
)",
        "try f()\ncatch err\n",
        "try f()\ncatch\n",
        "try const\n",
        "try const n = f()\n",
        "try const n = f() when\n",
        "local y = try const n = f() when n then n\n",
        "local y = try f() catch\n",
    };

    for (const char* source : sources)
    {
        INFO(source);
        check(source);

        ModulePtr module = getMainModule(/* forAutocomplete= */ true);
        SourceModule* sourceModule = getMainSourceModule();
        REQUIRE(module);
        REQUIRE(sourceModule);

        std::vector<std::string_view> lines = split(source, '\n');
        for (unsigned line = 0; line < lines.size(); ++line)
        {
            for (unsigned column = 0; column <= lines[line].size(); ++column)
            {
                Position position{line, column};
                findAstAncestryOfPosition(*sourceModule, position);
                findAncestryAtPositionForAutocomplete(*sourceModule, position);
                findExprOrLocalAtPosition(*sourceModule, position);
                findNodeAtPosition(*sourceModule, position);
                findScopeAtPosition(*module, position);
                findBindingAtPosition(*module, *sourceModule, position);
                Luau::findTypeAtPosition(*module, *sourceModule, position);
                Luau::findExpectedTypeAtPosition(*module, *sourceModule, position);
                getDocumentationSymbolAtPosition(*sourceModule, *module, position);
                autocomplete(line, column);
            }
        }
    }
}

TEST_CASE_FIXTURE(ACFixture, "types_are_suggested_after_a_negation")
{
    ScopedFastFlag sff{FFlag::DebugLuwuNegationTypes, true};

    check(R"(
        type Pet = "cat" | "dog"
        local a: ~@1
        local b: ~P@2 = 1
        local c: string & ~P@3 = "fish"
    )");

    for (char marker : {'1', '2', '3'})
    {
        auto ac = autocomplete(marker);
        CHECK(ac.entryMap.count("Pet"));
        CHECK(ac.entryMap.count("string"));
        CHECK_EQ(ac.context, AutocompleteContext::Type);
    }
}

TEST_SUITE_END();

