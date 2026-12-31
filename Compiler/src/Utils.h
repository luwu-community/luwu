// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Ast.h"
#include "Luau/DenseHash.h"

#include "ConstantFolding.h"

namespace Luau
{
namespace Compile
{

// Luwu unified AST walk: a NodeMap finds a node's constant by the node's number, where upstream hashes its address
inline bool isConstantTrue(const NodeMap<AstExpr, Constant>& constants, AstExpr* node)
{
    const Constant* cv = constants.find(node);

    return cv && cv->type != Constant::Type_Unknown && cv->isTruthful();
}

inline bool isConstantFalse(const NodeMap<AstExpr, Constant>& constants, AstExpr* node)
{
    const Constant* cv = constants.find(node);

    return cv && cv->type != Constant::Type_Unknown && !cv->isTruthful();
}

// true iff all execution paths through node subtree result in return/break/continue
// note: because this function doesn't visit loop nodes, it (correctly) only detects break/continue that refer to the outer control flow
inline bool alwaysTerminates(const NodeMap<AstExpr, Constant>& constants, AstStat* node)
{
    if (AstStatBlock* stat = node->as<AstStatBlock>())
    {
        for (size_t i = 0; i < stat->body.size; ++i)
        {
            if (alwaysTerminates(constants, stat->body.data[i]))
                return true;
        }

        return false;
    }

    if (node->is<AstStatReturn>())
        return true;

    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): `give` leaves its block like `return`
    if (node->is<AstStatBreak>() || node->is<AstStatContinue>() || node->is<AstStatGive>())
        return true;

    if (AstStatIf* stat = node->as<AstStatIf>())
    {
        // Luwu If Local (rfcs/control-flow/if-local.md): a constant first clause doesn't decide a `when` chain
        if (stat->clauses.size != 0)
            return stat->elsebody && alwaysTerminates(constants, stat->thenbody) && alwaysTerminates(constants, stat->elsebody);

        if (isConstantTrue(constants, stat->condition))
            return alwaysTerminates(constants, stat->thenbody);

        if (isConstantFalse(constants, stat->condition) && stat->elsebody)
            return alwaysTerminates(constants, stat->elsebody);

        return stat->elsebody && alwaysTerminates(constants, stat->thenbody) && alwaysTerminates(constants, stat->elsebody);
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): every arm leaves, and some arm always matches
    if (AstStatMatch* stat = node->as<AstStatMatch>())
    {
        if (!matchesEveryValue(stat->subject, stat->arms))
            return false;

        for (const AstMatchArm& arm : stat->arms)
        {
            if (!alwaysTerminates(constants, arm.body))
                return false;
        }

        return true;
    }

    return false;
}

template<typename T>
T* unwrapExprOfType(AstExpr* node)
{
    if (T* expr = node->as<T>())
        return expr;
    else if (AstExprGroup* expr = node->as<AstExprGroup>())
        return unwrapExprOfType<T>(expr->expr);
    else if (AstExprTypeAssertion* expr = node->as<AstExprTypeAssertion>())
        return unwrapExprOfType<T>(expr->expr);
    else
        return nullptr;
}

} // namespace Compile
} // namespace Luau
