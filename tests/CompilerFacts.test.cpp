// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Fixture.h"
#include "ScopedFlags.h"

#include "../Compiler/src/Facts.h"

#include "doctest.h"

#include <set>

LUAU_FASTFLAG(DebugLuwuMatchExpressions)

LUAU_FASTFLAG(DebugLuwuOkOperators)

using namespace Luau;
using namespace Luau::Compile;

namespace
{

// Sees every node, types included, and records the order it saw them in
struct EveryNodeFact
{
    static constexpr const char* kName = "EveryNodeFact";
    static constexpr bool kSeesTypes = true;

    using Handles = NodeKinds<>;
    using Ignores = AllNodeKinds;

    void fallback(AstNode*, WalkContext&, bool) {}
};

// Records what the walk's context says about each local and the order of enter and exit calls
struct LocalContextFact
{
    static constexpr const char* kName = "LocalContextFact";

    using Handles = NodeKinds<AstExprLocal, AstExprFunction>;
    using Ignores = NodeKinds<>;

    struct Seen
    {
        AstExprLocal* local;
        bool writeTarget;
        AstExprFunction* function;
        AstNode* parent;
    };

    std::vector<Seen> locals;
    std::vector<std::pair<AstExprFunction*, bool>> functionEvents;
    size_t fallbacks = 0;

    void enter(AstExprLocal* node, WalkContext& context)
    {
        locals.push_back({node, context.isWriteTarget(), context.function(), context.parent()});
    }

    void enter(AstExprFunction* node, WalkContext& context)
    {
        functionEvents.push_back({node, true});
    }

    void exit(AstExprFunction* node, WalkContext& context)
    {
        functionEvents.push_back({node, false});
    }

    void fallback(AstNode*, WalkContext&, bool entering)
    {
        if (entering)
            fallbacks++;
    }
};

// Visits every node, types included, the way a plain AstVisitor would if it asked for types
struct EveryNodeVisitor : AstVisitor
{
    std::vector<AstNode*> nodes;

    bool visit(AstNode* node) override
    {
        nodes.push_back(node);
        return true;
    }

    bool visit(AstType* node) override
    {
        return visit(static_cast<AstNode*>(node));
    }

    bool visit(AstTypePack* node) override
    {
        return visit(static_cast<AstNode*>(node));
    }
};

const char* const kFactsSource = R"(
    local x, y = 1, 2
    local function f(a: number, ...: string): (number, ...string)
        x = a
        y += 1
        local t: { [number]: typeof(x) } = { a, [a] = a + 1, g(...) }
        if a > 1 then
            return a, ...
        end
        for i = 1, 10 do
            t[i] = `{i}`
        end
        return f(a - 1, ...)
    end
    function x.field() return function() return y end end
    type T<U = number> = { x: U } | (string) -> ()
)";

} // namespace

TEST_SUITE_BEGIN("CompilerFacts");

TEST_CASE("AllNodeKindsListsEveryNodeClass")
{
    std::set<int> indices;
#define LUWU_NODE_KIND_INDEX(Class) indices.insert(Class::ClassIndex());
    LUWU_AST_NODE_KINDS(LUWU_NODE_KIND_INDEX)
#undef LUWU_NODE_KIND_INDEX

    // Every node class gets a class index when its constructor is compiled, so the count of indices is the count of
    // classes. A class missing from LUWU_AST_NODE_KINDS makes the list shorter.
    CHECK(indices.size() == size_t(gAstRttiIndex));
    CHECK(*indices.begin() == 1);
    CHECK(*indices.rbegin() == gAstRttiIndex);
}

TEST_CASE("EveryFactClassifiesEveryNodeKind")
{
    REQUIRE(!registeredFacts().empty());

    for (const RegisteredFact& fact : registeredFacts())
    {
        std::vector<const char*> missing;
        bool every = fact.classifiesEveryNodeKind(&missing);

        std::string names;
        for (const char* name : missing)
            names += std::string(names.empty() ? "" : ", ") + name;

        INFO(std::string(fact.name) << " neither handles nor ignores: " << names);
        CHECK(every);
    }
}

TEST_CASE_FIXTURE(Fixture, "FactsWalkReachesEveryNode")
{
    AstStatBlock* block = parse(kFactsSource);

    EveryNodeVisitor visitor;
    block->visit(&visitor);

    NodeIndex index;
    EveryNodeFact fact;
    FactsWalk<EveryNodeFact> walk{index, fact};
    walk.run(block);

    // The same nodes in the same order: the walk's pre-order is AstVisitor's
    REQUIRE(index.nodes().size() == visitor.nodes.size());
    for (size_t i = 0; i < visitor.nodes.size(); ++i)
        CHECK(index.nodes()[i].node == visitor.nodes[i]);
}

TEST_CASE_FIXTURE(Fixture, "FactsWalkNumbersSubtreesAsRanges")
{
    AstStatBlock* block = parse(kFactsSource);

    NodeIndex index;
    EveryNodeFact fact;
    FactsWalk<EveryNodeFact> walk{index, fact};
    walk.run(block);

    const std::vector<WalkedNode>& nodes = index.nodes();
    REQUIRE(!nodes.empty());
    CHECK(nodes[0].node == block);
    CHECK(nodes[0].parent == kNoNode);
    CHECK(nodes[0].exit == nodes.size());

    std::set<AstNode*> distinct;
    for (uint32_t i = 0; i < nodes.size(); ++i)
    {
        distinct.insert(nodes[i].node);
        CHECK(index.numberOf(nodes[i].node) == i);
        CHECK(nodes[i].exit > i);
        CHECK(nodes[i].exit <= nodes.size());

        if (i == 0)
            continue;

        // A child's range sits inside its parent's
        uint32_t parent = nodes[i].parent;
        REQUIRE(parent < i);
        CHECK(nodes[i].exit <= nodes[parent].exit);
        CHECK(index.contains(nodes[parent].node, nodes[i].node));
    }
    CHECK(distinct.size() == nodes.size());
}

TEST_CASE_FIXTURE(Fixture, "NodeIndexFindsKindsInRanges")
{
    AstStatBlock* block = parse("local a = 1 local f = function() return a + 1 end local b = 2");

    NodeIndex index;
    EveryNodeFact fact;
    FactsWalk<EveryNodeFact> walk{index, fact};
    walk.run(block);

    REQUIRE(block->body.size == 3);
    AstStatLocal* first = block->body.data[0]->as<AstStatLocal>();
    AstStatLocal* second = block->body.data[1]->as<AstStatLocal>();
    REQUIRE(first);
    REQUIRE(second);

    uint32_t firstNumber = index.numberOf(first);
    uint32_t secondNumber = index.numberOf(second);
    REQUIRE(firstNumber != kNoNode);
    REQUIRE(secondNumber != kNoNode);

    CHECK(!index.any<AstExprFunction>(firstNumber, index.nodes()[firstNumber].exit));
    CHECK(index.any<AstExprFunction>(secondNumber, index.nodes()[secondNumber].exit));
    CHECK(index.any<AstExprBinary>(secondNumber, index.nodes()[secondNumber].exit));
    CHECK(!index.any<AstExprBinary>(0, secondNumber));
    CHECK(!index.contains(first, second));
}

TEST_CASE_FIXTURE(Fixture, "NodeIndexFindsNodesOfAKindInASubtree")
{
    AstStatBlock* block = parse("local a = 1 local b: typeof(a) = a + a print(b)");

    NodeIndex index;
    EveryNodeFact fact;
    FactsWalk<EveryNodeFact> walk{index, fact};
    walk.run(block);

    REQUIRE(block->body.size == 3);
    AstStatLocal* second = block->body.data[1]->as<AstStatLocal>();
    REQUIRE(second);

    // `a + a` reads `a` twice; the `a` in `typeof(a)` never runs
    std::vector<AstExprLocal*> reads;
    index.forEachIn<AstExprLocal>(
        second,
        [&](AstExprLocal* local)
        {
            reads.push_back(local);
        }
    );
    CHECK(reads.size() == 2);

    // A node the index doesn't have is walked on its own
    Allocator allocator;
    AstExprLocal* outside = allocator.alloc<AstExprLocal>(Location(), reads[0]->local, false);
    AstExprGroup* group = allocator.alloc<AstExprGroup>(Location(), outside);
    std::vector<AstExprLocal*> outsideReads;
    index.forEachIn<AstExprLocal>(
        group,
        [&](AstExprLocal* local)
        {
            outsideReads.push_back(local);
        }
    );
    REQUIRE(outsideReads.size() == 1);
    CHECK(outsideReads[0] == outside);
}

TEST_CASE_FIXTURE(Fixture, "WalkContextKnowsWritesFunctionsAndParents")
{
    AstStatBlock* block = parse(R"(
        local x, t = 1, {}
        x = x + 1
        t[x] = x
        local function f(a)
            x += a
            return function() return a end
        end
    )");

    NodeIndex index;
    LocalContextFact fact;
    FactsWalk<LocalContextFact> walk{index, fact};
    walk.run(block);

    std::vector<std::string> seen;
    for (const LocalContextFact::Seen& local : fact.locals)
    {
        std::string text = local.local->local->name.value;
        text += local.writeTarget ? " write" : " read";
        text += local.function ? " in function" : " at top";
        seen.push_back(text);
        CHECK(local.parent != nullptr);
    }

    // `x = x + 1` writes x and reads it, `t[x] = x` only reads (the target is the index expression), and `x += a`
    // writes x from inside `f`
    std::vector<std::string> expected = {
        "x write at top",
        "x read at top",
        "t read at top",
        "x read at top",
        "x read at top",
        "x write in function",
        "a read in function",
        "a read in function",
    };
    CHECK(seen == expected);

    // Functions are entered and left like brackets, and a function isn't its own enclosing function
    REQUIRE(fact.functionEvents.size() == 4);
    CHECK(fact.functionEvents[0].second);
    CHECK(fact.functionEvents[1].second);
    CHECK(!fact.functionEvents[2].second);
    CHECK(!fact.functionEvents[3].second);
    CHECK(fact.functionEvents[1].first == fact.functionEvents[2].first);
    CHECK(fact.locals.back().function == fact.functionEvents[1].first);
}

TEST_CASE_FIXTURE(Fixture, "FactsWithoutTypesSkipCodeInTypes")
{
    AstStatBlock* block = parse("local x = 1 local y: typeof(x) = x");

    NodeIndex index;
    LocalContextFact fact;
    FactsWalk<LocalContextFact> walk{index, fact};
    walk.run(block);

    // The `x` in `typeof(x)` never runs, so a fact that doesn't see types doesn't see it
    REQUIRE(fact.locals.size() == 1);
    CHECK(!fact.locals[0].writeTarget);
}

TEST_CASE_FIXTURE(Fixture, "UnclassifiedNodesGoToTheFallback")
{
    AstStatBlock* block = parse("local x = 1 print(x)");

    clearFactsFallbacks();

    NodeIndex index;
    LocalContextFact fact;
    FactsWalk<LocalContextFact> walk{index, fact};
    walk.run(block);

    // LocalContextFact classifies only locals and functions, so everything else falls back and is logged
    CHECK(fact.fallbacks > 0);

    bool loggedCall = false;
    for (const FactsFallback& fallback : getFactsFallbacks())
    {
        CHECK(std::string(fallback.fact) == "LocalContextFact");
        loggedCall |= fallback.classIndex == AstExprCall::ClassIndex();
    }
    CHECK(loggedCall);

    clearFactsFallbacks();
}

TEST_CASE("FactsWalkHandlesDeepTrees")
{
    // A tree deeper than any recursive walk could manage: the walk keeps its own stack
    Allocator allocator;
    constexpr size_t kDepth = 200000;

    AstExpr* expr = allocator.alloc<AstExprConstantNumber>(Location(), 1.0);
    for (size_t i = 0; i < kDepth; ++i)
        expr = allocator.alloc<AstExprGroup>(Location(), expr);

    NodeIndex index;
    EveryNodeFact fact;
    FactsWalk<EveryNodeFact> walk{index, fact};
    walk.run(expr);

    CHECK(index.nodes().size() == kDepth + 1);
    CHECK(index.nodes().back().node->is<AstExprConstantNumber>());
}

// Records a replay's calls, skipping blocks and stopping at functions
struct RecordingReplay
{
    std::vector<std::pair<AstNode*, bool>> events;

    ReplayStep enter(const NodeIndex& index, uint32_t number, AstNode* parent)
    {
        AstNode* node = index.nodeAt(number);
        if (parent)
            CHECK(index.numberOf(parent) == index.nodes()[number].parent);

        if (node->is<AstStatBlock>() && parent)
            return ReplayStep::Skip;

        events.push_back({node, true});
        return node->is<AstExprFunction>() ? ReplayStep::Leaf : ReplayStep::Descend;
    }

    void exit(const NodeIndex& index, uint32_t number, AstNode* parent)
    {
        events.push_back({index.nodeAt(number), false});
    }
};

TEST_CASE_FIXTURE(Fixture, "NodeIndexReplaysWithoutWhatEnterSkips")
{
    AstStatBlock* block = parse("local a = 1 do local b = a end local f = function() return a end");

    NodeIndex index;
    EveryNodeFact fact;
    FactsWalk<EveryNodeFact> walk{index, fact};
    walk.run(block);

    RecordingReplay replay;
    index.replay(block, replay);

    // A skipped node gets no calls, and a leaf's exit comes right after its enter
    for (const auto& [node, entering] : replay.events)
        CHECK(!(node->is<AstStatBlock>() && node != block));

    bool functionLeft = false;
    for (size_t i = 0; i + 1 < replay.events.size(); ++i)
    {
        if (replay.events[i].first->is<AstExprFunction>() && replay.events[i].second)
        {
            CHECK(replay.events[i + 1].first == replay.events[i].first);
            CHECK(!replay.events[i + 1].second);
            functionLeft = true;
        }
    }
    CHECK(functionLeft);

    // Every enter is matched by an exit, innermost first
    std::vector<AstNode*> open;
    for (const auto& [node, entering] : replay.events)
    {
        if (entering)
        {
            open.push_back(node);
            continue;
        }

        REQUIRE(!open.empty());
        CHECK(open.back() == node);
        open.pop_back();
    }
    CHECK(open.empty());
    CHECK(replay.events.back().first == block);
}

TEST_CASE_FIXTURE(Fixture, "ChildCursorFindsChildrenInAnyOrder")
{
    AstStatBlock* block = parse("local t, k = {}, 1 local v = t[k]");

    NodeIndex index;
    EveryNodeFact fact;
    FactsWalk<EveryNodeFact> walk{index, fact};
    walk.run(block);

    AstStatLocal* local = block->body.data[1]->as<AstStatLocal>();
    REQUIRE(local);
    AstExprIndexExpr* indexExpr = local->values.data[0]->as<AstExprIndexExpr>();
    REQUIRE(indexExpr);

    uint32_t number = index.numberOf(indexExpr);

    ChildCursor inOrder{index, number};
    CHECK(inOrder.take(indexExpr->expr) == index.numberOf(indexExpr->expr));
    CHECK(inOrder.take(indexExpr->index) == index.numberOf(indexExpr->index));

    ChildCursor reversed{index, number};
    CHECK(reversed.take(indexExpr->index) == index.numberOf(indexExpr->index));
    CHECK(reversed.take(indexExpr->expr) == index.numberOf(indexExpr->expr));
}

TEST_CASE_FIXTURE(Fixture, "StampingIndexNumbersNodesItWalked")
{
    AstStatBlock* block = parse("local a = 1 a = a + 1");

    NodeIndex index{/* stampsNodes= */ true};
    EveryNodeFact fact;
    FactsWalk<EveryNodeFact> walk{index, fact};
    walk.run(block);

    for (uint32_t i = 0; i < index.nodes().size(); ++i)
        CHECK(index.numberOf(index.nodes()[i].node) == i);

    // A node the walk didn't reach has no number, even one with another walk's stamp
    Allocator allocator;
    AstExprConstantNil* outside = allocator.alloc<AstExprConstantNil>(Location());
    CHECK(index.numberOf(outside) == kNoNode);

    outside->walkNumber = 1;
    CHECK(index.numberOf(outside) == kNoNode);
}

TEST_CASE_FIXTURE(Fixture, "ForEachNodeInKnowsWriteTargetsAndSkipsChildren")
{
    AstStatBlock* block = parse("local t = {} t.x = function() return t.y end");

    NodeIndex index;
    EveryNodeFact fact;
    FactsWalk<EveryNodeFact> walk{index, fact};
    walk.run(block);

    std::vector<AstExprIndexName*> targets;
    std::vector<AstExprIndexName*> reads;
    index.forEachNodeIn(
        block,
        [&](AstNode* node, bool isWriteTarget)
        {
            if (AstExprIndexName* indexName = node->as<AstExprIndexName>())
                (isWriteTarget ? targets : reads).push_back(indexName);

            // `t.y` is inside the function, so skipping the function's children leaves it out
            return !node->is<AstExprFunction>();
        }
    );

    REQUIRE(targets.size() == 1);
    CHECK(targets[0]->index == "x");
    CHECK(reads.empty());
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the clauses a pattern makes (`case u then` binds the
// subject) are compiled like any other code, so the walk reaches them, as a visitor that opts in to them does
TEST_CASE_FIXTURE(Fixture, "FactsWalkReachesPatternClauses")
{
    ScopedFastFlag matchExpressions{FFlag::DebugLuwuMatchExpressions, true};

    AstStatBlock* block = parse(R"(
        local v = {}
        local r = match v
            case u then u
            else nil
    )");

    struct PatternClauseVisitor : EveryNodeVisitor
    {
        bool visitsPatternClauses() const override
        {
            return true;
        }
    };

    struct SourceVisitor : EveryNodeVisitor
    {
        bool visitsPatternClauses() const override
        {
            return false;
        }
    };

    PatternClauseVisitor withClauses;
    block->visit(&withClauses);
    SourceVisitor withoutClauses;
    block->visit(&withoutClauses);
    REQUIRE(withClauses.nodes.size() > withoutClauses.nodes.size());

    NodeIndex index;
    EveryNodeFact fact;
    FactsWalk<EveryNodeFact> walk{index, fact};
    walk.run(block);

    REQUIRE(index.nodes().size() == withClauses.nodes.size());
    for (size_t i = 0; i < withClauses.nodes.size(); ++i)
        CHECK(index.nodes()[i].node == withClauses.nodes[i]);
}

// Luwu ok operators: `x ?= v` writes x, so every fact that asks for writes (isWriteTarget) sees it
TEST_CASE_FIXTURE(Fixture, "OkAssignWritesItsTarget")
{
    ScopedFastFlag okOperators{FFlag::DebugLuwuOkOperators, true};

    AstStatBlock* block = parse(R"(
        local x = nil
        x ?= 1
    )");

    AstStatOkAssign* okAssign = block->body.data[1]->as<AstStatOkAssign>();
    REQUIRE(okAssign);
    CHECK(isWriteTarget(okAssign, okAssign->var));
    CHECK(!isWriteTarget(okAssign, okAssign->value));
}

TEST_SUITE_END();
