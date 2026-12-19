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
        FactsWalk<LocalWritesFact> walk{subtreeIndex, fact};
        walk.run(node);
        return subtreeWrites.contains(local);
    }

    const std::vector<uint32_t>* positions = writes.find(local);
    if (!positions)
        return false;

    uint32_t exit = index.nodes()[number].exit;
    auto it = std::lower_bound(positions->begin(), positions->end(), number);
    return it != positions->end() && *it < exit;
}

} // namespace Compile
} // namespace Luau
