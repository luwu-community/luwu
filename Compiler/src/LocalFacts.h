// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Ast.h"
#include "Luau/DenseHash.h"

#include <memory>
#include <stdint.h>
#include <vector>

namespace Luau
{
namespace Compile
{

class ErasedFact;
class NodeIndex;

// Where each local is written, as walk numbers in ascending order. A write is a target of `a, b = ...` or `x += v`, or
// the name of `function x() end`, in the declaring function or a nested one.
class LocalWrites
{
public:
    // The fact that records the module's writes, for a walk of the module that other facts share
    std::unique_ptr<ErasedFact> moduleFact();

    // Whether `node` or its subtree writes `local`. `index` is the module's numbering; a node it doesn't have, like one
    // the compiler synthesized, is walked on its own.
    bool writesIn(const NodeIndex& index, AstNode* node, AstLocal* local) const;

    // How many writes of `local` the module has
    size_t countOf(AstLocal* local) const
    {
        const std::vector<uint32_t>* positions = writes.find(local);
        return positions ? positions->size() : 0;
    }

    // Whether `body`, the statements of a block, writes `local` in the statement at `start` or after it
    bool writesInTail(const NodeIndex& index, const AstArray<AstStat*>& body, size_t start, AstLocal* local) const;

private:
    // Whether `local` is written by a node numbered in [begin, end)
    bool writesBetween(uint32_t begin, uint32_t end, AstLocal* local) const;

    DenseHashMap<AstLocal*, std::vector<uint32_t>> writes{nullptr};
};

// The member writes in the module, in walk order: targets like `t.x` and `t[k]` of `a, b = ...` and `x += v`, and names
// like `t.f` of `function t.f() end`
class MemberWrites
{
public:
    // The fact that records the module's member writes, for a walk of the module that other facts share
    std::unique_ptr<ErasedFact> moduleFact();

    // The member write targets in `node` or its subtree. `index` is the module's numbering; a node it doesn't have, like
    // one the compiler synthesized, is walked on its own.
    std::vector<AstExpr*> writesIn(const NodeIndex& index, AstNode* node) const;

private:
    struct Write
    {
        uint32_t number;
        AstExpr* target;
    };

    friend struct MemberWritesFact;
    std::vector<Write> writes;
};

} // namespace Compile
} // namespace Luau
