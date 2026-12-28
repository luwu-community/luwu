// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Facts.h"

#include "Luau/Compiler.h"

#include <algorithm>
#include <mutex>

namespace Luau
{
namespace Compile
{

void raiseCompileBudgetStop(const Location& location)
{
    CompileError::raise(location, "Compiling was stopped by the embedder");
}

namespace
{

std::vector<const char*> buildNodeKindNames()
{
    std::vector<const char*> names(size_t(gAstRttiIndex) + 1, "unknown node");
#define LUWU_NODE_KIND_NAME(Class) names[Class::ClassIndex()] = #Class;
    LUWU_AST_NODE_KINDS(LUWU_NODE_KIND_NAME)
#undef LUWU_NODE_KIND_NAME
    return names;
}

// Compiles can run on several threads at once, so the log is shared under a lock. Only nodes no fact classifies reach
// it, which the tests keep at zero.
std::mutex fallbackLock;
std::vector<FactsFallback> fallbacks;

} // namespace

namespace factsdetail
{

template<typename... T>
static void markTypeKinds(std::vector<bool>& kinds, NodeKinds<T...>)
{
    ((kinds[T::ClassIndex()] = true), ...);
}

const std::vector<bool>& typeNodeKinds()
{
    static const std::vector<bool> kinds = []
    {
        std::vector<bool> result(size_t(gAstRttiIndex) + 1, false);
        markTypeKinds(result, TypeNodeKinds{});
        return result;
    }();
    return kinds;
}

} // namespace factsdetail

const std::vector<bool>& expressionNodeKinds()
{
    static const std::vector<bool> kinds = []
    {
        std::vector<bool> result(size_t(gAstRttiIndex) + 1, false);
#define LUWU_MARK_EXPRESSION_KIND(Class) result[Class::ClassIndex()] = std::is_base_of_v<AstExpr, Class>;
        LUWU_AST_NODE_KINDS(LUWU_MARK_EXPRESSION_KIND)
#undef LUWU_MARK_EXPRESSION_KIND
        return result;
    }();
    return kinds;
}

const char* nodeKindName(int classIndex)
{
    static const std::vector<const char*> names = buildNodeKindNames();
    if (classIndex <= 0 || size_t(classIndex) >= names.size())
        return "unknown node";
    return names[classIndex];
}

// Groups `count` items by `groupOf(i)`, which is less than `groupCount`, and calls `place(i, position)` with each item's
// position in the grouped order. Items of one group stay in order. Returns where each group starts, with the end of the
// last group after them.
template<typename GroupOf, typename Place>
static std::vector<uint32_t> groupItems(size_t count, size_t groupCount, GroupOf&& groupOf, Place&& place)
{
    std::vector<uint32_t> starts(groupCount + 1, 0);
    for (size_t i = 0; i < count; ++i)
        starts[groupOf(i) + 1]++;
    for (size_t group = 0; group < groupCount; ++group)
        starts[group + 1] += starts[group];

    std::vector<uint32_t> next = starts;
    for (size_t i = 0; i < count; ++i)
        place(i, next[groupOf(i)]++);

    return starts;
}

void DispatchTable::finish()
{
    handlers.resize(added.size());
    starts = groupItems(
        added.size(),
        (size_t(gAstRttiIndex) + 1) * 2,
        [&](size_t i)
        {
            return added[i].event;
        },
        [&](size_t i, uint32_t position)
        {
            handlers[position] = added[i].handler;
        }
    );
}

void NodeIndex::buildLookups() const
{
    if (lookupsBuilt)
        return;

    byKind.resize(walked.size());
    kindStarts = groupItems(
        walked.size(),
        size_t(gAstRttiIndex) + 1,
        [&](size_t number)
        {
            return size_t(walked[number].node->classIndex);
        },
        [&](size_t number, uint32_t position)
        {
            byKind[position] = uint32_t(number);
        }
    );

    if (!readsStamps)
    {
        // Sized once: the map holds every node, and growing it rehashes each one several times
        size_t buckets = 16;
        while (buckets * 3 / 4 <= walked.size())
            buckets *= 2;
        numbers = DenseHashMap<AstNode*, uint32_t>(nullptr, buckets);

        for (uint32_t number = 0; number < walked.size(); ++number)
        {
            AstNode* node = walked[number].node;

            // A node reached twice would be numbered twice, and every range question about it would be wrong
            LUAU_ASSERT(!numbers.contains(node));
            numbers[node] = number;
        }
    }

    lookupsBuilt = true;
}

uint32_t NodeIndex::hashedNumberOf(AstNode* node) const
{
    buildLookups();
    const uint32_t* number = numbers.find(node);
    return number ? *number : kNoNode;
}

bool NodeIndex::any(int classIndex, uint32_t begin, uint32_t end) const
{
    KindNumbers numbersOfKind = numbersOf(classIndex);
    const uint32_t* it = std::lower_bound(numbersOfKind.begin, numbersOfKind.end, begin);
    return it != numbersOfKind.end && *it < end;
}

NodeIndex::KindNumbers NodeIndex::numbersOf(int classIndex) const
{
    buildLookups();
    if (classIndex <= 0 || classIndex > gAstRttiIndex)
        return {nullptr, nullptr};

    return {byKind.data() + kindStarts[classIndex], byKind.data() + kindStarts[classIndex + 1]};
}

bool NodeIndex::contains(AstNode* outer, AstNode* inner) const
{
    uint32_t outerNumber = numberOf(outer);
    uint32_t innerNumber = numberOf(inner);
    if (outerNumber == kNoNode || innerNumber == kNoNode)
        return false;

    return outerNumber <= innerNumber && innerNumber < walked[outerNumber].exit;
}

uint32_t NodeIndex::add(AstNode* node, uint32_t parent, bool inType)
{
    uint32_t number = uint32_t(walked.size());
    LUAU_ASSERT(!lookupsBuilt);

    if (stampsNodes)
    {
        // A node reached twice would be numbered twice, and every range question about it would be wrong
        LUAU_ASSERT(!(node->walkNumber < walked.size() && walked[node->walkNumber].node == node));
        node->walkNumber = number < AstNode::kNoWalkNumber ? number : AstNode::kNoWalkNumber;
    }

    walked.push_back({node, kNoNode, parent, inType});
    walkedCount = number + 1;
    readsStamps = stampsNodes && walkedCount < AstNode::kNoWalkNumber;
    return number;
}

namespace
{

// Numbers a subtree without recording anything else
struct NumberingOnly
{
    static constexpr const char* kName = "NumberingOnly";

    using Handles = NodeKinds<>;
    using Ignores = AllNodeKinds;

    void fallback(AstNode*, WalkContext&, bool) {}
};

} // namespace

void NodeIndex::numberSubtree(AstNode* root)
{
    LUAU_ASSERT(walked.empty());
    NumberingOnly numbering;
    FactsWalk<NumberingOnly> walk{*this, numbering};
    walk.run(root);
}

std::vector<AstNode*> NodeIndex::unnumberedNodesOfKindIn(AstNode* node, int classIndex)
{
    NodeIndex subtree;
    subtree.numberSubtree(node);

    std::vector<AstNode*> result;
    for (const WalkedNode& walked : subtree.walked)
    {
        if (walked.node->classIndex == classIndex && !walked.inType)
            result.push_back(walked.node);
    }
    return result;
}

void NodeIndex::close(uint32_t number)
{
    LUAU_ASSERT(number < walked.size());
    walked[number].exit = uint32_t(walked.size());
}

void NodeIndex::clear()
{
    walked.clear();
    walkedCount = 0;
    readsStamps = stampsNodes;
    numbers.clear();
    byKind.clear();
    kindStarts.clear();
    lookupsBuilt = false;
}

bool isWriteTarget(AstNode* parent, AstNode* node)
{
    if (!parent)
        return false;

    if (AstStatAssign* assign = parent->as<AstStatAssign>())
        return std::find(assign->vars.begin(), assign->vars.end(), node) != assign->vars.end();
    if (AstStatCompoundAssign* compound = parent->as<AstStatCompoundAssign>())
        return compound->var == node;
    // Luwu ok operators: `x ?= v` writes `x` when `x` isn't ok
    if (AstStatOkAssign* okAssign = parent->as<AstStatOkAssign>())
        return okAssign->var == node;
    if (AstStatFunction* function = parent->as<AstStatFunction>())
        return function->name == node;

    return false;
}

bool WalkContext::isWriteTarget() const
{
    return Compile::isWriteTarget(currentParent, current);
}

static std::vector<RegisteredFact>& factRegistry()
{
    static std::vector<RegisteredFact> facts;
    return facts;
}

const std::vector<RegisteredFact>& registeredFacts()
{
    return factRegistry();
}

bool registerFact(const RegisteredFact& fact)
{
    factRegistry().push_back(fact);
    return true;
}

std::vector<FactsFallback> getFactsFallbacks()
{
    std::lock_guard<std::mutex> lock(fallbackLock);
    return fallbacks;
}

void clearFactsFallbacks()
{
    std::lock_guard<std::mutex> lock(fallbackLock);
    fallbacks.clear();
}

void recordFactsFallback(const char* fact, AstNode* node)
{
    std::lock_guard<std::mutex> lock(fallbackLock);
    for (FactsFallback& fallback : fallbacks)
    {
        if (fallback.fact == fact && fallback.classIndex == node->classIndex)
        {
            fallback.count++;
            return;
        }
    }

    fallbacks.push_back({fact, node->classIndex, node->location, 1});
}

} // namespace Compile
} // namespace Luau
