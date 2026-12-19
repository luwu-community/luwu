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

private:
    DenseHashMap<AstLocal*, std::vector<uint32_t>> writes{nullptr};
};

} // namespace Compile
} // namespace Luau
