// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "CostModel.h"

#include "Luau/Bytecode.h"
#include "Luau/Common.h"
#include "Luau/DenseHash.h"

#include "ConstantFolding.h"
#include "Facts.h"
#include "Utils.h"

#include <limits.h>

LUAU_FASTFLAG(LuwuStringFormatFastcall)

namespace Luau
{
namespace Compile
{

inline uint64_t parallelAddSat(uint64_t x, uint64_t y)
{
    uint64_t r = x + y;
    uint64_t s = r & 0x8080808080808080ull; // saturation mask

    return (r ^ s) | (s - (s >> 7));
}

static uint64_t parallelMulSat(uint64_t a, int b)
{
    int bs = (b < 127) ? b : 127;

    // multiply every other value by b, yielding 14-bit products
    uint64_t l = bs * ((a >> 0) & 0x007f007f007f007full);
    uint64_t h = bs * ((a >> 8) & 0x007f007f007f007full);

    // each product is 14-bit, so adding 32768-128 sets high bit iff the sum is 128 or larger without an overflow
    uint64_t ls = l + 0x7f807f807f807f80ull;
    uint64_t hs = h + 0x7f807f807f807f80ull;

    // we now merge saturation bits as well as low 7-bits of each product into one
    uint64_t s = (hs & 0x8000800080008000ull) | ((ls & 0x8000800080008000ull) >> 8);
    uint64_t r = ((h & 0x007f007f007f007full) << 8) | (l & 0x007f007f007f007full);

    // the low bits are now correct for values that didn't saturate, and we simply need to mask them if high bit is 1
    return r | (s - (s >> 7));
}

struct Cost
{
    static const uint64_t kLiteral = ~0ull;

    // cost model: 8 bytes, where first byte is the baseline cost, and the next 7 bytes are discounts for when variable #i is constant
    uint64_t model;
    // constant mask: 8-byte 0xff mask; equal to all ff's for literals, for variables only byte #i (1+) is set to align with model
    uint64_t constant;

    Cost(int cost = 0, uint64_t constant = 0)
        : model(cost < 0x7f ? cost : 0x7f)
        , constant(constant)
    {
    }

    Cost operator+(const Cost& other) const
    {
        Cost result;
        result.model = parallelAddSat(model, other.model);
        return result;
    }

    Cost& operator+=(const Cost& other)
    {
        model = parallelAddSat(model, other.model);
        constant = 0;
        return *this;
    }

    Cost operator*(int other) const
    {
        Cost result;
        result.model = parallelMulSat(model, other);
        return result;
    }

    static Cost fold(const Cost& x, const Cost& y)
    {
        uint64_t newmodel = parallelAddSat(x.model, y.model);
        uint64_t newconstant = x.constant & y.constant;

        // the extra cost for folding is 1; the discount is 1 for the variable that is shared by x&y (or whichever one is used in x/y if the other is
        // literal)
        uint64_t extra = (newconstant == kLiteral) ? 0 : (1 | (0x0101010101010101ull & newconstant));

        Cost result;
        result.model = parallelAddSat(newmodel, extra);
        result.constant = newconstant;

        return result;
    }
};

// Luwu unified AST walk: models the cost of a function body from the module's numbering. The replay goes through the
// statements: each adds to the cost of the statement list it's in, and a loop multiplies its body's list. Statements
// after one that always terminates and a branch a constant condition rules out are skipped. An expression's cost is
// modeled from the costs of its children, which the numbering lists, so nothing walks the tree.
struct CostModel
{
    const DenseHashMap<AstExprCall*, int>& builtins;
    const NodeMap<AstExpr, Constant>& constants;
    const std::vector<bool>& expressionKinds = expressionNodeKinds();

    // The constant masks of the locals whose value comes from a parameter
    DenseHashMap<AstLocal*, uint64_t> vars{nullptr};

    // The cost of each statement list being modeled, the innermost last
    std::vector<Cost> lists;

    struct OpenLoop
    {
        Cost iterCost;
        int factor;
    };

    std::vector<OpenLoop> loops;

    struct OpenBlock
    {
        // How many of the block's statements were entered
        size_t entered;
        // How many of them run: the rest come after one that always terminates
        size_t reachable;
    };

    std::vector<OpenBlock> blocks;

    CostModel(const DenseHashMap<AstExprCall*, int>& builtins, const NodeMap<AstExpr, Constant>& constants)
        : builtins(builtins)
        , constants(constants)
    {
        lists.push_back(Cost());
    }

    // The statements that model their expressions when they're entered
    static bool modelsOwnExpressions(AstNode* node)
    {
        return node->is<AstStatLocal>() || node->is<AstStatAssign>() || node->is<AstStatFor>() || node->is<AstStatForIn>() ||
               node->is<AstStatWhile>() || node->is<AstStatRepeat>();
    }

    static bool isLoopBody(AstStatBlock* block, AstNode* parent)
    {
        if (!parent)
            return false;
        if (AstStatFor* loop = parent->as<AstStatFor>())
            return loop->body == block;
        if (AstStatForIn* loop = parent->as<AstStatForIn>())
            return loop->body == block;
        if (AstStatWhile* loop = parent->as<AstStatWhile>())
            return loop->body == block;
        if (AstStatRepeat* loop = parent->as<AstStatRepeat>())
            return loop->body == block;
        return false;
    }

    // Whether `child` of `node` runs: a constant condition runs one branch and skips the condition
    bool ifChildRuns(AstStatIf* node, AstNode* child)
    {
        if (node->clauses.size != 0)
            return true;

        if (isConstantFalse(constants, node->condition))
            return child == node->elsebody;

        if (isConstantTrue(constants, node->condition))
            return child == node->thenbody;

        return true;
    }

    void assign(AstExpr* expr)
    {
        // variable assignments reset variable mask, so that further uses of this variable aren't discounted
        // this doesn't work perfectly with backwards control flow like loops, but is good enough for a single pass
        if (AstExprLocal* lv = expr->as<AstExprLocal>())
            if (uint64_t* i = vars.find(lv->local))
                *i = 0;
    }

    bool getNumber(AstExpr* node, double& result)
    {
        if (const Constant* constant = constants.find(node))
        {
            if (constant->type == Constant::Type_Number)
            {
                result = constant->valueNumber;
                return true;
            }
        }

        return false;
    }

    void enterLoop(Cost iterCost, int factor = 3)
    {
        loops.push_back({iterCost, factor});
    }

    void exitLoop(Cost body)
    {
        OpenLoop loop = loops.back();
        loops.pop_back();

        lists.back() = lists.back() + (body + loop.iterCost) * loop.factor;
    }

    ReplayStep enter(const NodeIndex& index, uint32_t number, AstNode* parent)
    {
        AstNode* node = index.nodeAt(number);

        if (parent && !expressionKinds[parent->classIndex])
        {
            if (parent->is<AstStatBlock>())
            {
                OpenBlock& block = blocks.back();
                if (block.entered++ >= block.reachable)
                    return ReplayStep::Skip;
            }
            else if (AstStatIf* ifStat = parent->as<AstStatIf>(); ifStat && !ifChildRuns(ifStat, node))
            {
                return ReplayStep::Skip;
            }
            else if (AstStatWhile* loop = parent->as<AstStatWhile>(); loop && node != loop->body)
            {
                return ReplayStep::Skip;
            }
        }

        if (expressionKinds[node->classIndex])
        {
            // an expression of a statement that models its own was modeled when the statement was entered
            if (!parent || !modelsOwnExpressions(parent))
                lists.back() += model(index, number);

            return ReplayStep::Skip;
        }

        if (AstStatBlock* block = node->as<AstStatBlock>())
        {
            size_t reachable = 0;
            while (reachable < block->body.size && !alwaysTerminates(constants, block->body.data[reachable]))
                reachable++;

            // the statement that always terminates still runs
            blocks.push_back({0, std::min(reachable + 1, block->body.size)});

            if (isLoopBody(block, parent))
                lists.push_back(Cost());
        }
        else if (AstStatIf* ifStat = node->as<AstStatIf>(); ifStat && ifStat->clauses.size != 0)
        {
            // Luwu If Local (rfcs/control-flow/if-local.md): a constant first clause doesn't decide a `when` chain. Every
            // clause is modeled and adds a test.
            lists.back() += ifStat->clauses.size + (ifStat->elsebody && !ifStat->elsebody->is<AstStatIf>());
        }
        else if (AstStatMatch* match = node->as<AstStatMatch>())
        {
            // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a test and a jump per arm; the replay goes on
            // to model the subject and the arms
            lists.back() += 2 * match->arms.size;
        }
        else if (AstStatIf* ifStat = node->as<AstStatIf>())
        {
            // unconditional 'else' may require a jump after the 'if' body
            // note: this ignores cases when 'then' always terminates and also assumes comparison requires an extra instruction which may be false
            bool constantCondition = isConstantFalse(constants, ifStat->condition) || isConstantTrue(constants, ifStat->condition);
            if (!constantCondition)
                lists.back() += 1 + (ifStat->elsebody && !ifStat->elsebody->is<AstStatIf>());
        }
        else if (AstStatLocal* local = node->as<AstStatLocal>())
        {
            ChildCursor children{index, number};

            for (size_t i = 0; i < local->values.size; ++i)
            {
                Cost arg = model(index, children.take(local->values.data[i]));

                // propagate constant mask from expression through variables
                if (arg.constant && i < local->vars.size)
                    vars[local->vars.data[i]] = arg.constant;

                lists.back() += arg;
            }
        }
        else if (AstStatAssign* assignStat = node->as<AstStatAssign>())
        {
            for (size_t i = 0; i < assignStat->vars.size; ++i)
                assign(assignStat->vars.data[i]);

            // the targets come before the values in walk order, so each gets a cursor
            ChildCursor targets{index, number};
            ChildCursor values{index, number};

            for (AstExpr* var : assignStat->vars)
                values.take(var);

            for (size_t i = 0; i < assignStat->vars.size || i < assignStat->values.size; ++i)
            {
                Cost ac;
                if (i < assignStat->vars.size)
                    ac += model(index, targets.take(assignStat->vars.data[i]));
                if (i < assignStat->values.size)
                    ac += model(index, values.take(assignStat->values.data[i]));
                // local->local or constant->local assignment is not free
                lists.back() += ac.model == 0 ? Cost(1) : ac;
            }
        }
        else if (AstStatPush* push = node->as<AstStatPush>())
        {
            // Luwu Push and Pop Operators (rfcs/push-pop-operators.md): one instruction after the operands, which can call
            // __push
            ChildCursor children{index, number};
            lists.back() += model(index, children.take(push->target));

            for (AstExpr* value : push->values)
                lists.back() += model(index, children.take(value));

            lists.back() += 1;
            return ReplayStep::Skip;
        }
        else if (AstStatOkAssign* okAssign = node->as<AstStatOkAssign>())
        {
            assign(okAssign->var);

            // Luwu ok operators: the test and its jump, and an extra table operation when lhs isn't a local
            lists.back() += okAssign->var->is<AstExprLocal>() ? 2 : 4;
        }
        else if (AstStatCompoundAssign* compound = node->as<AstStatCompoundAssign>())
        {
            assign(compound->var);

            // if lhs is not a local, setting it requires an extra table operation
            lists.back() += compound->var->is<AstExprLocal>() ? 1 : 2;
        }
        else if (AstStatFor* loop = node->as<AstStatFor>())
        {
            ChildCursor children{index, number};
            lists.back() += model(index, children.take(loop->from));
            lists.back() += model(index, children.take(loop->to));

            if (loop->step)
                lists.back() += model(index, children.take(loop->step));

            int tripCount = -1;
            double from, to, step = 1;

            if (getNumber(loop->from, from) && getNumber(loop->to, to) && (!loop->step || getNumber(loop->step, step)))
                tripCount = getTripCount(from, to, step);

            enterLoop(1, tripCount < 0 ? 3 : tripCount);
        }
        else if (AstStatForIn* loop = node->as<AstStatForIn>())
        {
            ChildCursor children{index, number};
            for (size_t i = 0; i < loop->values.size; ++i)
                lists.back() += model(index, children.take(loop->values.data[i]));

            enterLoop(1);
        }
        else if (AstStatWhile* loop = node->as<AstStatWhile>())
        {
            // Luwu If Local (rfcs/control-flow/if-local.md): every clause of a `when` chain runs per iteration
            ChildCursor children{index, number};
            enterLoop(modelWhenChain(index, children, loop->condition, loop->clauses));
        }
        else if (AstStatRepeat* loop = node->as<AstStatRepeat>())
        {
            // the condition is modeled before the body, so the body's writes don't change it
            ChildCursor children{index, number};
            children.take(loop->body);
            enterLoop(model(index, children.take(loop->condition)));
        }
        else if (node->is<AstStatBreak>() || node->is<AstStatContinue>())
        {
            lists.back() += 1;
        }

        return ReplayStep::Descend;
    }

    void exit(const NodeIndex& index, uint32_t number, AstNode* parent)
    {
        AstNode* node = index.nodeAt(number);

        if (AstStatBlock* block = node->as<AstStatBlock>())
        {
            blocks.pop_back();

            if (isLoopBody(block, parent))
            {
                Cost body = lists.back();
                lists.pop_back();
                exitLoop(body);
            }
        }
    }

    // Luwu If Local (rfcs/control-flow/if-local.md): a condition and the rest of its `when` chain, each clause adding a test
    Cost modelWhenChain(
        const NodeIndex& index,
        ChildCursor& children,
        AstExpr* condition,
        const AstArray<AstIfClause>& clauses
    )
    {
        Cost cost = model(index, children.take(condition));
        for (size_t i = 1; i < clauses.size; ++i)
            cost += model(index, children.take(clauses.data[i].expr)) + 1;

        return cost;
    }

    // Luwu: the cost of a statement inside an expression, apart from the statements around the expression
    Cost modelStatement(const NodeIndex& index, AstStat* stat)
    {
        lists.push_back(Cost());
        index.replay(stat, *this);

        Cost inner = lists.back();
        lists.pop_back();
        return inner;
    }

    Cost model(const NodeIndex& index, uint32_t number)
    {
        AstExpr* node = static_cast<AstExpr*>(index.nodeAt(number));

        if (const Constant* c = constants.findNumbered(index, number, node); c && c->type != Constant::Type_Unknown)
            return Cost(0, Cost::kLiteral);

        if (node->is<AstExprConstantNil>() || node->is<AstExprConstantBool>() || node->is<AstExprConstantNumber>() ||
            node->is<AstExprConstantString>() || node->is<AstExprConstantInteger>())
        {
            return Cost(0, Cost::kLiteral);
        }
        else if (AstExprLocal* expr = node->as<AstExprLocal>())
        {
            const uint64_t* i = vars.find(expr->local);

            return Cost(0, i ? *i : 0); // locals typically don't require extra instructions to compute
        }
        else if (node->is<AstExprGlobal>())
        {
            return 1;
        }
        else if (node->is<AstExprVarargs>())
        {
            return 3;
        }
        else if (node->is<AstExprFunction>())
        {
            return 10; // high baseline cost due to allocation
        }

        ChildCursor children{index, number};

        if (AstExprGroup* expr = node->as<AstExprGroup>())
        {
            return model(index, children.take(expr->expr));
        }
        else if (AstExprCall* expr = node->as<AstExprCall>())
        {
            // builtin cost modeling is different from regular calls because we use FASTCALL to compile these
            // thus we use a cheaper baseline, don't account for function, and assume constant/local copy is free
            const int* bfid = builtins.find(expr);
            bool builtin = bfid != nullptr && *bfid != LBF_NONE;
            bool builtinShort = builtin && expr->args.size <= 3u; // FASTCALL1/2/3

            Cost cost = builtin ? 2 : 3;

            uint32_t func = children.take(expr->func);
            if (!builtin)
                cost += model(index, func);

            for (size_t i = 0; i < expr->args.size; ++i)
            {
                Cost ac = model(index, children.take(expr->args.data[i]));
                // for constants/locals we still need to copy them to the argument list
                cost += ac.model == 0 && !builtinShort ? Cost(1) : ac;
            }

            return cost;
        }
        else if (AstExprIndexName* expr = node->as<AstExprIndexName>())
        {
            return model(index, children.take(expr->expr)) + 1;
        }
        else if (AstExprIndexExpr* expr = node->as<AstExprIndexExpr>())
        {
            Cost object = model(index, children.take(expr->expr));
            return object + model(index, children.take(expr->index)) + 1;
        }
        else if (AstExprTable* expr = node->as<AstExprTable>())
        {
            Cost cost = 10; // high baseline cost due to allocation

            for (size_t i = 0; i < expr->items.size; ++i)
            {
                const AstExprTable::Item& item = expr->items.data[i];

                if (item.key)
                    cost += model(index, children.take(item.key));

                cost += model(index, children.take(item.value));
                cost += 1;
            }

            return cost;
        }
        else if (AstExprUnary* expr = node->as<AstExprUnary>())
        {
            return Cost::fold(model(index, children.take(expr->expr)), Cost(0, Cost::kLiteral));
        }
        else if (AstExprBinary* expr = node->as<AstExprBinary>())
        {
            Cost left = model(index, children.take(expr->left));
            return Cost::fold(left, model(index, children.take(expr->right)));
        }
        else if (AstExprCompareChain* expr = node->as<AstExprCompareChain>())
        {
            // costs as much as its comparisons, each of which folds if both of its operands are constant
            Cost cost = model(index, children.take(expr->operands.data[0]));

            for (size_t i = 1; i < expr->operands.size; ++i)
                cost = Cost::fold(cost, model(index, children.take(expr->operands.data[i])));

            return cost;
        }
        else if (AstExprTypeAssertion* expr = node->as<AstExprTypeAssertion>())
        {
            return model(index, children.take(expr->expr));
        }
        else if (AstExprIfElse* expr = node->as<AstExprIfElse>())
        {
            // Luwu If Local (rfcs/control-flow/if-local.md): every clause in a `when` chain is evaluated and tested
            // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the names of a pattern are read as its
            // alternatives are tested, so a condition they share is evaluated once
            Cost condition;
            if (!expr->repeatsCondition())
                condition = modelWhenChain(index, children, expr->condition, expr->clauses);
            Cost trueExpr = model(index, children.take(expr->trueExpr));
            return condition + trueExpr + model(index, children.take(expr->falseExpr)) + 2;
        }
        else if (AstExprInterpString* expr = node->as<AstExprInterpString>())
        {
            // Baseline cost of string.format
            // Luwu: with the string.format fastcall, an interpolated string costs what a builtin call does. One FASTCALL
            // runs in place of upstream's NAMECALL and CALL.
            Cost cost = FFlag::LuwuStringFormatFastcall ? 2 : 3;

            for (AstExpr* innerExpression : expr->expressions)
                cost += model(index, children.take(innerExpression));

            return cost;
        }
        else if (AstExprInstantiate* expr = node->as<AstExprInstantiate>())
        {
            return model(index, children.take(expr->expr));
        }
        else if (AstExprSelfClass* expr = node->as<AstExprSelfClass>())
        {
            return model(index, children.take(expr->classOf));
        }
        else if (AstExprTableComprehension* expr = node->as<AstExprTableComprehension>())
        {
            // Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): an allocation plus the loop, modeled like any loop
            return modelStatement(index, expr->loop) + Cost(1, 0);
        }
        else if (AstExprDo* expr = node->as<AstExprDo>())
        {
            // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): the cost of the block, modeled like any statements
            return modelStatement(index, expr->body);
        }
        else if (AstExprMatch* expr = node->as<AstExprMatch>())
        {
            // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the subject, then each arm like an if-else
            // expression's branch: every clause is evaluated and tested
            Cost cost = model(index, children.take(expr->subject.value));
            for (const AstMatchArm& arm : expr->arms)
            {
                if (arm.condition)
                    cost += model(index, children.take(arm.condition)) + 2;
                for (size_t i = 1; i < arm.clauses.size; ++i)
                    cost += model(index, children.take(arm.clauses.data[i].expr)) + 1;

                cost += model(index, children.take(arm.value));
            }

            return cost;
        }
        else if (AstExprMatchPattern* expr = node->as<AstExprMatchPattern>())
        {
            // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the value, then a test per alternative
            Cost cost = expr->value ? model(index, children.take(expr->value)) : Cost();
            for (const AstPatternAlternative& alternative : expr->alternatives)
                cost += (alternative.operand ? model(index, children.take(alternative.operand)) : Cost()) + 1;
            return cost;
        }
        else if (AstExprGlobDestructure* expr = node->as<AstExprGlobDestructure>())
        {
            return model(index, children.take(expr->value)) + 1;
        }
        else if (AstExprPop* expr = node->as<AstExprPop>())
        {
            // Luwu Push and Pop Operators (rfcs/push-pop-operators.md): one instruction, which can call __pop
            return model(index, children.take(expr->expr)) + 1;
        }
        else if (AstExprTry* expr = node->as<AstExprTry>())
        {
            // Luwu try expressions: wrapping the value and jumping over the handler
            return model(index, children.take(expr->expr)) + 3;
        }
        // Luwu ok operators: OKTEST and a jump, and a chain's move to its target
        else if (AstExprOkStep* expr = node->as<AstExprOkStep>())
        {
            return model(index, children.take(expr->expr)) + 2;
        }
        else if (AstExprOkTest* expr = node->as<AstExprOkTest>())
        {
            return model(index, children.take(expr->expr)) + 1;
        }
        else if (AstExprOkChain* expr = node->as<AstExprOkChain>())
        {
            return model(index, children.take(expr->expr)) + 1;
        }
        else if (AstExprOkCoalesce* expr = node->as<AstExprOkCoalesce>())
        {
            Cost left = model(index, children.take(expr->left));
            return left + model(index, children.take(expr->right)) + 2;
        }
        else
        {
            // An expression kind this model doesn't know costs one for each node in it
            uint32_t size = index.nodes()[number].exit - number;
            return Cost(int(std::min(size, 0x7fu)));
        }
    }
};

uint64_t modelCost(
    const NodeIndex& index,
    AstNode* root,
    AstLocal* const* vars,
    size_t varCount,
    const DenseHashMap<AstExprCall*, int>& builtins,
    const NodeMap<AstExpr, Constant>& constants
)
{
    CostModel model{builtins, constants};
    for (size_t i = 0; i < varCount && i < 7; ++i)
        model.vars[vars[i]] = 0xffull << (i * 8 + 8);

    index.replay(root, model);

    return model.lists.back().model;
}

uint64_t modelCost(AstNode* root, AstLocal* const* vars, size_t varCount)
{
    DenseHashMap<AstExprCall*, int> builtins{nullptr};
    NodeIndex index;
    NodeMap<AstExpr, Constant> constants{index};

    return modelCost(index, root, vars, varCount, builtins, constants);
}

int computeCost(uint64_t model, const bool* varsConst, size_t varCount)
{
    int cost = int(model & 0x7f);

    // don't apply discounts to what is likely a saturated sum
    if (cost == 0x7f)
        return cost;

    for (size_t i = 0; i < varCount && i < 7; ++i)
        cost -= int((model >> (i * 8 + 8)) & 0x7f) * varsConst[i];

    return cost;
}

int getTripCount(double from, double to, double step)
{
    // we compute trip count in integers because that way we know that the loop math (repeated addition) is precise
    int fromi = (from >= -32767 && from <= 32767 && double(int(from)) == from) ? int(from) : INT_MIN;
    int toi = (to >= -32767 && to <= 32767 && double(int(to)) == to) ? int(to) : INT_MIN;
    int stepi = (step >= -32767 && step <= 32767 && double(int(step)) == step) ? int(step) : INT_MIN;

    if (fromi == INT_MIN || toi == INT_MIN || stepi == INT_MIN || stepi == 0)
        return -1;

    if ((stepi < 0 && toi > fromi) || (stepi > 0 && toi < fromi))
        return 0;

    return (toi - fromi) / stepi + 1;
}

} // namespace Compile
} // namespace Luau
