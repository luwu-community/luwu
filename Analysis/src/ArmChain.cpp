// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/ArmChain.h"

#include "Luau/AstUtils.h"
#include "Luau/Error.h"
#include "Luau/Module.h"
#include "Luau/Type.h"
#include "Luau/TypeUtils.h"

#include <algorithm>
#include <string_view>

namespace Luau
{

namespace
{

// Every arm is compared with the patterns of the arms before it. Comparing stops after this many patterns. Only
// generated code has that many.
constexpr size_t kMaxComparedPatterns = 2000;

AstNode* firstOf(AstStatBlock* block)
{
    return block && block->body.size > 0 ? block->body.data[0] : nullptr;
}

// The `end` closing a statement at `location`
Position endKeyword(const Location& location)
{
    const unsigned length = 3;
    return Position{location.end.line, location.end.column - std::min(length, location.end.column)};
}

template<typename Match>
ArmChain chainOfMatch(Match* node)
{
    ArmChain chain;
    chain.keyword = "match";
    chain.keywordLocation = node->matchLocation;
    chain.attributes = node->attributes;
    chain.matched = node->subject.value;
    chain.matchedLocal = node->subject.local;

    // Luwu try expressions: a name that takes every value of a `try` doesn't take its errors
    const bool takesAll = !node->subject.tried;

    for (const AstMatchArm& arm : node->arms)
    {
        AstNode* body = arm.value ? static_cast<AstNode*>(arm.value) : firstOf(arm.body);
        const AstNode* code = arm.value ? static_cast<AstNode*>(arm.value) : arm.body;
        const bool isCase = arm.kind == AstMatchArm::Case;
        const bool isCatch = arm.kind == AstMatchArm::Catch;
        const bool takesInterrupts = arm.errors == AstMatchArm::NamedErrors;
        const Location location = code ? Location{arm.keywordLocation.begin, code->location.end} : arm.keywordLocation;
        ChainArm written{
            arm.condition, arm.clauses, isCase, arm.pattern(), arm.keywordLocation, body, location, isCatch, takesInterrupts
        };

        if (chain.catchAll)
        {
            chain.afterCatchAll.push_back(std::move(written));
        }
        else if (arm.kind == AstMatchArm::Else || arm.catchAll)
        {
            chain.newArmAt = arm.keywordLocation.begin;
            if (arm.kind == AstMatchArm::Else || !takesAll)
                break;
            chain.catchAll = arm.keywordLocation;
        }
        else
        {
            chain.arms.push_back(std::move(written));
        }
    }
    return chain;
}

// The alternatives of one pattern are compared with those of another here. "Takes" means that every value the second
// matches is one the first matches too.
struct PatternComparer
{
    const Module* module;

    // The type of the objects that the class or trait `operand` names makes, or null
    const ExternType* objectTypeOf(AstExpr* operand) const
    {
        const TypeId* type = module ? module->astTypes.find(operand) : nullptr;
        const ExternType* nominal = type ? get<ExternType>(follow(*type)) : nullptr;
        const Obj* object = nominal && nominal->relation ? nominal->relation->get_if<Obj>() : nullptr;
        return object ? get<ExternType>(follow(object->ty)) : nullptr;
    }

    // What `type()` gives for every value `alternative` matches, or empty when that isn't known
    static std::string_view typeName(const AstPatternAlternative& alternative)
    {
        if (alternative.kind == AstPatternAlternative::Tag)
            return alternative.tagIsTypeof ? std::string_view{} : std::string_view{alternative.tag.value};
        if (alternative.kind == AstPatternAlternative::Table)
            return "table";
        if (alternative.kind != AstPatternAlternative::Value)
            return {};

        AstExpr* operand = unwrapGroup(alternative.operand);
        if (operand->is<AstExprConstantNil>())
            return "nil";
        if (operand->is<AstExprConstantString>())
            return "string";
        if (operand->is<AstExprConstantBool>())
            return "boolean";
        if (operand->is<AstExprConstantNumber>())
            return "number";
        return operand->is<AstExprConstantInteger>() ? "integer" : std::string_view{};
    }

    // Whether no value matches both. False when that isn't known.
    bool neverBoth(const AstPatternAlternative& a, const AstPatternAlternative& b) const
    {
        const std::string_view typeOfA = typeName(a);
        const std::string_view typeOfB = typeName(b);
        const bool bothValues = a.kind == AstPatternAlternative::Value && b.kind == AstPatternAlternative::Value;
        if (!typeOfA.empty() && !typeOfB.empty())
            return typeOfA != typeOfB || (bothValues && !similar(unwrapGroup(a.operand), unwrapGroup(b.operand)));

        // An object, a tag, or a bundle is never nil or a literal
        const auto isMade = [this](const AstPatternAlternative& alternative)
        {
            if (alternative.kind == AstPatternAlternative::Trait || alternative.kind == AstPatternAlternative::Bundle)
                return true;
            return alternative.kind == AstPatternAlternative::Class && objectTypeOf(alternative.operand) != nullptr;
        };
        const auto isPlain = [](const AstPatternAlternative& alternative, std::string_view type)
        {
            return alternative.kind == AstPatternAlternative::Value && !type.empty();
        };
        return (isPlain(a, typeOfA) && isMade(b)) || (isPlain(b, typeOfB) && isMade(a));
    }

    // `takes` without what the alternatives test inside the value
    bool takesOuter(const AstPatternAlternative& a, const AstPatternAlternative& b) const
    {
        if (a.kind == AstPatternAlternative::Tag)
        {
            const bool sameTag = b.kind == AstPatternAlternative::Tag && a.tag == b.tag && a.tagIsTypeof == b.tagIsTypeof;
            return sameTag || (!a.tagIsTypeof && typeName(b) == a.tag.value);
        }
        if (a.kind == AstPatternAlternative::Bundle)
        {
            if (b.kind != AstPatternAlternative::Bundle)
                return false;
            const size_t sizeOfA = a.fields ? a.fields->fields.size : 0;
            const size_t sizeOfB = b.fields ? b.fields->fields.size : 0;
            return a.openEnded ? sizeOfB >= sizeOfA : !b.openEnded && sizeOfB == sizeOfA;
        }
        if (a.kind == AstPatternAlternative::Table)
            return b.kind == AstPatternAlternative::Table;

        if (!a.operand || !b.operand)
            return false;
        if (a.kind == AstPatternAlternative::Value)
            return b.kind == AstPatternAlternative::Value && similar(unwrapGroup(a.operand), unwrapGroup(b.operand));

        const bool sameName = a.kind == b.kind && isStablePath(a.operand) && similar(unwrapGroup(a.operand), unwrapGroup(b.operand));
        if (sameName)
            return true;

        // `Animal` takes every `Cat` when `Cat` implements or extends it
        const ExternType* objectOfA = objectTypeOf(a.operand);
        const ExternType* objectOfB = objectTypeOf(b.operand);
        return objectOfA && objectOfB && isSubclass(objectOfB, objectOfA);
    }

    // Whether both read the same key, position, or element of the value
    static bool sameKey(const AstDestructureField& a, const AstDestructureField& b)
    {
        if (a.keyExpr || b.keyExpr)
            return a.keyExpr && b.keyExpr && a.keyIsPosition == b.keyIsPosition && similar(a.keyExpr, b.keyExpr);
        return a.key == b.key;
    }

    // Whether whatever `b` tests inside the value passes the tests `a` makes there
    bool takesInside(const AstDestructurePattern* a, const AstDestructurePattern* b) const
    {
        if (!a)
            return true;

        for (size_t i = 0; i < a->fields.size; ++i)
        {
            const AstDestructureField& read = a->fields.data[i];
            // `Cat(name)` takes every `Cat`, whatever its name is
            if (!read.target.test && !read.target.location)
                continue;
            if (!read.target.test || !b || a->positional != b->positional)
                return false;

            const auto passes = [&](const AstDestructureField& other)
            {
                return other.target.test && takes(read.target.test, other.target.test);
            };

            bool found = false;
            if (a->positional)
            {
                found = i < b->fields.size && passes(b->fields.data[i]);
            }
            else
            {
                for (const AstDestructureField& other : b->fields)
                    found = found || (sameKey(read, other) && passes(other));
            }
            if (!found)
                return false;
        }
        return true;
    }

    bool takes(const AstPatternAlternative& a, const AstPatternAlternative& b) const
    {
        return takesOuter(a, b) && takesInside(a.fields, b.fields);
    }

    bool takes(const AstExprMatchPattern* a, const AstPatternAlternative& b) const
    {
        if (a->negated)
        {
            for (const AstPatternAlternative& excluded : a->alternatives)
            {
                if (!neverBoth(excluded, b))
                    return false;
            }
            return a->alternatives.size > 0;
        }

        for (const AstPatternAlternative& alternative : a->alternatives)
        {
            if (takes(alternative, b))
                return true;
        }
        return false;
    }

    bool takes(const AstExprMatchPattern* a, const AstExprMatchPattern* b) const
    {
        if (b->negated)
        {
            // `is not nil` takes what `is not (nil | "a")` matches: everything the first turns down, the second does too
            if (!a->negated || a->alternatives.size == 0)
                return false;
            for (const AstPatternAlternative& excluded : a->alternatives)
            {
                bool excludedByB = false;
                for (const AstPatternAlternative& other : b->alternatives)
                    excludedByB = excludedByB || takes(other, excluded);
                if (!excludedByB)
                    return false;
            }
            return true;
        }

        for (const AstPatternAlternative& alternative : b->alternatives)
        {
            if (!takes(a, alternative))
                return false;
        }
        return b->alternatives.size > 0;
    }
};

// Finds the arms of one chain that never run
class UnreachableArmFinder
{
public:
    UnreachableArmFinder(const ArmChain& chain, const Module* module)
        : chain(chain)
        , comparer{module}
    {
    }

    std::vector<UnreachableArm> find()
    {
        std::vector<UnreachableArm> found;
        for (const ChainArm& arm : chain.arms)
        {
            std::vector<Location> takenBy;
            if (isTaken(arm, takenBy))
                found.push_back(UnreachableArm{&arm, inSourceOrder(std::move(takenBy))});
            else
                recordTaken(arm);
        }

        for (const ChainArm& arm : chain.afterCatchAll)
            found.push_back(UnreachableArm{&arm, {*chain.catchAll}, /* afterCatchAll= */ true});
        return found;
    }

private:
    // A pattern whose values an earlier arm takes
    struct TakenPattern
    {
        AstExpr* subject;
        const AstExprMatchPattern* pattern;
        const ChainArm* arm;
    };

    const ArmChain& chain;
    PatternComparer comparer;
    std::vector<TakenPattern> taken;

    static std::vector<Location> inSourceOrder(std::vector<Location> locations)
    {
        const auto isBefore = [](const Location& a, const Location& b)
        {
            return a.begin < b.begin;
        };
        std::sort(locations.begin(), locations.end(), isBefore);
        locations.erase(std::unique(locations.begin(), locations.end()), locations.end());
        return locations;
    }

    // The value `pattern` tests, or null when reading it again could give another value
    AstExpr* subjectOf(const AstExprMatchPattern* pattern) const
    {
        if (!pattern->value)
            return chain.matched;
        return isStablePath(pattern->value) ? pattern->value : nullptr;
    }

    // Whether two arms test the same value. A `when` arm of a `match` can test the matched value by its name.
    bool sameSubject(AstExpr* a, AstExpr* b) const
    {
        if (a == b)
            return true;
        if (chain.matched && b == chain.matched)
            return readsSubject(a, b, chain.matchedLocal);
        return readsSubject(b, a, a == chain.matched ? chain.matchedLocal : nullptr);
    }

    // Luwu try expressions: whether `earlier` tests the same value as `arm` and takes interrupts if `arm` does
    static bool testsSameErrors(const ChainArm& earlier, const ChainArm& arm)
    {
        return earlier.isCatch == arm.isCatch && (earlier.takesInterrupts || !arm.takesInterrupts);
    }

    bool isTaken(const ChainArm& arm, const AstExprMatchPattern* pattern, std::vector<Location>& takenBy) const
    {
        AstExpr* subject = subjectOf(pattern);
        if (!subject)
            return false;

        const auto takesFrom = [&](const auto& tested)
        {
            for (const TakenPattern& earlier : taken)
            {
                bool sameValue = testsSameErrors(*earlier.arm, arm) && sameSubject(subject, earlier.subject);
                if (sameValue && comparer.takes(earlier.pattern, tested))
                {
                    takenBy.push_back(earlier.arm->keyword);
                    return true;
                }
            }
            return false;
        };

        if (pattern->negated)
            return takesFrom(pattern);

        for (const AstPatternAlternative& alternative : pattern->alternatives)
        {
            if (!takesFrom(alternative))
                return false;
        }
        return pattern->alternatives.size > 0;
    }

    // Whether earlier arms took every value that passes `condition`
    bool isTaken(const ChainArm& arm, AstExpr* condition, std::vector<Location>& takenBy) const
    {
        condition = unwrapGroup(condition);
        if (const AstExprMatchPattern* pattern = condition->as<AstExprMatchPattern>())
            return isTaken(arm, pattern, takenBy);

        const AstExprBinary* binary = condition->as<AstExprBinary>();
        if (binary && binary->op == AstExprBinary::And)
            return isTaken(arm, binary->left, takenBy) || isTaken(arm, binary->right, takenBy);
        if (binary && binary->op == AstExprBinary::Or)
            return isTaken(arm, binary->left, takenBy) && isTaken(arm, binary->right, takenBy);
        return false;
    }

    bool isTaken(const ChainArm& arm, std::vector<Location>& takenBy) const
    {
        if (arm.isCase || arm.isCatch)
            return arm.casePattern && isTaken(arm, arm.casePattern, takenBy);
        if (arm.clauses.size == 0)
            return arm.condition && isTaken(arm, arm.condition, takenBy);

        for (const AstIfClause& clause : arm.clauses)
        {
            if (!clause.declaration && clause.expr && isTaken(arm, clause.expr, takenBy))
                return true;
        }
        return false;
    }

    // Records the patterns whose every value passes `condition`
    void recordTaken(AstExpr* condition, const ChainArm& arm)
    {
        condition = unwrapGroup(condition);
        if (const AstExprMatchPattern* pattern = condition->as<AstExprMatchPattern>())
        {
            AstExpr* subject = subjectOf(pattern);
            if (subject && taken.size() < kMaxComparedPatterns)
                taken.push_back(TakenPattern{subject, pattern, &arm});
            return;
        }

        const AstExprBinary* binary = condition->as<AstExprBinary>();
        if (binary && binary->op == AstExprBinary::Or)
        {
            recordTaken(binary->left, arm);
            recordTaken(binary->right, arm);
        }
    }

    void recordTaken(const ChainArm& arm)
    {
        const bool testsPattern = arm.isCase || arm.isCatch;
        AstExpr* condition = testsPattern ? arm.casePattern : nullptr;
        for (const AstIfClause& clause : arm.clauses)
        {
            // A `when` turns down values that match the pattern
            if (clause.whenLocation)
                return;
            // A pattern that binds names comes before the clauses for those names and for the patterns nested in it
            if (!testsPattern && !condition && !clause.declaration)
                condition = clause.expr;
        }
        if (!testsPattern && arm.clauses.size == 0)
            condition = arm.condition;
        if (condition)
            recordTaken(condition, arm);
    }
};

} // namespace

bool ArmChainVisitor::visit(AstExprMatch* node)
{
    // Luwu ok operators: `x ? case ...` tests what `x` holds when it isn't ok, and gives an ok value back
    if (node->okPosition)
        return true;

    ArmChain chain = chainOfMatch(node);
    chain.expr = node;
    visitChain(chain);
    return true;
}

bool ArmChainVisitor::visit(AstStatMatch* node)
{
    ArmChain chain = chainOfMatch(node);
    if (!chain.newArmAt && node->hasEnd)
        chain.newArmAt = node->armsEndLocation ? node->armsEndLocation->begin : endKeyword(node->location);
    visitChain(chain);
    return true;
}

bool ArmChainVisitor::visit(AstStatIf* node)
{
    if (continued.contains(node))
        return true;

    ArmChain chain;
    chain.keyword = "if";
    chain.keywordLocation = node->ifLocation;
    chain.attributes = node->attributes;

    AstStatIf* link = node;
    while (true)
    {
        const Location location{link->ifLocation.begin, link->thenbody->location.end};
        chain.arms.push_back(ChainArm{link->condition, link->clauses, false, nullptr, link->ifLocation, firstOf(link->thenbody), location});
        AstStatIf* next = link->elsebody ? link->elsebody->as<AstStatIf>() : nullptr;
        if (!next)
            break;
        // The links are part of this chain
        continued.insert(next);
        link = next;
    }

    AstStatBlock* lastBlock = link->elsebody ? link->elsebody->as<AstStatBlock>() : link->thenbody;
    if (link->elsebody && link->elseLocation)
        chain.newArmAt = link->elseLocation->begin;
    else if (lastBlock && lastBlock->hasEnd)
        chain.newArmAt = endKeyword(node->location);

    visitChain(chain);
    return true;
}

bool ArmChainVisitor::visit(AstExprIfElse* node)
{
    if (continued.contains(node))
        return true;

    ArmChain chain;
    chain.keyword = "if";
    chain.keywordLocation = node->ifLocation;
    chain.attributes = node->attributes;
    chain.expr = node;

    AstExprIfElse* link = node;
    while (true)
    {
        const Location location{link->ifLocation.begin, link->trueExpr->location.end};
        chain.arms.push_back(ChainArm{link->condition, link->clauses, false, nullptr, link->ifLocation, link->trueExpr, location});
        AstExprIfElse* next = link->elseLocation ? nullptr : link->falseExpr->as<AstExprIfElse>();
        if (!next)
            break;
        continued.insert(next);
        link = next;
    }
    if (link->elseLocation)
        chain.newArmAt = link->elseLocation->begin;

    visitChain(chain);
    return true;
}

bool isStablePath(AstExpr* expr)
{
    expr = unwrapGroup(expr);
    if (expr->is<AstExprLocal>() || expr->is<AstExprGlobal>())
        return true;
    if (AstExprIndexName* field = expr->as<AstExprIndexName>())
        return isStablePath(field->expr);

    AstExprIndexExpr* element = expr->as<AstExprIndexExpr>();
    if (!element)
        return false;

    AstExpr* index = unwrapGroup(element->index);
    const bool sameIndex = index->is<AstExprConstantString>() || index->is<AstExprConstantNumber>() || isStablePath(index);
    return sameIndex && isStablePath(element->expr);
}

bool readsSubject(AstExpr* expr, AstExpr* subject, AstLocal* matchedLocal)
{
    expr = unwrapGroup(expr);
    AstExprLocal* local = expr->as<AstExprLocal>();
    if (local && matchedLocal && local->local == matchedLocal)
        return true;
    return isStablePath(expr) && similar(expr, unwrapGroup(subject));
}

std::vector<UnreachableArm> findUnreachableArms(const ArmChain& chain, const Module* module)
{
    const bool hasLaterArm = chain.arms.size() > 1 || !chain.afterCatchAll.empty();
    return hasLaterArm ? UnreachableArmFinder{chain, module}.find() : std::vector<UnreachableArm>{};
}

void dropErrorsInUnreachableArms(AstStat* root, Module& module)
{
    if (module.errors.empty())
        return;

    struct CollectUnreachable : ArmChainVisitor
    {
        const Module* module = nullptr;
        std::vector<Location> arms;

        void visitChain(const ArmChain& chain) override
        {
            for (const UnreachableArm& unreachable : findUnreachableArms(chain, module))
                arms.push_back(unreachable.arm->location);
        }
    };

    CollectUnreachable unreachable;
    unreachable.module = &module;
    root->visit(&unreachable);
    if (unreachable.arms.empty())
        return;

    const auto isInUnreachableArm = [&](const TypeError& error)
    {
        // A misspelled name or a missing module is wrong whether the arm runs or not
        if (get<UnknownSymbol>(error) || get<UnknownRequire>(error))
            return false;

        const auto holdsError = [&](const Location& arm)
        {
            return arm.encloses(error.location);
        };
        return std::any_of(unreachable.arms.begin(), unreachable.arms.end(), holdsError);
    };
    module.errors.erase(std::remove_if(module.errors.begin(), module.errors.end(), isInUnreachableArm), module.errors.end());
}

} // namespace Luau
