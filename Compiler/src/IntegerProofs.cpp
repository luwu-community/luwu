// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "IntegerProofs.h"

#include "Luau/Compiler.h"
#include "Luau/IntegerCalls.h"

#include "Builtins.h"
#include "FunctionFacts.h"

#include <string_view>

namespace Luau
{
namespace Compile
{

// Whether `op` on two integers gives an integer when it doesn't raise
// allow(similar-code): the other functions that switch over operators only give each operator's name
static bool isIntegerArithmetic(AstExprBinary::Op op)
{
    switch (op)
    {
    case AstExprBinary::Add:
    case AstExprBinary::Sub:
    case AstExprBinary::Mul:
    case AstExprBinary::Div:
    case AstExprBinary::FloorDiv:
    case AstExprBinary::Mod:
    case AstExprBinary::Pow:
        return true;
    case AstExprBinary::Concat:
    case AstExprBinary::CompareNe:
    case AstExprBinary::CompareEq:
    case AstExprBinary::CompareLt:
    case AstExprBinary::CompareLe:
    case AstExprBinary::CompareGt:
    case AstExprBinary::CompareGe:
    case AstExprBinary::And:
    case AstExprBinary::Or:
    case AstExprBinary::Op__Count:
        return false;
    }

    return false;
}

IntegerProofs::IntegerProofs(
    const NodeIndex& index,
    const DenseHashMap<AstName, Global>& globals,
    const DenseHashMap<AstLocal*, Variable>& variables,
    const DenseHashMap<AstExprCall*, int>& builtins,
    const NodeMap<AstExpr, Constant>& constants
)
    : index(index)
    , globals(globals)
    , variables(variables)
    , builtins(builtins)
    , constants(constants)
{
}

bool IntegerProofs::isInteger(AstExpr* node) const
{
    while (AstExprGroup* group = node->as<AstExprGroup>())
        node = group->expr;

    if (const Constant* constant = constants.find(node); constant && constant->type == Constant::Type_Integer)
        return true;

    if (AstExprLocal* le = node->as<AstExprLocal>())
    {
        const bool* holds = integerLocals.find(le->local);
        const bool* proven = le->upvalue ? nullptr : provenLocals.find(le->local);
        return (holds && *holds) || (proven && *proven);
    }

    if (AstExprUnary* unary = node->as<AstExprUnary>())
        return unary->op == AstExprUnary::Op::Minus && isInteger(unary->expr);

    if (AstExprBinary* binary = node->as<AstExprBinary>())
        return isIntegerArithmetic(binary->op) && isInteger(binary->left) && isInteger(binary->right);

    AstExprCall* call = node->as<AstExprCall>();
    if (!call)
        return false;

    if (call->self)
    {
        const IntegerBitBuiltin* bits = bitMethod(call);
        return bits && bits->bfid != LBF_INTEGER_BTEST;
    }

    const int* bfid = builtins.find(call);
    if (!bfid)
        return false;

    bool bitFunction = findIntegerBitBuiltin(*bfid) && *bfid != LBF_INTEGER_BTEST;
    return bitFunction || *bfid == LBF_INTEGER_CAST;
}

const IntegerBitBuiltin* IntegerProofs::bitMethod(AstExprCall* call) const
{
    AstExprIndexName* method = call->func->as<AstExprIndexName>();
    if (!call->self || !method || method->qualifiedTrait || method->selfQualified)
        return nullptr;

    const IntegerBitBuiltin* bits = findIntegerBitBuiltin(method->index.value);
    return bits && isInteger(method->expr) ? bits : nullptr;
}

// Adds the writes to locals in `root`: the targets of assignments, compound assignments, and `function x()` names. A target
// that isn't a plain local or an index writes every local in it, and the value of such a write is unknown.
void IntegerProofs::gatherWrites(AstNode* root, std::vector<Write>& writes) const
{
    auto writeTarget = [&](AstExpr* var)
    {
        if (AstExprLocal* le = var->as<AstExprLocal>())
        {
            writes.push_back({le->local});
            return;
        }

        if (var->is<AstExprIndexName>() || var->is<AstExprIndexExpr>() || var->is<AstExprGlobal>())
            return;

        index.forEachIn<AstExprLocal>(
            var,
            [&](AstExprLocal* local)
            {
                writes.push_back({local->local});
            }
        );
    };

    index.forEachNodeIn(
        root,
        [&](AstNode* node, bool isWriteTarget)
        {
            if (AstStatAssign* assign = node->as<AstStatAssign>())
            {
                for (size_t i = 0; i < assign->vars.size; ++i)
                {
                    AstExprLocal* le = assign->vars.data[i]->as<AstExprLocal>();
                    if (le && i < assign->values.size)
                        writes.push_back({le->local, assign->values.data[i]});
                    else
                        writeTarget(assign->vars.data[i]);
                }
            }
            else if (AstStatCompoundAssign* compound = node->as<AstStatCompoundAssign>())
            {
                if (AstExprLocal* le = compound->var->as<AstExprLocal>())
                    writes.push_back({le->local, compound->value, compound->op, true});
                else
                    writeTarget(compound->var);
            }
            else if (AstStatFunction* function = node->as<AstStatFunction>())
            {
                writeTarget(function->name);
            }

            return true;
        }
    );
}

bool IntegerProofs::isIntegerWrite(const Write& write) const
{
    bool arithmetic = !write.compound || isIntegerArithmetic(write.op);
    return write.value && arithmetic && isInteger(write.value);
}

// Every local declared with a value starts out as an integer. That leaves out a final binding read above its declaration
// because the binding can be nil there. Then a local drops out when its initial value or a write to it
// might not be an integer, until a pass drops none. Each local left only ever gets integers computed from integers.
void IntegerProofs::findLocals(AstNode* root)
{
    std::vector<Write> writes;
    gatherWrites(root, writes);

    for (auto& [local, variable] : variables)
    {
        if (variable.init && !local->hoistedUntil)
            integerLocals[local] = true;
    }

    for (const Write& write : writes)
    {
        if (!write.value)
            integerLocals[write.local] = false;
    }

    // A chain of locals each set from the previous one takes a pass per link. A long chain gives up.
    const int kMaxPasses = 16;
    bool dropped = true;
    for (int pass = 0; dropped; ++pass)
    {
        if (pass == kMaxPasses)
        {
            integerLocals.clear();
            return;
        }

        dropped = false;
        for (auto& [local, holds] : integerLocals)
        {
            if (holds && !isInteger(variables.find(local)->init))
            {
                holds = false;
                dropped = true;
            }
        }

        for (const Write& write : writes)
        {
            bool* holds = integerLocals.find(write.local);
            if (holds && *holds && !isIntegerWrite(write))
            {
                *holds = false;
                dropped = true;
            }
        }
    }
}

// What `expr` holds when it's a local nothing writes, followed through such locals
AstExpr* IntegerProofs::initialValueOf(AstExpr* expr) const
{
    // a local's initializer can't name the local itself, but a bound keeps a malformed chain from looping
    constexpr int kMaxLocals = 16;
    for (int i = 0; i < kMaxLocals; ++i)
    {
        while (AstExprGroup* group = expr->as<AstExprGroup>())
            expr = group->expr;

        AstExprLocal* local = expr->as<AstExprLocal>();
        AstExpr* init = local ? getKnownInit(variables, local) : nullptr;
        if (!init)
            return expr;

        expr = init;
    }
    return expr;
}

std::optional<IntegerMode> IntegerProofs::modeNamedBy(AstExpr* expr) const
{
    AstExprIndexName* field = initialValueOf(expr)->as<AstExprIndexName>();
    if (!field)
        return std::nullopt;

    AstExprGlobal* library = initialValueOf(field->expr)->as<AstExprGlobal>();
    if (!library || library->name != "integer" || getGlobalState(globals, library->name) != Global::Default)
        return std::nullopt;

    if (field->index == "dynamic")
        return IntegerMode_Dynamic;

    for (int mode = IntegerMode_I8; mode <= IntegerMode_U64; mode++)
    {
        if (field->index == integerModeSuffix(IntegerMode(mode)))
            return IntegerMode(mode);
    }
    return std::nullopt;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the value `value is integer` or `value is integer.u8`
// checks is an integer. Every alternative must be one of these, and the pattern must bind nothing.
AstExpr* IntegerProofs::patternValue(AstExprMatchPattern* pattern) const
{
    if (pattern->negated || pattern->implements || !pattern->value || pattern->subject || pattern->alternatives.size == 0)
        return nullptr;

    for (const AstPatternAlternative& alternative : pattern->alternatives)
    {
        bool tag = alternative.kind == AstPatternAlternative::Tag && !alternative.tagIsTypeof && alternative.tag == "integer";
        bool mode = alternative.kind == AstPatternAlternative::Class && alternative.operand && modeNamedBy(alternative.operand);
        if (alternative.fields || (!tag && !mode))
            return nullptr;
    }

    return pattern->value;
}

// The value `expr` checks is an integer when `expr` is an integer pattern (patternValue), or `type(value) == "integer"` with
// the builtin `type`, or null
AstExpr* IntegerProofs::testedValue(AstExpr* expr) const
{
    if (AstExprMatchPattern* pattern = expr->as<AstExprMatchPattern>())
        return patternValue(pattern);

    AstExprBinary* compare = expr->as<AstExprBinary>();
    if (!compare || compare->op != AstExprBinary::CompareEq)
        return nullptr;

    AstExprCall* call = compare->left->as<AstExprCall>();
    AstExprConstantString* name = compare->right->as<AstExprConstantString>();
    if (!call)
    {
        call = compare->right->as<AstExprCall>();
        name = compare->left->as<AstExprConstantString>();
    }

    const int* bfid = call ? builtins.find(call) : nullptr;
    if (!bfid || *bfid != LBF_TYPE || call->args.size != 1 || !name)
        return nullptr;

    if (std::string_view(name->value.data, name->value.size) != "integer")
        return nullptr;

    return call->args.data[0];
}

// The local `expr` proves holds an integer (testedValue) when the function being looked at declares it, or null
AstLocal* IntegerProofs::testedLocal(AstExpr* expr) const
{
    while (AstExprGroup* group = expr->as<AstExprGroup>())
        expr = group->expr;

    AstExpr* value = testedValue(expr);
    while (AstExprGroup* group = value ? value->as<AstExprGroup>() : nullptr)
        value = group->expr;

    AstExprLocal* le = value ? value->as<AstExprLocal>() : nullptr;
    if (!le || le->upvalue)
        return nullptr;

    // no part of this function proves anything about a local that a nested function writes: that write can run at any point
    const Variable* variable = variables.find(le->local);
    return variable && variable->writtenByNestedFunction ? nullptr : le->local;
}

// Whether every write to `local` in `statements` gives an integer when `local` holds one as they start. Unlike a class proof,
// a write that keeps the local an integer leaves the proof standing: `x = x:bxor(x:lshift(13))` in a loop doesn't end it.
bool IntegerProofs::writesKeepInteger(AstStat* const* statements, size_t count, AstLocal* local)
{
    std::vector<Write> writes;
    for (size_t i = 0; i < count; ++i)
        gatherWrites(statements[i], writes);

    bool previous = setProven(local, true);

    bool keeps = true;
    for (const Write& write : writes)
    {
        if (write.local == local && !isIntegerWrite(write))
        {
            keeps = false;
            break;
        }
    }

    setProven(local, previous);
    return keeps;
}

AstLocal* IntegerProofs::provenByCondition(AstExpr* condition, AstStat* thenBody)
{
    AstLocal* local = testedLocal(condition);
    return local && writesKeepInteger(&thenBody, 1, local) ? local : nullptr;
}

AstLocal* IntegerProofs::provenByAssert(AstStat* stat, const AstArray<AstStat*>& body, size_t index)
{
    AstStatExpr* statExpr = stat->as<AstStatExpr>();
    AstExprCall* call = statExpr ? statExpr->expr->as<AstExprCall>() : nullptr;
    const int* bfid = call ? builtins.find(call) : nullptr;
    if (!bfid || *bfid != LBF_ASSERT || call->args.size == 0)
        return nullptr;

    // a write in the assert's later arguments has to keep the integer too
    AstLocal* local = testedLocal(call->args.data[0]);
    return local && writesKeepInteger(body.data + index, body.size - index, local) ? local : nullptr;
}

bool IntegerProofs::setProven(AstLocal* local, bool proven)
{
    bool& entry = provenLocals[local];
    bool previous = entry;
    entry = proven;
    return previous;
}

// Follows a module's code in order and collects the calls to bit builtins for findIntegerCalls
struct IntegerCallFinder
{
    // A proof, and the block or then-branch it ends with
    struct Proof
    {
        AstNode* region;
        AstLocal* local;
        bool previous;
    };

    IntegerProofs& proofs;
    const DenseHashMap<AstExprCall*, int>& builtins;
    IntegerCalls& calls;
    std::vector<Proof> active;

    void prove(AstNode* region, AstLocal* local)
    {
        if (local)
            active.push_back({region, local, proofs.setProven(local, true)});
    }

    ReplayStep enter(const NodeIndex& index, uint32_t number, AstNode* parent)
    {
        AstNode* node = index.nodeAt(number);

        AstStatIf* branch = parent ? parent->as<AstStatIf>() : nullptr;
        if (branch && node == branch->thenbody)
            prove(node, proofs.provenByCondition(branch->condition, branch->thenbody));

        if (AstExprCall* call = node->as<AstExprCall>())
        {
            if (proofs.bitMethod(call))
                calls.methods.insert(call);

            const int* bfid = builtins.find(call);
            if (const IntegerBitBuiltin* bits = bfid ? findIntegerBitBuiltin(*bfid) : nullptr)
                calls.functions[call] = bits;
        }

        return ReplayStep::Descend;
    }

    void exit(const NodeIndex& index, uint32_t number, AstNode* parent)
    {
        AstNode* node = index.nodeAt(number);

        while (!active.empty() && active.back().region == node)
        {
            proofs.setProven(active.back().local, active.back().previous);
            active.pop_back();
        }

        AstStatBlock* block = parent ? parent->as<AstStatBlock>() : nullptr;
        if (!block || !node->is<AstStatExpr>())
            return;

        for (size_t i = 0; i < block->body.size; ++i)
        {
            if (block->body.data[i] == node)
            {
                prove(block, proofs.provenByAssert(block->body.data[i], block->body, i));
                return;
            }
        }
    }
};

} // namespace Compile

IntegerCalls findIntegerCalls(AstStatBlock* root, AstNameTable& names)
{
    using namespace Compile;

    CompileOptions options;
    options.optimizationLevel = 2;

    NodeIndex index;
    DenseHashMap<AstName, Global> globals{AstName{}};
    DenseHashMap<AstLocal*, Variable> variables{nullptr};
    DenseHashMap<AstName, AstLocal*> classLocals{AstName{}};
    bool getfenvUsed = false;
    bool setfenvUsed = false;
    TableEscapes tableEscapes;

    ErasedFacts facts;
    facts.facts.push_back(makeValueFact(globals, variables, classLocals));
    facts.facts.push_back(makeFenvUsesFact(getfenvUsed, setfenvUsed));
    facts.facts.push_back(makeTableEscapeFact(tableEscapes));
    FactsWalk<ErasedFacts>{index, facts}.run(root);

    DenseHashMap<AstExprCall*, int> builtins{nullptr};
    analyzeBuiltins(builtins, globals, variables, options, index, root, names);

    DenseHashMap<AstLocal*, TableConstantKind> tableConstants{nullptr};
    buildTableConstantMap(tableConstants, variables, tableEscapes, index);

    NodeMap<AstExpr, Constant> constants{index};
    DenseHashMap<AstLocal*, Constant> localConstants{nullptr};
    foldConstants(
        index,
        constants,
        variables,
        localConstants,
        getfenvUsed || setfenvUsed ? nullptr : &builtins,
        /* foldLibraryK= */ false,
        /* vectorDoublePrecision= */ false,
        /* libraryMemberConstantCb= */ nullptr,
        root,
        names,
        tableConstants,
        /* classConstants= */ DenseHashMap<AstExprIndexName*, AstExpr*>{nullptr}
    );

    IntegerProofs proofs{index, globals, variables, builtins, constants};
    proofs.findLocals(root);

    IntegerCalls calls;
    IntegerCallFinder finder{proofs, builtins, calls};
    index.replay(root, finder);
    return calls;
}

} // namespace Luau
