// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Fixture.h"

#include "Luau/Ast.h"

#include "doctest.h"

#include <stdexcept>

LUAU_FASTFLAG(LuwuGenericNominals)

using namespace Luau;

namespace
{

class AstVisitorTracking : public AstVisitor
{
private:
    std::vector<AstNode*> visitedNodes;
    std::set<size_t> seen;

public:
    bool visit(AstNode* n) override
    {
        visitedNodes.push_back(n);
        return true;
    }

    AstNode* operator[](size_t index)
    {
        REQUIRE(index < visitedNodes.size());

        seen.insert(index);
        return visitedNodes[index];
    }

    ~AstVisitorTracking() override
    {
        std::string s = "Seen " + std::to_string(seen.size()) + " nodes but got " + std::to_string(visitedNodes.size());
        CHECK_MESSAGE(seen.size() == visitedNodes.size(), s);
    }
};

class AstTypeVisitorTrackingWiths : public AstVisitorTracking
{
public:
    using AstVisitorTracking::visit;
    bool visit(AstType* n) override
    {
        return visit((AstNode*)n);
    }
};

} // namespace

TEST_SUITE_BEGIN("AstVisitorTest");

TEST_CASE_FIXTURE(Fixture, "TypeAnnotationsAreNotVisited")
{
    AstStatBlock* block = parse(R"(
        local a: A<number>
    )");

    AstVisitorTracking v;
    block->visit(&v);

    CHECK(v[0]->is<AstStatBlock>());
    CHECK(v[1]->is<AstStatLocal>());
    // We should not have v[2] that points to the annotation
    // We should not have v[3] that points to the type argument 'number' in A.
}

TEST_CASE_FIXTURE(Fixture, "LocalTwoBindings")
{
    AstStatBlock* block = parse(R"(
        local a, b
    )");

    AstVisitorTracking v;
    block->visit(&v);

    CHECK(v[0]->is<AstStatBlock>());
    CHECK(v[1]->is<AstStatLocal>());
}

TEST_CASE_FIXTURE(Fixture, "LocalTwoAnnotatedBindings")
{
    AstStatBlock* block = parse(R"(
        local a: A, b: B<number>
    )");

    AstTypeVisitorTrackingWiths v;
    block->visit(&v);

    CHECK(v[0]->is<AstStatBlock>());
    CHECK(v[1]->is<AstStatLocal>());
    CHECK(v[2]->is<AstTypeReference>());
    CHECK(v[3]->is<AstTypeReference>());
    CHECK(v[4]->is<AstTypeReference>());
}

TEST_CASE_FIXTURE(Fixture, "LocalTwoAnnotatedBindingsWithTwoValues")
{
    AstStatBlock* block = parse(R"(
        local a: A, b: B<number> = 1, 2
    )");

    AstTypeVisitorTrackingWiths v;
    block->visit(&v);

    CHECK(v[0]->is<AstStatBlock>());
    CHECK(v[1]->is<AstStatLocal>());
    CHECK(v[2]->is<AstTypeReference>());
    CHECK(v[3]->is<AstTypeReference>());
    CHECK(v[4]->is<AstTypeReference>());
    CHECK(v[5]->is<AstExprConstantNumber>());
    CHECK(v[6]->is<AstExprConstantNumber>());
}

namespace
{

// Records `visit` and `endVisit` as a stream of events, and can stop the walk at one node kind
class EndVisitTracking : public AstVisitor
{
public:
    struct Event
    {
        AstNode* node;
        bool end;
    };

    std::vector<Event> events;
    // `visit` returns false for nodes of this class, so their children aren't walked
    int stopAt = -1;
    // `visit` throws for nodes of this class
    int throwAt = -1;

    bool visit(AstNode* node) override
    {
        events.push_back({node, false});
        if (node->classIndex == throwAt)
            throw std::runtime_error("stop");
        return node->classIndex != stopAt;
    }

    // Types and type packs have their own defaults, which return false
    bool visit(AstType* node) override
    {
        return visit(static_cast<AstNode*>(node));
    }

    bool visit(AstTypePack* node) override
    {
        return visit(static_cast<AstNode*>(node));
    }

    void endVisit(AstNode* node) override
    {
        events.push_back({node, true});
    }

    size_t indexOf(AstNode* node, bool end) const
    {
        for (size_t i = 0; i < events.size(); ++i)
        {
            if (events[i].node == node && events[i].end == end)
                return i;
        }
        return events.size();
    }
};

const char* const kEndVisitSource = R"(
    local function f(a: number, ...: string): (number, ...string)
        local t = { a, [a] = a + 1, g(...) }
        if a > 1 then
            return a, ...
        end
        while true do
            break
        end
        for i = 1, 10 do
            t[i] = `{i}`
        end
        return f(a - 1, ...)
    end
    type T<U = number> = { x: U } | (string) -> ()
)";

} // namespace

// Luwu Attributes (rfcs/attributes-for-types-variables-fields-classes.md): a visitor that opts in sees attributes
// and their arguments before the function's body
TEST_CASE_FIXTURE(Fixture, "AttributesAndTheirArgumentsAreVisitedOnRequest")
{
    struct AttributeTracking : AstVisitorTracking
    {
        using AstVisitorTracking::visit;
        bool visit(AstAttr* node) override
        {
            return visit(static_cast<AstNode*>(node));
        }
    };

    AstStatBlock* block = parse(R"(
        @[deprecated {use = "g"}]
        local function f() end
    )");

    AttributeTracking v;
    block->visit(&v);

    CHECK(v[0]->is<AstStatBlock>());
    CHECK(v[1]->is<AstStatLocalFunction>());
    CHECK(v[2]->is<AstExprFunction>());
    CHECK(v[3]->is<AstAttr>());
    CHECK(v[4]->is<AstExprTable>());
    CHECK(v[5]->is<AstExprConstantString>());
    CHECK(v[6]->is<AstExprConstantString>());
    CHECK(v[7]->is<AstStatBlock>());
}

// Luwu unified AST walk: `visit` is the only child list, so a visitor reaches generic parameters and their defaults,
// a call's type arguments and an extern type's indexer, which upstream's `visit` skips
TEST_CASE_FIXTURE(Fixture, "VisitReachesGenericsTypeArgumentsAndExternIndexers")
{
    ScopedFastFlag genericNominals{FFlag::LuwuGenericNominals, true};

    struct TypeNames : AstVisitor
    {
        std::vector<std::string> names;

        bool visit(AstType*) override
        {
            return true;
        }

        bool visit(AstTypePack*) override
        {
            return true;
        }

        bool visit(AstTypeReference* node) override
        {
            names.push_back(node->name.value);
            return true;
        }

        bool visit(AstGenericType* node) override
        {
            names.push_back(std::string("<") + node->name.value + ">");
            return true;
        }

        bool visit(AstGenericTypePack* node) override
        {
            names.push_back(std::string("<") + node->name.value + "...>");
            return true;
        }
    };

    ParseOptions options;
    options.allowDeclarationSyntax = true;
    AstStatBlock* block = parse(
        R"(
        local function first<A, B...>(x: A) return x end
        local n = first<<Arg>>(1)
        type F = <C>(C) -> C
        declare function pick<D>(a: D): D
        declare extern type Box<E = EDefault, G... = ...GDefault> with
            value: E
            [Key]: Value
        end
    )",
        options
    );

    TypeNames visitor;
    block->visit(&visitor);

    std::vector<std::string> expected = {
        "<A>", "<B...>", "A", "Arg", "<C>", "C", "C", "<D>", "D", "D", "<E>", "EDefault", "<G...>", "GDefault", "E", "Key", "Value",
    };
    CHECK_EQ(visitor.names, expected);
}

TEST_CASE_FIXTURE(Fixture, "EndVisitPairsWithVisit")
{
    AstStatBlock* block = parse(kEndVisitSource);

    EndVisitTracking v;
    block->visit(&v);

    // Every `visit` gets exactly one `endVisit`, and the events nest like brackets
    std::vector<AstNode*> open;
    for (const EndVisitTracking::Event& event : v.events)
    {
        if (!event.end)
        {
            open.push_back(event.node);
            continue;
        }

        REQUIRE(!open.empty());
        CHECK(open.back() == event.node);
        open.pop_back();
    }
    CHECK(open.empty());
    CHECK(v.events.size() > 60);
}

TEST_CASE_FIXTURE(Fixture, "EndVisitRunsAfterChildren")
{
    AstStatBlock* block = parse("local x = f(1 + 2)");

    EndVisitTracking v;
    block->visit(&v);

    REQUIRE(block->body.size == 1);
    AstStatLocal* local = block->body.data[0]->as<AstStatLocal>();
    REQUIRE(local);
    REQUIRE(local->values.size == 1);
    AstExprCall* call = local->values.data[0]->as<AstExprCall>();
    REQUIRE(call);
    REQUIRE(call->args.size == 1);
    AstExprBinary* sum = call->args.data[0]->as<AstExprBinary>();
    REQUIRE(sum);

    CHECK(v.indexOf(sum->left, true) < v.indexOf(sum->right, false));
    CHECK(v.indexOf(sum->right, true) < v.indexOf(sum, true));
    CHECK(v.indexOf(call->func, true) < v.indexOf(sum, false));
    CHECK(v.indexOf(sum, true) < v.indexOf(call, true));
    CHECK(v.indexOf(call, true) < v.indexOf(local, true));
    CHECK(v.indexOf(local, true) < v.indexOf(block, true));
    CHECK(v.indexOf(block, true) == v.events.size() - 1);
}

TEST_CASE_FIXTURE(Fixture, "EndVisitRunsWhenVisitReturnsFalse")
{
    AstStatBlock* block = parse("local f = function() return 1 + 2 end print(f)");

    EndVisitTracking v;
    v.stopAt = AstExprFunction::ClassIndex();
    block->visit(&v);

    REQUIRE(block->body.size == 2);
    AstStatLocal* local = block->body.data[0]->as<AstStatLocal>();
    REQUIRE(local);
    REQUIRE(local->values.size == 1);
    AstExprFunction* function = local->values.data[0]->as<AstExprFunction>();
    REQUIRE(function);

    // The function's `endVisit` comes right after its `visit`: nothing inside it was walked
    size_t visited = v.indexOf(function, false);
    REQUIRE(visited < v.events.size());
    CHECK(v.indexOf(function, true) == visited + 1);
    CHECK(v.indexOf(function->body, false) == v.events.size());
    CHECK(v.indexOf(block->body.data[1], true) < v.events.size());
}

TEST_CASE_FIXTURE(Fixture, "EndVisitRunsWhileUnwinding")
{
    AstStatBlock* block = parse("local x = { 1 + 2 }");

    EndVisitTracking v;
    v.throwAt = AstExprBinary::ClassIndex();
    CHECK_THROWS_AS(block->visit(&v), std::runtime_error);

    // Every node the walk entered is left, the one that threw included, so a visitor's stacks stay balanced
    size_t visits = 0;
    size_t ends = 0;
    for (const EndVisitTracking::Event& event : v.events)
        (event.end ? ends : visits)++;
    CHECK(visits == ends);
    CHECK(v.events.back().node == block);
}

TEST_SUITE_END();
