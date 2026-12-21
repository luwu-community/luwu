// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "LocalFacts.h"

#include "Facts.h"

#include <algorithm>

namespace Luau
{
namespace Compile
{

// Records the walk number of every write to a local
struct LocalWritesFact
{
    static constexpr const char* kName = "LocalWritesFact";

    using Handles = NodeKinds<AstExprLocal>;
    using Ignores = Concat<NodeKinds<AstExprFunction, AstStatClass, AstStatTypeFunction, AstExprGlobal>, Without<OrdinaryNodeKinds, AstExprLocal>>;

    DenseHashMap<AstLocal*, std::vector<uint32_t>>& writes;
    // How many nodes the walk is inside whose kind this fact doesn't know
    size_t unknownNodes = 0;

    explicit LocalWritesFact(DenseHashMap<AstLocal*, std::vector<uint32_t>>& writes)
        : writes(writes)
    {
    }

    void enter(AstExprLocal* node, WalkContext& context)
    {
        // A const local can't be written by any syntax, so an unknown node doesn't write it either
        bool mayBeWritten = unknownNodes > 0 && !node->local->isConst;
        if (context.isWriteTarget() || mayBeWritten)
            writes[node->local].push_back(context.number());
    }

    // A node kind this fact doesn't know might write any non-const local in it
    void fallback(AstNode* node, WalkContext& context, bool entering)
    {
        if (entering)
            unknownNodes++;
        else
            unknownNodes--;
    }
};

LUWU_REGISTER_FACT(LocalWritesFact);

std::unique_ptr<ErasedFact> LocalWrites::moduleFact()
{
    return std::make_unique<ErasedFactOf<LocalWritesFact>>(writes);
}

bool LocalWrites::writesIn(const NodeIndex& index, AstNode* node, AstLocal* local) const
{
    uint32_t number = index.numberOf(node);
    if (number == kNoNode)
    {
        DenseHashMap<AstLocal*, std::vector<uint32_t>> subtreeWrites{nullptr};
        LocalWritesFact fact{subtreeWrites};
        NodeIndex subtreeIndex;
        subtreeIndex.budget = index.budget;
        FactsWalk<LocalWritesFact> walk{subtreeIndex, fact};
        walk.run(node);
        return subtreeWrites.contains(local);
    }

    return writesBetween(number, index.nodes()[number].exit, local);
}

bool LocalWrites::writesBetween(uint32_t begin, uint32_t end, AstLocal* local) const
{
    const std::vector<uint32_t>* positions = writes.find(local);
    if (!positions)
        return false;

    auto it = std::lower_bound(positions->begin(), positions->end(), begin);
    return it != positions->end() && *it < end;
}

bool LocalWrites::writesInTail(const NodeIndex& index, const AstArray<AstStat*>& body, size_t start, AstLocal* local) const
{
    if (start >= body.size)
        return false;

    // When the walk reached the block that holds `body`, it numbered every statement in it. The statements from `start`
    // on are then one range of numbers.
    uint32_t first = index.numberOf(body.data[start]);
    uint32_t parent = first == kNoNode ? kNoNode : index.nodes()[first].parent;
    AstStatBlock* block = parent == kNoNode ? nullptr : index.nodes()[parent].node->as<AstStatBlock>();
    if (block && block->body.data == body.data && block->body.size == body.size)
        return writesBetween(first, index.nodes()[parent].exit, local);

    for (size_t i = start; i < body.size; ++i)
    {
        if (writesIn(index, body.data[i], local))
            return true;
    }

    return false;
}

// Records the walk number of every member write target
struct MemberWritesFact
{
    static constexpr const char* kName = "MemberWritesFact";

    using Handles = NodeKinds<AstExprIndexName, AstExprIndexExpr>;
    using Ignores = Concat<NodeKinds<AstExprFunction, AstStatClass, AstStatTypeFunction, AstExprGlobal>, Without<OrdinaryNodeKinds, AstExprIndexName, AstExprIndexExpr>>;

    std::vector<MemberWrites::Write>& writes;

    explicit MemberWritesFact(std::vector<MemberWrites::Write>& writes)
        : writes(writes)
    {
    }

    void enter(AstExprIndexName* node, WalkContext& context)
    {
        if (context.isWriteTarget())
            writes.push_back({context.number(), node});
    }

    void enter(AstExprIndexExpr* node, WalkContext& context)
    {
        if (context.isWriteTarget())
            writes.push_back({context.number(), node});
    }

    // Only index expressions write members, and every index expression is classified
    void fallback(AstNode* node, WalkContext& context, bool entering) {}
};

LUWU_REGISTER_FACT(MemberWritesFact);

std::unique_ptr<ErasedFact> MemberWrites::moduleFact()
{
    return std::make_unique<ErasedFactOf<MemberWritesFact>>(writes);
}

std::vector<AstExpr*> MemberWrites::writesIn(const NodeIndex& index, AstNode* node) const
{
    std::vector<AstExpr*> targets;

    uint32_t number = index.numberOf(node);
    if (number == kNoNode)
    {
        std::vector<Write> subtreeWrites;
        MemberWritesFact fact{subtreeWrites};
        NodeIndex subtreeIndex;
        subtreeIndex.budget = index.budget;
        FactsWalk<MemberWritesFact> walk{subtreeIndex, fact};
        walk.run(node);

        for (const Write& write : subtreeWrites)
            targets.push_back(write.target);
        return targets;
    }

    uint32_t exit = index.nodes()[number].exit;
    auto first = std::lower_bound(
        writes.begin(),
        writes.end(),
        number,
        [](const Write& write, uint32_t value)
        {
            return write.number < value;
        }
    );

    for (auto it = first; it != writes.end() && it->number < exit; ++it)
        targets.push_back(it->target);
    return targets;
}

} // namespace Compile
} // namespace Luau
