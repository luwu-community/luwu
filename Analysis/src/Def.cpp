// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/Def.h"

#include "Luau/Common.h"
#include "Luau/DenseHash.h"

#include <algorithm>

namespace Luau
{

bool containsSubscriptedDefinition(DefId def)
{
    if (auto cell = get<Cell>(def))
        return cell->subscripted;
    else if (auto phi = get<Phi>(def))
        return std::any_of(phi->operands.begin(), phi->operands.end(), containsSubscriptedDefinition);
    else
        return false;
}

// Luwu: a long `match` gives a phi node one operand per arm. Upstream searches the whole list before adding each operand.
// This searches a short list the same way and switches to a hash set once the list is long.
struct OperandCollector
{
    static constexpr size_t kMaxSearchedOperands = 32;

    std::vector<DefId>* operands;
    DenseHashSet<const Def*> seen{nullptr};

    bool contains(DefId def)
    {
        if (operands->size() <= kMaxSearchedOperands)
            return std::find(operands->begin(), operands->end(), def) != operands->end();

        if (seen.empty())
        {
            for (DefId operand : *operands)
                seen.insert(operand);
        }

        return seen.contains(def);
    }

    void add(DefId def)
    {
        operands->push_back(def);
        if (!seen.empty())
            seen.insert(def);
    }

    void collect(DefId def)
    {
        if (contains(def))
            return;
        else if (get<Cell>(def))
            add(def);
        else if (auto phi = get<Phi>(def))
        {
            // A trivial phi node has no operands to populate, so we push this definition in directly.
            if (phi->operands.empty())
                return add(def);

            for (const Def* operand : phi->operands)
                collect(NotNull{operand});
        }
    }
};

void collectOperands(DefId def, std::vector<DefId>* operands)
{
    LUAU_ASSERT(operands);
    OperandCollector{operands}.collect(def);
}

void collectOperands(const std::vector<DefId>& defs, std::vector<DefId>* operands)
{
    LUAU_ASSERT(operands);
    OperandCollector collector{operands};
    for (DefId def : defs)
        collector.collect(def);
}

DefId DefArena::freshCell(Symbol sym, Location location, bool subscripted)
{
    return NotNull{allocator.allocate(Def{Cell{subscripted}, sym, location})};
}

DefId DefArena::phi(DefId a, DefId b)
{
    return phi({a, b});
}

DefId DefArena::phi(const std::vector<DefId>& defs)
{
    std::vector<DefId> operands;
    collectOperands(defs, &operands);

    // There's no need to allocate a Phi node for a singleton set.
    if (operands.size() == 1)
        return operands[0];
    else
        return NotNull{allocator.allocate(Def{Phi{std::move(operands)}})};
}

} // namespace Luau
