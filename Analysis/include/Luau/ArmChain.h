// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Ast.h"
#include "Luau/DenseHash.h"
#include "Luau/Location.h"

#include <optional>
#include <vector>

namespace Luau
{

struct Module;

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): one arm of a `match`, or one branch of an `if`/`elseif`
struct ChainArm
{
    // Null for an `else` written after an arm that takes every value
    AstExpr* condition = nullptr;
    AstArray<AstIfClause> clauses{nullptr, 0};
    // A `case` arm: its pattern tests the value of the `match`
    bool isCase = false;
    AstExpr* casePattern = nullptr;
    Location keyword;
    // The first statement or the value the arm runs, or null when it's empty
    AstNode* body = nullptr;
    // From the keyword to the end of the arm's code
    Location location;
    // Luwu try expressions: a `catch` arm, whose pattern tests the error, and an arm that takes interrupts because it names
    // the error's class
    bool isCatch = false;
    bool takesInterrupts = false;
};

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a `match`, or an `if` with its `elseif`s
struct ArmChain
{
    // `if` or `match`
    const char* keyword = "";
    Location keywordLocation;
    AstArray<AstAttr*> attributes{nullptr, 0};
    // The chain when it's an expression, and null for a statement
    AstExpr* expr = nullptr;
    // A `match`'s value and the local its arms read it from. Null for an `if`.
    AstExpr* matched = nullptr;
    AstLocal* matchedLocal = nullptr;
    // The arms that test something. The list stops at the `else` or at the arm that takes every value.
    std::vector<ChainArm> arms;
    // The arm that takes every value without an `else` (`case other then`), followed by the arms written after it
    std::optional<Location> catchAll;
    std::vector<ChainArm> afterCatchAll;
    // Where a new arm goes: at the `else` or the `end`
    std::optional<Position> newArmAt;
};

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): calls `visitChain` with every `match` and every `if`
class ArmChainVisitor : public AstVisitor
{
protected:
    virtual void visitChain(const ArmChain& chain) = 0;

    bool visit(AstExprMatch* node) override;
    bool visit(AstStatMatch* node) override;
    bool visit(AstExprIfElse* node) override;
    bool visit(AstStatIf* node) override;

private:
    // The `elseif`s of chains already visited
    DenseHashSet<AstNode*> continued{nullptr};
};

// Whether `expr` is a variable or a property or element of one. Those read the same value in every arm.
bool isStablePath(AstExpr* expr);

// Whether `expr` reads `subject` or the local that a `match` holds the value of `subject` in
bool readsSubject(AstExpr* expr, AstExpr* subject, AstLocal* matchedLocal);

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): an arm that never runs because earlier arms take every
// value it tests for
struct UnreachableArm
{
    const ChainArm* arm;
    // The keywords of the arms that take its values, in source order
    std::vector<Location> takenBy;
    // The arm follows `case other then`. That arm takes every value there is.
    bool afterCatchAll = false;
};

// The arms of `chain` that never run. It compares the patterns themselves and reads `module` (which may be null) for the
// types of the classes and traits they name.
std::vector<UnreachableArm> findUnreachableArms(const ArmChain& chain, const Module* module);

// Drops the type errors in arms that never run. They only say that no value is left for the arm, and the UnreachableArm
// lint reports that.
void dropErrorsInUnreachableArms(AstStat* root, Module& module);

} // namespace Luau
