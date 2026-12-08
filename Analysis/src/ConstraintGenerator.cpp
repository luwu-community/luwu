// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/ConstraintGenerator.h"

#include "Luau/ApplyTypeFunction.h"
#include "Luau/Ast.h"
#include "Luau/AstQuery.h"
#include "Luau/ClassMemberNames.h"
#include "Luau/AstUtils.h"
#include "Luau/BuiltinDefinitions.h"
#include "Luau/BuiltinTypeFunctions.h"
#include "Luau/NativeNames.h"
#include "Luau/Common.h"
#include "Luau/Constraint.h"
#include "Luau/ControlFlow.h"
#include "Luau/ControlFlowGraph.h"
#include "Luau/DcrLogger.h"
#include "Luau/Def.h"
#include "Luau/DenseHash.h"
#include "Luau/Instantiation2.h"
#include "Luau/IntegerModes.h"
#include "Luau/IterativeTypeVisitor.h"
#include "Luau/ModuleResolver.h"
#include "Luau/Normalize.h"
#include "Luau/NotNull.h"
#include "Luau/RecursionCounter.h"
#include "Luau/Refinement.h"
#include "Luau/Scope.h"
#include "Luau/Simplify.h"
#include "Luau/StringUtils.h"
#include "Luau/Subtyping.h"
#include "Luau/TimeTrace.h"
#include "Luau/Type.h"
#include "Luau/TypeFunction.h"
#include "Luau/TypeFunctionError.h"
#include "Luau/TypePack.h"
#include "Luau/TypeStateMap.h"
#include "Luau/TypeUtils.h"
#include "Luau/Unifier2.h"
#include "Luau/VisitType.h"

#include <algorithm>
#include <functional>
#include <memory>

LUAU_DYNAMIC_FASTINTVARIABLE(LuauConstraintGeneratorRecursionLimit, 300)

LUAU_FASTINT(LuauCheckRecursionLimit)
LUAU_FASTFLAG(DebugLuauLogSolverToJson)
LUAU_FASTFLAG(DebugLuauMagicTypes)
LUAU_FASTINTVARIABLE(LuauPrimitiveInferenceInTableLimit, 500)
LUAU_FASTFLAGVARIABLE(LuauDisallowRedefiningBuiltinTypes)
LUAU_FASTFLAG(LuauTypeFunctionStructuredErrors)
LUAU_FASTFLAG(LuwuClasses)
LUAU_FASTFLAG(DebugLuwuIntegers)
LUAU_FASTFLAG(LuwuDeclareStatements)
LUAU_FASTFLAGVARIABLE(LuauRemovePrimitiveTypeConstraintAndSubtypingUnifier)
LUAU_FLAGVERSION(LuauRemovePrimitiveTypeConstraintAndSubtypingUnifier, 2)
LUAU_FASTFLAGVARIABLE(DebugLuauCFG)
LUAU_FASTFLAG(LuwuDefaultArguments)
LUAU_FASTFLAGVARIABLE(LuwuExternTypeUseDefinitionScope)
LUAU_FASTFLAG(LuwuGenericNominals)
LUAU_FASTFLAG(DebugLuauCyclicRequireTypeInference)
LUAU_FASTFLAG(DebugLuwuUserDefinedRefinements)
// Luwu literal types: `literal<B>` in parameter and local annotations, and `V<literal<B>>` validators (in progress)
LUAU_FASTFLAGVARIABLE(DebugLuwuLiteralTypes)
LUAU_FASTFLAG(DebugLuwuTryExpressions)
LUAU_FASTFLAG(DebugLuwuBuiltinClasses)

namespace Luau
{

const AstStat* getFallthrough(const AstStat* node); // TypeInfer.cpp

// Luwu Traits (rfcs/classes/traits.md): whether `record` is a trait's
static bool isTraitRecord(const ClassDeclRecord* record)
{
    const ExternType* type = record ? get<ExternType>(follow(record->ty)) : nullptr;
    return type && type->traitInfo;
}

// Luwu Traits (rfcs/classes/traits.md): finds a `Self` in the annotations it visits
struct NamesSelf : AstVisitor
{
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a pattern is checked as what it means in plain code
    bool visitsPatternChecks() const override
    {
        return true;
    }

    bool found = false;

    bool visit(AstType* ty) override
    {
        return !found;
    }

    bool visit(AstTypePack* pack) override
    {
        return !found;
    }

    bool visit(AstTypeReference* ref) override
    {
        if (!ref->prefix && ref->name == "Self")
            found = true;
        return !found;
    }
};

// Luwu Traits (rfcs/classes/traits.md): whether `Self` in `scope` is the one a class or trait binds for itself, not a type
// the code named `Self`
static bool isOwnSelf(const Scope& scope, const ClassDeclRecord* record)
{
    std::optional<TypeFun> self = scope.lookupType("Self");
    return record && self && self->typeParams.empty() && follow(self->type) == follow(record->ty);
}

// Luwu Traits (rfcs/classes/traits.md): the function `name` that a method of `type` overrides: the one the traits it
// implements (a class) or needs (a trait) provide. Of several, the one that needs the others, as the runtime picks it. A
// trait from this module has its signature in `signatures`; one from another module is solved already.
static std::optional<TypeId> overriddenTraitFunction(
    const ExternType* type,
    const Name& name,
    const DenseHashMap<TypeId, std::map<Name, TypeId>>& signatures
)
{
    const ExternType* provider = nullptr;
    std::optional<TypeId> function;

    for (TypeId trait : type->implementedTraits)
    {
        const ExternType* traitType = get<ExternType>(follow(trait));
        if (!traitType || !traitType->traitInfo)
            continue;

        std::optional<TypeId> provided;
        const std::map<Name, TypeId>* local = signatures.find(follow(trait));
        if (auto it = local ? local->find(name) : std::map<Name, TypeId>::const_iterator{}; local && it != local->end())
            provided = it->second;
        else if (const Property* prop = findNominalMember(traitType, name); prop && prop->readTy)
            provided = follow(*prop->readTy);

        if (!provided || !get<FunctionType>(follow(*provided)))
            continue;

        if (!provider || isSubclass(traitType, provider))
        {
            provider = traitType;
            function = follow(*provided);
        }
    }

    return function;
}

// Luwu Traits (rfcs/classes/traits.md): the `...T` a function type takes, if it ends in one
static std::optional<TypePackId> variadicTailOf(const FunctionType* function)
{
    if (!function)
        return std::nullopt;

    std::optional<TypePackId> tail = flatten(function->argTypes).second;
    if (tail && get<VariadicTypePack>(follow(*tail)))
        return follow(*tail);
    return std::nullopt;
}

// Luwu Traits (rfcs/classes/traits.md): a trait's members that implementing classes don't get by their name: its expected
// constructor, its factory and its `__implemented` hook (ClassMemberName::traitAlone)
static bool belongsToTraitAlone(const std::string& name)
{
    const ClassMemberName* special = findClassMemberName(name.c_str());
    return special && special->traitAlone;
}

// Luwu Traits (rfcs/classes/traits.md): a trait's members that implementing classes don't get, with its `own` ones
static bool belongsToTraitAlone(const ExternType::TraitInfo& info, const std::string& name)
{
    return belongsToTraitAlone(name) || info.traitOnly.count(name) > 0;
}

// Luwu Traits (rfcs/classes/traits.md): whether one of a trait's members that implementing classes get needs an object:
// a field of each object, a member only objects read or a method taking `self`
static bool traitMemberNeedsObject(const AstStatClass* trait)
{
    for (const AstClassMember& member : trait->members)
    {
        const AstClassMethod* method = member.get_if<AstClassMethod>();
        const AstClassProperty* prop = member.get_if<AstClassProperty>();
        if (method && belongsToTraitAlone(method->functionName.value))
            continue;

        uint8_t bits = method ? classPlacementBits(*method) : prop ? classPlacementBits(*prop) : 0;
        if ((bits & (AstClassInherit_Classes | AstClassInherit_Objects)) == 0)
            continue;

        bool takesSelf = method && method->function->args.size > 0 && method->function->args.data[0]->name == "self";
        if ((bits & AstClassInherit_Classes) == 0 || takesSelf)
            return true;
    }
    return false;
}

// Luwu Traits (rfcs/classes/traits.md): whether one of a trait's members isn't copied onto the values of traits needing
// it: anything placed other than `inherit(traits)` or `own`, or a method taking `self`
static bool traitMemberNotOnTraits(const AstStatClass* trait)
{
    for (const AstClassMember& member : trait->members)
    {
        const AstClassMethod* method = member.get_if<AstClassMethod>();
        const AstClassProperty* prop = member.get_if<AstClassProperty>();
        if (method && belongsToTraitAlone(method->functionName.value))
            continue;

        uint8_t bits = method ? classPlacementBits(*method) : prop ? classPlacementBits(*prop) : 0;
        if ((bits & (AstClassInherit_Classes | AstClassInherit_Objects | AstClassInherit_Traits)) == 0)
            continue;

        bool takesSelf = method && method->function->args.size > 0 && method->function->args.data[0]->name == "self";
        if ((bits & AstClassInherit_Traits) == 0 || takesSelf)
            return true;
    }
    return false;
}

// Luwu Traits (rfcs/classes/traits.md): the map of a class's member types that has the members of this placement. A static
// member may share its name with an object field, and a trait's scoped member with an unscoped one, so those have
// separate maps.
static DenseHashMap<AstName, TypeId>& memberTypesFor(
    bool classOnly,
    bool scoped,
    DenseHashMap<AstName, TypeId>& memberTypes,
    DenseHashMap<AstName, TypeId>& staticMemberTypes,
    DenseHashMap<AstName, TypeId>& scopedMemberTypes
)
{
    if (scoped)
        return scopedMemberTypes;

    return classOnly ? staticMemberTypes : memberTypes;
}

// The class or trait value of the object type `objectType`, or nullptr
static ExternType* classValueTypeOf(const ExternType* objectType)
{
    if (!objectType->relation)
        return nullptr;

    const Klass* klass = get_if<Klass>(&*objectType->relation);
    return klass ? getMutable<ExternType>(follow(klass->ty)) : nullptr;
}

// Luwu Traits (rfcs/classes/traits.md): whether only the class or trait value reads a member, as written: `static`, or a
// pattern with `own` or `classes` and no `objects`. Such a member may share an object field's name.
static bool writtenClassOnly(AstClassMemberPlacement placement, const AstClassInheritPattern* pattern)
{
    if (!pattern)
        return placement == AstClassMemberPlacement::Static;

    bool onValue = (pattern->bits & (AstClassInherit_Own | AstClassInherit_Classes)) != 0;
    return onValue && (pattern->bits & AstClassInherit_Objects) == 0;
}

// Luwu Traits (rfcs/classes/traits.md): whether the declaring value reads a member: a trait's when its placement has `own`,
// a class's when it has `own` or `classes`
static bool onDeclaringValue(const AstStatClass* decl, uint8_t bits)
{
    uint8_t words = decl->isTrait ? AstClassInherit_Own : AstClassInherit_Own | AstClassInherit_Classes;
    return (bits & words) != 0;
}


// Luwu Traits (rfcs/classes/traits.md): whether a trait defines a member `name` that its own value reads (`own`)
static bool definesOwnMember(const AstStatClass* trait, const std::string& name)
{
    for (const AstClassMember& member : trait->members)
    {
        const AstClassProperty* prop = member.get_if<AstClassProperty>();
        const AstClassMethod* method = member.get_if<AstClassMethod>();
        bool expected = prop ? prop->expectLocation.has_value() : method->expectLocation.has_value();
        const char* memberName = prop ? prop->name.value : method->functionName.value;
        uint8_t bits = prop ? classPlacementBits(*prop) : classPlacementBits(*method);

        if (!expected && name == memberName && (bits & AstClassInherit_Own))
            return true;
    }

    return false;
}

// Luwu Traits (rfcs/classes/traits.md): where a class or trait declares a member `name` it provides, rather than expects
static std::optional<Location> providedMemberLocation(const AstStatClass* decl, const std::string& name)
{
    for (const AstClassMember& member : decl->members)
    {
        const AstClassProperty* prop = member.get_if<AstClassProperty>();
        if (prop && !prop->expectLocation && !prop->qualifiedTrait && name == prop->name.value)
            return prop->nameLocation;

        const AstClassMethod* method = member.get_if<AstClassMethod>();
        if (method && !method->expectLocation && !method->qualifiedTrait && name == method->functionName.value)
            return method->nameLocation;
    }

    return std::nullopt;
}

// Luwu Traits (rfcs/classes/traits.md): whether objects can read a class's or trait's function. A method is shared and a
// function without `self` static, unless it says otherwise; a metamethod is found on its own.
static bool isClassFunctionReadableThroughObjects(const AstClassMethod& method)
{
    return !method.scopedLocation && (classPlacementBits(method) & AstClassInherit_Objects) != 0;
}

// Luwu Traits (rfcs/classes/traits.md): whether a method leaves out a parameter or return annotation, which an overridden
// function can fill in
static bool hasUnannotatedSignature(AstExprFunction* fn)
{
    if (!fn->returnAnnotation)
        return true;

    for (AstLocal* arg : fn->args)
    {
        if (!arg->annotation && arg->name != "self")
            return true;
    }

    return fn->vararg && !fn->varargAnnotation;
}

// Luwu Traits (rfcs/classes/traits.md): whether an annotation names `Self`
static bool typeNamesSelf(AstType* annotation)
{
    NamesSelf names;
    annotation->visit(&names);
    return names.found;
}

// Luwu Traits (rfcs/classes/traits.md): whether a function's parameter or return annotations name `Self`
static bool signatureNamesSelf(AstExprFunction* fn)
{
    NamesSelf names;
    for (AstLocal* arg : fn->args)
    {
        if (arg->annotation)
            arg->annotation->visit(&names);
    }
    if (fn->varargAnnotation)
        fn->varargAnnotation->visit(&names);
    if (fn->returnAnnotation)
        fn->returnAnnotation->visit(&names);

    return names.found;
}

// Luwu doc references: the first table or function type written as an argument of a user-defined type function call
// (`Freeze<{ ... }>`), or null
static AstType* typeFunctionLiteralArgument(const Scope& scope, AstType* annotation)
{
    AstTypeReference* call = annotation->as<AstTypeReference>();
    if (!call || call->prefix || call->parameters.size == 0)
        return nullptr;

    std::optional<TypeFun> callee = scope.lookupType(call->name.value);
    const TypeFunctionInstanceType* function = callee ? get<TypeFunctionInstanceType>(follow(callee->type)) : nullptr;
    if (!function || !function->userFuncData.definition)
        return nullptr;

    for (const AstTypeOrPack& param : call->parameters)
    {
        if (param.type && (param.type->is<AstTypeTable>() || param.type->is<AstTypeFunction>()))
            return param.type;
    }

    return nullptr;
}

// Luwu Push and Pop Operators (rfcs/push-pop-operators.md)
static bool isPushOrPopMetamethod(const Name& name)
{
    return name == "__push" || name == "__pop";
}

// Luwu literal types: the `literal<B>` a parameter annotation is, or has among its type arguments (`V<..., literal<B>, ...>`)
static AstTypeReference* findLiteralReference(const Scope& scope, AstType* annotation)
{
    AstTypeReference* outer = annotation->as<AstTypeReference>();
    if (!outer)
        return nullptr;

    if (isLiteralTypeReference(scope, outer))
        return outer;

    for (const AstTypeOrPack& param : outer->parameters)
    {
        AstTypeReference* inner = param.type ? param.type->as<AstTypeReference>() : nullptr;
        if (inner && isLiteralTypeReference(scope, inner))
            return inner;
    }

    return nullptr;
}

std::optional<ConstraintGenerator::ResolvedLiteral> ConstraintGenerator::literalOfType(TypeId ty)
{
    if (!FFlag::DebugLuwuLiteralTypes)
        return std::nullopt;

    ty = follow(ty);
    if (const GenericType* generic = get<GenericType>(ty); generic && generic->literalBase)
        return ConstraintGenerator::ResolvedLiteral{generic->literalBase, ty, nullptr};

    // A validator is still an alias expansion while constraints are generated, and a type function once expanded
    const std::vector<TypeId>* arguments = nullptr;
    if (const TypeFunctionInstanceType* instance = get<TypeFunctionInstanceType>(ty))
        arguments = &instance->typeArguments;
    else if (const PendingExpansionType* pending = get<PendingExpansionType>(ty))
        arguments = &pending->typeArguments;
    if (!arguments)
        return std::nullopt;

    for (TypeId arg : *arguments)
    {
        const GenericType* generic = get<GenericType>(follow(arg));
        if (generic && generic->literalBase)
            return ConstraintGenerator::ResolvedLiteral{generic->literalBase, follow(arg), ty};
    }

    return std::nullopt;
}

// Luwu literal types: where `literal<B>` doesn't work yet, which is everywhere but the annotation of a parameter, a local
// or a table field, and the type arguments of a validator there
static const char* literalNotSupportedHereMessage()
{
    return "literal<T> only works in parameter, local, table field and type alias annotations, like "
           "'name: Validate<literal<string>>'";
}

// Luwu literal types: a union with two literal members could check a literal two ways
static const char* const kOneLiteralMemberMessage = "A union can have only one literal<T> member: two would check a literal two ways";

// Luwu literal types: the variadic type of `...: T`, which is where a variadic parameter's annotation is
static AstType* variadicParameterAnnotation(AstTypePack* tail)
{
    AstTypePackVariadic* variadic = tail ? tail->as<AstTypePackVariadic>() : nullptr;
    return variadic ? variadic->variadicType : nullptr;
}

static bool isValidClassMetamethod(const Name& name)
{
    const ClassMemberName* special = findClassMemberName(name.c_str());
    return (special && special->kind == ClassMemberNameKind::Metamethod) || isPushOrPopMetamethod(name);
}

static std::optional<AstExpr*> matchRequire(const AstExprCall& call)
{
    const char* require = "require";

    if (call.args.size != 1)
        return std::nullopt;

    const AstExprGlobal* funcAsGlobal = call.func->as<AstExprGlobal>();
    if (!funcAsGlobal || funcAsGlobal->name != require)
        return std::nullopt;

    if (call.args.size != 1)
        return std::nullopt;

    return call.args.data[0];
}

// Whether `local` is assigned anywhere in the tree a visit starts from, by `=`, a compound assignment or a function
// statement
struct LocalAssignmentFinder : AstVisitor
{
    const AstLocal* local;
    bool assigned = false;

    explicit LocalAssignmentFinder(const AstLocal* local)
        : local(local)
    {
    }

    void check(const AstExpr* target)
    {
        const AstExprLocal* name = target->as<AstExprLocal>();
        if (name && name->local == local)
            assigned = true;
    }

    bool visit(AstStatAssign* node) override
    {
        for (AstExpr* var : node->vars)
            check(var);
        return !assigned;
    }

    bool visit(AstStatCompoundAssign* node) override
    {
        check(node->var);
        return !assigned;
    }

    bool visit(AstStatOkAssign* node) override
    {
        check(node->var);
        return !assigned;
    }

    bool visit(AstStatFunction* node) override
    {
        check(node->name);
        return !assigned;
    }

    bool visit(AstNode* node) override
    {
        return !assigned;
    }
};

// Luwu exhaustive fallthrough: adds to `branches` each statement that `getFallthrough` can hand back for `stat` because
// it may run none of its branches. An `if` without an `else` maps to the `if` that starts its `elseif` chain, which is
// `chainHead` when `stat` is an `elseif`.
static void findTailBranches(const AstStat* stat, const AstStatIf* chainHead, DenseHashMap<const AstStat*, const AstStatIf*>& branches)
{
    if (const AstStatBlock* block = stat->as<AstStatBlock>())
    {
        if (block->body.size != 0)
            findTailBranches(block->body.data[block->body.size - 1], nullptr, branches);
    }
    else if (const AstStatIf* ifStatement = stat->as<AstStatIf>())
    {
        const AstStatIf* head = chainHead ? chainHead : ifStatement;
        findTailBranches(ifStatement->thenbody, nullptr, branches);

        if (!ifStatement->elsebody)
            branches[ifStatement] = head;
        else if (ifStatement->elsebody->is<AstStatIf>())
            findTailBranches(ifStatement->elsebody, head, branches);
        else
            findTailBranches(ifStatement->elsebody, nullptr, branches);
    }
    else if (const AstStatRepeat* repeat = stat->as<AstStatRepeat>())
    {
        findTailBranches(repeat->body, nullptr, branches);
    }
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a `match` without a catch-all arm
    else if (const AstStatMatch* match = stat->as<AstStatMatch>())
    {
        for (const AstMatchArm& arm : match->arms)
            findTailBranches(arm.body, nullptr, branches);

        if (!matchesEveryValue(match->arms))
            branches[match] = nullptr;
    }
}

// Luwu exhaustive fallthrough: the locals a condition tests directly. A local only read through a field (`t.kind`) or
// inside a function doesn't count.
struct TestedLocalFinder : AstVisitor
{
    std::vector<const AstExprLocal*> locals;

    bool visit(AstExprLocal* node) override
    {
        locals.push_back(node);
        return false;
    }

    bool visit(AstExprIndexName* node) override
    {
        return false;
    }

    bool visit(AstExprIndexExpr* node) override
    {
        return false;
    }

    bool visit(AstExprFunction* node) override
    {
        return false;
    }
};

// Luwu exhaustive fallthrough: the locals the conditions of an `elseif` chain test, from `head` to the `if` without an `else`
static std::vector<DefId> chainTestedLocals(const DataFlowGraph& dfg, const AstStatIf* head)
{
    TestedLocalFinder finder;
    for (const AstStatIf* link = head; link; link = link->elsebody ? link->elsebody->as<AstStatIf>() : nullptr)
        link->condition->visit(&finder);

    std::vector<DefId> tested;
    for (const AstExprLocal* local : finder.locals)
    {
        if (std::optional<DefId> def = dfg.getDefOptional(local))
            tested.push_back(*def);
    }

    return tested;
}

// Luwu exhaustive fallthrough: the local a `match` statement's arms test
static std::vector<DefId> matchSubjectDefs(const DataFlowGraph& dfg, const AstMatchSubject& subject)
{
    if (subject.declaration && subject.local)
        return {dfg.getDef(subject.local)};

    if (std::optional<DefId> def = subject.value ? dfg.getDefOptional(subject.value) : std::nullopt)
        return {*def};

    return {};
}

// The `require(...)` call that `local` is declared with by a statement of `block`, if it is
static const AstExprCall* requireInitializer(AstStatBlock* block, const AstLocal* local)
{
    for (AstStat* statement : block->body)
    {
        const AstStatLocal* declaration = statement->as<AstStatLocal>();
        if (!declaration)
            continue;

        for (size_t i = 0; i < declaration->vars.size && i < declaration->values.size; ++i)
        {
            if (declaration->vars.data[i] != local)
                continue;

            const AstExprCall* call = declaration->values.data[i]->as<AstExprCall>();
            if (call && matchRequire(*call))
                return call;
            return nullptr;
        }
    }
    return nullptr;
}

// Luwu forwarded module types: the path of the module a module root returns unchanged, if it does. That's
// `return require(path)`, or `return m` for an `m` declared by `local m = require(path)` and never assigned again.
static std::optional<AstExpr*> forwardedRequirePath(AstStatBlock* block)
{
    if (block->body.size == 0)
        return std::nullopt;

    const AstStatReturn* ret = block->body.data[block->body.size - 1]->as<AstStatReturn>();
    if (!ret || ret->list.size != 1)
        return std::nullopt;

    AstExpr* value = ret->list.data[0];
    while (const AstExprGroup* group = value->as<AstExprGroup>())
        value = group->expr;

    if (const AstExprCall* call = value->as<AstExprCall>())
        return matchRequire(*call);

    const AstExprLocal* returned = value->as<AstExprLocal>();
    if (!returned)
        return std::nullopt;

    const AstExprCall* initializer = requireInitializer(block, returned->local);
    if (!initializer)
        return std::nullopt;

    LocalAssignmentFinder finder{returned->local};
    block->visit(&finder);
    if (finder.assigned)
        return std::nullopt;
    return matchRequire(*initializer);
}


namespace
{

Checkpoint checkpoint(const ConstraintGenerator* cg)
{
    if (FFlag::DebugLuauCyclicRequireTypeInference)
        return Checkpoint{cg->cgraph->constraints.size()};
    return Checkpoint{cg->constraints.size()};
}

template<typename F>
void forEachConstraint(const Checkpoint& start, const Checkpoint& end, const ConstraintGenerator* cg, F f)
{
    if (FFlag::DebugLuauCyclicRequireTypeInference)
    {
        for (size_t i = start.offset; i < end.offset; ++i)
        {
            f(cg->cgraph->constraints[i]);
        }
    }
    else
    {
        for (size_t i = start.offset; i < end.offset; ++i)
        {
            f(cg->constraints[i]);
        }
    }
}

// Luwu: upstream gives function bodies a second version of this, `addAllAsDependenciesAndChainReturns` ("HACK!! TODO
// clip"). It also makes each `return` wait for the one before it so that the first `return` decides the function's type.
// Luwu joins a function's returns (ConstraintSolver::dispatchInferredReturn) and doesn't need them in order.

/**
 * For all constraints [C] from [start] to [end], block dispatching
 * [target] on [C].
 */
LUAU_NOINLINE void addAllAsDependencies(const Checkpoint& start, const Checkpoint& end, const ConstraintGenerator* cg, NotNull<Constraint> target)
{
    forEachConstraint(
        start,
        end,
        cg,
        [cg, target](const ConstraintPtr& ptr)
        {
            cg->cgraph->addDependencyOf(ptr.get(), target);
        }
    );
}

/**
 * For all constraints [C] from [start] to [end], block dispatching
 * [C] on [target].
 */
LUAU_NOINLINE void addAllAsReverseDependencies(
    const Checkpoint& start,
    const Checkpoint& end,
    const ConstraintGenerator* cg,
    NotNull<Constraint> target
)
{
    forEachConstraint(
        start,
        end,
        cg,
        [cg, target](const ConstraintPtr& ptr)
        {
            cg->cgraph->addDependencyOf(target, ptr.get());
        }
    );
}

// Luwu: the shape of `fn`'s returns if its return type is inferred from them. A function with one `return` takes that
// return's type as it is and needs none.
std::optional<ConstraintGenerator::ReturnShape> inferredReturnShape(const AstExprFunction* fn)
{
    if (fn->returnAnnotation)
        return std::nullopt;

    std::vector<AstStatReturn*> returns = findOwnReturns(fn);
    if (returns.size() < 2)
        return std::nullopt;

    // Which positions some `return` gives a cast to `any`, and which a value of its own. A call or `...` at the end gives
    // values at its position and every one after it.
    size_t positions = 0;
    for (AstStatReturn* ret : returns)
        positions = std::max(positions, size_t(ret->list.size));
    if (positions == 0)
        return std::nullopt;

    std::vector<bool> casts(positions, false);
    std::vector<bool> ownValues(positions, false);
    for (AstStatReturn* ret : returns)
    {
        for (size_t i = 0; i < ret->list.size; ++i)
        {
            AstExpr* value = ret->list.data[i];
            if (isAnyCast(value))
            {
                casts[i] = true;
                continue;
            }

            bool givesTheRest = i + 1 == ret->list.size && (value->is<AstExprCall>() || value->is<AstExprVarargs>());
            for (size_t j = i; j < (givesTheRest ? positions : i + 1); ++j)
                ownValues[j] = true;
        }
    }

    ConstraintGenerator::ReturnShape shape;
    shape.ignoredAnyCasts.resize(positions);
    for (size_t i = 0; i < positions; ++i)
        shape.ignoredAnyCasts[i] = casts[i] && ownValues[i];
    return shape;
}

// Luwu: `exprTypes`, the values of `ret`, with each `x :: any` the shape ignores replaced by `never` so it adds nothing to
// the join
TypePackId withoutAnyCasts(
    NotNull<TypeArena> arena,
    NotNull<BuiltinTypes> builtinTypes,
    const ConstraintGenerator::ReturnShape& shape,
    AstStatReturn* ret,
    TypePackId exprTypes
)
{
    auto [values, tail] = flatten(exprTypes);
    bool replaced = false;
    for (size_t i = 0; i < ret->list.size && i < values.size() && i < shape.ignoredAnyCasts.size(); ++i)
    {
        if (shape.ignoredAnyCasts[i] && isAnyCast(ret->list.data[i]))
        {
            values[i] = builtinTypes->neverType;
            replaced = true;
        }
    }

    if (!replaced)
        return exprTypes;
    return arena->addTypePack(TypePack{std::move(values), tail});
}

struct HasFreeType : TypeOnceVisitor
{
    bool result = false;

    HasFreeType()
        : TypeOnceVisitor("TypeOnceVisitor", /* skipBoundTypes */ true)
    {
    }

    bool visit(TypeId ty) override
    {
        if (result || ty->persistent)
            return false;
        return true;
    }

    bool visit(TypePackId tp) override
    {
        if (result)
            return false;
        return true;
    }

    bool visit(TypeId ty, const ExternType&) override
    {
        return false;
    }

    bool visit(TypeId ty, const FreeType&) override
    {
        result = true;
        return false;
    }

    bool visit(TypePackId ty, const FreeTypePack&) override
    {
        result = true;
        return false;
    }
};

bool hasFreeType(TypeId ty)
{
    HasFreeType hft{};
    hft.traverse(ty);
    return hft.result;
}

struct GlobalNameCollector : public AstVisitor
{
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a pattern is checked as what it means in plain code
    bool visitsPatternChecks() const override
    {
        return true;
    }

    DenseHashSet<AstName> names;

    GlobalNameCollector()
        : names(AstName())
    {
    }

    bool visit(AstExprGlobal* node) override
    {
        names.insert(node->name);
        return true;
    }
};

// Luwu: backported from upstream 0.734 (`LuauUdtfPopulateEnv`), unflagged here because it is a bug fix. A type function
// refers to the other type functions in its block (itself included) as globals. This gives each such use the
// function's type, so a call to one is typed rather than `*error-type*`, which would hide mistakes in what is done
// with its result.
struct TypeFunctionEnvGlobalBinder : AstVisitor
{
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a pattern is checked as what it means in plain code
    bool visitsPatternChecks() const override
    {
        return true;
    }

    NotNull<Scope> environmentScope;
    NotNull<const DataFlowGraph> dfg;
    // The type function whose body is being visited, and whether the visit is inside one of its `for ... in` headers.
    AstName current;
    bool inLoopHeader = false;

    TypeFunctionEnvGlobalBinder(NotNull<Scope> environmentScope, NotNull<const DataFlowGraph> dfg)
        : environmentScope(environmentScope)
        , dfg(dfg)
    {
    }

    bool visit(AstExprGlobal* global) override
    {
        // A type function used as its own loop's iterator (`for _, x in f(t) do`) keeps `*error-type*`. The loop waits on
        // the call, the call on the function's type, and that type on the whole body, loop included, so binding it here
        // leaves the solver stuck ("outstanding free or blocked type"). Upstream binds it and doesn't get stuck, but its
        // loop variable ends up untyped all the same.
        if (inLoopHeader && global->name == current)
            return true;

        if (auto ty = environmentScope->lookup(global->name))
            environmentScope->lvalueTypes[dfg->getDef(global)] = *ty;

        return true;
    }

    bool visit(AstStatForIn* forIn) override
    {
        bool wasInLoopHeader = inLoopHeader;
        inLoopHeader = true;
        for (AstExpr* value : forIn->values)
            value->visit(this);
        inLoopHeader = wasInLoopHeader;

        forIn->body->visit(this);
        return false;
    }
};

// Luwu Classes (rfcs/classes): where a field default or trait argument can see the primary constructor's parameters.
// The end column is included so a cursor right after the last character still finds the scope.
Location initializerExpressionLocation(const AstExpr* expr)
{
    return Location{expr->location.begin, Position{expr->location.end.line, expr->location.end.column + 1}};
}

} // namespace

ConstraintGenerator::ConstraintGenerator(
    ModulePtr module,
    NotNull<Normalizer> normalizer,
    NotNull<TypeFunctionRuntime> typeFunctionRuntime,
    NotNull<ModuleResolver> moduleResolver,
    NotNull<BuiltinTypes> builtinTypes,
    NotNull<InternalErrorReporter> ice,
    ScopePtr globalScope,
    ScopePtr typeFunctionScope,
    std::function<void(const ModuleName&, const ScopePtr&)> prepareModuleScope,
    DcrLogger* logger,
    NotNull<DataFlowGraph> dfg,
    std::vector<RequireCycle> requireCycles,
    NotNull<ConstraintGraph> cgraph,
    CFG::TypeStateMap* typestate
)
    : module(module)
    , builtinTypes(builtinTypes)
    , arena(normalizer->arena)
    , rootScope(nullptr)
    , dfg(dfg)
    , normalizer(normalizer)
    , typeFunctionRuntime(typeFunctionRuntime)
    , moduleResolver(moduleResolver)
    , ice(ice)
    , globalScope(std::move(globalScope))
    , typeFunctionScope(std::move(typeFunctionScope))
    , prepareModuleScope(std::move(prepareModuleScope))
    , requireCycles(std::move(requireCycles))
    , logger(logger)
    , cgraph(cgraph)
    , typestate(typestate)
{
    LUAU_ASSERT(module);
}

ConstraintSet ConstraintGenerator::run(AstStatBlock* block)
{
    visitModuleRoot(block);

    if (FFlag::DebugLuauCyclicRequireTypeInference)
        return ConstraintSet{NotNull{rootScope}, {}, {}, DenseHashMap<Scope*, TypeId>{nullptr}, std::move(errors)};
    return ConstraintSet{NotNull{rootScope}, std::move(constraints), std::move(freeTypes), std::move(scopeToFunction), std::move(errors)};
}

ConstraintSet ConstraintGenerator::runOnFragment(const ScopePtr& resumeScope, AstStatBlock* block)
{
    visitFragmentRoot(resumeScope, block);

    if (FFlag::DebugLuauCyclicRequireTypeInference)
        return ConstraintSet{NotNull{rootScope}, {}, {}, DenseHashMap<Scope*, TypeId>{nullptr}, std::move(errors)};
    return ConstraintSet{NotNull{rootScope}, std::move(constraints), std::move(freeTypes), std::move(scopeToFunction), std::move(errors)};
}

void ConstraintGenerator::visitModuleRoot(AstStatBlock* block)
{
    LUAU_TIMETRACE_SCOPE("ConstraintGenerator::visitModuleRoot", "Typechecking");

    LUAU_ASSERT(scopes.empty());
    LUAU_ASSERT(rootScope == nullptr);
    ScopePtr scope = std::make_shared<Scope>(globalScope);
    rootScope = scope.get();
    scopes.emplace_back(block->location, scope);
    rootScope->location = block->location;
    module->astScopes[block] = NotNull{scope.get()};

    interiorFreeTypes.emplace_back();

    // Create module-local scope for the type function environment
    ScopePtr localTypeFunctionScope = std::make_shared<Scope>(typeFunctionScope);
    localTypeFunctionScope->location = block->location;
    typeFunctionRuntime->rootScope = localTypeFunctionScope;

    rootScope->returnType = freshTypePack(scope, Polarity::Positive);
    TypeId moduleFnTy = arena->addType(FunctionType{TypeLevel{}, builtinTypes->anyTypePack, rootScope->returnType});

    if (declaresFileGlobals())
        hoistDeclarations(block);

    prepopulateGlobalScope(scope, block);

    // A declared global has its declared type, so an assignment to it must not become its type the way an
    // assignment to an undeclared global does.
    for (const auto& [name, _] : hoistedDeclarations)
        uninitializedGlobals.erase(name);

    Checkpoint start = checkpoint(this);

    ControlFlow cf = visitBlockWithoutChildScope(scope, block);
    if (cf == ControlFlow::None)
        addConstraint(scope, block->location, PackSubtypeConstraint{builtinTypes->emptyTypePack, rootScope->returnType});

    forwardRequiredTypes(block);

    Checkpoint end = checkpoint(this);

    TypeId result = arena->addType(BlockedType{});
    // Luwu: `noGenerics` is set by name. Luwu's fields come before it in GeneralizationConstraint, so a positional
    // initializer sets one of those instead, and the module's free types escape as unbound generics (`leaky_generics`).
    GeneralizationConstraint moduleGeneralization{result, moduleFnTy};
    moduleGeneralization.noGenerics = true;
    NotNull<Constraint> genConstraint = addConstraint(scope, block->location, std::move(moduleGeneralization));

    scope->interiorFreeTypes = std::move(interiorFreeTypes.back().types);
    scope->interiorFreeTypePacks = std::move(interiorFreeTypes.back().typePacks);

    getMutable<BlockedType>(result)->setOwner(genConstraint);

    addAllAsDependencies(start, end, this, genConstraint);

    interiorFreeTypes.pop_back();

    if (!FFlag::DebugLuauCFG)
        fillInInferredBindings(scope, block);

    if (logger)
        logger->captureGenerationModule(module);

    for (const auto& [ty, domain] : localTypes)
    {
        // FIXME: This isn't the most efficient thing.
        TypeId domainTy = builtinTypes->neverType;
        for (TypeId d : domain)
        {
            d = follow(d);
            if (d == ty)
                continue;
            domainTy = simplifyUnion(scope, Location{}, domainTy, d);
        }

        LUAU_ASSERT(get<BlockedType>(ty));
        asMutable(ty)->ty.emplace<BoundType>(domainTy);
    }

    for (TypeId ty : unionsToSimplify)
        addConstraint(scope, block->location, SimplifyConstraint{ty});
}

// Luwu forwarded module types: a module whose root returns another module's value unchanged (`return require(path)`)
// exports that module's types as well. A link file then needs nothing more. A type the forwarding module exports
// itself wins over a forwarded one of the same name. Upstream exports only the types a module declares.
void ConstraintGenerator::forwardRequiredTypes(AstStatBlock* block)
{
    std::optional<AstExpr*> path = forwardedRequirePath(block);
    if (!path)
        return;

    std::optional<ModuleInfo> moduleInfo = moduleResolver->resolveModuleInfo(module->name, **path);
    if (!moduleInfo)
        return;

    // a module in a require cycle with this one isn't checked yet
    for (const RequireCycle& cycle : requireCycles)
    {
        if (!cycle.path.empty() && cycle.path.front() == moduleInfo->name)
            return;
    }

    ModulePtr required = moduleResolver->getModule(moduleInfo->name);
    if (!required)
        return;

    module->forwardedTypeBindings = required->exportedTypeBindings;
}

void ConstraintGenerator::visitFragmentRoot(const ScopePtr& resumeScope, AstStatBlock* block)
{
    // We prepopulate global data in the resumeScope to avoid writing data into the old modules scopes
    prepopulateGlobalScopeForFragmentTypecheck(globalScope, resumeScope, block);
    // Pre
    interiorFreeTypes.emplace_back();
    visitBlockWithoutChildScope(resumeScope, block);
    // Post
    interiorFreeTypes.pop_back();

    if (!FFlag::DebugLuauCFG)
        fillInInferredBindings(resumeScope, block);

    if (logger)
        logger->captureGenerationModule(module);

    for (const auto& [ty, domain] : localTypes)
    {
        // FIXME: This isn't the most efficient thing.
        TypeId domainTy = builtinTypes->neverType;
        for (TypeId d : domain)
        {
            d = follow(d);
            if (d == ty)
                continue;
            domainTy = simplifyUnion(resumeScope, resumeScope->location, domainTy, d);
        }

        LUAU_ASSERT(get<BlockedType>(ty));
        asMutable(ty)->ty.emplace<BoundType>(domainTy);
    }
}


TypeId ConstraintGenerator::freshType(const ScopePtr& scope, Polarity polarity)
{
    const TypeId ft = Luau::freshType(arena, builtinTypes, scope.get(), polarity);
    interiorFreeTypes.back().types.push_back(ft);
    if (FFlag::DebugLuauCyclicRequireTypeInference)
        cgraph->freeTypes.insert(ft);
    else
        freeTypes.insert(ft);
    return ft;
}

TypePackId ConstraintGenerator::freshTypePack(const ScopePtr& scope, Polarity polarity)
{
    FreeTypePack f{scope.get(), polarity};
    TypePackId result = arena->addTypePack(TypePackVar{std::move(f)});
    interiorFreeTypes.back().typePacks.push_back(result);
    return result;
}

TypePackId ConstraintGenerator::addTypePack(std::vector<TypeId> head, std::optional<TypePackId> tail)
{
    if (head.empty())
    {
        if (tail)
            return *tail;
        else
            return builtinTypes->emptyTypePack;
    }
    else
        return arena->addTypePack(TypePack{std::move(head), tail});
}

ScopePtr ConstraintGenerator::childScope(AstNode* node, const ScopePtr& parent)
{
    ScopePtr scope = childScope(node->location, parent);
    module->astScopes[node] = scope.get();

    return scope;
}

// Luwu: a scope for part of a node, such as the rest of a `match`'s arms, which no AstNode spans
ScopePtr ConstraintGenerator::childScope(const Location& location, const ScopePtr& parent)
{
    auto scope = std::make_shared<Scope>(parent);
    scopes.emplace_back(location, scope);
    scope->location = location;

    scope->returnType = parent->returnType;
    scope->varargPack = parent->varargPack;

    parent->children.emplace_back(scope.get());

    return scope;
}

std::optional<TypeId> ConstraintGenerator::lookup(const ScopePtr& scope, Location location, DefId def, bool prototype)
{
    if (get<Cell>(def))
        return scope->lookup(def);
    if (auto phi = get<Phi>(def))
    {
        if (auto found = scope->lookup(def))
            return *found;
        else if (!prototype && phi->operands.size() == 1)
            return lookup(scope, location, phi->operands.at(0), prototype);
        else if (!prototype)
            return std::nullopt;

        TypeId res = builtinTypes->neverType;

        for (DefId operand : phi->operands)
        {
            // `scope->lookup(operand)` may return nothing because we only bind a type to that operand
            // once we've seen that particular `DefId`. In this case, we need to prototype those typeArguments
            // and use those at a later time.
            std::optional<TypeId> ty = lookup(scope, location, operand, /*prototype*/ false);
            if (!ty)
            {
                ty = arena->addType(BlockedType{});
                localTypes.try_insert(*ty, {});
                rootScope->lvalueTypes[operand] = *ty;
            }

            res = makeUnion(scope, location, res, *ty);
        }

        scope->lvalueTypes[def] = res;
        return res;
    }
    else
        ice->ice("ConstraintGenerator::lookup is inexhaustive?");
}

TypeId ConstraintGenerator::resolveRHSType(const ScopePtr& scope, Location location, AstExpr* expr)
{
    LUAU_ASSERT(FFlag::DebugLuauCFG);
    TypeId ty = typestate->getRHSType(expr);
    LUAU_ASSERT(ty);
    ty = follow(ty);
    if (auto c = typestate->getOptionalConstraint(ty))
    {
        auto oc = addConstraint(scope, location, std::move(*c));
        if (auto bt = getMutable<BlockedType>(ty))
            bt->setOwner(oc.get());
    }

    return ty;
}

TypeId ConstraintGenerator::resolveLHSType(const ScopePtr& scope, Location location, const CFG::LValue& lv)
{
    LUAU_ASSERT(FFlag::DebugLuauCFG);
    TypeId ty = typestate->getLHSType(lv);
    LUAU_ASSERT(ty);
    ty = follow(ty);
    if (auto c = typestate->getOptionalConstraint(ty))
    {
        auto oc = addConstraint(scope, location, std::move(*c));
        if (auto bt = getMutable<BlockedType>(ty))
            bt->setOwner(oc.get());
    }

    return ty;
}

NotNull<Constraint> ConstraintGenerator::addConstraint(const ScopePtr& scope, const Location& location, ConstraintV cv)
{
    if (FFlag::DebugLuauCyclicRequireTypeInference)
        return NotNull{cgraph->constraints.emplace_back(new Constraint{NotNull{scope.get()}, location, std::move(cv)}).get()};
    return NotNull{constraints.emplace_back(new Constraint{NotNull{scope.get()}, location, std::move(cv)}).get()};
}

NotNull<Constraint> ConstraintGenerator::addConstraint(const ScopePtr& scope, std::unique_ptr<Constraint> c)
{
    if (FFlag::DebugLuauCyclicRequireTypeInference)
        return NotNull{cgraph->constraints.emplace_back(std::move(c)).get()};
    return NotNull{constraints.emplace_back(std::move(c)).get()};
}

void ConstraintGenerator::unionRefinements(
    const ScopePtr& scope,
    Location location,
    const RefinementContext& lhs,
    const RefinementContext& rhs,
    RefinementContext& dest,
    std::vector<ConstraintV>* constraints
)
{
    const auto intersect = [&](const std::vector<TypeId>& types)
    {
        if (1 == types.size())
            return types[0];
        else if (2 == types.size())
            return makeIntersect(scope, location, types[0], types[1]);

        return arena->addType(IntersectionType{types});
    };

    for (auto& [def, partition] : lhs)
    {
        auto rhsIt = rhs.find(def);
        if (rhsIt == rhs.end())
            continue;

        LUAU_ASSERT(!partition.discriminantTypes.empty());
        LUAU_ASSERT(!rhsIt->second.discriminantTypes.empty());

        TypeId leftDiscriminantTy = partition.discriminantTypes.size() == 1 ? partition.discriminantTypes[0] : intersect(partition.discriminantTypes);

        TypeId rightDiscriminantTy =
            rhsIt->second.discriminantTypes.size() == 1 ? rhsIt->second.discriminantTypes[0] : intersect(rhsIt->second.discriminantTypes);

        dest.insert(def, {});
        dest.get(def)->discriminantTypes.push_back(makeUnion(scope, location, leftDiscriminantTy, rightDiscriminantTy));
        dest.get(def)->shouldAppendNilType |= partition.shouldAppendNilType || rhsIt->second.shouldAppendNilType;
    }
}

void ConstraintGenerator::computeRefinement(
    const ScopePtr& scope,
    Location location,
    RefinementId refinement,
    RefinementContext* refis,
    bool sense,
    bool eq,
    std::vector<ConstraintV>* constraints
)
{
    if (!refinement)
        return;
    else if (auto variadic = get<Variadic>(refinement))
    {
        for (RefinementId refi : variadic->refinements)
            computeRefinement(scope, location, refi, refis, sense, eq, constraints);
    }
    else if (auto negation = get<Negation>(refinement))
        return computeRefinement(scope, location, negation->refinement, refis, !sense, eq, constraints);
    else if (auto conjunction = get<Conjunction>(refinement))
    {
        RefinementContext lhsRefis;
        RefinementContext rhsRefis;

        computeRefinement(scope, location, conjunction->lhs, sense ? refis : &lhsRefis, sense, eq, constraints);
        computeRefinement(scope, location, conjunction->rhs, sense ? refis : &rhsRefis, sense, eq, constraints);

        if (!sense)
            unionRefinements(scope, location, lhsRefis, rhsRefis, *refis, constraints);
    }
    else if (auto disjunction = get<Disjunction>(refinement))
    {
        RefinementContext lhsRefis;
        RefinementContext rhsRefis;

        computeRefinement(scope, location, disjunction->lhs, sense ? &lhsRefis : refis, sense, eq, constraints);
        computeRefinement(scope, location, disjunction->rhs, sense ? &rhsRefis : refis, sense, eq, constraints);

        if (sense)
            unionRefinements(scope, location, lhsRefis, rhsRefis, *refis, constraints);
    }
    else if (auto equivalence = get<Equivalence>(refinement))
    {
        computeRefinement(scope, location, equivalence->lhs, refis, sense, true, constraints);
        computeRefinement(scope, location, equivalence->rhs, refis, sense, true, constraints);
    }
    else if (auto proposition = get<Proposition>(refinement))
    {
        TypeId discriminantTy = proposition->discriminantTy;

        // if we have a negative sense, then we need to negate the discriminant
        if (!sense && proposition->negativeDiscriminantTy)
        {
            // Luwu user-defined refinements: the solver decides it (see Proposition)
            discriminantTy = proposition->negativeDiscriminantTy;
        }
        else if (!sense)
        {
            if (auto nt = get<NegationType>(follow(discriminantTy)))
                discriminantTy = nt->ty;
            else
                discriminantTy = arena->addType(NegationType{discriminantTy});
        }

        if (eq)
            discriminantTy = createTypeFunctionInstance(builtinTypes->typeFunctions->singletonFunc, {discriminantTy}, {}, scope, location);

        // Luwu: a test on a property (`h.enc`) refines the property and each table it's read from
        const bool testsProperty = proposition->key->propName.has_value();
        const TypeId propertyDiscriminantTy = discriminantTy;
        std::string propertyPath;

        for (const RefinementKey* key = proposition->key; key; key = key->parent)
        {
            refis->insert(key->def, {});
            refis->get(key->def)->discriminantTypes.push_back(discriminantTy);
            if (testsProperty)
            {
                refis->get(key->def)->propertyTests.emplace_back(propertyPath, propertyDiscriminantTy);
                if (key->propName)
                    propertyPath = propertyPath.empty() ? *key->propName : *key->propName + "." + propertyPath;
            }

            // Reached leaf node
            if (!key->propName)
                break;

            TypeId nextDiscriminantTy = arena->addType(TableType{});
            NotNull<TableType> table{getMutable<TableType>(nextDiscriminantTy)};
            table->props[*key->propName] = Property::readonly(discriminantTy);
            table->scope = scope.get();
            table->state = TableState::Sealed;

            discriminantTy = nextDiscriminantTy;
        }

        // When the top-level expression is `t[x]`, we want to refine it into `nil`, not `never`.
        LUAU_ASSERT(refis->get(proposition->key->def));
        refis->get(proposition->key->def)->shouldAppendNilType =
            (sense || !eq) && containsSubscriptedDefinition(proposition->key->def) && !proposition->implicitFromCall;
    }
}

namespace
{

/*
 * Constraint generation may be called upon to simplify an intersection or union
 * of typeArguments that are not sufficiently solved yet.  We use
 * FindSimplificationBlockers to recognize these typeArguments and defer the
 * simplification until constraint solution.
 */
struct FindSimplificationBlockers : IterativeTypeVisitor
{
    bool found = false;

    FindSimplificationBlockers()
        : IterativeTypeVisitor("FindSimplificationBlockers", /* skipBoundTypes */ true)
    {
    }

    bool visit(TypeId) override
    {
        return !found;
    }

    bool visit(TypeId, const BlockedType&) override
    {
        found = true;
        return false;
    }

    bool visit(TypeId, const FreeType&) override
    {
        found = true;
        return false;
    }

    bool visit(TypeId, const PendingExpansionType&) override
    {
        found = true;
        return false;
    }

    // We do not need to know anything at all about a function's argument or
    // return typeArguments in order to simplify it in an intersection or union.
    bool visit(TypeId, const FunctionType&) override
    {
        return false;
    }

    bool visit(TypeId, const ExternType&) override
    {
        return false;
    }
};

bool mustDeferIntersection(TypeId ty)
{
    FindSimplificationBlockers bts;
    bts.run(ty);
    return bts.found;
}
} // namespace

enum RefinementsOpKind
{
    Intersect,
    Refine,
    None
};

void ConstraintGenerator::applyRefinements(const ScopePtr& scope, Location location, RefinementId refinement)
{
    if (!refinement)
        return;

    RefinementContext refinements;
    std::vector<ConstraintV> constraints;
    computeRefinement(scope, location, refinement, &refinements, /*sense*/ true, /*eq*/ false, &constraints);
    auto flushConstraints = [this, &scope, &location](RefinementsOpKind kind, TypeId ty, std::vector<TypeId>& discriminants)
    {
        if (discriminants.empty())
            return ty;
        if (kind == RefinementsOpKind::None)
        {
            LUAU_ASSERT(false);
            return ty;
        }
        std::vector<TypeId> args = {ty};
        const TypeFunction& func =
            kind == RefinementsOpKind::Intersect ? builtinTypes->typeFunctions->intersectFunc : builtinTypes->typeFunctions->refineFunc;
        LUAU_ASSERT(!func.name.empty());
        args.insert(args.end(), discriminants.begin(), discriminants.end());
        TypeId resultType = createTypeFunctionInstance(func, std::move(args), {}, scope, location);
        discriminants.clear();
        return resultType;
    };

    for (auto& [def, partition] : refinements)
    {
        // Luwu Destructuring (rfcs/destructuring.md): a position read (`b.1`) records its type in the scope it's checked
        // in. A condition checks some of its parts in separate scopes (the right side of `and`, an if-else expression's
        // condition), which the branch being refined isn't inside, so its type is looked up by its definition too. Upstream
        // has only property reads, which are refined through the table they're read from instead.
        std::optional<TypeId> defTy = lookup(scope, location, def);
        if (const TypeId* positionRead = defTy ? nullptr : positionReadTypes.find(def))
            defTy = *positionRead;

        if (defTy)
        {
            TypeId ty = *defTy;
            // Intersect ty with every discriminant type. If either type is not
            // sufficiently solved, we queue the intersection up via an
            // IntersectConstraint.
            // For each discriminant ty, we accumulated it onto ty, creating a longer and longer
            // sequence of refine constraints. On every loop of this we called mustDeferIntersection.
            // For sufficiently large typeArguments, we would blow the stack.
            // Instead, we record all the discriminant typeArguments in sequence
            // and then dispatch a single refine constraint with multiple arguments. This helps us avoid
            // the potentially expensive check on mustDeferIntersection
            std::vector<TypeId> discriminants;
            RefinementsOpKind kind = RefinementsOpKind::None;
            bool mustDefer = mustDeferIntersection(ty);
            for (TypeId dt : partition.discriminantTypes)
            {
                mustDefer = mustDefer || mustDeferIntersection(dt);
                if (mustDefer)
                {
                    if (kind == RefinementsOpKind::Intersect)
                        ty = flushConstraints(kind, ty, discriminants);
                    kind = RefinementsOpKind::Refine;

                    discriminants.push_back(dt);
                }
                else
                {
                    ErrorSuppression status = shouldSuppressErrors(normalizer, ty);
                    if (status == ErrorSuppression::NormalizationFailed)
                        reportError(location, NormalizationTooComplex{});
                    if (kind == RefinementsOpKind::Refine)
                        ty = flushConstraints(kind, ty, discriminants);
                    kind = RefinementsOpKind::Intersect;

                    discriminants.push_back(dt);

                    if (status == ErrorSuppression::Suppress)
                    {
                        ty = flushConstraints(kind, ty, discriminants);
                        ty = makeUnion(scope, location, ty, builtinTypes->errorType);
                    }
                }
            }

            // Finalize - if there are any discriminants left, make one big constraint for refining them
            if (kind != RefinementsOpKind::None)
                ty = flushConstraints(kind, ty, discriminants);

            if (!partition.propertyTests.empty())
                ty = refineUnlessContradicted(scope, location, def, *defTy, ty, partition);

            if (partition.shouldAppendNilType)
                ty = createTypeFunctionInstance(builtinTypes->typeFunctions->weakoptionalFunc, {ty}, {}, scope, location);
            updateRValueRefinements(scope, def, ty);
        }
    }

    // Recorded after every def is refined, so each one compares against the tests from before this refinement
    for (auto& [def, partition] : refinements)
    {
        if (partition.propertyTests.empty())
            continue;
        Scope::PropertyTests tests;
        if (const Scope::PropertyTests* earlier = scope->lookupPropertyTests(def))
            tests = *earlier;
        for (const auto& [path, discriminant] : partition.propertyTests)
            tests[path].push_back(discriminant);
        scope->propertyTests[def] = std::move(tests);
    }

    for (auto& c : constraints)
        addConstraint(scope, location, c);
}

// Luwu: a test on a property that contradicts an earlier one (`if not h.enc then init(h); if h.enc then`) doesn't make
// the property, or the tables it's read from, `never`. A call or a write through an alias can change a property
// between two tests, and the solver tracks neither, so the later test refines the type from before the first one
// instead. Upstream gives `never`, the same as TypeScript, and then nothing it's used for is checked. A union that runs
// out of members over several tests (`kind == "a"`, then `elseif kind == "b"`, then `else`) is still `never`: those
// tests don't contradict each other.
TypeId ConstraintGenerator::refineUnlessContradicted(
    const ScopePtr& scope,
    Location location,
    DefId def,
    TypeId unrefined,
    TypeId refined,
    const RefinementPartition& partition
)
{
    std::optional<TypeId> base = scope->lookupPropertyRefinementBase(def);
    const Scope::PropertyTests* earlier = scope->lookupPropertyTests(def);
    if (!base || !earlier)
    {
        scope->propertyRefinementBases[def] = unrefined;
        return refined;
    }

    // One intersection per property tested again: it's uninhabited when the tests contradict
    std::vector<TypeId> args{refined, refined};
    for (const auto& [path, discriminant] : partition.propertyTests)
    {
        auto it = earlier->find(path);
        if (it == earlier->end())
            continue;
        std::vector<TypeId> tests = it->second;
        tests.push_back(discriminant);
        args.push_back(createTypeFunctionInstance(builtinTypes->typeFunctions->intersectFunc, std::move(tests), {}, scope, location));
    }
    if (args.size() == 2)
        return refined;

    std::vector<TypeId> fallbackArgs{*base};
    fallbackArgs.insert(fallbackArgs.end(), partition.discriminantTypes.begin(), partition.discriminantTypes.end());
    args[1] = createTypeFunctionInstance(builtinTypes->typeFunctions->refineFunc, std::move(fallbackArgs), {}, scope, location);
    return createTypeFunctionInstance(builtinTypes->typeFunctions->unlessneverFunc, std::move(args), {}, scope, location);
}

/*
 * To support things like recursive and corecursive type aliases, we handle them
 * in two passes. First, we do a surface scan where we count generic arguments
 * and stub types in with BlockedTypes.  Later, we'll process the bodies of
 * these statements and actually work out how to expand them.  In the case of
 * class definitions, we'll run type inference on class methods during that
 * second pass.
 *
 * This function implements the early prototyping pass.  The main execution flow
 * of ConstraintGenerator handles the second pass.
 */
// Luwu Declare Statements (rfcs/declare-statements.md): a declaration's `__type` follows the rules an embedder's class
// is held to (rfcs/native-classes.md): a string of a require-by-string namespace, `.` and the class's name
void ConstraintGenerator::checkDeclaredTypeName(const AstClassProperty& property, const Name& className)
{
    const AstTypeSingletonString* text = property.ty ? property.ty->as<AstTypeSingletonString>() : nullptr;
    Location location = property.ty ? property.ty->location : property.nameLocation;
    if (!text)
    {
        reportError(location, GenericError{format("Write '__type' as a string, like '__type = \"@std/fs/path.%s\"'", className.c_str())});
        return;
    }

    size_t nameStart = 0;
    if (!isValidNativeTypeName(text->value.data, text->value.size, nameStart))
    {
        std::string written(text->value.data, text->value.size);
        reportError(
            location,
            GenericError{format(
                "Write '__type' as a namespace, '.' and the class's name, like \"@std/fs/path.%s\": '%s' isn't one",
                className.c_str(),
                written.c_str()
            )}
        );
        return;
    }

    std::string name(text->value.data + nameStart, text->value.size - nameStart);
    if (name != className)
        reportError(location, GenericError{format("'__type' ends in '%s', but the class is '%s'; end it in '%s'", name.c_str(), className.c_str(), className.c_str())});
}

// Luwu Classes (rfcs/classes): the types of a class, created before any statement of its block is checked so that code
// above the class can refer to it. `declared` is a `declare class` (rfcs/declare-statements.md), which gets the same
// types and no value.
std::vector<GenericTypeDefinition> ClassDeclRecord::ownTypeParams() const
{
    return std::vector<GenericTypeDefinition>(typeParams.begin() + outerTypeParamCount, typeParams.end());
}

std::vector<GenericTypePackDefinition> ClassDeclRecord::ownTypePackParams() const
{
    return std::vector<GenericTypePackDefinition>(typePackParams.begin() + outerTypePackParamCount, typePackParams.end());
}

void ConstraintGenerator::prototypeNestedClasses(
    const ScopePtr& scope,
    const ScopePtr& defnScope,
    AstStatClass* classDecl,
    DenseHashMap<Name, Location>& typeNameLocations,
    TableType::Props& staticProps,
    const std::vector<GenericTypeDefinition>& typeParams,
    const std::vector<GenericTypePackDefinition>& typePackParams
)
{
    for (const AstClassNestedDeclaration& nested : classDecl->nestedDeclarations)
    {
        AstStatClass* inner = nested.classDecl;
        if (!inner)
            continue;

        // The nested class's scope is the block's, so it doesn't see this class's `Self` or member types, and it gets
        // this class's generics from `typeParams`. The type checker finds a scope by where it's written, though, so it's
        // found through this class's scope too.
        prototypeClass(scope, inner, typeNameLocations, /* declared= */ false, typeParams, typePackParams);
        if (ScopePtr* innerScope = astClassDefiningScopes.find(inner); innerScope && defnScope != scope)
            defnScope->children.emplace_back(innerScope->get());

        auto binding = scope->bindings.find(inner->name->name);
        if (binding == scope->bindings.end())
            continue;

        Property prop = Property::readonly(binding->second.typeId);
        prop.location = inner->name->location;
        prop.isPrivate = nested.visibility == AstClassMemberVisibility::Private;
        prop.isConst = true;
        staticProps[inner->declaredName()] = prop;
    }
}

namespace
{

// Luwu Nested Declarations (rfcs/nested-declarations.md): collects the `type Slot = T` entries of a type's tables. The walk
// doesn't enter an entry, whose entries are members of the entry, or an expression in `typeof(...)`, which declares nothing.
struct TypeEntryCollector : AstVisitor
{
    std::vector<AstStatTypeAlias*> entries;

    bool visit(AstTypeTable* table) override
    {
        entries.insert(entries.end(), table->declarations.begin(), table->declarations.end());
        return true;
    }

    bool visit(AstStatTypeAlias*) override
    {
        return false;
    }

    bool visit(AstExpr*) override
    {
        return false;
    }
};

} // namespace

std::vector<AstStatTypeAlias*> ConstraintGenerator::collectTypeEntries(AstType* type)
{
    TypeEntryCollector collector;
    type->visit(&collector);
    return std::move(collector.entries);
}

void ConstraintGenerator::prototypeMemberTypes(const ScopePtr& scope, AstArray<AstStat*> statements)
{
    MemberTypeParents parents;
    DenseHashMap<AstName, AstStatClass*> classesByName{AstName()};
    std::vector<AstStatTypeAlias*> dotted;

    for (AstStat* stat : statements)
    {
        if (AstStatClass* classDecl = stat->as<AstStatClass>())
            classesByName[classDecl->name->name] = classDecl;
    }

    for (AstStat* stat : statements)
    {
        if (AstStatClass* classDecl = stat->as<AstStatClass>())
        {
            prototypeClassMemberTypes(scope, classDecl, classDecl->exported, classesByName, parents);
            continue;
        }

        AstStatTypeAlias* alias = stat->as<AstStatTypeAlias>();
        if (!alias || alias->name == kParseNameError)
            continue;

        if (alias->qualifiers.size > 0)
        {
            dotted.push_back(alias);
            continue;
        }

        ScopePtr* defnScope = astTypeAliasDefiningScopes.find(alias);
        std::optional<TypeFun> fun = scope->lookupType(alias->name.value);
        if (!defnScope || !fun)
            continue;

        MemberTypeParent parent{*defnScope, fun->typeParams, fun->typePackParams, alias->exported};
        parents[alias->name.value] = parent;

        for (AstStatTypeAlias* entry : collectTypeEntries(alias->type))
            prototypeMemberType(scope, scope, alias->name.value, parent, entry, entry->exported, *defnScope, parents);
    }

    // `type Response.Success.Animal` after `type Response.Success`, whichever is written first
    std::stable_sort(
        dotted.begin(),
        dotted.end(),
        [](const AstStatTypeAlias* a, const AstStatTypeAlias* b)
        {
            return a->qualifiers.size < b->qualifiers.size;
        }
    );

    for (AstStatTypeAlias* member : dotted)
    {
        std::string parentName;
        for (const AstQualifierName& qualifier : member->qualifiers)
        {
            if (!parentName.empty())
                parentName += '.';
            parentName += qualifier.name.value;
        }

        auto parent = parents.find(parentName);
        if (parent == parents.end())
        {
            Location qualifiers(member->qualifiers.data[0].location, member->qualifiers.data[member->qualifiers.size - 1].location);
            reportError(
                qualifiers,
                GenericError{format("Declare '%s' in this module to add '%s' to it", parentName.c_str(), member->name.value)}
            );
            continue;
        }

        prototypeMemberType(scope, scope, parentName, parent->second, member, member->exported, nullptr, parents);
    }
}

void ConstraintGenerator::prototypeClassMemberTypes(
    const ScopePtr& scope,
    AstStatClass* classDecl,
    bool exported,
    const DenseHashMap<AstName, AstStatClass*>& classesByName,
    MemberTypeParents& parents
)
{
    std::unique_ptr<ClassDeclRecord>* record = classDeclRecords.find(classDecl->name);
    ScopePtr* defnScope = astClassDefiningScopes.find(classDecl);
    if (!record || !defnScope)
        return;

    const std::string className = classDecl->name->name.value;
    MemberTypeParent parent{*defnScope, (*record)->typeParams, (*record)->typePackParams, exported};
    parents[className] = parent;

    for (const AstClassNestedDeclaration& nested : classDecl->nestedDeclarations)
    {
        bool isPrivate = nested.visibility == AstClassMemberVisibility::Private;

        if (AstStatClass* inner = nested.classDecl)
        {
            // `List.Node` is the type of a nested class's objects
            std::optional<TypeFun> innerFun = scope->lookupType(inner->name->name.value);
            if (!innerFun)
                continue;

            const ScopePtr& bindingScope = isPrivate ? *defnScope : scope;
            bindingScope->importedTypeBindings[className][inner->declaredName()] = *innerFun;

            // in the body, `Self.Node` takes only the nested class's generics: this class's are in scope already
            std::unique_ptr<ClassDeclRecord>* innerRecord = classDeclRecords.find(inner->name);
            TypeFun selfFun = *innerFun;
            if (innerRecord)
            {
                selfFun.typeParams = (*innerRecord)->ownTypeParams();
                selfFun.typePackParams = (*innerRecord)->ownTypePackParams();
            }
            (*defnScope)->importedTypeBindings["Self"][inner->declaredName()] = selfFun;

            bool innerExported = exported && !isPrivate;
            if (innerExported)
                scope->exportedTypeBindings[inner->name->name.value] = *innerFun;
            if (isPrivate)
                scope->privateMemberTypes.insert(inner->name->name.value);

            prototypeClassMemberTypes(scope, inner, innerExported, classesByName, parents);
            continue;
        }

        AstStatTypeAlias* alias = nested.typeAlias;
        if (!alias)
            continue;

        const ScopePtr& bindingScope = isPrivate ? *defnScope : scope;
        prototypeMemberType(scope, bindingScope, className, parent, alias, exported && !isPrivate, nullptr, parents);

        const MemberTypeDeclaration* member = memberTypeDeclarations.find(alias);
        if (!member)
            continue;

        // in the body, a member type is `Self.X`, where the class's generics are in scope already
        (*defnScope)->importedTypeBindings["Self"][alias->name.value] =
            TypeFun{member->ownTypeParams, member->ownTypePackParams, member->type, alias->location};
        if (isPrivate)
            scope->privateMemberTypes.insert(member->qualifiedName);
    }

    // Luwu Nested Declarations (rfcs/nested-declarations.md): a trait's `static` and `shared` member types are member types of the
    // classes implementing it too. Only a trait from this module that has no generics gives them yet.
    for (const AstClassTraitRef& ref : classDecl->implements)
    {
        AstExprGlobal* traitName = ref.trait->as<AstExprGlobal>();
        AstStatClass* const* trait = traitName ? classesByName.find(traitName->name) : nullptr;
        if (!trait || !(*trait)->isTrait || (*trait)->generics.size > 0 || (*trait)->genericPacks.size > 0)
            continue;

        for (const AstClassNestedDeclaration& nested : (*trait)->nestedDeclarations)
        {
            const MemberTypeDeclaration* member = nested.typeAlias ? memberTypeDeclarations.find(nested.typeAlias) : nullptr;
            bool reachesClass = member && reachesImplementingClasses(nested) && nested.visibility == AstClassMemberVisibility::Public;
            if (!reachesClass)
                continue;

            TypeFun fun{member->typeParams, member->typePackParams, member->type, nested.typeAlias->location};
            scope->importedTypeBindings[className][nested.typeAlias->name.value] = fun;
            (*defnScope)->importedTypeBindings["Self"][nested.typeAlias->name.value] = fun;
        }
    }
}

void ConstraintGenerator::prototypeMemberType(
    const ScopePtr& scope,
    const ScopePtr& bindingScope,
    const std::string& parentName,
    const MemberTypeParent& parent,
    AstStatTypeAlias* member,
    bool exported,
    const ScopePtr& unqualifiedScope,
    MemberTypeParents& parents
)
{
    if (member->name == kParseNameError)
        return;

    std::string qualifiedName = parentName + "." + member->name.value;

    std::unordered_map<Name, TypeFun>& siblings = bindingScope->importedTypeBindings[parentName];
    if (auto previous = siblings.find(member->name.value); previous != siblings.end())
    {
        reportError(member->nameLocation, DuplicateTypeDefinition{qualifiedName, previous->second.definitionLocation});
        return;
    }

    // A dotted declaration is written in the block, outside its outer type, so its scope is the block's: the type checker
    // finds a type's scope by where the type is written.
    bool dotted = member->qualifiers.size > 0;
    ScopePtr defnScope = childScope(member, dotted ? scope : parent.defnScope);

    // the outer types' generics are in scope in the member, whatever scope the member is written in
    for (const GenericTypeDefinition& param : parent.typeParams)
    {
        if (const GenericType* generic = get<GenericType>(follow(param.ty)))
            defnScope->privateTypeBindings[generic->name] = TypeFun{param.ty};
    }

    for (const GenericTypePackDefinition& param : parent.typePackParams)
    {
        if (const GenericTypePack* generic = get<GenericTypePack>(follow(param.tp)))
            defnScope->privateTypePackBindings[generic->name] = param.tp;
    }

    MemberTypeDeclaration declaration;
    declaration.qualifiedName = qualifiedName;
    declaration.type = arena->addType(BlockedType{});

    for (const auto& [name, generic] : createGenerics(defnScope, member->generics, /* useCache */ true, /* addTypes */ false))
        declaration.ownTypeParams.push_back(generic);

    for (const auto& [name, generic] : createGenericPacks(defnScope, member->genericPacks, /* useCache */ true, /* addTypes */ false))
        declaration.ownTypePackParams.push_back(generic);

    declaration.typeParams = parent.typeParams;
    declaration.typeParams.insert(declaration.typeParams.end(), declaration.ownTypeParams.begin(), declaration.ownTypeParams.end());
    declaration.typePackParams = parent.typePackParams;
    declaration.typePackParams.insert(declaration.typePackParams.end(), declaration.ownTypePackParams.begin(), declaration.ownTypePackParams.end());

    TypeFun qualified{declaration.typeParams, declaration.typePackParams, declaration.type, member->location};
    siblings[member->name.value] = qualified;

    if (exported && !parent.exported)
        reportError(
            member->nameLocation,
            GenericError{format("Export '%s' too: an exported member type's outer type has to be exported", parentName.c_str())}
        );
    else if (exported)
        scope->exportedTypeBindings[qualifiedName] = qualified;

    if (unqualifiedScope)
        unqualifiedScope->privateTypeBindings[member->name.value] =
            TypeFun{declaration.ownTypeParams, declaration.ownTypePackParams, declaration.type, member->location};

    MemberTypeParent self{defnScope, declaration.typeParams, declaration.typePackParams, exported && parent.exported};
    astTypeAliasDefiningScopes[member] = defnScope;
    memberTypeDeclarations[member] = std::move(declaration);
    parents[qualifiedName] = self;

    for (AstStatTypeAlias* entry : collectTypeEntries(member->type))
        prototypeMemberType(scope, bindingScope, qualifiedName, self, entry, entry->exported, defnScope, parents);
}

void ConstraintGenerator::resolveMemberType(AstStatTypeAlias* member)
{
    MemberTypeDeclaration* declaration = memberTypeDeclarations.find(member);
    ScopePtr* defnScope = astTypeAliasDefiningScopes.find(member);
    if (!declaration || !defnScope || declaration->resolved)
        return;

    declaration->resolved = true;

    resolveGenericDefaultParameters(*defnScope, member->generics, member->genericPacks, declaration->ownTypeParams, declaration->ownTypePackParams);
    TypeId ty = resolveType(*defnScope, member->type, /* inTypeArguments */ false, /* replaceErrorWithFresh */ false);

    if (occursCheck(declaration->type, ty))
    {
        emplaceType<BoundType>(asMutable(declaration->type), builtinTypes->anyType);
        reportError(member->nameLocation, OccursCheckFailed{});
    }
    else
        emplaceType<BoundType>(asMutable(declaration->type), ty);

    std::vector<TypeId> typeParams;
    for (const GenericTypeDefinition& param : declaration->typeParams)
        typeParams.push_back(param.ty);

    std::vector<TypePackId> typePackParams;
    for (const GenericTypePackDefinition& param : declaration->typePackParams)
        typePackParams.push_back(param.tp);

    addConstraint(
        *defnScope,
        member->type->location,
        NameConstraint{ty, declaration->qualifiedName, /*synthetic=*/false, std::move(typeParams), std::move(typePackParams)}
    );
}

void ConstraintGenerator::prototypeClass(
    const ScopePtr& scope,
    AstStatClass* classDecl,
    DenseHashMap<Name, Location>& typeNameLocations,
    bool declared,
    const std::vector<GenericTypeDefinition>& outerTypeParams,
    const std::vector<GenericTypePackDefinition>& outerTypePackParams
)
{
    LUAU_ASSERT(FFlag::LuwuClasses);

    Name declName = classDecl->name->name.value;

    if (Location* loc = typeNameLocations.find(declName))
    {
        reportError(classDecl->location, DuplicateTypeDefinition{declName, *loc});
        if (!declared)
        {
            scope->bindings[classDecl->name->name] = Binding{builtinTypes->errorType, classDecl->location};
            scope->lvalueTypes[dfg->getDef(classDecl->name)] = builtinTypes->errorType;
        }
        return;
    }
    typeNameLocations[declName] = classDecl->location;

    // Luwu Declare Statements (rfcs/declare-statements.md): a declared class is a type and nothing else; its class
    // value is reached through `class<T>` (a cast, or a module's type).
    TypeId theTy = nullptr;
    if (!declared)
    {
        theTy = arena->addType(BlockedType{});
        scope->bindings[classDecl->name->name] = Binding{theTy, classDecl->name->location};
        scope->lvalueTypes[dfg->getDef(classDecl->name)] = theTy;
        classGlobalNames.insert(classDecl->name->name);
    }

    // Under LuwuGenericNominals, property and method type annotations are resolved
    // against the class's own definition scope, so that references to the class's own
    // generics (e.g. the `T` in `class Box<T> ... end`) resolve correctly. See the
    // equivalent handling for `declare extern type` above.
    ScopePtr defnScope = scope;
    if (FFlag::LuwuGenericNominals)
    {
        defnScope = childScope(classDecl, scope);
        astClassDefiningScopes[classDecl] = defnScope;
    }

    // Objects are ExternTypes, where the metatable field represents the metamethods associated with the instance, ** not ** the class itself.
    // Class: ExternType { props, parent: top class type, metatable: {__call -- this lets it be called as a constructor } }
    // Object: ExternType { props, parent: top object type for now, metatable: instance metamethods }
    // TODO: we should add a direct reference to the `class` on the `object` type (probably useful for class.of)
    TableType::Props staticProps;
    ExternType::Props props;
    TableType::Props instanceMetatableProps;
    DenseHashMap<AstName, TypeId> memberTypes{AstName{""}};


    DenseHashMap<AstName, TypeId> staticMemberTypes{AstName{""}};
    DenseHashMap<AstName, TypeId> scopedMemberTypes{AstName{""}};
    DenseHashMap<AstName, TypeId> classValueMethodTypes{AstName{""}};
    DenseHashMap<AstName, TypeId> valueMetamethodTypes{AstName{""}};
    // Luwu Traits (rfcs/classes/traits.md): a trait's members only implementing classes' values read (TraitInfo::classesOnlyProps)
    ExternType::Props classesOnlyProps;
    // Luwu Traits (rfcs/classes/traits.md): a trait's members the traits needing it get (TraitInfo::forTraitsProps). A copy
    // is the needing trait's value's, read but not written through it.
    ExternType::Props forTraitsProps;
    auto addForTraits = [&](AstName name, TypeId type, const Location& location, bool isPrivate)
    {
        Property copy = Property::readonly(type);
        copy.location = location;
        copy.isPrivate = isPrivate;
        forTraitsProps[name.value] = copy;
    };
    const bool isGenericClass = FFlag::LuwuGenericNominals && (classDecl->generics.size != 0 || classDecl->genericPacks.size != 0 ||
                                                               !outerTypeParams.empty() || !outerTypePackParams.empty());
    // Names of `props` entries that are actual fields (AstClassProperty), not methods.
    // See ClassFieldUserData's doc comment for why this needs tracking separately.
    std::set<Name> instanceFieldNames;

    TypeId ctorArgTy = arena->addType(TableType{TableType::Props{}, std::nullopt, TypeLevel{}, scope.get(), TableState::Sealed});
    TableType* ctorArgTable = getMutable<TableType>(ctorArgTy);
    LUAU_ASSERT(ctorArgTable);

    // Whether the whole constructor argument table can be omitted (`Class()`), i.e. every
    // property either has a default value or there are no properties at all.
    bool anyRequiredCtorArg = false;

    // Luwu Classes (rfcs/classes): a primary constructor's parameters each declare a field
    // (public and mutable unless qualified), unless the class body restates the parameter -- in which case the restatement is
    // the declaration, and carries the access specifier and modifiers. The constructor's own
    // type is built from the parameters in the second pass, once their annotations can be
    // resolved; see visit(AstStatClass*).
    auto restatedInBody = [&](const AstName& name)
    {
        for (const AstClassMember& member : classDecl->members)
            if (const AstClassProperty* prop = member.get_if<AstClassProperty>();
                prop && prop->name == name && isObjectField(*prop))
                return true;

        return false;
    };

    for (const auto& member : classDecl->members)
    {
        Luau::visit(
            overloaded{
                [&](const AstClassProperty& classProp)
                {
                    // Luwu Declare Statements (rfcs/declare-statements.md): `__type` says what `typeof` gives for the
                    // objects, and isn't a field
                    if (classProp.name == "__type")
                    {
                        if (declared)
                            checkDeclaredTypeName(classProp, declName);
                        return;
                    }

                    // Luwu Traits (rfcs/classes/traits.md): `Animal.species = value` isn't a member of the class
                    // (checkQualifiedField)
                    if (classProp.qualifiedTrait)
                        return;

                    bool scoped = classProp.scopedLocation.has_value();
                    bool classOnly = writtenClassOnly(classProp.placement, classProp.inheritPattern);
                    DenseHashMap<AstName, TypeId>& types = memberTypesFor(classOnly, scoped, memberTypes, staticMemberTypes, scopedMemberTypes);
                    if (types.contains(classProp.name))
                        return;

                    auto [propertyType, _] = types.try_insert(classProp.name, arena->addType(BlockedType{}));

                    if (classDecl->isTrait && !classProp.scopedLocation && !classProp.expectLocation &&
                        (classPlacementBits(classProp) & AstClassInherit_Traits))
                        addForTraits(classProp.name, propertyType, classProp.nameLocation, classProp.visibility == AstClassMemberVisibility::Private);

                    // Luwu Traits (rfcs/classes/traits.md): a `shared`, `static` or `own` field is one value on the class
                    // value, written through it unless it's const. A shared one is read through objects too, but not written.
                    // The trait's value has its scoped fields' values too, which objects only reach qualified.
                    if (!isObjectField(classProp))
                    {
                        Property classValueProp = Property::rw(propertyType);
                        classValueProp.location = classProp.nameLocation;
                        applyDeprecatedAttribute(classValueProp, classProp.attributes);
                        classValueProp.isPrivate = classProp.visibility == AstClassMemberVisibility::Private;
                        classValueProp.isFinal = classDecl->isTrait && classProp.finalLocation.has_value();
                        classValueProp.isConst = classProp.isConst || classValueProp.isFinal;
                        // A scoped field belongs to implementing classes, so the trait's value doesn't have it. Otherwise the
                        // placement says who reads it: the declaring value, implementing classes' values, objects.
                        uint8_t bits = classPlacementBits(classProp);
                        if (!scoped && onDeclaringValue(classDecl, bits))
                            staticProps[classProp.name.value] = classValueProp;
                        else if (!scoped && classDecl->isTrait && (bits & AstClassInherit_Classes))
                            classesOnlyProps[classProp.name.value] = classValueProp;

                        if ((bits & AstClassInherit_Objects) && !classProp.scopedLocation)
                        {
                            Property objectProp = classValueProp;
                            objectProp.isSharedField = true;
                            props[classProp.name.value] = objectProp;
                        }
                        return;
                    }

                    auto& p = props[classProp.name.value];
                    instanceFieldNames.insert(classProp.name.value);

                    // This needs to be blocked initially: if this
                    // type refers to a type that contains a typeof
                    // or an alias that we have yet to define, then
                    // we'll ICE or misbehave.
                    p = Property::rw(propertyType);
                    p.location = classProp.nameLocation;

                    applyDeprecatedAttribute(p, classProp.attributes);
                    if (FFlag::LuwuClasses)
                    {
                        p.isPrivate = classProp.visibility == AstClassMemberVisibility::Private;
                        p.isFinal = classDecl->isTrait && classProp.finalLocation.has_value();
                        p.isConst = classProp.isConst || p.isFinal;
                    }

                    // We make the constructor take read-only args.
                    // This is true, in that we do not write to the
                    // table you pass for constructing an object.
                    //
                    // A property with a default value doesn't need to be provided by the
                    // caller (the default fills it in), so its key in the constructor's
                    // argument table is optional.
                    // A declared class's `name = T` has an `=` and no defaultValue.
                    if (classProp.defaultValue || classProp.equalsLocation)
                        ctorArgTable->props[classProp.name.value] =
                            Property::readonly(makeOption(builtinTypes, *arena, propertyType));
                    else
                    {
                        anyRequiredCtorArg = true;
                        ctorArgTable->props[classProp.name.value] = Property::readonly(propertyType);
                    }
                },
                [&](const AstClassMethod& method)
                {
                    // Luwu Traits (rfcs/classes/traits.md): the value's own metamethod is in the class value's metatable
                    if (isValueMetamethod(method))
                    {
                        if (!method.qualifiedTrait)
                            valueMetamethodTypes.try_insert(method.functionName, arena->addType(BlockedType{}));
                        return;
                    }

                    // Luwu Traits (rfcs/classes/traits.md): a qualified implementation isn't a member of the class
                    // (checkQualifiedImplementation)
                    bool scoped = method.scopedLocation.has_value();
                    bool classOnly = writtenClassOnly(method.placement, method.inheritPattern);
                    DenseHashMap<AstName, TypeId>& types = memberTypesFor(classOnly, scoped, memberTypes, staticMemberTypes, scopedMemberTypes);
                    if (method.qualifiedTrait || types.contains(method.functionName))
                        return;

                    auto [propertyType, _] = types.try_insert(method.functionName, arena->addType(BlockedType{}));

                    uint8_t methodBits = classPlacementBits(method);
                    if (classDecl->isTrait && !scoped && !method.expectLocation && (methodBits & AstClassInherit_Traits))
                    {
                        addForTraits(method.functionName, propertyType, method.nameLocation, method.visibility == AstClassMemberVisibility::Private);
                        if (!(methodBits & AstClassInherit_Classes))
                            forTraitsOnlyFunctions.insert(method.function);
                    }

                    auto prop = Property::readonly(propertyType);
                    prop.location = method.nameLocation;
                    // Luwu Traits (rfcs/classes/traits.md): an implementing class may leave an optional expected function
                    // out, so through the trait it reads as `F?` (expectedTraitFunction gives its `F`)
                    if (method.isOptional)
                        prop.readTy = makeOption(builtinTypes, *arena, propertyType);
                    if (FFlag::LuwuClasses)
                        prop.isPrivate = method.visibility == AstClassMemberVisibility::Private;
                    // Luwu Classes (rfcs/classes): an instance method is also readable through the
                    // class value, with the same type (`self` is the object type): `Cls.method(obj)`
                    // and `Cls.method` as a value are how it is called without method-call syntax.
                    // A metamethod stays on the instance metatable only.
                    const bool takesSelf = method.function->args.size >= 1 && method.function->args.data[0]->name == "self";
                    const bool isMetamethod = isValidClassMetamethod(method.functionName.value);
                    // Luwu Traits (rfcs/classes/traits.md): a trait's expected function only exists in implementing classes
                    // A scoped one belongs to implementing classes and is only read qualified.
                    const bool readableAsMember = (!takesSelf || method.functionName == "__init" || !isMetamethod) && !method.expectLocation && !scoped;
                    // Luwu Traits (rfcs/classes/traits.md): the placement says whether the declaring value reads it, or only
                    // implementing classes' values do (`inherit(classes)` in a trait)
                    const uint8_t placementBits = classPlacementBits(method);
                    const bool readableThroughClass = readableAsMember && onDeclaringValue(classDecl, placementBits);
                    if (readableAsMember && !readableThroughClass && classDecl->isTrait && (placementBits & AstClassInherit_Classes))
                        classesOnlyProps[method.functionName.value] = prop;
                    // Luwu Traits (rfcs/classes/traits.md): a method is shared, and a function without `self` static, unless
                    // it says otherwise. Objects can't read a static, trait-only or scoped one.
                    const bool readableThroughObjects = isClassFunctionReadableThroughObjects(method);
                    // Luwu Generic Nominals (rfcs/generics-on-extern-types.md): nothing instantiates a generic class's generics
                    // when a method is read through the class value, so it gets a type of its own that is generic over them
                    // (quantifyOverClassGenerics). A static (`function make(v: T): Box<T>`) needs it as much as a method does.
                    const bool needsOwnClassValueType = readableThroughClass && isGenericClass && method.functionName != "__init";
                    if (needsOwnClassValueType)
                    {
                        Property classValueProp = prop;
                        TypeId classValueTy = arena->addType(BlockedType{});
                        classValueProp.readTy = classValueTy;
                        classValueMethodTypes[method.functionName] = classValueTy;
                        staticProps[method.functionName.value] = classValueProp;
                    }
                    else if (readableThroughClass)
                        staticProps[method.functionName.value] = prop;
                    // The parser will report an error for classes that define disallowed metamethods.
                    // The RFC also requires that it is a syntax error for methods to have __ in their name whos name is not in the
                    // validClassMetamethod set.
                    // Luwu Traits (rfcs/classes/traits.md): a scoped function is on the trait's value only
                    if (isMetamethod)
                        instanceMetatableProps[method.functionName.value] = prop;
                    else if (readableThroughObjects)
                        props[method.functionName.value] = prop;
                }
            },
            member
        );
    }

    if (classDecl->primaryConstructor)
    {
        for (size_t i = 0; i < classDecl->primaryConstructor->args.size; ++i)
        {
            AstLocal* param = classDecl->primaryConstructor->args.data[i];

            if (memberTypes.contains(param->name) || restatedInBody(param->name))
                continue;

            auto [propertyType, _] = memberTypes.try_insert(param->name, arena->addType(BlockedType{}));
            instanceFieldNames.insert(param->name.value);

            // a parameter's field is public and non-const unless the parameter says otherwise
            // (`class SshKey(private const key: string)`); restating it in the class body is
            // the other way to say the same thing
            auto& p = props[param->name.value];
            p = Property::rw(propertyType);
            p.location = param->location;

            if (FFlag::LuwuClasses &&
                classDecl->primaryConstructor->argsQualifiers.size == classDecl->primaryConstructor->args.size)
            {
                const AstClassPrimaryConstructorParamQualifiers& qualifiers = classDecl->primaryConstructor->argsQualifiers.data[i];
                p.isPrivate = qualifiers.visibility == AstClassMemberVisibility::Private;
                p.isConst = qualifiers.isConst;
            }
        }
    }

    TypeId instanceMetatable = arena->addType(TableType{instanceMetatableProps, std::nullopt, TypeLevel{}, scope.get(), TableState::Sealed});

    auto classFieldUserData = std::make_shared<ClassFieldUserData>();
    classFieldUserData->fieldNames = std::move(instanceFieldNames);

    // Luwu Traits (rfcs/classes/traits.md): only a class is destructured by position (see compileClassDeclaration)
    if (classDecl->primaryConstructor && !classDecl->isTrait)
    {
        std::vector<Name> positionalFields;
        for (AstLocal* param : classDecl->primaryConstructor->args)
            positionalFields.emplace_back(param->name.value);
        classFieldUserData->positionalFields = std::move(positionalFields);
    }

    TypeId classInstanceTy = arena->addType(
        ExternType{
            declName,
            std::move(props),
            builtinTypes->objectType,
            instanceMetatable,
            Tags{},
            std::move(classFieldUserData),
            module->name,
            classDecl->location
        }
    );

    // Luwu Traits (rfcs/classes/traits.md): what implementing classes need to know about the trait (see implementTraits)
    if (classDecl->isTrait)
    {
        ExternType::TraitInfo info;
        info.hasParameters = classDecl->primaryConstructor && classDecl->primaryConstructor->args.size > 0;

        if (const AstClassPrimaryConstructor* params = classDecl->primaryConstructor)
        {
            for (size_t i = 0; i < params->args.size; ++i)
                info.parameters.push_back({params->args.data[i]->name.value, params->argsDefaults.data[i] != nullptr});
        }

        for (const AstClassMember& member : classDecl->members)
        {
            const AstClassProperty* written = member.get_if<AstClassProperty>();
            const AstClassMethod* writtenMethod = member.get_if<AstClassMethod>();
            if ((written && written->qualifierLocation) || (writtenMethod && writtenMethod->qualifierLocation))
                info.hasAccessSpecifiers = true;

            AstName memberName = written ? written->name : writtenMethod->functionName;
            uint8_t bits = written ? classPlacementBits(*written) : classPlacementBits(*writtenMethod);
            bool qualified = written ? written->qualifiedTrait != nullptr : writtenMethod->qualifiedTrait != nullptr;
            if (!qualified && !(bits & (AstClassInherit_Classes | AstClassInherit_Objects)))
                info.traitOnly.insert(memberName.value);
            else if (!qualified && (bits & AstClassInherit_Objects) && !(bits & AstClassInherit_Classes))
                info.notOnClassValues.insert(memberName.value);

            bool expected = written ? written->expectLocation.has_value() : writtenMethod->expectLocation.has_value();
            if (expected && (bits & AstClassInherit_Traits))
                info.forTraitsExpectations.insert(memberName.value);

            AstClassExpectTarget target = written ? written->expectTarget : writtenMethod->expectTarget;
            if (target != AstClassExpectTarget::Any)
                info.expectTargets[memberName.value] = target == AstClassExpectTarget::Class ? ExternType::TraitInfo::Provider::Class
                                                                                               : ExternType::TraitInfo::Provider::Trait;

            const AstClassProperty* scopedField = written && written->scopedLocation ? written : nullptr;
            if (scopedField)
            {
                const char* fieldName = scopedField->name.value;
                if (TypeId* type = scopedMemberTypes.find(scopedField->name))
                    info.scopedMembers[fieldName] = *type;
                info.scopedFields.insert(fieldName);

                if (scopedField->placement == AstClassMemberPlacement::Default)
                    info.scopedObjectFields.insert(fieldName);
                else if (scopedField->placement == AstClassMemberPlacement::Static)
                    info.scopedStatics.insert(fieldName);

                if (scopedField->isConst || scopedField->finalLocation)
                    info.scopedConsts.insert(fieldName);

                if (scopedField->expectLocation)
                    info.scopedExpectations[scopedField->name.value] = false;
                else if (scopedField->finalLocation)
                    info.finals.insert(scopedField->name.value);
            }
            else if (const AstClassProperty* prop = member.get_if<AstClassProperty>(); prop && prop->expectLocation)
                info.expectations[prop->name.value] = false;
            else if (prop && prop->finalLocation)
                info.finals.insert(prop->name.value);
            else if (const AstClassMethod* method = member.get_if<AstClassMethod>(); method && method->scopedLocation)
            {
                if (effectivePlacement(*method) == AstClassMemberPlacement::Static)
                    info.scopedStatics.insert(method->functionName.value);

                TypeId* type = scopedMemberTypes.find(method->functionName);
                if (type && method->isOptional)
                    info.scopedMembers[method->functionName.value] = makeOption(builtinTypes, *arena, *type);
                else if (type)
                    info.scopedMembers[method->functionName.value] = *type;

                if (method->expectLocation)
                    info.scopedExpectations[method->functionName.value] = method->isOptional;
                else if (method->finalLocation)
                    info.finals.insert(method->functionName.value);
            }
            else if (method && method->expectLocation)
                info.expectations[method->functionName.value] = method->isOptional;
            else if (method && method->finalLocation)
                info.finals.insert(method->functionName.value);
        }

        info.classesOnlyProps = std::move(classesOnlyProps);
        info.forTraitsProps = forTraitsProps;
        info.needsObject = traitMemberNeedsObject(classDecl);
        info.notOnTraitValues = traitMemberNotOnTraits(classDecl);
        getMutable<ExternType>(classInstanceTy)->traitInfo = std::move(info);
    }

    // Luwu Nested Declarations (rfcs/nested-declarations.md): a nested class is generic over its outer classes' generics
    // first. It sees them by name until one of its own shadows them: those are bound later, in visitClass.
    std::vector<GenericTypeDefinition> classTypeParams = outerTypeParams;
    std::vector<GenericTypePackDefinition> classTypePackParams = outerTypePackParams;

    for (const GenericTypeDefinition& param : outerTypeParams)
    {
        if (const GenericType* generic = get<GenericType>(follow(param.ty)))
            defnScope->privateTypeBindings[generic->name] = TypeFun{param.ty};
    }

    for (const GenericTypePackDefinition& param : outerTypePackParams)
    {
        if (const GenericTypePack* generic = get<GenericTypePack>(follow(param.tp)))
            defnScope->privateTypePackBindings[generic->name] = param.tp;
    }

    if (FFlag::LuwuGenericNominals)
    {
        // Not from the cache: it is keyed by name in the enclosing scope, so `class Box<T>` would get the `T` of an earlier
        // `trait Holder<T>` or `class List<T>`. That `T`'s scope is the other declaration's, and subtyping only treats a
        // generic as itself inside its own scope, so `T <: T?` would fail in Box's body.
        for (const auto& [name, gen] : createGenerics(defnScope, classDecl->generics, /* useCache */ false, /* addTypes */ false))
            classTypeParams.push_back(gen);
        for (const auto& [name, genPack] : createGenericPacks(defnScope, classDecl->genericPacks, /* useCache */ false, /* addTypes */ false))
            classTypePackParams.push_back(genPack);

        // Methods implicitly take `self`, typed as the bare object type
        // (classInstanceTy). For a generic class, `self` needs to be `Box<T>` (applied to
        // the class's own generics), not the bare, unparameterized `Box` -- otherwise
        // calling a method on `Box<number>` fails to match against `self`, since neither
        // side would look like the other nominally. See the equivalent handling for
        // `declare extern type` above.
        ExternType* classInstanceEtv = getMutable<ExternType>(classInstanceTy);
        for (const GenericTypeDefinition& param : classTypeParams)
            classInstanceEtv->instantiatedTypeParams.push_back(param.ty);
        for (const GenericTypePackDefinition& param : classTypePackParams)
            classInstanceEtv->instantiatedTypePackParams.push_back(param.tp);
        classInstanceEtv->hasUnresolvedGenerics =
            !classInstanceEtv->instantiatedTypeParams.empty() || !classInstanceEtv->instantiatedTypePackParams.empty();
    }

    if (!declared)
        prototypeNestedClasses(scope, defnScope, classDecl, typeNameLocations, staticProps, classTypeParams, classTypePackParams);

    // Luwu Traits (rfcs/classes/traits.md): `Self` in a class is the class's own object type (`Box<T>` in `class Box<T>`).
    // In a trait it is whichever class implements it. The trait itself stands in for that class here, which is what a
    // value typed as the trait has; a method naming `Self` is generic over it instead (checkFunctionSignature), and a
    // field naming it gets a template for implementing classes (visitClass). A type the code itself names `Self` wins.
    if (FFlag::LuwuTraits && FFlag::LuwuGenericNominals && !defnScope->lookupType("Self"))
        defnScope->privateTypeBindings["Self"] = TypeFun{classInstanceTy};

    // A primary constructor counts here too: its `__init` is synthesized from the parameter
    // list, so neither it nor the constructor is the POD table constructor below.
    bool hasCustomInit = classDecl->primaryConstructor != nullptr;
    for (const auto& member : classDecl->members)
    {
        if (const auto* method = member.get_if<AstClassMethod>(); method && method->functionName == "__init")
        {
            hasCustomInit = true;
            break;
        }
    }

    // Blocked alongside ctorTy, and filled in with it once the parameters resolve.
    TypeId primaryInitTy = nullptr;

    // Luwu Traits (rfcs/classes/traits.md): a trait's parameters are its `implements` arguments, not a constructor
    if (classDecl->primaryConstructor && !classDecl->isTrait)
    {
        primaryInitTy = arena->addType(BlockedType{});

        Property initProp = Property::readonly(primaryInitTy);
        initProp.location = classDecl->primaryConstructor->argLocation;
        initProp.isPrivate = classDecl->primaryConstructor->visibility == AstClassMemberVisibility::Private;

        if (ExternType* classInstanceEtv = getMutable<ExternType>(classInstanceTy))
            classInstanceEtv->props()["__init"] = initProp;
        staticProps["__init"] = initProp;
    }

    // If the class defines a custom `__init` or a primary constructor,
    // the constructor's real signature isn't known until `__init`'s
    // signature or the parameters' annotations have been resolved (see
    // visit(AstStatClass*)), so we leave this blocked for now.
    // Luwu Traits (rfcs/classes/traits.md): a trait is only callable when it defines `__create`, a factory whose type is known once its signature
    // is (visitClass)
    bool traitHasCreate = false;
    if (classDecl->isTrait)
    {
        for (const auto& member : classDecl->members)
        {
            if (const auto* method = member.get_if<AstClassMethod>(); method && method->functionName == "__create" && !method->expectLocation)
                traitHasCreate = true;
        }
    }

    TypeId ctorTy = nullptr;
    if (classDecl->isTrait)
    {
        if (traitHasCreate)
            ctorTy = arena->addType(BlockedType{});
    }
    else if (hasCustomInit)
    {
        ctorTy = arena->addType(BlockedType{});
    }
    else
    {
        std::vector<TypeId> podCtorGenerics;
        std::vector<TypePackId> podCtorGenericPacks;
        for (const GenericTypeDefinition& param : classTypeParams)
            podCtorGenerics.push_back(param.ty);
        for (const GenericTypePackDefinition& param : classTypePackParams)
            podCtorGenericPacks.push_back(param.tp);

        // Classes with no members, or where every property has a default value, can be
        // constructed either with no arguments (`Empty()`) or with an argument table
        // (`Empty {}`); make the argument optional so both call shapes typecheck.
        TypeId ctorArgTyForCall = !anyRequiredCtorArg ? makeOption(builtinTypes, *arena, ctorArgTy) : ctorArgTy;
        TypePackId ctorArgsPack = arena->addTypePack({builtinTypes->unknownType, ctorArgTyForCall});

        ctorTy = arena->addType(FunctionType{
            podCtorGenerics,
            podCtorGenericPacks,
            ctorArgsPack,
            arena->addTypePack({classInstanceTy}),
            /* defn */ std::nullopt,
            /* hasSelf */ true
        });

        // The default POD constructor is a real function like any other, so it should be
        // directly callable as `object:__init(...)`/`Class.__init(...)`, just like a
        // user-defined `__init` is.
        TypeId initTy = arena->addType(FunctionType{
            std::move(podCtorGenerics),
            std::move(podCtorGenericPacks),
            arena->addTypePack({classInstanceTy, ctorArgTyForCall}),
            arena->addTypePack({}),
            /* defn */ std::nullopt,
            /* hasSelf */ true
        });
        Property initProp = Property::readonly(initTy);
        initProp.location = classDecl->location;
        if (ExternType* classInstanceEtv = getMutable<ExternType>(classInstanceTy))
            classInstanceEtv->props()["__init"] = initProp;
        staticProps["__init"] = initProp;
    }

    TableType::Props classValueMetatableProps;
    if (ctorTy)
        classValueMetatableProps["__call"] = Property::readonly(ctorTy);
    for (auto [name, ty] : valueMetamethodTypes)
        classValueMetatableProps[name.value] = Property::readonly(ty);

    TypeId metatableTy =
        arena->addType(TableType{std::move(classValueMetatableProps), std::nullopt, TypeLevel{}, scope.get(), TableState::Sealed});

    // Luwu Traits (rfcs/classes/traits.md): a trait's value is a `trait`, not a `class`
    TypeId valueRoot = classDecl->isTrait ? builtinTypes->traitType : builtinTypes->classType;
    TypeId externTy =
        arena->addType(ExternType{declName, staticProps, valueRoot, metatableTy, Tags{}, nullptr, module->name, classDecl->location});

    // Setup a bidirectional relationship between classes and objects
    getMutable<ExternType>(externTy)->relation.emplace(Obj{classInstanceTy});
    getMutable<ExternType>(classInstanceTy)->relation.emplace(Klass{externTy});

    attachDeclarationComments(classInstanceTy, classDecl->location);
    attachDeclarationComments(externTy, classDecl->location);

    // Luwu Nested Declarations (rfcs/nested-declarations.md): nesting gives no private access either way
    for (const AstClassNestedDeclaration& nested : classDecl->nestedDeclarations)
    {
        if (!nested.classDecl)
            continue;

        getMutable<ExternType>(externTy)->nestedDefinitionLocations.push_back(nested.classDecl->location);
        getMutable<ExternType>(classInstanceTy)->nestedDefinitionLocations.push_back(nested.classDecl->location);
    }

    // Luwu Traits (rfcs/classes/traits.md): `class<Trait>`, the class value of any class implementing the trait (see TraitInfo). It has the trait's
    // functions, expected ones included since every implementing class defines them, and is callable when the trait
    // expects `__init` (typed in visitClass, once that signature is resolved). Its name differs from the trait value's,
    // which is also a class-rooted extern type declared at the same place, so the two are never the same nominal type.
    if (classDecl->isTrait)
    {
        const ExternType::TraitInfo& traitInfo = *get<ExternType>(classInstanceTy)->traitInfo;
        ExternType::Props implementorProps;
        for (const auto& [name, prop] : staticProps)
        {
            if (!belongsToTraitAlone(traitInfo, name) && !traitInfo.notOnClassValues.count(name))
                implementorProps[name] = prop;
        }
        for (const auto& [name, prop] : traitInfo.classesOnlyProps)
            implementorProps[name] = prop;

        bool expectsInit = false;
        for (const AstClassMember& member : classDecl->members)
        {
            const AstClassMethod* method = member.get_if<AstClassMethod>();
            if (!method || !method->expectLocation)
                continue;

            if (method->functionName == "__init")
            {
                expectsInit = true;
                continue;
            }

            bool scoped = method->scopedLocation.has_value();
            bool classOnly = writtenClassOnly(method->placement, method->inheritPattern);
            if (TypeId* methodTy = memberTypesFor(classOnly, scoped, memberTypes, staticMemberTypes, scopedMemberTypes).find(method->functionName))
            {
                Property prop = Property::readonly(*methodTy);
                prop.location = method->nameLocation;
                prop.isPrivate = method->visibility == AstClassMemberVisibility::Private;
                implementorProps[method->functionName.value] = prop;
            }
        }

        TableType::Props implementorMetatableProps;
        if (expectsInit)
            implementorMetatableProps["__call"] = Property::readonly(arena->addType(BlockedType{}));

        TypeId implementorMetatable =
            arena->addType(TableType{std::move(implementorMetatableProps), std::nullopt, TypeLevel{}, scope.get(), TableState::Sealed});

        TypeId implementorTy = arena->addType(
            ExternType{
                "class<" + declName + ">",
                std::move(implementorProps),
                builtinTypes->classType,
                implementorMetatable,
                Tags{},
                nullptr,
                module->name,
                classDecl->location
            }
        );

        getMutable<ExternType>(classInstanceTy)->traitInfo->implementorClass = implementorTy;

        // `trait<Trait>`, the value of any trait needing this one, which has the members those traits get
        if (!forTraitsProps.empty())
        {
            TypeId implementorTrait = arena->addType(
                ExternType{"trait<" + declName + ">", forTraitsProps, builtinTypes->traitType, std::nullopt, Tags{}, nullptr, module->name, classDecl->location}
            );
            getMutable<ExternType>(classInstanceTy)->traitInfo->implementorTrait = implementorTrait;
        }
    }

    if (theTy)
    {
        LUAU_ASSERT(!is<BoundType>(theTy));
        [[maybe_unused]] const BlockedType* bt = get<BlockedType>(theTy);
        LUAU_ASSERT(bt);
        LUAU_ASSERT(bt->getOwner() == nullptr);

        // Luwu Symbols (rfcs/symbols.md): `symbol Continue` names its one value, not a class
        bool namesValue = classDecl->symbolKind == AstSymbolKind::Bodyless;
        emplaceType<BoundType>(asMutable(theTy), namesValue ? classInstanceTy : externTy);
    }

    // A class in a definition file is a global type, like everything else declared there.
    bool exported = classDecl->exported || (declared && !declaresFileGlobals());
    if (exported)
        scope->exportedTypeBindings[classDecl->name->name.value] =
            TypeFun{classTypeParams, classTypePackParams, classInstanceTy, classDecl->location};
    else
        scope->privateTypeBindings[classDecl->name->name.value] =
            TypeFun{classTypeParams, classTypePackParams, classInstanceTy, classDecl->location};

    classDeclRecords[classDecl->name] = std::make_unique<ClassDeclRecord>(
        ClassDeclRecord{
            classInstanceTy,
            std::move(memberTypes),
            ctorTy,
            primaryInitTy,
            std::move(classTypeParams),
            std::move(classTypePackParams),
            std::move(classValueMethodTypes),
            std::move(staticMemberTypes),
            std::move(scopedMemberTypes),
            std::move(valueMetamethodTypes),
            declared
        }
    );
    classDeclRecords[classDecl->name]->outerTypeParamCount = outerTypeParams.size();
    classDeclRecords[classDecl->name]->outerTypePackParamCount = outerTypePackParams.size();
}

// A trait named by an `implements` or `needs` entry, through the type it declares: `Trait` in this module, or
// `mod.Trait` from a module this one requires. Returns the trait's object type, or nullptr when the entry names
// nothing known to be a trait.
std::optional<ConstraintGenerator::TraitInstantiation> ConstraintGenerator::instantiateTraitRef(const ScopePtr& scope, const AstClassTraitRef& ref)
{
    if (!FFlag::LuwuGenericNominals || ref.typeArguments.size == 0)
        return std::nullopt;

    std::optional<TypeFun> traitFun = lookupTraitRef(scope, ref);
    if (!traitFun || traitFun->typeParams.empty())
        return std::nullopt;

    // the type reference `ref` spells, as `resolveType` would read it
    std::optional<AstName> prefix;
    AstName name;
    if (AstExprGlobal* global = ref.trait->as<AstExprGlobal>())
        name = global->name;
    else if (AstExprIndexName* index = ref.trait->as<AstExprIndexName>())
    {
        name = index->index;
        if (AstExprLocal* moduleLocal = index->expr->as<AstExprLocal>())
            prefix = moduleLocal->local->name;
        else if (AstExprGlobal* moduleGlobal = index->expr->as<AstExprGlobal>())
            prefix = moduleGlobal->name;
        else
            return std::nullopt;
    }
    else
        return std::nullopt;

    TraitInstantiation result;
    for (const AstTypeOrPack& arg : ref.typeArguments)
    {
        if (!arg.type)
            return std::nullopt;

        result.args.push_back(resolveType_(scope, arg.type, /* inTypeArguments */ true));
    }

    // missing arguments take the trait's defaults
    for (size_t i = 0; i < traitFun->typeParams.size(); ++i)
    {
        result.params.push_back(traitFun->typeParams[i].ty);

        if (i >= result.args.size())
            result.args.push_back(traitFun->typeParams[i].defaultValue.value_or(builtinTypes->unknownType));
    }

    result.args.resize(result.params.size());

    result.instantiated = arena->addType(PendingExpansionType{prefix, name, result.args, {}});
    addConstraint(scope, ref.location, TypeAliasExpansionConstraint{/* target */ result.instantiated});
    return result;
}

ConstraintGenerator::TraitInstantiation ConstraintGenerator::instantiateImpliedTrait(
    const ScopePtr& scope,
    Location location,
    TypeId trait,
    std::vector<TypeId> args,
    std::vector<TypeId> copiedReferences
)
{
    const ExternType* traitType = get<ExternType>(follow(trait));
    LUAU_ASSERT(traitType);

    TraitInstantiation result;
    result.params = traitType->instantiatedTypeParams;
    result.args = args;
    result.instantiated = instantiateGenericNominal(arena, trait, std::move(args), {}, copiedReferences);

    for (TypeId reference : copiedReferences)
        addConstraint(scope, location, TypeAliasExpansionConstraint{reference});

    return result;
}

TypeId ConstraintGenerator::instantiateTraitMember(
    const ScopePtr& scope,
    Location location,
    TypeId trait,
    const TraitInstantiation& instantiation,
    TypeId ty
)
{
    TypeId placeholder = arena->addType(BlockedType{});
    NotNull<Constraint> constraint = addConstraint(
        scope,
        location,
        InstantiateNominalPropConstraint{ty, placeholder, trait, instantiation.instantiated, instantiation.params, instantiation.args, {}, {}}
    );
    getMutable<BlockedType>(placeholder)->setOwner(constraint);
    return placeholder;
}

Property ConstraintGenerator::instantiateTraitProperty(
    const ScopePtr& scope,
    Location location,
    TypeId trait,
    const TraitInstantiation& instantiation,
    const Property& prop
)
{
    Property result = prop;
    if (prop.isShared())
    {
        result.readTy = instantiateTraitMember(scope, location, trait, instantiation, *prop.readTy);
        result.writeTy = result.readTy;
        return result;
    }

    if (prop.readTy)
        result.readTy = instantiateTraitMember(scope, location, trait, instantiation, *prop.readTy);
    if (prop.writeTy)
        result.writeTy = instantiateTraitMember(scope, location, trait, instantiation, *prop.writeTy);
    return result;
}

std::optional<TypeFun> ConstraintGenerator::lookupTraitRef(const ScopePtr& scope, const AstClassTraitRef& ref)
{
    if (std::optional<TypeFun> found = scope->lookupTraitRef(ref))
        return found;

    // A local isn't solved yet, so a path through tables (`entities.Trait`) starts from the one value assigned to the local
    // that the entry reads, `{ Trait = Trait }`. A local assigned more than one value isn't followed.
    AstExprIndexName* path = ref.trait->as<AstExprIndexName>();
    AstExprLocal* root = path ? pathRoot(path)->as<AstExprLocal>() : nullptr;
    std::optional<TypeId> local = root ? scope->lookup(dfg->getDef(root)) : std::nullopt;
    const TypeIds* assigned = local ? localTypes.find(*local) : nullptr;
    if (!assigned || assigned->size() != 1)
        return std::nullopt;

    return objectsThroughTables(*assigned->begin(), path);
}

TypeId ConstraintGenerator::resolveTraitRef(const ScopePtr& scope, const AstClassTraitRef& ref)
{
    std::optional<TypeFun> traitFun = lookupTraitRef(scope, ref);
    if (!traitFun)
        return nullptr;

    TypeId traitTy = follow(traitFun->type);
    const ExternType* traitType = get<ExternType>(traitTy);
    return traitType && traitType->traitInfo ? traitTy : nullptr;
}

// Luwu Traits (rfcs/classes/traits.md): "Traits 'A', 'B' and 'C' are codependent. ..." for traits that need each
// other, in the order the cycle goes. luaR_checkneedscycles words the runtime's error the same way.
static std::string codependentTraitsMessage(const std::vector<TypeId>& cycle)
{
    std::string names;
    for (size_t i = 0; i < cycle.size(); ++i)
    {
        if (i + 1 == cycle.size())
            names += " and ";
        else if (i > 0)
            names += ", ";

        // only traits are linked by `needs` (linkTraitNeeds)
        const ExternType* traitType = get<ExternType>(follow(cycle[i]));
        LUAU_ASSERT(traitType);
        names += "'" + traitType->name + "'";
    }

    return "Traits " + names +
           " are codependent. This is an unhealthy relationship; consider merging these traits or factoring out common members "
           "into a new trait";
}

void ConstraintGenerator::recordNeededTypeArguments(
    AstStatClass* trait,
    const AstClassTraitRef& ref,
    TypeId needed,
    ExternType* traitType
)
{
    std::unique_ptr<ClassDeclRecord>* record = classDeclRecords.find(trait->name);
    ScopePtr* defnScope = astClassDefiningScopes.find(trait);
    if (!record || !defnScope)
        return;

    // The type arguments are written in the trait's own generics. The trait's body binds those only after resolving their
    // defaults, so this scope binds them for the entry alone. It is registered under the entry's location, so it encloses
    // nothing else.
    ScopePtr refScope = std::make_shared<Scope>(*defnScope);
    refScope->location = ref.location;
    scopes.emplace_back(ref.location, refScope);
    (*defnScope)->children.emplace_back(refScope.get());

    std::vector<GenericTypeDefinition> typeParams = (*record)->ownTypeParams();
    for (size_t i = 0; i < trait->generics.size && i < typeParams.size(); ++i)
        refScope->privateTypeBindings[trait->generics.data[i]->name.value] = TypeFun{typeParams[i].ty};

    std::vector<GenericTypePackDefinition> typePackParams = (*record)->ownTypePackParams();
    for (size_t i = 0; i < trait->genericPacks.size && i < typePackParams.size(); ++i)
        refScope->privateTypePackBindings[trait->genericPacks.data[i]->name.value] = typePackParams[i].tp;

    if (std::optional<TraitInstantiation> instantiation = instantiateTraitRef(refScope, ref))
        traitType->traitInfo->neededTypeArguments.emplace_back(needed, std::move(instantiation->args));
}

void ConstraintGenerator::linkTraitNeeds(const ScopePtr& scope, const AstArray<AstStat*>& statements)
{
    // A trait statement, or a `declare trait` or `trait type` (Luwu Declare Statements, rfcs/declare-statements.md),
    // which the file's own block links, like it prototypes it.
    auto traitOf = [&](AstStat* stat) -> AstStatClass*
    {
        AstStatClass* trait = stat->as<AstStatClass>();
        if (AstStatDeclareClass* declared = stat->as<AstStatDeclareClass>())
        {
            bool linkedByFileBlock = declaresFileGlobals() && scope.get() != rootScope;
            trait = linkedByFileBlock ? nullptr : declared->shape;
        }

        return trait && trait->isTrait ? trait : nullptr;
    };

    for (AstStat* stat : statements)
    {
        AstStatClass* trait = traitOf(stat);
        if (!trait || trait->needs.size == 0)
            continue;

        std::unique_ptr<ClassDeclRecord>* record = classDeclRecords.find(trait->name);
        ExternType* traitType = record ? getMutable<ExternType>(follow((*record)->ty)) : nullptr;
        if (!traitType)
            continue;

        for (const AstClassTraitRef& ref : trait->needs)
        {
            TypeId needed = resolveTraitRef(scope, ref);
            if (!needed)
                continue;

            traitType->implementedTraits.push_back(needed);

            if (traitType->traitInfo && ref.typeArguments.size > 0)
                recordNeededTypeArguments(trait, ref, needed, traitType);
        }
    }

    // A trait lists a trait it needs with type arguments as an instantiation in its own generics (`Base<T>` for
    // `needs Base<T>`), so its own instantiations are subtypes of the needed trait's (`Mut<string>` of `Base<string>`). An
    // instantiation copies its template's list when it is made, so a needed trait's list is instantiated before the list
    // of a trait needing it. Traits from elsewhere were linked when their own block was.
    DenseHashMap<const ExternType*, AstStatClass*> traitDecls{nullptr};
    for (AstStat* stat : statements)
    {
        AstStatClass* trait = traitOf(stat);
        std::unique_ptr<ClassDeclRecord>* record = trait ? classDeclRecords.find(trait->name) : nullptr;
        if (const ExternType* traitType = record ? get<ExternType>(follow((*record)->ty)) : nullptr)
            traitDecls[traitType] = trait;
    }

    DenseHashSet<const ExternType*> needsInstantiated{nullptr};
    std::function<void(ExternType*)> instantiateNeeds = [&](ExternType* traitType)
    {
        AstStatClass** trait = traitType ? traitDecls.find(traitType) : nullptr;
        if (!trait || needsInstantiated.contains(traitType))
            return;

        needsInstantiated.insert(traitType);

        for (TypeId& needed : traitType->implementedTraits)
        {
            instantiateNeeds(getMutable<ExternType>(follow(needed)));

            std::vector<TypeId> copiedReferences;
            std::optional<std::vector<TypeId>> args = neededTraitTypeArguments(arena, *traitType, needed, {}, copiedReferences);
            if (args)
            {
                Location location = (*trait)->name->location;
                needed = instantiateImpliedTrait(scope, location, needed, std::move(*args), std::move(copiedReferences)).instantiated;
            }
        }
    };

    for (AstStat* stat : statements)
    {
        AstStatClass* trait = traitOf(stat);
        std::unique_ptr<ClassDeclRecord>* record = trait ? classDeclRecords.find(trait->name) : nullptr;
        if (record)
            instantiateNeeds(getMutable<ExternType>(follow((*record)->ty)));
    }

    // A trait-typed value has the members of the traits it needs, metamethods included, which every implementing class
    // implements too. Each needed trait is visited once, however the `needs` graph branches or loops.
    for (AstStat* stat : statements)
    {
        AstStatClass* trait = traitOf(stat);
        std::unique_ptr<ClassDeclRecord>* record = trait ? classDeclRecords.find(trait->name) : nullptr;
        ExternType* traitType = record ? getMutable<ExternType>(follow((*record)->ty)) : nullptr;
        if (!traitType || !traitType->traitInfo || traitType->implementedTraits.empty())
            continue;

        TableType* traitMetatable = traitType->metatable ? getMutable<TableType>(follow(*traitType->metatable)) : nullptr;
        Location location = trait->name->location;

        // A needed trait, with the type arguments its `needs` entry gives it, in this trait's generics (`needs Base<T>`)
        struct Needed
        {
            TypeId ty;
            std::optional<std::vector<TypeId>> args;
            std::vector<TypeId> copiedReferences;
        };

        std::vector<Needed> pending;
        DenseHashSet<const ExternType*> visited{nullptr};
        visited.insert(traitType);
        // the needed trait each `inherit(traits)` copy came from
        std::map<Name, const ExternType*> copiedFrom;

        // `from`'s needs. `fromArgs` are `from`'s own type arguments in this trait's generics, substituted into its entries.
        auto pushNeeds = [&](const ExternType* from, const std::optional<std::vector<TypeId>>& fromArgs)
        {
            for (TypeId listed : from->implementedTraits)
            {
                TypeId neededTy = traitTemplateOf(listed);
                const ExternType* neededType = get<ExternType>(neededTy);
                if (!neededType || visited.contains(neededType))
                    continue;

                visited.insert(neededType);

                Needed needed{neededTy, std::nullopt, {}};
                needed.args = neededTraitTypeArguments(arena, *from, neededTy, fromArgs.value_or(std::vector<TypeId>{}), needed.copiedReferences);
                pending.push_back(std::move(needed));
            }
        };

        pushNeeds(traitType, std::nullopt);

        // A trait's value implements each trait it needs that gives it everything (traitDescribesTraitValues)
        if (ExternType* traitValueType = classValueTypeOf(traitType))
        {
            for (TypeId listed : traitType->implementedTraits)
            {
                const ExternType* neededType = get<ExternType>(follow(listed));
                if (neededType && traitDescribesTraitValues(neededType))
                    traitValueType->implementedTraits.push_back(listed);
            }
        }

        // `expect trait to implement own`: each trait this one needs directly may ask it to define a member as its own
        for (TypeId listed : traitType->implementedTraits)
        {
            const ExternType* neededType = get<ExternType>(traitTemplateOf(listed));
            if (!neededType || !neededType->traitInfo)
                continue;

            const ExternType::TraitInfo& neededInfo = *neededType->traitInfo;
            for (const auto& [name, optional] : neededInfo.expectations)
            {
                auto target = neededInfo.expectTargets.find(name);
                bool ownExpectation = neededInfo.traitOnly.count(name) && !neededInfo.forTraitsExpectations.count(name) &&
                                      target != neededInfo.expectTargets.end() && target->second == ExternType::TraitInfo::Provider::Trait;
                if (!ownExpectation || definesOwnMember(trait, name))
                    continue;

                reportError(
                    location,
                    GenericError{format(
                        "Define 'own %s' in trait '%s': every trait that needs '%s' has to",
                        name.c_str(),
                        trait->name->name.value,
                        neededType->name.c_str()
                    )}
                );
            }
        }

        while (!pending.empty())
        {
            Needed needed = std::move(pending.back());
            pending.pop_back();

            const ExternType* neededType = get<ExternType>(needed.ty);
            LUAU_ASSERT(neededType);

            // `trait Mut<T> needs Base<T>`: Mut's copy of Base's `first(self): T?` returns Mut's `T`
            std::optional<TraitInstantiation> instantiation;
            if (needed.args)
                instantiation = instantiateImpliedTrait(scope, location, needed.ty, *needed.args, std::move(needed.copiedReferences));

            auto asSeenHere = [&](const Property& prop)
            {
                return instantiation ? instantiateTraitProperty(scope, location, needed.ty, *instantiation, prop) : prop;
            };

            // `expect class to implement`: only an implementing class may provide the member, not this trait
            if (neededType->traitInfo)
            {
                for (const auto& [name, provider] : neededType->traitInfo->expectTargets)
                {
                    std::optional<Location> declared = providedMemberLocation(trait, name);
                    if (provider != ExternType::TraitInfo::Provider::Class || !declared)
                        continue;

                    reportError(
                        *declared,
                        GenericError{format(
                            "Trait '%s' can't provide '%s': only classes implementing '%s' can",
                            trait->name->name.value,
                            name.c_str(),
                            neededType->name.c_str()
                        )}
                    );
                }
            }

            for (const auto& [name, prop] : neededType->props())
            {
                bool alone = neededType->traitInfo ? belongsToTraitAlone(*neededType->traitInfo, name) : belongsToTraitAlone(name);
                bool copyable = !alone && !traitType->props().count(name);
                if (copyable)
                {
                    traitType->props()[name] = asSeenHere(prop);
                    traitType->traitInfo->fromNeeds.insert(name);
                }
            }

            // `inherit(traits)`: this trait's value gets a copy of each member the needed trait gives the traits needing
            // it, unless it has the name itself, and is a `trait<Needed>`
            ExternType* traitValueType = classValueTypeOf(traitType);
            const ExternType::TraitInfo* neededInfo = neededType->traitInfo ? &*neededType->traitInfo : nullptr;
            if (traitValueType && neededInfo && neededInfo->implementorTrait)
            {
                for (const auto& [name, prop] : neededInfo->forTraitsProps)
                {
                    auto provider = copiedFrom.find(name);
                    if (provider != copiedFrom.end() && provider->second != neededType)
                        reportError(
                            location,
                            GenericError{format(
                                "Trait '%s' gets '%s' from both '%s' and '%s'; define it in '%s' to choose",
                                trait->name->name.value,
                                name.c_str(),
                                provider->second->name.c_str(),
                                neededType->name.c_str(),
                                trait->name->name.value
                            )}
                        );

                    if (traitValueType->props().count(name))
                        continue;

                    // the copy is this trait's own: implementing classes don't get it
                    traitValueType->props()[name] = asSeenHere(prop);
                    traitType->traitInfo->traitOnly.insert(name);
                    copiedFrom[name] = neededType;
                }

                traitValueType->implementedTraits.push_back(*neededInfo->implementorTrait);
            }

            const TableType* neededMetatable = neededType->metatable ? get<TableType>(follow(*neededType->metatable)) : nullptr;
            if (traitMetatable && neededMetatable)
            {
                for (const auto& [name, prop] : neededMetatable->props)
                {
                    if (traitMetatable->props.count(name))
                        continue;

                    traitMetatable->props[name] = asSeenHere(prop);
                    traitType->traitInfo->fromNeeds.insert(name);
                }
            }

            pushNeeds(neededType, needed.args);
        }
    }

    // Traits that need each other are always implemented together, so they should be one trait (the runtime raises too).
    // The traits on the shortest path of `needs` from `from` to `target`, both included; empty when there is none. A
    // breadth-first search with a visited set, so cycles elsewhere in the graph end it.
    auto needsPath = [](TypeId from, TypeId target)
    {
        // each trait reached, with the index of the trait it was reached from
        const size_t noParent = ~size_t(0);
        std::vector<std::pair<TypeId, size_t>> reached{{follow(from), noParent}};
        DenseHashSet<TypeId> visited{nullptr};
        visited.insert(follow(from));

        for (size_t i = 0; i < reached.size(); ++i)
        {
            TypeId current = reached[i].first;

            if (current == target)
            {
                std::vector<TypeId> path;
                for (size_t at = i; at != noParent; at = reached[at].second)
                    path.push_back(reached[at].first);
                std::reverse(path.begin(), path.end());
                return path;
            }

            const ExternType* currentType = get<ExternType>(current);
            if (!currentType)
                continue;

            for (TypeId listed : currentType->implementedTraits)
            {
                TypeId next = traitTemplateOf(listed);
                if (visited.contains(next))
                    continue;

                visited.insert(next);
                reached.emplace_back(next, i);
            }
        }

        return std::vector<TypeId>{};
    };

    for (AstStat* stat : statements)
    {
        AstStatClass* trait = traitOf(stat);
        if (!trait || trait->needs.size == 0)
            continue;

        std::unique_ptr<ClassDeclRecord>* record = classDeclRecords.find(trait->name);
        if (!record)
            continue;

        TypeId traitTy = follow((*record)->ty);

        for (const AstClassTraitRef& ref : trait->needs)
        {
            TypeId needed = resolveTraitRef(scope, ref);
            if (!needed)
                continue;

            if (needed == traitTy)
            {
                reportError(ref.trait->location, GenericError{format("Trait '%s' needs itself", trait->name->name.value)});
                continue;
            }

            // this trait, then the traits from `needed` back around to it
            std::vector<TypeId> cycle = needsPath(needed, traitTy);
            if (cycle.empty())
                continue;

            cycle.pop_back();
            cycle.insert(cycle.begin(), traitTy);

            reportError(ref.trait->location, GenericError{codependentTraitsMessage(cycle)});
        }
    }
}

void ConstraintGenerator::bindTraitImplementorConstructor(ClassDeclRecord* traitRecord, TypeId initSignature)
{
    const ExternType* traitType = get<ExternType>(follow(traitRecord->ty));
    const FunctionType* init = get<FunctionType>(follow(initSignature));
    if (!traitType || !traitType->traitInfo || !traitType->traitInfo->implementorClass || !init)
        return;

    const ExternType* implementor = get<ExternType>(follow(*traitType->traitInfo->implementorClass));
    const TableType* metatable = implementor && implementor->metatable ? get<TableType>(follow(*implementor->metatable)) : nullptr;
    auto call = metatable ? metatable->props.find("__call") : TableType::Props::const_iterator{};
    bool callIsBlocked = metatable && call != metatable->props.end() && call->second.readTy && is<BlockedType>(follow(*call->second.readTy));
    if (!callIsBlocked)
        return;

    // `__init(self, ...)` becomes `(class, ...) -> Trait`, like a class's own constructor
    auto [argHead, argTail] = flatten(init->argTypes);
    std::vector<TypeId> ctorArgs{builtinTypes->unknownType};
    if (argHead.size() > 1)
        ctorArgs.insert(ctorArgs.end(), argHead.begin() + 1, argHead.end());

    TypePackId ctorArgsPack = argTail ? arena->addTypePack(std::move(ctorArgs), *argTail) : arena->addTypePack(std::move(ctorArgs));
    TypeId ctor = arena->addType(FunctionType{ctorArgsPack, arena->addTypePack({traitRecord->ty}), /* defn */ std::nullopt, /* hasSelf */ true});

    if (FunctionType* ctorFtv = getMutable<FunctionType>(ctor))
        ctorFtv->argNames = init->argNames;

    emplaceType<BoundType>(asMutable(follow(*call->second.readTy)), ctor);
}

// The checks mirror luaR_implementtraits's, which raise at runtime; each error underlines the `implements` entry of the
// trait it is about (for a trait implied through `needs`, the entry that implied it).
// Luwu Traits (rfcs/classes/traits.md): a qualifier (`Json` in `function Json.name`) as the entry `implements Json` would be
static AstClassTraitRef qualifierTraitRef(AstExpr* qualifier)
{
    AstClassTraitRef ref;
    ref.trait = qualifier;
    ref.location = qualifier->location;
    return ref;
}

// Luwu Traits (rfcs/classes/traits.md): the value type of a class or trait whose object type is `objectType`
static const ExternType* classValueOf(const ExternType* objectType)
{
    if (!objectType->relation)
        return nullptr;

    const Klass* klass = get_if<Klass>(&*objectType->relation);
    return klass ? get<ExternType>(follow(klass->ty)) : nullptr;
}

TypeId ConstraintGenerator::qualifiedMemberTrait(
    const ScopePtr& scope,
    AstStatClass* cls,
    ClassDeclRecord* record,
    AstExpr* qualifiedTrait,
    const char* name,
    const char* what
)
{
    TypeId trait = resolveTraitRef(scope, qualifierTraitRef(qualifiedTrait));
    const ExternType* traitType = trait ? get<ExternType>(trait) : nullptr;
    const ExternType* classType = get<ExternType>(follow(record->ty));

    bool implemented = false;
    if (classType && traitType)
    {
        for (TypeId implementedTrait : classType->implementedTraits)
            implemented |= follow(implementedTrait) == trait;
    }

    if (!traitType)
    {
        const char* verb = cls->isTrait ? "needs" : "implements";
        reportError(qualifiedTrait->location, GenericError{format("'%s' is qualified with something that isn't a trait; qualify it with a trait '%s' %s", name, cls->name->name.value, verb)});
        return nullptr;
    }

    if (!implemented)
    {
        const char* traitName = traitType->name.c_str();
        reportError(
            qualifiedTrait->location,
            GenericError{format("'%s' %s of '%s', so it has to %s '%s'", cls->name->name.value, what, traitName, cls->isTrait ? "need" : "implement", traitName)}
        );
        return nullptr;
    }

    return trait;
}

void ConstraintGenerator::checkQualifiedField(const ScopePtr& scope, AstStatClass* cls, ClassDeclRecord* record, const AstClassProperty& prop)
{
    const char* name = prop.name.value;
    // TypeChecker2 finds the scoped field's type through the trait's type
    check(scope, prop.qualifiedTrait);
    TypeId trait = qualifiedMemberTrait(scope, cls, record, prop.qualifiedTrait, name, "sets a scoped field");
    const ExternType* traitType = trait ? get<ExternType>(trait) : nullptr;
    const ExternType::TraitInfo* info = traitType && traitType->traitInfo ? &*traitType->traitInfo : nullptr;

    std::optional<TypeId> expected;
    if (info && info->scopedFields.count(name))
    {
        if (auto it = info->scopedMembers.find(name); it != info->scopedMembers.end())
            expected = it->second;
    }

    // Luwu Traits (rfcs/classes/traits.md): the class spells the field's placement: `Animal.x = v` for one in each object,
    // `shared Animal.x = v` and `static Animal.x = v` for one on the class
    AstClassMemberPlacement placement = AstClassMemberPlacement::Shared;
    const char* requirement = "shared";
    if (info && info->scopedObjectFields.count(name))
    {
        placement = AstClassMemberPlacement::Default;
        requirement = "a field of each object";
    }
    else if (info && info->scopedStatics.count(name))
    {
        placement = AstClassMemberPlacement::Static;
        requirement = "static";
    }

    if (info && !info->scopedFields.count(name))
    {
        reportError(prop.nameLocation, GenericError{format("Trait '%s' has no scoped field '%s' to set", traitType->name.c_str(), name)});
    }
    else if (info && info->finals.count(name))
    {
        reportError(prop.nameLocation, GenericError{format("'%s' is final in trait '%s' and can't be overridden", name, traitType->name.c_str())});
    }
    else if (info && classMemberPlacementIn(cls->isTrait, prop.placement) != placement)
    {
        const char* traitName = traitType->name.c_str();
        const char* modifier = toString(placement);
        std::string message = format(
            "'%s.%s' must be %s for '%s' to implement '%s': write '%s%s%s.%s = value'",
            traitName,
            name,
            requirement,
            cls->name->name.value,
            traitName,
            modifier ? modifier : "",
            modifier ? " " : "",
            traitName,
            name
        );
        reportError(prop.placementLocation ? *prop.placementLocation : prop.nameLocation, GenericError{message});
    }

    std::optional<TypeId> annotated = prop.ty ? std::optional<TypeId>{resolveType(scope, prop.ty, false)} : std::nullopt;
    std::optional<TypeId> target = annotated ? annotated : expected;
    if (!prop.defaultValue)
        return;

    // TypeChecker2 reports a value that doesn't fit
    Inference found = check(scope, prop.defaultValue, target);
    if (target)
        addConstraint(scope, prop.defaultValue->location, SubtypeConstraint{found.ty, *target});
}

void ConstraintGenerator::checkQualifiedImplementation(
    const ScopePtr& scope,
    AstStatClass* cls,
    ClassDeclRecord* record,
    const AstClassMethod& method,
    bool declared
)
{
    const char* name = method.functionName.value;
    TypeId trait = qualifiedMemberTrait(scope, cls, record, method.qualifiedTrait, name, "implements a function");
    // TypeChecker2 checks the implementation against the trait's function through the qualifier's type
    check(scope, method.qualifiedTrait);
    const ExternType* traitType = trait ? get<ExternType>(trait) : nullptr;

    // the trait's function, as its own code has it
    std::optional<TypeId> expected;
    if (traitType)
    {
        // a trait from another module has its scoped functions' types in its TraitInfo, since its value doesn't have them
        const std::map<Name, TypeId>* local = traitFunctionSignatures.find(trait);
        const std::map<Name, TypeId>* scoped = traitType->traitInfo ? &traitType->traitInfo->scopedMembers : nullptr;
        if (auto it = local ? local->find(name) : std::map<Name, TypeId>::const_iterator{}; local && it != local->end())
            expected = it->second;
        else if (auto found = scoped ? scoped->find(name) : std::map<Name, TypeId>::const_iterator{};
                 scoped && found != scoped->end() && get<FunctionType>(follow(found->second)))
            expected = follow(found->second);
        else if (const ExternType* traitValue = classValueOf(traitType))
        {
            auto prop = traitValue->props().find(name);
            if (prop != traitValue->props().end() && prop->second.readTy && get<FunctionType>(follow(*prop->second.readTy)))
                expected = follow(*prop->second.readTy);
        }
    }

    if (traitType && !expected)
        reportError(method.nameLocation, GenericError{format("Trait '%s' has no function '%s' to implement", traitType->name.c_str(), name)});
    else if (traitType && traitType->traitInfo && traitType->traitInfo->finals.count(name))
        reportError(method.nameLocation, GenericError{format("'%s' is final in trait '%s' and can't be overridden", name, traitType->name.c_str())});

    // an unannotated implementation takes its types from the trait's function, like an override
    bool overrides = expected && hasUnannotatedSignature(method.function);
    FunctionSignature sig;
    {
        ScopedMemberValue<bool> override{checkingOverride, overrides};
        sig = checkFunctionSignature(scope, record, method.function, overrides ? expected : std::nullopt, method.function->location);
    }

    Checkpoint start = checkpoint(this);
    if (!declared)
        checkFunctionBody(sig.bodyScope, method.function);
    Checkpoint end = checkpoint(this);

    TypeId functionType = arena->addType(BlockedType{});
    NotNull<Scope> constraintScope{sig.signatureScope ? sig.signatureScope.get() : sig.bodyScope.get()};
    std::unique_ptr<Constraint> c =
        std::make_unique<Constraint>(constraintScope, method.function->location, GeneralizationConstraint{functionType, sig.signature});
    addAllAsDependencies(start, end, this, NotNull{c.get()});

    NotNull<Constraint> generalization = addConstraint(scope, std::move(c));
    getMutable<BlockedType>(functionType)->setOwner(generalization);
    module->astTypes[method.function] = functionType;
}

void ConstraintGenerator::checkScopedExpectations(const ScopePtr& scope, AstStatClass* cls)
{
    // whether `cls` declares the scoped member `name` for `trait`: `scoped function name` or `scoped name` in a trait, or
    // its version `function Trait.name` or `Trait.name = value` in a class or a trait that needs `trait`
    auto declares = [&](TypeId trait, const Name& name)
    {
        for (const AstClassMember& member : cls->members)
        {
            const AstClassMethod* method = member.get_if<AstClassMethod>();
            const AstClassProperty* prop = member.get_if<AstClassProperty>();
            AstName memberName = method ? method->functionName : prop->name;
            if (memberName != name.c_str())
                continue;

            bool scoped = method ? method->scopedLocation.has_value() : prop->scopedLocation.has_value();
            AstExpr* qualifiedTrait = method ? method->qualifiedTrait : prop->qualifiedTrait;
            if (cls->isTrait && scoped)
                return true;
            if (qualifiedTrait && resolveTraitRef(scope, qualifierTraitRef(qualifiedTrait)) == trait)
                return true;
        }

        return false;
    };

    const AstArray<AstClassTraitRef>& refs = cls->isTrait ? cls->needs : cls->implements;
    for (const AstClassTraitRef& ref : refs)
    {
        TypeId trait = resolveTraitRef(scope, ref);
        const ExternType* traitType = trait ? get<ExternType>(trait) : nullptr;
        if (!traitType || !traitType->traitInfo)
            continue;

        for (const auto& [name, optional] : traitType->traitInfo->scopedExpectations)
        {
            if (optional || declares(trait, name))
                continue;

            const char* traitName = traitType->name.c_str();
            const char* className = cls->name->name.value;
            bool isField = traitType->traitInfo->scopedFields.count(name) > 0;
            if (cls->isTrait)
                reportError(
                    ref.location,
                    GenericError{format(
                        "'%s' needs '%s', so it has to declare 'scoped %s%s'", className, traitName, isField ? "" : "function ", name.c_str()
                    )}
                );
            else
                reportError(
                    ref.location,
                    GenericError{format(
                        "Missing %s '%s.%s' required for '%s' to implement '%s'", isField ? "field" : "function", traitName, name.c_str(), className, traitName
                    )}
                );
        }
    }
}

void ConstraintGenerator::checkTraitArguments(const ScopePtr& initializerScope, AstStatClass* cls)
{
    for (const AstClassTraitRef& ref : cls->implements)
    {
        TypeId trait = resolveTraitRef(initializerScope, ref);
        const ExternType* traitType = trait ? get<ExternType>(trait) : nullptr;
        const ExternType::TraitInfo* info = traitType ? &*traitType->traitInfo : nullptr;

        if (!info)
        {
            for (AstExpr* arg : ref.args)
                check(initializerScope, arg);
            continue;
        }

        const std::vector<ExternType::TraitInfo::Parameter>& params = info->parameters;

        size_t required = 0;
        for (const ExternType::TraitInfo::Parameter& param : params)
            if (!param.hasDefault)
                required++;

        if (!ref.hasArgs && required > 0)
        {
            std::string signature = traitType->name + "(";
            for (size_t i = 0; i < params.size(); ++i)
                signature += (i > 0 ? ", " : "") + params[i].name;
            signature += ")";

            reportError(ref.trait->location, GenericError{format("This trait must be called: '%s'", signature.c_str())});
        }
        else if (ref.hasArgs && (ref.args.size < required || ref.args.size > params.size()))
        {
            std::string expected = required == params.size() ? std::to_string(required) : format("%zu to %zu", required, params.size());
            reportError(
                ref.location,
                GenericError{format(
                    "Trait '%s' takes %s argument%s, but %zu %s given",
                    traitType->name.c_str(),
                    expected.c_str(),
                    params.size() == 1 ? "" : "s",
                    ref.args.size,
                    ref.args.size == 1 ? "was" : "were"
                )}
            );
        }

        // Each argument is the value of the parameter's field, and is checked against its type. A generic trait's field
        // types mention its own generic parameters, which the arguments aren't checked against.
        std::optional<TypeFun> traitFun = lookupTraitRef(initializerScope, ref);
        bool isGeneric = traitFun && (!traitFun->typeParams.empty() || !traitFun->typePackParams.empty());

        for (size_t i = 0; i < ref.args.size; ++i)
        {
            AstExpr* arg = ref.args.data[i];
            auto field = i < params.size() && !isGeneric ? traitType->props().find(params[i].name) : traitType->props().end();
            std::optional<TypeId> expectedType = field != traitType->props().end() ? field->second.readTy : std::nullopt;

            Inference found = check(initializerScope, arg, expectedType);
            if (expectedType)
                addConstraint(initializerScope, arg->location, SubtypeConstraint{found.ty, *expectedType});
        }
    }
}

void ConstraintGenerator::resolveSelfFieldTemplate(const ScopePtr& traitScope, ClassDeclRecord* trait, const AstClassProperty& field)
{
    ExternType* traitType = getMutable<ExternType>(follow(trait->ty));
    if (!traitType || !traitType->traitInfo)
        return;

    ExternType::TraitInfo& info = *traitType->traitInfo;
    if (!info.selfMarker)
        info.selfMarker = arena->addType(GenericType{traitScope.get(), "Self", Polarity::Mixed});

    // Resolved before the field's own type, which then has the last word on what the annotation resolved to
    ScopePtr templateScope = std::make_shared<Scope>(traitScope);
    templateScope->privateTypeBindings["Self"] = TypeFun{*info.selfMarker};
    info.selfFieldTemplates[field.name.value] = resolveType(templateScope, field.ty, /* inTypeArguments */ false);
}

std::map<Name, TypeId> ConstraintGenerator::implementTraits(const ScopePtr& scope, AstStatClass* cls, ClassDeclRecord* record)
{
    std::map<Name, TypeId> expectedFieldTypes;

    ExternType* classType = getMutable<ExternType>(follow(record->ty));
    if (!classType)
        return expectedFieldTypes;

    const std::string className = cls->name->name.value;

    // The listed traits, then the traits without parameters they need, each once (the runtime's rule)
    std::vector<std::pair<TypeId, Location>> traits;
    DenseHashSet<TypeId> seen{nullptr};

    // A generic trait listed with type arguments (`implements Listable<string>`): the class implements that
    // instantiation, and what it gets from the trait has the arguments substituted for the trait's generics
    std::map<TypeId, TraitInstantiation> instantiations;

    for (const AstClassTraitRef& ref : cls->implements)
    {
        TypeId trait = resolveTraitRef(scope, ref);
        if (!trait || seen.contains(trait))
            continue;

        seen.insert(trait);
        traits.emplace_back(trait, ref.trait->location);

        if (std::optional<TraitInstantiation> instantiation = instantiateTraitRef(scope, ref))
            instantiations.emplace(trait, std::move(*instantiation));
    }

    // `ty`, a type from `trait`'s declaration, as the class sees it
    auto instantiateMember = [&](TypeId trait, TypeId ty, Location location) -> TypeId
    {
        auto it = instantiations.find(trait);
        if (it == instantiations.end())
            return ty;

        return instantiateTraitMember(scope, location, trait, it->second, ty);
    };

    auto instantiateProperty = [&](TypeId trait, const Property& prop, Location location)
    {
        auto it = instantiations.find(trait);
        if (it == instantiations.end())
            return prop;

        return instantiateTraitProperty(scope, location, trait, it->second, prop);
    };

    // A trait function generic over `Self`, as this class has it: the class for `Self` and for `self` (`Self & Trait`),
    // so it isn't generic in the class
    auto instantiateSelfFunction = [&](TypeId trait, const Property& prop, const ExternType::TraitInfo::SelfFunction& function, Location location)
    {
        TraitInstantiation instantiation;
        if (auto it = instantiations.find(trait); it != instantiations.end())
            instantiation = it->second;
        else
            instantiation.instantiated = trait;

        instantiation.params.push_back(function.generic);
        instantiation.args.push_back(record->ty);
        if (function.selfType)
        {
            instantiation.params.push_back(function.selfType);
            instantiation.args.push_back(record->ty);
        }

        return instantiateTraitProperty(scope, location, trait, instantiation, prop);
    };

    // A member of `trait` as this class has it
    auto instantiateMemberOf = [&](TypeId trait, const ExternType* traitType, const Name& name, const Property& prop, Location location)
    {
        const ExternType::TraitInfo& info = *traitType->traitInfo;
        if (auto function = info.selfFunctions.find(name); function != info.selfFunctions.end())
            return instantiateSelfFunction(trait, prop, function->second, location);
        return instantiateProperty(trait, prop, location);
    };

    // A trait field naming `Self`, as this class has it: the field's template with the class for `Self`, and the trait's
    // arguments for its generics
    auto instantiateSelfField = [&](TypeId trait, const Property& prop, TypeId fieldTemplate, TypeId selfMarker, Location location)
    {
        TraitInstantiation instantiation;
        if (auto it = instantiations.find(trait); it != instantiations.end())
            instantiation = it->second;
        else
            instantiation.instantiated = trait;

        instantiation.params.push_back(selfMarker);
        instantiation.args.push_back(record->ty);

        Property templated = prop;
        templated.readTy = fieldTemplate;
        if (prop.writeTy)
            templated.writeTy = fieldTemplate;

        return instantiateTraitProperty(scope, location, trait, instantiation, templated);
    };

    for (size_t i = 0; i < traits.size(); ++i)
    {
        const ExternType* traitType = get<ExternType>(traits[i].first);
        LUAU_ASSERT(traitType);

        for (TypeId listed : traitType->implementedTraits)
        {
            TypeId needed = traitTemplateOf(listed);
            const ExternType* neededType = get<ExternType>(needed);
            bool implied = neededType && neededType->traitInfo && !neededType->traitInfo->hasParameters;

            if (!implied || seen.contains(needed))
                continue;

            seen.insert(needed);
            traits.emplace_back(needed, traits[i].second);

            // `implements Mut<string>`, where `Mut<T>` needs `Base<T>`, implements `Base<string>`. A mismatch with a
            // listed `Base<...>` is reported by TypeChecker2, once the arguments are solved.
            auto needing = instantiations.find(traits[i].first);
            std::vector<TypeId> needingArguments = needing != instantiations.end() ? needing->second.args : std::vector<TypeId>{};
            std::vector<TypeId> copiedReferences;
            std::optional<std::vector<TypeId>> arguments =
                neededTraitTypeArguments(arena, *traitType, needed, needingArguments, copiedReferences);
            if (!arguments)
                continue;

            Location location = traits[i].second;
            instantiations.emplace(needed, instantiateImpliedTrait(scope, location, needed, std::move(*arguments), std::move(copiedReferences)));
        }
    }


    auto fieldNamesOf = [](const ExternType* objectType) -> std::set<Name>*
    {
        ClassFieldUserData* data = dynamic_cast<ClassFieldUserData*>(objectType->userData.get());
        return data ? &data->fieldNames : nullptr;
    };

    ExternType* classValueType = classValueTypeOf(classType);
    TableType* classMetatable = classType->metatable ? getMutable<TableType>(follow(*classType->metatable)) : nullptr;
    std::set<Name>* classFields = fieldNamesOf(classType);

    // What the class declares itself, before any trait adds to it, and which trait added each name since
    std::set<Name> own;
    for (const auto& [name, _] : classType->props())
        own.insert(name);
    if (classMetatable)
    {
        for (const auto& [name, _] : classMetatable->props)
            own.insert(name);
    }

    // The class's own member `name`, as it declares it
    auto ownProperty = [&](const Name& name) -> const Property*
    {
        if (auto it = classType->props().find(name); it != classType->props().end())
            return &it->second;
        if (classMetatable)
        {
            if (auto it = classMetatable->props.find(name); it != classMetatable->props.end())
                return &it->second;
        }
        return nullptr;
    };

    // the class's own statics, before any trait adds to its value
    std::set<Name> ownStatics;
    if (classValueType)
    {
        for (const auto& [name, _] : classValueType->props())
            ownStatics.insert(name);
    }

    // A class may define a function a trait also defines, replacing the trait's, but not change whether it is public:
    // that is part of what the trait promises about every class implementing it. A method is both on the class's value
    // and in its metatable, so it is met twice.
    std::set<Name> accessReported;

    // Where the class declares its own member `name`: a field, a function, or a primary constructor parameter
    auto ownMemberLocation = [&](const Name& name) -> std::optional<Location>
    {
        for (const AstClassMember& member : cls->members)
        {
            if (const AstClassProperty* prop = member.get_if<AstClassProperty>(); prop && name == prop->name.value && !prop->qualifiedTrait)
                return prop->nameLocation;
            if (const AstClassMethod* method = member.get_if<AstClassMethod>(); method && name == method->functionName.value)
                return method->nameLocation;
        }

        if (cls->primaryConstructor)
        {
            for (AstLocal* param : cls->primaryConstructor->args)
                if (name == param->name.value)
                    return param->location;
        }

        return std::nullopt;
    };

    // An error about the class's own member `name` goes on the trait it breaks and on the member itself
    auto reportOnMember = [&](const Name& name, Location traitLocation, const std::string& message)
    {
        reportError(traitLocation, GenericError{message});

        if (std::optional<Location> memberLocation = ownMemberLocation(name))
            reportError(*memberLocation, GenericError{message});
    };

    // "'x' must be public for 'C' to implement 'T'"
    auto reportRequirement = [&](const Name& name, const char* requirement, const ExternType* traitType, Location location)
    {
        reportOnMember(
            name, location, format("'%s' must be %s for '%s' to implement '%s'", name.c_str(), requirement, className.c_str(), traitType->name.c_str())
        );
    };

    auto checkOverrideAccess = [&](
        const Name& name,
        const Property& traitProp,
        const Property* ownProp,
        const ExternType* traitType,
        Location location
    )
    {
        bool changesAccess = ownProp && ownProp->isPrivate != traitProp.isPrivate;
        if (!changesAccess || !accessReported.insert(name).second)
            return;

        reportRequirement(name, traitProp.isPrivate ? "private" : "public", traitType, location);
    };

    // Whether the class gives its own field `name` a value: a default, or the primary constructor parameter it restates
    auto ownFieldHasValue = [&](const Name& name)
    {
        for (const AstClassMember& member : cls->members)
        {
            const AstClassProperty* prop = member.get_if<AstClassProperty>();
            if (prop && name == prop->name.value && prop->defaultValue && !prop->qualifiedTrait)
                return true;
        }

        if (cls->primaryConstructor)
        {
            for (AstLocal* param : cls->primaryConstructor->args)
                if (name == param->name.value)
                    return true;
        }

        return false;
    };

    // A class field that overrides a trait's keeps what the trait promises about it: whether it is public, whether it
    // is const, and its type, which TypeChecker2 compares (checkTraitFieldExpectations) and an unannotated initializer
    // is inferred against. The class also has to give it a value: otherwise it would keep a value the trait computes,
    // but lose a constant one (luaR_implementtraits refuses it too).
    auto checkFieldOverride = [&](const Name& name, const Property& traitProp, TypeId trait, const ExternType* traitType, Location location)
    {
        const Property* ownProp = ownProperty(name);
        checkOverrideAccess(name, traitProp, ownProp, traitType, location);

        bool changesConst = ownProp && ownProp->isConst != traitProp.isConst;
        if (changesConst && accessReported.insert(name).second)
            reportRequirement(name, traitProp.isConst ? "const" : "non-const", traitType, location);

        if (!ownFieldHasValue(name))
            reportOnMember(
                name,
                location,
                format(
                    "Class '%s' overrides '%s' of trait '%s', so it has to give '%s' a value",
                    className.c_str(),
                    name.c_str(),
                    traitType->name.c_str(),
                    name.c_str()
                )
            );

        if (traitProp.readTy)
            expectedFieldTypes.try_emplace(name, instantiateMember(trait, *traitProp.readTy, location));
    };

    // An expected `__init` asks for a constructor; the POD table constructor's `__init` doesn't count
    bool hasConstructor = cls->primaryConstructor != nullptr;
    for (const AstClassMember& member : cls->members)
    {
        if (const AstClassMethod* method = member.get_if<AstClassMethod>(); method && method->functionName == "__init")
            hasConstructor = true;
    }

    // Every trait that provides each name the class doesn't define itself
    std::map<Name, std::vector<const ExternType*>> providers;
    for (const auto& traitEntry : traits)
    {
        const ExternType* traitType = get<ExternType>(traitEntry.first);
        const ExternType::TraitInfo& info = *traitType->traitInfo;

        // A static (on the trait's value) is overridden by the class's own static, an instance member by its own member
        auto addProvider = [&](const Name& name, bool isStatic)
        {
            bool provided = !belongsToTraitAlone(info, name) && !info.expectations.count(name) && !info.fromNeeds.count(name);
            bool classDefines = isStatic ? ownStatics.count(name) > 0 : own.count(name) > 0;
            if (!provided || classDefines)
                return;

            std::vector<const ExternType*>& list = providers[name];
            if (std::find(list.begin(), list.end(), traitType) == list.end())
                list.push_back(traitType);
        };

        for (const auto& [name, _] : traitType->props())
            addProvider(name, /* isStatic */ false);

        const TableType* traitMetatable = traitType->metatable ? get<TableType>(follow(*traitType->metatable)) : nullptr;
        if (traitMetatable)
        {
            for (const auto& [name, _] : traitMetatable->props)
                addProvider(name, /* isStatic */ false);
        }

        if (const ExternType* traitValueType = classValueTypeOf(traitType))
        {
            for (const auto& [name, _] : traitValueType->props())
            {
                if (!info.notOnClassValues.count(name))
                    addProvider(name, /* isStatic */ true);
            }
        }
        for (const auto& [name, _] : info.classesOnlyProps)
            addProvider(name, /* isStatic */ true);
    }

    // The trait whose member the class gets for each name: a trait's function overrides the function of a trait it
    // needs, so the provider that needs every other one wins (luaR_overridingtrait's rule). Absent when none does.
    std::map<Name, const ExternType*> winners;
    for (const auto& [name, list] : providers)
    {
        for (const ExternType* candidate : list)
        {
            bool needsAll = std::all_of(
                list.begin(),
                list.end(),
                [&](const ExternType* other)
                {
                    return other == candidate || isSubclass(candidate, other);
                }
            );

            if (needsAll)
            {
                winners[name] = candidate;
                break;
            }
        }
    }

    // For a name no provider wins, the first two providers neither of which needs the other, as the runtime reports them.
    // A name can be both a property and a metamethod of one trait, so each clash is reported once.
    std::map<Name, std::pair<const ExternType*, const ExternType*>> clashes;
    std::set<Name> clashReported;
    for (const auto& [name, list] : providers)
    {
        if (winners.count(name))
            continue;

        for (size_t i = 0; i < list.size() && !clashes.count(name); ++i)
        {
            for (size_t j = i + 1; j < list.size() && !clashes.count(name); ++j)
            {
                bool related = isSubclass(list[i], list[j]) || isSubclass(list[j], list[i]);
                if (!related)
                    clashes[name] = {list[i], list[j]};
            }
        }
    }

    for (const auto& traitEntry : traits)
    {
        TypeId trait = traitEntry.first;
        // a named local rather than a structured binding: the lambdas below capture it (C++17)
        Location location = traitEntry.second;

        auto instantiation = instantiations.find(trait);
        TypeId implemented = instantiation != instantiations.end() ? instantiation->second.instantiated : trait;
        classType->implementedTraits.push_back(implemented);

        const ExternType* traitType = get<ExternType>(trait);
        const ExternType::TraitInfo& info = *traitType->traitInfo;
        std::set<Name>* traitFields = fieldNamesOf(traitType);

        // the class's value is a `class<Trait>`, and implements the trait itself when nothing in it needs an object
        if (classValueType && info.implementorClass)
            classValueType->implementedTraits.push_back(*info.implementorClass);
        if (classValueType && traitDescribesClassValues(traitType))
            classValueType->implementedTraits.push_back(implemented);

        auto isTraitField = [&](const Name& name)
        {
            return traitFields && traitFields->count(name) > 0;
        };

        // Whether the trait's member `name` is added to the class, reporting a clash when it can't be
        auto provide = [&](const Name& name, const Property& traitProp)
        {
            // a trait's constructor and hooks belong to the trait alone, and a needed trait's members to that trait
            if (belongsToTraitAlone(info, name) || info.expectations.count(name) || info.fromNeeds.count(name))
                return false;

            // The class's own member overrides the trait's, a field as well as a function, unless the trait's is final
            if (own.count(name))
            {
                bool classDeclaresField = classFields && classFields->count(name);
                bool overridesField = isTraitField(name) && classDeclaresField;

                if (isTraitField(name) != classDeclaresField)
                    reportOnMember(name, location, format("'%s' is already provided by trait '%s'", name.c_str(), traitType->name.c_str()));
                else if (info.finals.count(name))
                    reportOnMember(name, location, format("'%s' is final in trait '%s' and can't be overridden", name.c_str(), traitType->name.c_str()));
                else if (overridesField)
                    checkFieldOverride(name, traitProp, trait, traitType, location);
                else
                    checkOverrideAccess(name, traitProp, ownProperty(name), traitType, location);

                return false;
            }

            if (auto winner = winners.find(name); winner != winners.end())
                return winner->second == traitType;

            // No provider needs every other one: reported once, on the entry of the second of the clashing pair
            auto clash = clashes.find(name);
            bool reportsHere = clash != clashes.end() && clash->second.second == traitType;
            if (!reportsHere || !clashReported.insert(name).second)
                return false;

            const ExternType* first = clash->second.first;
            std::string message = format(
                "Traits '%s' and '%s' both provide '%s' and neither needs the other; define '%s' in class '%s' to choose",
                first->name.c_str(),
                traitType->name.c_str(),
                name.c_str(),
                name.c_str(),
                className.c_str()
            );

            reportError(location, GenericError{std::move(message)});
            return false;
        };

        for (const auto& [name, prop] : traitType->props())
        {
            if (!provide(name, prop))
                continue;

            auto selfTemplate = info.selfFieldTemplates.find(name);
            if (selfTemplate != info.selfFieldTemplates.end() && info.selfMarker)
                classType->props()[name] = instantiateSelfField(trait, prop, selfTemplate->second, *info.selfMarker, location);
            else
                classType->props()[name] = instantiateMemberOf(trait, traitType, name, prop, location);

            if (classFields && isTraitField(name))
                classFields->insert(name);
        }

        ExternType* traitValueType = classValueTypeOf(traitType);
        if (traitValueType && classValueType)
        {
            // the class value gets the trait value's members implementing classes' values read, and the ones only they read
            std::vector<std::pair<Name, Property>> classValueMembers;
            for (const auto& [name, prop] : traitValueType->props())
            {
                if (!info.notOnClassValues.count(name))
                    classValueMembers.emplace_back(name, prop);
            }
            for (const auto& [name, prop] : info.classesOnlyProps)
                classValueMembers.emplace_back(name, prop);

            for (const auto& [name, prop] : classValueMembers)
            {
                bool provided = !belongsToTraitAlone(info, name) && info.expectations.count(name) == 0;
                if (provided && ownStatics.count(name))
                {
                    // provide() met the members objects read, and reported a final one there
                    bool staticOnly = traitType->props().count(name) == 0;
                    auto own = classValueType->props().find(name);
                    if (staticOnly && info.finals.count(name))
                        reportOnMember(
                            name, location, format("'%s' is final in trait '%s' and can't be overridden", name.c_str(), traitType->name.c_str())
                        );
                    else
                        checkOverrideAccess(name, prop, own != classValueType->props().end() ? &own->second : nullptr, traitType, location);
                    continue;
                }

                // the winning provider's static (a method is on the value too; its winner is the same)
                auto winner = winners.find(name);
                bool isWinner = winner == winners.end() || winner->second == traitType;
                if (provided && isWinner && !classValueType->props().count(name))
                    classValueType->props()[name] = instantiateMemberOf(trait, traitType, name, prop, location);
            }
        }

        const TableType* traitMetatable = traitType->metatable ? get<TableType>(follow(*traitType->metatable)) : nullptr;
        if (traitMetatable && classMetatable)
        {
            for (const auto& [name, prop] : traitMetatable->props)
            {
                if (provide(name, prop))
                    classMetatable->props[name] = instantiateMemberOf(trait, traitType, name, prop, location);
            }
        }
    }

    // Every expectation has to be met by the finished class, by the class itself or by another trait
    for (const auto& [trait, location] : traits)
    {
        const ExternType* traitType = get<ExternType>(trait);

        for (const auto& [name, optional] : traitType->traitInfo->expectations)
        {
            // `expect trait to implement own`: the traits needing it define the member, not the class
            if (traitType->traitInfo->traitOnly.count(name))
                continue;

            // `expect trait to implement`: only a trait that needs this one may provide the member
            auto target = traitType->traitInfo->expectTargets.find(name);
            bool onlyTraitsProvide = target != traitType->traitInfo->expectTargets.end() &&
                                     target->second == ExternType::TraitInfo::Provider::Trait;
            if (onlyTraitsProvide && (own.count(name) || ownStatics.count(name)))
            {
                reportOnMember(
                    name,
                    location,
                    format(
                        "Class '%s' can't provide '%s': only traits that need '%s' can",
                        className.c_str(),
                        name.c_str(),
                        traitType->name.c_str()
                    )
                );
                continue;
            }

            // An expected `__init` asks for a constructor, of any access (the trait may call a private one). Its
            // parameters are compared with the constructor's by TypeChecker2.
            if (name == "__init")
            {
                if (!hasConstructor)
                    reportError(
                        location,
                        GenericError{format("Missing constructor required for '%s' to implement '%s'", className.c_str(), traitType->name.c_str())}
                    );
                continue;
            }

            auto expectedProp = traitType->props().find(name);
            auto found = classType->props().find(name);
            bool inMetatable = classMetatable && classMetatable->props.count(name);

            if (found == classType->props().end() && !inMetatable)
            {
                // an optional function the class leaves out reads as nil, with the trait's `F?` type
                if (optional && expectedProp != traitType->props().end() && expectedProp->second.readTy)
                {
                    classType->props()[name] = instantiateProperty(trait, expectedProp->second, location);
                    continue;
                }

                // TypeChecker2 reports it, once the member's type is known (checkTraitFieldExpectations)
                continue;
            }

            if (found == classType->props().end() || expectedProp == traitType->props().end())
                continue;

            if (found->second.isPrivate != expectedProp->second.isPrivate)
                reportRequirement(name, expectedProp->second.isPrivate ? "private" : "public", traitType, location);
            else if (found->second.isConst != expectedProp->second.isConst)
                reportRequirement(name, expectedProp->second.isConst ? "const" : "non-const", traitType, location);
            // A field's type is compared with the trait's by TypeChecker2, once both are known. An unannotated field's
            // default is inferred against it, so `const kind = "Bolt"` fits `expect const kind: "Las" | "Bolt"`.
            std::set<Name>* traitFields = fieldNamesOf(traitType);
            if (traitFields && traitFields->count(name) && expectedProp->second.readTy)
                expectedFieldTypes.try_emplace(name, instantiateMember(trait, *expectedProp->second.readTy, location));
        }
    }

    return expectedFieldTypes;
}

void ConstraintGenerator::prototypeTypeDefinitions(const ScopePtr& scope, AstStatBlock* block)
{
    DenseHashMap<Name, Location> typeNameLocations{Name{}};

    bool hasTypeFunction = false;
    ScopePtr typeFunctionEnvScope;

    // Luwu Declare Statements (rfcs/declare-statements.md): an extern type or class declared in a `do` block applies to
    // the whole file, like every declaration, so the file's own block prototypes them too.
    AstArray<AstStat*> statements = block->body;
    std::vector<AstStat*> withNestedDeclarations;
    if (declaresFileGlobals() && scope.get() == rootScope)
    {
        withNestedDeclarations.assign(block->body.begin(), block->body.end());
        for (AstStat* stat : block->body)
        {
            if (AstStatBlock* inner = stat->as<AstStatBlock>())
                collectNestedTypeDeclarations(inner, withNestedDeclarations);
        }
        statements = AstArray<AstStat*>{withNestedDeclarations.data(), withNestedDeclarations.size()};
    }

    // In order to enable mutually-recursive type aliases, we need to
    // populate the type bindings before we actually check any of the
    // alias statements.
    for (AstStat* stat : statements)
    {
        if (auto alias = stat->as<AstStatTypeAlias>())
        {
            if (FFlag::LuauDisallowRedefiningBuiltinTypes && globalScope->builtinTypeNames.contains(alias->name.value))
            {
                reportError(alias->location, DuplicateTypeDefinition{alias->name.value});
                continue;
            }

            // A type alias might have no name if the code is syntactically
            // illegal. We mustn't prepopulate anything in this case.
            if (alias->name == kParseNameError || alias->name == "typeof")
                continue;

            // Luwu Nested Declarations (rfcs/nested-declarations.md): `type Response.Success = T` is a member of
            // `Response`, prototyped with the other member types (prototypeMemberTypes)
            if (alias->qualifiers.size > 0)
                continue;

            if (const Location* loc = typeNameLocations.find(alias->name.value))
            {
                reportError(alias->location, DuplicateTypeDefinition{alias->name.value, *loc});
                continue;
            }

            ScopePtr defnScope = childScope(alias, scope);

            TypeId initialType = arena->addType(BlockedType{});
            TypeFun initialFun{initialType};

            /* The boolean toggle `addTypes` decides whether or not to introduce the generic type/pack param into the privateType/Pack bindings.
               This map is used by resolveType(Pack) to determine whether or not to produce an error for `F<T... = ...T>`. Because we are delaying
               the the initialization of the generic default to the point at which we check the type alias, we need to ensure that we don't
               prematurely add `T` as this will cause us to allow the above example (T is in the bindings so we return that as the resolved type).
               Done this way, we can evaluate the default safely and then introduce the variable into the map again once the default has been
               evaluated. Note, only generic type aliases support default generic parameters.
             */

            for (const auto& [name, gen] : createGenerics(defnScope, alias->generics, /* useCache */ true, /* addTypes */ false))
            {
                initialFun.typeParams.push_back(gen);
            }

            for (const auto& [name, genPack] : createGenericPacks(defnScope, alias->genericPacks, /* useCache */ true, /* addTypes */ false))
            {
                initialFun.typePackParams.push_back(genPack);
            }
            initialFun.definitionLocation = alias->location;
            if (alias->errorHint)
                initialFun.errorHint = arena->addType(BlockedType{});

            if (alias->exported)
                scope->exportedTypeBindings[alias->name.value] = std::move(initialFun);
            else
                scope->privateTypeBindings[alias->name.value] = std::move(initialFun);

            astTypeAliasDefiningScopes[alias] = defnScope;
            typeNameLocations[alias->name.value] = alias->location;
        }
        else if (auto function = stat->as<AstStatTypeFunction>())
        {
            hasTypeFunction = true;

            // If a type function w/ same name has already been defined, error for having duplicates
            if (const Location* loc = typeNameLocations.find(function->name.value))
            {
                reportError(function->location, DuplicateTypeDefinition{function->name.value, *loc});
                continue;
            }

            // Create TypeFunctionInstanceType
            std::vector<TypeId> typeParams;
            typeParams.reserve(function->body->args.size);

            std::vector<GenericTypeDefinition> quantifiedTypeParams;
            quantifiedTypeParams.reserve(function->body->args.size);

            for (size_t i = 0; i < function->body->args.size; i++)
            {
                std::string name = format("T%zu", i);
                TypeId ty = arena->addType(GenericType{name, Polarity::Unknown});
                typeParams.push_back(ty);

                GenericTypeDefinition genericTy{ty};
                quantifiedTypeParams.push_back(genericTy);
            }

            if (FFlag::LuauTypeFunctionStructuredErrors)
            {
                if (std::optional<TypeFunctionError> error = typeFunctionRuntime->registerFunction(function))
                    reportError(function->location, BuiltInTypeFunctionError{*error});
            }
            else
            {
                if (std::optional<std::string> error = typeFunctionRuntime->registerFunction_DEPRECATED(function))
                    reportError(function->location, GenericError{*error});
            }

            UserDefinedFunctionData udtfData;

            udtfData.owner = module;
            udtfData.definition = function;

            TypeId typeFunctionTy = arena->addType(
                TypeFunctionInstanceType{NotNull{&builtinTypes->typeFunctions->userFunc}, std::move(typeParams), {}, function->name, udtfData}
            );

            TypeFun typeFunction{std::move(quantifiedTypeParams), typeFunctionTy};

            typeFunction.definitionLocation = function->location;

            // Set type bindings and definition locations for this user-defined type function
            if (function->exported)
                scope->exportedTypeBindings[function->name.value] = std::move(typeFunction);
            else
                scope->privateTypeBindings[function->name.value] = std::move(typeFunction);

            typeNameLocations[function->name.value] = function->location;
        }
        else if (auto classDeclaration = stat->as<AstStatDeclareExternType>())
        {
            // A class might have no name if the code is syntactically
            // illegal. We mustn't prepopulate anything in this case.
            if (classDeclaration->name == kParseNameError)
                continue;

            // Luwu Declare Statements (rfcs/declare-statements.md): the file's own block has prototyped it already.
            if (declaresFileGlobals() && scope.get() != rootScope)
                continue;

            if (const Location* loc = typeNameLocations.find(classDeclaration->name.value))
            {
                // Luwu: at the name; the declaration spans its whole body
                reportError(classDeclaration->nameLocation, DuplicateTypeDefinition{classDeclaration->name.value, *loc});
                continue;
            }

            ScopePtr defnScope = childScope(classDeclaration, scope);

            if (FFlag::LuwuExternTypeUseDefinitionScope || FFlag::LuwuGenericNominals)
                astExternTypeDefiningScopes[classDeclaration] = defnScope;

            TypeId initialType = arena->addType(BlockedType{});
            TypeFun initialFun{initialType};
            initialFun.definitionLocation = classDeclaration->location;

            if (FFlag::LuwuGenericNominals)
            {
                for (const auto& [name, gen] : createGenerics(defnScope, classDeclaration->generics, /* useCache */ true, /* addTypes */ false))
                    initialFun.typeParams.push_back(gen);

                for (const auto& [name, genPack] :
                     createGenericPacks(defnScope, classDeclaration->genericPacks, /* useCache */ true, /* addTypes */ false))
                    initialFun.typePackParams.push_back(genPack);
            }

            externTypeBindings(*scope, classDeclaration)[classDeclaration->name.value] = std::move(initialFun);

            typeNameLocations[classDeclaration->name.value] = classDeclaration->location;
        }
        else if (auto classDecl = stat->as<AstStatClass>())
        {
            prototypeClass(scope, classDecl, typeNameLocations, /* declared= */ false);
        }
        else if (auto declaredClass = stat->as<AstStatDeclareClass>())
        {
            // Luwu Declare Statements (rfcs/declare-statements.md): the file's own block has prototyped it already.
            if (declaresFileGlobals() && scope.get() != rootScope)
                continue;

            prototypeClass(scope, declaredClass->shape, typeNameLocations, /* declared= */ true);
        }
    }

    prototypeMemberTypes(scope, statements);

    if (FFlag::LuwuTraits)
    {
        // Luwu Traits (rfcs/classes/traits.md): a trait can need one another module exports (`needs core.Element`), so the
        // block's requires are imported before its traits are linked. Visiting each `local` imports it again, to the same
        // types.
        for (AstStat* stat : statements)
        {
            if (AstStatLocal* statLocal = stat->as<AstStatLocal>())
                importRequiredTypes(scope, statLocal);
        }

        linkTraitNeeds(scope, statements);
    }

    if (hasTypeFunction)
        typeFunctionEnvScope = std::make_shared<Scope>(typeFunctionRuntime->rootScope);

    std::vector<TypeFunctionInstanceType*> createdTypeFunctions;
    DenseHashMap<AstStatTypeFunction*, const TypeFunctionInstanceType*> referencedTypeFunctions{nullptr};

    // Additional pass for user-defined type functions to fill in their environments completely
    for (AstStat* stat : block->body)
    {
        if (auto function = stat->as<AstStatTypeFunction>())
        {
            // Similar to global pre-population, create a binding for each type function in the scope upfront
            TypeId bt = arena->addType(BlockedType{});
            typeFunctionEnvScope->bindings[function->name] = Binding{bt, function->location};
            astTypeFunctionEnvironmentScopes[function] = typeFunctionEnvScope;

            // Find the type function we have already created
            TypeFunctionInstanceType* mainTypeFun = nullptr;

            if (auto it = scope->privateTypeBindings.find(function->name.value); it != scope->privateTypeBindings.end())
                mainTypeFun = getMutable<TypeFunctionInstanceType>(it->second.type);

            if (!mainTypeFun)
            {
                if (auto it = scope->exportedTypeBindings.find(function->name.value); it != scope->exportedTypeBindings.end())
                    mainTypeFun = getMutable<TypeFunctionInstanceType>(it->second.type);
            }

            // Fill it with all visible type functions and referenced type aliases
            if (mainTypeFun)
            {
                createdTypeFunctions.push_back(mainTypeFun);

                GlobalNameCollector globalNameCollector;
                stat->visit(&globalNameCollector);

                UserDefinedFunctionData& userFuncData = mainTypeFun->userFuncData;
                size_t level = 0;

                auto addToEnvironment = [this, &globalNameCollector, &referencedTypeFunctions](
                                            UserDefinedFunctionData& userFuncData, ScopePtr scope, const Name& name, TypeFun tf, size_t level
                                        )
                {
                    if (auto ty = get<TypeFunctionInstanceType>(follow(tf.type)); ty && ty->userFuncData.definition)
                    {
                        if (userFuncData.environmentFunction.find(name))
                            return;

                        userFuncData.environmentFunction[name] = std::make_pair(ty->userFuncData.definition, level);

                        referencedTypeFunctions[ty->userFuncData.definition] = ty;

                        if (auto it = astTypeFunctionEnvironmentScopes.find(ty->userFuncData.definition))
                        {
                            if (auto existing = (*it)->linearSearchForBinding(name, /* traverseScopeChain */ false))
                                scope->bindings[ty->userFuncData.definition->name] = Binding{existing->typeId, ty->userFuncData.definition->location};
                        }
                    }
                    else if (!get<TypeFunctionInstanceType>(follow(tf.type)))
                    {
                        if (userFuncData.environmentAlias.find(name))
                            return;

                        AstName astName = module->names->get(name.c_str());

                        // Only register globals that we have detected to be used
                        if (!globalNameCollector.names.find(astName))
                            return;

                        // Function evaluation environment needs a stable reference to the alias
                        module->typeFunctionAliases.push_back(std::make_unique<TypeFun>(tf));

                        userFuncData.environmentAlias[name] = std::make_pair(module->typeFunctionAliases.back().get(), level);

                        // TODO: create a specific type alias type
                        scope->bindings[astName] = Binding{builtinTypes->anyType, tf.definitionLocation.value_or(Location())};
                    }
                };

                // Go up the scopes to register type functions and aliases, but without reaching into the global scope
                for (Scope* curr = scope.get(); curr && curr != globalScope.get(); curr = curr->parent.get())
                {
                    for (auto& [name, tf] : curr->privateTypeBindings)
                        addToEnvironment(userFuncData, typeFunctionEnvScope, name, tf, level);

                    for (auto& [name, tf] : curr->exportedTypeBindings)
                        addToEnvironment(userFuncData, typeFunctionEnvScope, name, tf, level);

                    level++;
                }
            }
        }
    }

    if (typeFunctionEnvScope)
    {
        TypeFunctionEnvGlobalBinder binder{NotNull{typeFunctionEnvScope.get()}, dfg};

        for (AstStat* stat : block->body)
        {
            if (auto function = stat->as<AstStatTypeFunction>())
            {
                binder.current = function->name;
                function->body->visit(&binder);
            }
        }
    }

    // Finally, we need to include aliases from functions we might call
    for (TypeFunctionInstanceType* type : createdTypeFunctions)
    {
        UserDefinedFunctionData& sourceFuncData = type->userFuncData;

        // Go over all functions in our environment
        for (const auto& [targetFuncName, definitionAndLevel] : sourceFuncData.environmentFunction)
        {
            if (const TypeFunctionInstanceType** it = referencedTypeFunctions.find(definitionAndLevel.first))
            {
                const UserDefinedFunctionData& targetFuncData = (*it)->userFuncData;

                for (const auto& [aliasName, typeAndLevel] : targetFuncData.environmentAlias)
                {
                    if (!sourceFuncData.environmentAlias.find(aliasName))
                    {
                        // Combine definition levels because we are viewing target function aliases from the perspective of the target function
                        sourceFuncData.environmentAlias[aliasName] = {typeAndLevel.first, typeAndLevel.second + definitionAndLevel.second};
                    }
                }
            }
        }
    }
}

namespace
{

// Whether `local` is read or written anywhere in `node`
bool mentionsLocal(AstNode* node, const AstLocal* local)
{
    struct Finder : AstVisitor
    {
        const AstLocal* local = nullptr;
        bool found = false;

        bool visit(AstNode*) override
        {
            return !found;
        }

        bool visit(AstExprLocal* expr) override
        {
            found = found || expr->local == local;
            return false;
        }
    };

    Finder finder;
    finder.local = local;
    node->visit(&finder);
    return finder.found;
}

// The argument holding the value when `call` pushes onto `receiver`: `x:push(v)`, `x:pushback(v)`, `x:pushfront(v)`, or
// `x:insert(i, v)`. nullopt for any other call, or one whose arguments read `receiver` themselves.
std::optional<size_t> pushedValueIndex(const AstExprCall* call, const AstLocal* receiver)
{
    const AstExprIndexName* method = call->self ? call->func->as<AstExprIndexName>() : nullptr;
    const AstExprLocal* object = method ? method->expr->as<AstExprLocal>() : nullptr;
    if (!object || object->local != receiver)
        return std::nullopt;

    std::optional<size_t> index;
    if (method->index == "push" || method->index == "pushback" || method->index == "pushfront")
        index = 0;
    else if (method->index == "insert")
        index = 1;
    if (!index || *index >= call->args.size)
        return std::nullopt;

    for (AstExpr* arg : call->args)
    {
        if (mentionsLocal(arg, receiver))
            return std::nullopt;
    }
    return index;
}

} // namespace

// Luwu collections: finds each `local x = C()` in `block`, without arguments or an annotation, whose next use is a push.
// Its constructor gets an element type that push binds (firstPushElementTypes, firstPushes). The solver only applies it
// when `C` turns out to be Vec or VecDeque.
void ConstraintGenerator::findFirstPushes(AstStatBlock* block)
{
    for (size_t i = 0; i < block->body.size; i++)
    {
        const AstStatLocal* declaration = block->body.data[i]->as<AstStatLocal>();
        bool oneValue = declaration && declaration->vars.size == 1 && declaration->values.size == 1;
        if (!oneValue || declaration->vars.data[0]->annotation)
            continue;

        AstExprCall* constructor = declaration->values.data[0]->as<AstExprCall>();
        bool empty = constructor && constructor->args.size == 0 && !constructor->self && constructor->typeArguments.size == 0;
        if (!empty || constructor->func->is<AstExprInstantiate>())
            continue;

        AstLocal* container = declaration->vars.data[0];
        for (size_t j = i + 1; j < block->body.size; j++)
        {
            AstStat* stat = block->body.data[j];
            if (!mentionsLocal(stat, container))
                continue;

            const AstStatExpr* statement = stat->as<AstStatExpr>();
            AstExprCall* push = statement ? statement->expr->as<AstExprCall>() : nullptr;
            if (std::optional<size_t> valueIndex = push ? pushedValueIndex(push, container) : std::nullopt)
            {
                TypeId elementType = arena->addType(BlockedType{});
                firstPushElementTypes[constructor] = elementType;
                firstPushes[push] = FirstPush{elementType, *valueIndex};
            }
            break;
        }
    }
}

ControlFlow ConstraintGenerator::visitBlockWithoutChildScope(const ScopePtr& scope, AstStatBlock* block)
{
    RecursionCounter counter{&recursionCount};

    if (recursionCount >= DFInt::LuauConstraintGeneratorRecursionLimit)
    {
        reportCodeTooComplex(block->location);
        return ControlFlow::None;
    }

    prototypeTypeDefinitions(scope, block);
    if (FFlag::DebugLuwuBuiltinClasses)
        findFirstPushes(block);

    std::optional<ControlFlow> firstControlFlow;
    for (AstStat* stat : block->body)
    {
        ControlFlow cf = visit(scope, stat);
        if (cf != ControlFlow::None && !firstControlFlow)
            firstControlFlow = cf;
    }

    return firstControlFlow.value_or(ControlFlow::None);
}

ControlFlow ConstraintGenerator::visit(const ScopePtr& scope, AstStat* stat)
{
    RecursionCounter counter{&recursionCount};
    std::optional<RecursionLimiter> limiter;

    if (recursionCount >= DFInt::LuauConstraintGeneratorRecursionLimit)
    {
        reportCodeTooComplex(stat->location);
        return ControlFlow::None;
    }

    if (auto s = stat->as<AstStatBlock>())
        return visit(scope, s);
    else if (auto i = stat->as<AstStatIf>())
        return visit(scope, i);
    else if (auto match = stat->as<AstStatMatch>())
        return visit(scope, match);
    else if (auto s = stat->as<AstStatWhile>())
        return visit(scope, s);
    else if (auto s = stat->as<AstStatRepeat>())
        return visit(scope, s);
    else if (stat->is<AstStatBreak>())
        return ControlFlow::Breaks;
    else if (stat->is<AstStatContinue>())
        return ControlFlow::Continues;
    else if (auto r = stat->as<AstStatReturn>())
        return visit(scope, r);
    else if (auto g = stat->as<AstStatGive>())
        return visit(scope, g);
    else if (auto item = stat->as<AstStatComprehensionItem>())
        return visit(scope, item);
    else if (auto e = stat->as<AstStatExpr>())
    {
        checkPack(scope, e->expr);
        applyOrLeaveRefinements(scope, AstArray<AstExpr*>{&e->expr, 1});

        if (auto call = e->expr->as<AstExprCall>(); call && dfg->callNeverReturns(call))
            return ControlFlow::Throws;

        return ControlFlow::None;
    }
    else if (auto s = stat->as<AstStatLocal>())
        return visit(scope, s);
    else if (auto s = stat->as<AstStatFor>())
        return visit(scope, s);
    else if (auto s = stat->as<AstStatForIn>())
        return visit(scope, s);
    else if (auto a = stat->as<AstStatAssign>())
        return visit(scope, a);
    else if (auto a = stat->as<AstStatCompoundAssign>())
        return visit(scope, a);
    else if (auto p = stat->as<AstStatPush>())
        return visit(scope, p);
    else if (auto a = stat->as<AstStatOkAssign>())
        return visit(scope, a);
    else if (auto f = stat->as<AstStatFunction>())
        return visit(scope, f);
    else if (auto f = stat->as<AstStatLocalFunction>())
        return visit(scope, f);
    else if (auto a = stat->as<AstStatTypeAlias>())
        return visit(scope, a);
    else if (auto f = stat->as<AstStatTypeFunction>())
        return visit(scope, f);
    else if (auto s = stat->as<AstStatDeclareGlobal>())
        return visit(scope, s);
    else if (auto s = stat->as<AstStatDeclareFunction>())
        return visit(scope, s);
    else if (auto s = stat->as<AstStatDeclareExternType>())
        return visit(scope, s);
    else if (auto s = stat->as<AstStatDeclareClass>())
        return visit(scope, s);
    else if (auto s = stat->as<AstStatClass>())
    {
        LUAU_ASSERT(FFlag::LuwuClasses);
        return visit(scope, s);
    }
    else if (auto s = stat->as<AstStatError>())
        return visit(scope, s);
    else
    {
        LUAU_ASSERT(0 && "Internal error: Unknown AstStat type");
        return ControlFlow::None;
    }
}

ConstraintGenerator::ResolvedAnnotation ConstraintGenerator::resolveLocalAnnotation(const ScopePtr& scope, AstLocal* local)
{
    if (ResolvedAnnotation* resolved = bundleElementAnnotations.find(local))
        return *resolved;

    polarity = Polarity::Positive;
    if (FFlag::DebugLuwuLiteralTypes)
        return resolveLiteralCheckAnnotation(scope, local->annotation, /* inTypeArguments */ false, /* replaceErrorWithFresh */ false);
    return ResolvedAnnotation{resolveType(scope, local->annotation, /* inTypeArguments */ false), std::nullopt};
}

// Luwu bundles: each `.(...)` (Parser::parseDotPositional) that `expr` can evaluate to, looking through parentheses,
// if-else branches, the values a `do` expression gives and a `match`'s arms
static void collectDotPositionals(AstExpr* expr, std::vector<AstExprCall*>& out)
{
    if (AstExprGroup* group = expr->as<AstExprGroup>())
    {
        collectDotPositionals(group->expr, out);
    }
    else if (AstExprIfElse* ifElse = expr->as<AstExprIfElse>())
    {
        collectDotPositionals(ifElse->trueExpr, out);
        collectDotPositionals(ifElse->falseExpr, out);
    }
    else if (AstExprDo* doExpr = expr->as<AstExprDo>(); doExpr && !doExpr->shorthand)
    {
        for (AstStatGive* give : doExpr->gives())
        {
            if (!give->item)
                collectDotPositionals(give->value, out);
        }
    }
    else if (AstExprMatch* match = expr->as<AstExprMatch>())
    {
        for (const AstMatchArm& arm : match->arms)
            collectDotPositionals(arm.value, out);
    }
    else if (AstExprCall* call = expr->as<AstExprCall>(); call && call->fromDotPositional)
    {
        out.push_back(call);
    }
}

// Luwu bundles: how many values the `.(...)` that `expr` evaluates to holds, the first of collectDotPositionals whose size
// is known. 0 when there's none.
static size_t dotPositionalSize(AstExpr* expr)
{
    std::vector<AstExprCall*> calls;
    collectDotPositionals(expr, calls);

    for (AstExprCall* call : calls)
    {
        if (call->args.size == 0)
            continue;

        // a last value that's a call or `...` decides the size at runtime
        AstExpr* last = call->args.data[call->args.size - 1];
        if (!last->is<AstExprCall>() && !last->is<AstExprVarargs>())
            return call->args.size;
    }
    return 0;
}

// Luwu Destructuring (rfcs/destructuring.md): a positional pattern on a `.(...)` value gives the bundle its elements'
// annotations as its expected type, so `const .(format: Format, extension: string) = .("Zip", "zip")` checks "Zip"
// against `Format` instead of widening it to `string`. An element without an annotation expects nothing, and is `unknown`
// in the bundle's expected type, which pushes nothing into its value.
std::optional<TypeId> ConstraintGenerator::expectedBundleType(const ScopePtr& scope, AstStatLocal* statLocal)
{
    AstDestructurePattern* pattern = statLocal->destructure;
    if (!pattern || !pattern->positional || statLocal->vars.size != 1 || statLocal->values.size != 1 || statLocal->vars.data[0]->annotation)
        return std::nullopt;

    // the bundle class of each fixed size, as the `bundle` library exports them, then `BigBundle` for any larger one
    static const char* const kBundles[] = {
        "Bundle0", "Bundle1", "Bundle2", "Bundle3", "Bundle4", "Bundle5", "Bundle6",
    };
    static constexpr size_t kBundleCount = sizeof(kBundles) / sizeof(kBundles[0]);

    size_t size = dotPositionalSize(statLocal->values.data[0]);
    const char* className = size < kBundleCount ? kBundles[size] : "BigBundle";
    if (size == 0 || pattern->fields.size != size || !globalScope->lookupImportedType("bundle", className))
        return std::nullopt;

    std::vector<std::optional<TypeId>> elements;
    std::vector<TypeId> positions;
    bool annotated = false;
    for (const AstDestructureField& field : pattern->fields)
    {
        AstLocal* local = field.target.location ? nullptr : field.target.local;
        if (!local || !local->annotation)
        {
            elements.push_back(std::nullopt);
            positions.push_back(builtinTypes->unknownType);
            continue;
        }

        ResolvedAnnotation annotation = resolveLocalAnnotation(scope, local);
        bundleElementAnnotations[local] = annotation;
        elements.push_back(annotation.type);
        positions.push_back(annotation.type);
        annotated = true;
    }

    if (!annotated)
        return std::nullopt;

    expectDotPositionalElements(statLocal->values.data[0], elements);

    // a `BigBundle`'s positions are its one type pack
    std::vector<TypeId> typeArguments;
    std::vector<TypePackId> packArguments;
    if (size < kBundleCount)
        typeArguments = std::move(positions);
    else
        packArguments.push_back(arena->addTypePack(std::move(positions)));

    TypeId bundle =
        arena->addType(PendingExpansionType{AstName{"bundle"}, AstName{className}, std::move(typeArguments), std::move(packArguments)});
    addConstraint(globalScope, statLocal->location, TypeAliasExpansionConstraint{/* target */ bundle});
    return bundle;
}

// Each `.(...)` that `expr` evaluates to (collectDotPositionals) with as many values as there are elements
void ConstraintGenerator::expectDotPositionalElements(AstExpr* expr, const std::vector<std::optional<TypeId>>& elements)
{
    std::vector<AstExprCall*> calls;
    collectDotPositionals(expr, calls);

    for (AstExprCall* call : calls)
    {
        if (call->args.size == elements.size())
            dotPositionalElementTypes[call] = elements;
    }
}

ControlFlow ConstraintGenerator::visit(const ScopePtr& scope, AstStatLocal* statLocal)
{
    std::vector<TypeId> annotatedTypes;
    annotatedTypes.reserve(statLocal->vars.size);
    bool hasAnnotation = false;

    std::vector<std::optional<TypeId>> expectedTypes;
    expectedTypes.reserve(statLocal->vars.size);

    std::vector<TypeId> assignees;
    assignees.reserve(statLocal->vars.size);

    // Luwu literal types: a local annotated `literal<B>` takes its value's literal type, so it is inferred like an
    // unannotated one, with `B` as the expected type
    std::vector<bool> literalLocals(statLocal->vars.size, false);

    // Used to name the first value type, even if it's not placed in varTypes,
    // for the purpose of synthetic name attribution.
    std::optional<TypeId> firstValueType;

    for (AstLocal* local : statLocal->vars)
    {
        const Location location = local->location;

        TypeId assignee;
        if (FFlag::DebugLuauCFG)
        {
            assignee = resolveLHSType(scope, location, CFG::LValue{Symbol{local}});
        }
        else
        {
            assignee = arena->addType(BlockedType{});
        }

        localTypes.try_insert(assignee, {});
        assignees.push_back(assignee);

        if (!firstValueType)
            firstValueType = assignee;

        ResolvedAnnotation annotation{nullptr, std::nullopt};
        if (local->annotation)
            annotation = resolveLocalAnnotation(scope, local);

        if (annotation.check)
        {
            literalLocals[assignees.size() - 1] = true;
            module->literalLocals[local] = *annotation.check;

            annotatedTypes.push_back(builtinTypes->unknownType);
            expectedTypes.emplace_back(annotation.type);
            scope->bindings[local] = Binding{builtinTypes->unknownType, location};
            inferredBindings[local] = {scope.get(), location, {assignee}};
        }
        else if (local->annotation)
        {
            hasAnnotation = true;
            TypeId annotationTy = annotation.type;
            annotatedTypes.push_back(annotationTy);
            expectedTypes.emplace_back(annotationTy);
            scope->bindings[local] = Binding{annotationTy, location};
        }
        else
        {
            // annotatedTypes must contain one type per local.  If a particular
            // local has no annotation at, assume the most conservative thing.
            annotatedTypes.push_back(builtinTypes->unknownType);

            expectedTypes.emplace_back(std::nullopt);
            scope->bindings[local] = Binding{builtinTypes->unknownType, location};

            inferredBindings[local] = {scope.get(), location, {assignee}};
        }

        if (!FFlag::DebugLuauCFG)
        {
            DefId def = dfg->getDef(local);
            scope->lvalueTypes[def] = assignee;
        }
    }

    if (std::optional<TypeId> bundle = expectedBundleType(scope, statLocal))
        expectedTypes[0] = bundle;

    Checkpoint start = checkpoint(this);
    TypePackId rvaluePack = checkPack(scope, statLocal->values, expectedTypes).tp;
    Checkpoint end = checkpoint(this);
    applyOrLeaveRefinements(scope, statLocal->values);

    std::vector<TypeId> deferredTypes;
    auto [head, tail] = flatten(rvaluePack);

    DenseHashSet<BlockedType*> freshBlockedTypes{nullptr};

    for (size_t i = 0; i < statLocal->vars.size && i < head.size(); ++i)
    {
        if (!literalLocals[i])
            continue;

        if (std::optional<TypeId> literal = undecidedLiteral(head[i]))
            emplaceType<BoundType>(asMutable(follow(head[i])), *literal);

        // The value has to fit `B`. TypeChecker2 reports a value that isn't a literal.
        if (TypeId* base = module->astResolvedTypes.find(statLocal->vars.data[i]->annotation))
            addConstraint(scope, statLocal->values.data[std::min(i, statLocal->values.size - 1)]->location, SubtypeConstraint{head[i], *base});
    }

    for (size_t i = 0; i < statLocal->vars.size; ++i)
    {
        LUAU_ASSERT(get<BlockedType>(assignees[i]));
        TypeIds* localDomain = localTypes.find(assignees[i]);
        LUAU_ASSERT(localDomain);

        if (statLocal->vars.data[i]->annotation && !literalLocals[i])
        {
            localDomain->insert(annotatedTypes[i]);
            if (i >= head.size() && tail)
            {
                deferredTypes.push_back(arena->addType(BlockedType{}));
                freshBlockedTypes.insert(getMutable<BlockedType>(deferredTypes.back()));
            }
        }
        else
        {
            if (i < head.size())
            {
                localDomain->insert(head[i]);
            }
            else if (tail)
            {
                deferredTypes.push_back(arena->addType(BlockedType{}));
                localDomain->insert(deferredTypes.back());
                freshBlockedTypes.insert(getMutable<BlockedType>(deferredTypes.back()));
            }
            else
            {
                localDomain->insert(builtinTypes->nilType);
            }
        }
    }

    if (hasAnnotation)
    {
        TypePackId annotatedPack = arena->addTypePack(std::move(annotatedTypes));
        addConstraint(scope, statLocal->location, PackSubtypeConstraint{rvaluePack, annotatedPack});
    }

    if (!deferredTypes.empty())
    {
        LUAU_ASSERT(tail);
        NotNull<Constraint> uc = addConstraint(scope, statLocal->location, UnpackConstraint{deferredTypes, *tail});

        addAllAsDependencies(start, end, this, uc);
        // This is a separate set from `deferredTypes` to
        // distinguish between blocked types we just minted
        // and blocked types that correspond to annotations.
        for (BlockedType* bt : freshBlockedTypes)
            bt->setOwner(uc);
    }

    if (statLocal->vars.size == 1 && statLocal->values.size == 1 && firstValueType && scope.get() == rootScope && !hasAnnotation)
    {
        AstLocal* var = statLocal->vars.data[0];
        AstExpr* value = statLocal->values.data[0];

        if (value->is<AstExprTable>())
            addConstraint(scope, value->location, NameConstraint{*firstValueType, var->name.value, /*synthetic*/ true});
        else if (const AstExprCall* call = value->as<AstExprCall>())
        {
            if (matchSetMetatable(*call))
                addConstraint(scope, value->location, NameConstraint{*firstValueType, var->name.value, /*synthetic*/ true});
        }
    }

    importRequiredTypes(scope, statLocal);

    // Luwu: a table or function written as a local's value is that local's own (attachDeclarationComments)
    for (AstExpr* value : statLocal->values)
    {
        bool literal = value->is<AstExprTable>() || value->is<AstExprFunction>();
        if (TypeId* valueTy = literal ? module->astTypes.find(value) : nullptr)
            attachDeclarationComments(*valueTy, statLocal->location);
    }

    return ControlFlow::None;
}

void ConstraintGenerator::importRequiredTypes(const ScopePtr& scope, AstStatLocal* statLocal)
{
    // To correctly handle 'require', we need to import the exported type bindings into the variable 'namespace'.
    for (size_t i = 0; i < statLocal->values.size && i < statLocal->vars.size; ++i)
    {
        const AstExprCall* call = statLocal->values.data[i]->as<AstExprCall>();
        if (!call)
            continue;

        auto maybeRequire = matchRequire(*call);
        if (!maybeRequire)
            continue;

        AstExpr* require = *maybeRequire;

        const Name name{statLocal->vars.data[i]->name.value};

        auto moduleInfo = moduleResolver->resolveModuleInfo(module->name, *require);
        ModulePtr module = moduleInfo ? moduleResolver->getModule(moduleInfo->name) : nullptr;
        if (!module)
        {
            scope->unresolvedRequires.insert(name);
            continue;
        }

        scope->importedTypeBindings[name] = module->exportedTypeBindings;
        scope->importedModules[name] = moduleInfo->name;

        // Luwu Nested Declarations (rfcs/nested-declarations.md): a module exports `Response.Success` by its qualified name,
        // so `m.Response.Success` resolves through the prefix `m.Response`
        std::vector<Name> prefixes{name};
        for (const auto& [exportedName, tf] : module->exportedTypeBindings)
        {
            size_t dot = exportedName.rfind('.');
            if (dot == Name::npos)
                continue;

            Name prefix = name + "." + exportedName.substr(0, dot);
            scope->importedTypeBindings[prefix][exportedName.substr(dot + 1)] = tf;
            prefixes.push_back(std::move(prefix));
        }

        // Imported typeArguments of requires that transitively refer to current module have to be replaced with 'any'
        for (const auto& [location, path] : requireCycles)
        {
            if (path.empty() || path.front() != moduleInfo->name)
                continue;

            for (const Name& prefix : prefixes)
            {
                for (auto& [name, tf] : scope->importedTypeBindings[prefix])
                    tf = TypeFun{{}, {}, builtinTypes->anyType};
            }
        }
    }

    bindModuleAliases(scope, statLocal);

    if (FFlag::LuwuClasses)
        bindImportedTypes(scope, statLocal);
}

// Luwu Destructuring (rfcs/destructuring.md): how deep `hub.a.b` paths to modules a required module exports go, and how
// many of them one local imports. Modules that export the same modules under several names multiply the paths.
constexpr size_t kMaxExportedModuleDepth = 8;
constexpr size_t kMaxExportedModulePaths = 256;

// Luwu Destructuring (rfcs/destructuring.md): a local holding a module, `const m = require(p)`, `const m = hub.t` or
// `const m = other`, imports its types like a require does, along with the modules it exports (`m.t.Cat`). An exported
// one is exported as a module too.
void ConstraintGenerator::bindModuleAliases(const ScopePtr& scope, AstStatLocal* statLocal)
{
    for (size_t i = 0; i < statLocal->values.size && i < statLocal->vars.size; ++i)
    {
        AstLocal* local = statLocal->vars.data[i];
        const Name name{local->name.value};
        AstExpr* value = statLocal->values.data[i];

        // A require was imported just before this, under the local's name
        const AstExprCall* call = value->as<AstExprCall>();
        bool isRequire = call && matchRequire(*call);

        std::optional<Name> path = isRequire ? std::optional<Name>{name} : importedModulePath(scope, value);
        std::optional<ModuleName> moduleName = path ? findImportedModule(scope, *path) : std::nullopt;
        ModulePtr imported = moduleName && *moduleName != module->name ? moduleResolver->getModule(*moduleName) : nullptr;

        // A builtin library (`const lib = collections`) has its types filed in the global scope but no module to resolve
        if (!imported && !isRequire && moduleName)
        {
            if (const std::unordered_map<Name, TypeFun>* types = findImportedTypes(scope, *path))
            {
                scope->importedTypeBindings[name] = *types;
                scope->importedModules[name] = *moduleName;
            }
        }

        if (!imported)
            continue;

        if (!isRequire)
        {
            scope->importedTypeBindings[name] = imported->exportedTypeBindings;
            scope->importedModules[name] = *moduleName;
        }

        importExportedModules(scope, name, imported, *moduleName);

        if (local->isExported && scope.get() == rootScope)
            module->exportedModules[name] = *moduleName;
    }
}

// Imports the modules `imported` (named `importedName`) exports under `alias.field`, and the ones they export under
// `alias.field.field`, shorter paths first
void ConstraintGenerator::importExportedModules(
    const ScopePtr& scope,
    const Name& alias,
    const ModulePtr& imported,
    const ModuleName& importedName
)
{
    struct PendingPath
    {
        Name path;
        ModulePtr module;
        // the modules the path went through, `module` last
        std::vector<ModuleName> modules;
    };

    std::vector<PendingPath> queue{PendingPath{alias, imported, {importedName}}};
    size_t importedPaths = 0;
    for (size_t i = 0; i < queue.size(); ++i)
    {
        // a copy: pushing to the queue can move its entries
        const PendingPath current = queue[i];
        if (current.modules.size() > kMaxExportedModuleDepth)
            continue;

        for (const auto& [field, nestedName] : current.module->exportedModules)
        {
            // A module in a require cycle with this one isn't checked yet. One already on the path (two modules that
            // export each other) is imported under the shorter path.
            bool onPath = std::find(current.modules.begin(), current.modules.end(), nestedName) != current.modules.end();
            bool revisits = nestedName == module->name || onPath;
            ModulePtr nested = revisits ? nullptr : moduleResolver->getModule(nestedName);
            if (!nested)
                continue;

            if (importedPaths == kMaxExportedModulePaths)
                return;
            ++importedPaths;

            const Name path = current.path + "." + field;
            scope->importedTypeBindings[path] = nested->exportedTypeBindings;
            scope->importedModules[path] = nestedName;

            std::vector<ModuleName> modules = current.modules;
            modules.push_back(nestedName);
            queue.push_back(PendingPath{path, nested, std::move(modules)});
        }
    }
}

// The name a module is imported under when `expr` holds one: a local (`m`), or a path through the modules it exports
// (`hub.t`)
std::optional<Name> ConstraintGenerator::importedModulePath(const ScopePtr& scope, const AstExpr* expr)
{
    std::optional<Name> path;
    if (const AstExprLocal* local = expr->as<AstExprLocal>())
        path = Name{local->local->name.value};
    // a builtin library, whose types the global scope files like a required module's
    else if (const AstExprGlobal* global = expr->as<AstExprGlobal>())
        path = Name{global->name.value};
    else if (const AstExprIndexName* index = expr->as<AstExprIndexName>())
    {
        if (std::optional<Name> base = importedModulePath(scope, index->expr))
            path = *base + "." + index->index.value;
    }

    if (!path || !findImportedModule(scope, *path))
        return std::nullopt;

    return path;
}

const std::unordered_map<Name, TypeFun>* ConstraintGenerator::findImportedTypes(const ScopePtr& scope, const Name& path)
{
    for (const Scope* s = scope.get(); s; s = s->parent.get())
    {
        if (auto it = s->importedTypeBindings.find(path); it != s->importedTypeBindings.end())
            return &it->second;
    }

    return nullptr;
}

std::optional<ModuleName> ConstraintGenerator::findImportedModule(const ScopePtr& scope, const Name& path)
{
    for (const Scope* s = scope.get(); s; s = s->parent.get())
    {
        if (auto it = s->importedModules.find(path); it != s->importedModules.end())
            return it->second;
    }

    return std::nullopt;
}

// Luwu Destructuring (rfcs/destructuring.md): a local bound to a field of a module that exports a type of the same name,
// `local Point = geometry.Point`, `local Point = require(...).Point` or a destructured `const geometry.{Point} =
// require(...)`, brings that type along, as if `type Point = geometry.Point` were written next to it. The type is a
// class's for a class, and any type the module exports under the field's name otherwise. A builtin library's types come
// the same way (`const .{ option } = collections`). An exported local exports the type too. A type the scope already
// declares under that name wins.
void ConstraintGenerator::bindImportedTypes(const ScopePtr& scope, AstStatLocal* statLocal)
{
    for (size_t i = 0; i < statLocal->values.size && i < statLocal->vars.size; ++i)
    {
        const AstExprIndexName* index = statLocal->values.data[i]->as<AstExprIndexName>();
        if (!index)
            continue;

        std::optional<TypeFun> imported = importedFieldType(scope, index);
        if (!imported)
            continue;

        AstLocal* local = statLocal->vars.data[i];
        const Name name{local->name.value};
        if (scope->privateTypeBindings.count(name) || scope->exportedTypeBindings.count(name))
            continue;

        if (local->isExported)
            scope->exportedTypeBindings[name] = *imported;
        else
            scope->privateTypeBindings[name] = *imported;

        importedTypeLocals.insert(local);
    }
}

// The type a required module exports under `index`'s field name, read through a local holding the module
// (`geometry.Point`), a module it exports (`hub.t.Point`), a builtin library (`collections.option`) or straight off the
// require (`require(...).Point`)
std::optional<TypeFun> ConstraintGenerator::importedFieldType(const ScopePtr& scope, const AstExprIndexName* index)
{
    const Name field{index->index.value};
    std::optional<TypeFun> imported;

    if (std::optional<Name> modulePath = importedModulePath(scope, index->expr))
        imported = scope->lookupImportedType(*modulePath, field);
    else if (const AstExprCall* call = index->expr->as<AstExprCall>())
    {
        std::optional<AstExpr*> require = matchRequire(*call);
        std::optional<ModuleInfo> moduleInfo = require ? moduleResolver->resolveModuleInfo(module->name, **require) : std::nullopt;
        ModulePtr required = moduleInfo ? moduleResolver->getModule(moduleInfo->name) : nullptr;
        if (!required)
            return std::nullopt;

        // A module in a require cycle with this one has no types to give yet
        for (const RequireCycle& cycle : requireCycles)
        {
            if (!cycle.path.empty() && cycle.path.front() == moduleInfo->name)
                return std::nullopt;
        }

        if (auto it = required->exportedTypeBindings.find(field); it != required->exportedTypeBindings.end())
            imported = it->second;
    }

    return imported;
}

// Luwu Destructuring (rfcs/destructuring.md): a module that returns its classes in a table, `return { Cat = Cat }` or
// `return .{Cat}`, exports their types under the table's keys, like `export class` does. A required module in it is
// exported as one (`return { t = t }`).
void ConstraintGenerator::exportReturnedTypes(const ScopePtr& scope, AstStatReturn* ret)
{
    if (scope.get() != rootScope || ret->list.size != 1)
        return;

    const AstExprTable* table = ret->list.data[0]->as<AstExprTable>();
    if (!table)
        return;

    for (const AstExprTable::Item& item : table->items)
    {
        if (item.kind != AstExprTable::Item::Kind::Record)
            continue;

        const AstExprConstantString* key = item.key->as<AstExprConstantString>();
        if (!key)
            continue;

        const Name name{key->value.data, key->value.size};
        if (std::optional<Name> modulePath = importedModulePath(scope, item.value))
        {
            if (std::optional<ModuleName> moduleName = findImportedModule(scope, *modulePath))
                module->exportedModules[name] = *moduleName;
            continue;
        }

        // A class declared in this module is referenced as a global
        std::optional<AstName> className;
        if (const AstExprGlobal* global = item.value->as<AstExprGlobal>(); global && classGlobalNames.contains(global->name))
            className = global->name;
        else if (const AstExprLocal* local = item.value->as<AstExprLocal>(); local && importedTypeLocals.contains(local->local))
            className = local->local->name;

        if (!className)
            continue;

        std::optional<TypeFun> classType = scope->lookupType(className->value);
        if (!classType || scope->exportedTypeBindings.count(name))
            continue;

        scope->exportedTypeBindings[name] = *classType;
    }
}

ControlFlow ConstraintGenerator::visit(const ScopePtr& scope, AstStatFor* for_)
{
    TypeId annotationTy = builtinTypes->numberType;
    if (for_->var->annotation)
        annotationTy = resolveType(scope, for_->var->annotation, /* inTypeArguments */ false);

    auto inferNumber = [&](AstExpr* expr)
    {
        if (!expr)
            return;

        TypeId t = check(scope, expr).ty;
        addConstraint(scope, expr->location, SubtypeConstraint{t, builtinTypes->numberType});
    };

    inferNumber(for_->from);
    inferNumber(for_->to);
    inferNumber(for_->step);

    ScopePtr forScope = childScope(for_, scope);
    forScope->bindings[for_->var] = Binding{annotationTy, for_->var->location};

    DefId def = dfg->getDef(for_->var);
    forScope->lvalueTypes[def] = annotationTy;
    updateRValueRefinements(forScope, def, annotationTy);

    visit(forScope, for_->body);

    scope->inheritAssignments(forScope);

    return ControlFlow::None;
}

ControlFlow ConstraintGenerator::visit(const ScopePtr& scope, AstStatForIn* forIn)
{
    ScopePtr loopScope = childScope(forIn, scope);
    TypePackId iterator = checkPack(scope, forIn->values).tp;

    std::vector<TypeId> variableTypes;
    variableTypes.reserve(forIn->vars.size);

    for (AstLocal* var : forIn->vars)
    {
        TypeId loopVar = arena->addType(BlockedType{});
        variableTypes.push_back(loopVar);

        DefId def = dfg->getDef(var);

        if (var->annotation)
        {
            TypeId annotationTy = resolveType(loopScope, var->annotation, /*inTypeArguments*/ false);
            loopScope->bindings[var] = Binding{annotationTy, var->location};
            addConstraint(scope, var->location, SubtypeConstraint{loopVar, annotationTy});
            loopScope->lvalueTypes[def] = annotationTy;
        }
        else
        {
            loopScope->bindings[var] = Binding{loopVar, var->location};
            loopScope->lvalueTypes[def] = loopVar;
        }
    }

    auto iterable = addConstraint(
        loopScope, getLocation(forIn->values), IterableConstraint{iterator, variableTypes, forIn->values.data[0], &module->astForInNextTypes}
    );

    // Add an intersection ReduceConstraint for the key variable to denote that it can't be nil
    AstLocal* keyVar = *forIn->vars.begin();
    const DefId keyDef = dfg->getDef(keyVar);
    const TypeId loopVar = loopScope->lvalueTypes[keyDef];

    // Luwu: `refine` rather than `intersect`, like the value in ConstraintSolver::tryDispatchIterableTable (from upstream 0.734)
    const TypeId intersectionTy =
        createTypeFunctionInstance(builtinTypes->typeFunctions->refineFunc, {loopVar, builtinTypes->notNilType}, {}, loopScope, keyVar->location);

    loopScope->bindings[keyVar] = Binding{intersectionTy, keyVar->location};
    loopScope->lvalueTypes[keyDef] = intersectionTy;

    auto c = addConstraint(loopScope, keyVar->location, ReduceConstraint{intersectionTy});
    cgraph->addDependencyOf(iterable, c);
    for (TypeId var : variableTypes)
    {
        auto bt = getMutable<BlockedType>(var);
        LUAU_ASSERT(bt);
        bt->setOwner(iterable);
    }

    Checkpoint start = checkpoint(this);
    visit(loopScope, forIn->body);
    Checkpoint end = checkpoint(this);

    scope->inheritAssignments(loopScope);

    // This iter constraint must dispatch first.
    addAllAsReverseDependencies(start, end, this, iterable);
    return ControlFlow::None;
}

ControlFlow ConstraintGenerator::visit(const ScopePtr& scope, AstStatWhile* while_)
{
    // Luwu If Local (rfcs/control-flow/if-local.md): `while local x = f() when c do`, checked like an `if`'s chain
    if (while_->clauses.size != 0)
    {
        ScopePtr chainScope = ifClausesScope(while_->clauses, while_->body, scope);
        checkIfClauses(chainScope, while_->clauses);

        ScopePtr whileScope = childScope(while_, chainScope);
        visit(whileScope, while_->body);

        chainScope->inheritAssignments(whileScope);
        scope->inheritAssignments(chainScope);

        return ControlFlow::None;
    }

    if (FFlag::DebugLuauCFG)
    {
        check(scope, while_->condition);
        ScopePtr whileScope = childScope(while_->body, scope);
        visit(whileScope, while_->body);
        return ControlFlow::None;
    }

    RefinementId refinement = check(scope, while_->condition).refinement;

    ScopePtr whileScope = childScope(while_, scope);
    applyRefinements(whileScope, while_->condition->location, refinement);

    visit(whileScope, while_->body);

    scope->inheritAssignments(whileScope);

    return ControlFlow::None;
}

ControlFlow ConstraintGenerator::visit(const ScopePtr& scope, AstStatRepeat* repeat)
{
    ScopePtr repeatScope = childScope(repeat, scope);

    visitBlockWithoutChildScope(repeatScope, repeat->body);

    check(repeatScope, repeat->condition);

    scope->inheritAssignments(repeatScope);

    return ControlFlow::None;
}

// Luwu: the reason `@[nodiscard("reason")]` gives, or empty
static std::string nodiscardReasonOf(const AstAttr* attr)
{
    if (attr->args.size == 0)
        return {};

    const AstExprConstantString* reason = attr->args.data[0]->as<AstExprConstantString>();
    return reason ? std::string(reason->value.data, reason->value.size) : std::string();
}

static void propagateDeprecatedAttributeToConstraint(ConstraintV& c, const AstExprFunction* func)
{
    if (GeneralizationConstraint* genConstraint = c.get_if<GeneralizationConstraint>())
    {
        AstAttr* deprecatedAttribute = func->getAttribute(AstAttr::Type::Deprecated);
        genConstraint->hasDeprecatedAttribute = deprecatedAttribute != nullptr;
        if (deprecatedAttribute)
        {
            genConstraint->deprecatedInfo = deprecatedAttribute->deprecatedInfo();
        }

        // Luwu: `@nodiscard` travels the same way
        if (AstAttr* nodiscard = func->getAttribute(AstAttr::Type::Nodiscard))
        {
            genConstraint->hasNodiscardAttribute = true;
            genConstraint->nodiscardReason = nodiscardReasonOf(nodiscard);
        }
    }
}

ControlFlow ConstraintGenerator::visit(const ScopePtr& scope, AstStatLocalFunction* function)
{
    // Local
    // Global
    // Dotted path
    // Self?

    TypeId functionType = nullptr;
    auto ty = scope->lookup(function->name);
    LUAU_ASSERT(!ty.has_value()); // The parser ensures that every local function has a distinct Symbol for its name.

    functionType = arena->addType(BlockedType{});
    scope->bindings[function->name] = Binding{functionType, function->name->location};

    FunctionSignature sig = checkFunctionSignature(scope, nullptr, function->func, /* expectedType */ std::nullopt, function->name->location);
    attachDeclarationComments(sig.signature, function->location);
    sig.bodyScope->bindings[function->name] = Binding{sig.signature, function->name->location};

    DefId def = dfg->getDef(function->name);
    scope->lvalueTypes[def] = functionType;
    updateRValueRefinements(scope, def, functionType);
    sig.bodyScope->lvalueTypes[def] = sig.signature;
    updateRValueRefinements(sig.bodyScope, def, sig.signature);

    Checkpoint start = checkpoint(this);
    checkFunctionBody(sig.bodyScope, function->func);
    Checkpoint end = checkpoint(this);

    NotNull<Scope> constraintScope{sig.signatureScope ? sig.signatureScope.get() : sig.bodyScope.get()};
    std::unique_ptr<Constraint> c =
        std::make_unique<Constraint>(constraintScope, function->name->location, GeneralizationConstraint{functionType, sig.signature});

    propagateDeprecatedAttributeToConstraint(c->c, function->func);

    addAllAsDependencies(start, end, this, NotNull{c.get()});
    getMutable<BlockedType>(functionType)->setOwner(addConstraint(scope, std::move(c)));
    module->astTypes[function->func] = functionType;

    return ControlFlow::None;
}

ControlFlow ConstraintGenerator::visit(const ScopePtr& scope, AstStatFunction* function)
{
    // Name could be AstStatLocal, AstStatGlobal, AstStatIndexName.
    // With or without self

    Checkpoint start = checkpoint(this);
    FunctionSignature sig = checkFunctionSignature(scope, nullptr, function->func, /* expectedType */ std::nullopt, function->name->location);
    attachDeclarationComments(sig.signature, function->location);

    DefId def = dfg->getDef(function->name);

    if (AstExprLocal* localName = function->name->as<AstExprLocal>())
    {
        sig.bodyScope->bindings[localName->local] = Binding{sig.signature, localName->location};
        sig.bodyScope->lvalueTypes[def] = sig.signature;
        updateRValueRefinements(sig.bodyScope, def, sig.signature);
    }
    else if (AstExprGlobal* globalName = function->name->as<AstExprGlobal>())
    {
        sig.bodyScope->bindings[globalName->name] = Binding{sig.signature, globalName->location};
        sig.bodyScope->lvalueTypes[def] = sig.signature;
        updateRValueRefinements(sig.bodyScope, def, sig.signature);
    }
    else if (function->name->is<AstExprIndexName>())
    {
        updateRValueRefinements(sig.bodyScope, def, sig.signature);
    }

    if (auto indexName = function->name->as<AstExprIndexName>())
    {
        auto beginProp = checkpoint(this);
        auto [fn, _] = check(scope, indexName);
        auto endProp = checkpoint(this);
        auto pftc = addConstraint(
            sig.signatureScope,
            function->func->location,
            PushFunctionTypeConstraint{
                fn,
                sig.signature,
                NotNull{function->func},
                /* isSelf */ indexName->op == ':',
            }
        );

        addAllAsDependencies(beginProp, endProp, this, pftc);

        auto beginBody = checkpoint(this);
        checkFunctionBody(sig.bodyScope, function->func);
        auto endBody = checkpoint(this);

        addAllAsReverseDependencies(beginBody, endBody, this, pftc);
    }
    else
    {
        checkFunctionBody(sig.bodyScope, function->func);
    }

    Checkpoint end = checkpoint(this);

    TypeId generalizedType = arena->addType(BlockedType{});
    const ScopePtr& constraintScope = sig.signatureScope ? sig.signatureScope : sig.bodyScope;

    NotNull<Constraint> c = addConstraint(constraintScope, function->name->location, GeneralizationConstraint{generalizedType, sig.signature});
    getMutable<BlockedType>(generalizedType)->setOwner(c);

    propagateDeprecatedAttributeToConstraint(c->c, function->func);

    addAllAsDependencies(start, end, this, c);
    std::optional<TypeId> existingFunctionTy = follow(lookup(scope, function->name->location, def));

    if (AstExprLocal* localName = function->name->as<AstExprLocal>())
    {
        visitLValue(scope, localName, generalizedType);

        scope->bindings[localName->local] = Binding{sig.signature, localName->location};
        scope->lvalueTypes[def] = sig.signature;
    }
    else if (AstExprGlobal* globalName = function->name->as<AstExprGlobal>())
    {
        if (!existingFunctionTy)
            ice->ice("prepopulateGlobalScope did not populate a global name", globalName->location);

        if (auto bt = get<BlockedType>(*existingFunctionTy); bt && uninitializedGlobals.contains(globalName->name))
        {
            LUAU_ASSERT(bt->getOwner() == nullptr);
            uninitializedGlobals.erase(globalName->name);
            emplaceType<BoundType>(asMutable(*existingFunctionTy), generalizedType);
        }


        scope->bindings[globalName->name] = Binding{sig.signature, globalName->location};
        scope->lvalueTypes[def] = sig.signature;
    }
    else if (AstExprIndexName* indexName = function->name->as<AstExprIndexName>())
    {
        visitLValue(scope, indexName, generalizedType);
    }
    else if (function->name->is<AstExprError>())
    {
        generalizedType = builtinTypes->errorType;
    }

    if (generalizedType == nullptr)
        ice->ice("generalizedType == nullptr", function->location);

    updateRValueRefinements(scope, def, generalizedType);

    return ControlFlow::None;
}

ControlFlow ConstraintGenerator::visit(const ScopePtr& scope, AstStatReturn* ret)
{
    // At this point, the only way scope->returnType should have anything
    // interesting in it is if the function has an explicit return annotation.
    // If this is the case, then we can expect that the return expression
    // conforms to that.
    std::vector<std::optional<TypeId>> expectedTypes;
    for (TypeId ty : scope->returnType)
        expectedTypes.emplace_back(ty);
    TypePackId exprTypes = checkPack(scope, ret->list, expectedTypes).tp;
    PackSubtypeConstraint returnConstraint{exprTypes, scope->returnType};
    if (const ReturnShape* shape = inferredReturnShapes.find(scope->returnType))
    {
        returnConstraint.subPack = withoutAnyCasts(arena, builtinTypes, *shape, ret, exprTypes);
        returnConstraint.inferredReturn = true;
    }
    addConstraint(scope, ret->location, std::move(returnConstraint));

    exportReturnedTypes(scope, ret);

    return ControlFlow::Returns;
}

ControlFlow ConstraintGenerator::visit(const ScopePtr& scope, AstStatBlock* block)
{
    ScopePtr innerScope = childScope(block, scope);

    ControlFlow flow = visitBlockWithoutChildScope(innerScope, block);

    // An AstStatBlock has linear control flow, i.e. one entry and one exit, so we can inherit
    // all the changes to the environment occurred by the statements in that block.
    if (!FFlag::DebugLuauCFG)
    {
        scope->inheritRefinements(innerScope);
        scope->inheritAssignments(innerScope);
    }


    return flow;
}

// TODO Clip?
static void bindFreeType(TypeId a, TypeId b)
{
    FreeType* af = getMutable<FreeType>(a);
    FreeType* bf = getMutable<FreeType>(b);

    LUAU_ASSERT(af || bf);

    if (!bf)
        emplaceType<BoundType>(asMutable(a), b);
    else if (!af)
        emplaceType<BoundType>(asMutable(b), a);
    else if (subsumes(bf->scope, af->scope))
        emplaceType<BoundType>(asMutable(a), b);
    else if (subsumes(af->scope, bf->scope))
        emplaceType<BoundType>(asMutable(b), a);
}

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): every value of a statement runs, so after a value that is `x or return`
// (asLeaveGuard), `x` is truthy, and after `x and return`, falsy.
// Luwu ok operators: after `x ? return` (asOkLeave), `x` is ok.
void ConstraintGenerator::applyOrLeaveRefinements(const ScopePtr& scope, const AstArray<AstExpr*>& values)
{
    for (AstExpr* value : values)
    {
        if (AstExprOkCoalesce* okLeave = asOkLeave(value))
        {
            const RefinementKey* key = dfg->getRefinementKey(okLeave->left);
            TypeId* okTy = okLeaveTypes.find(okLeave);
            if (key && okTy)
                updateRValueRefinements(scope, key->def, *okTy);
            continue;
        }

        AstExprBinary* guard = asLeaveGuard(value);
        if (!guard)
            continue;

        if (RefinementId* refinement = orLeaveRefinements.find(guard->right); refinement && *refinement)
            applyRefinements(scope, value->location, *refinement);
    }
}

ControlFlow ConstraintGenerator::visit(const ScopePtr& scope, AstStatAssign* assign)
{
    std::vector<std::optional<TypeId>> expectedTypes;
    for (size_t i = 0; i < assign->vars.size && i < assign->values.size; ++i)
        expectedTypes.push_back(expectedTypeOfAssignedBundle(scope, assign->vars.data[i], assign->values.data[i]));
    TypePackId resultPack = checkPack(scope, assign->values, expectedTypes).tp;
    applyOrLeaveRefinements(scope, assign->values);

    std::vector<TypeId> valueTypes;
    valueTypes.reserve(assign->vars.size);

    auto [head, tail] = flatten(resultPack);
    if (head.size() >= assign->vars.size)
    {
        // If the resultPack is definitely long enough for each variable, we can
        // skip the UnpackConstraint and use the result typeArguments directly.

        for (size_t i = 0; i < assign->vars.size; ++i)
            valueTypes.push_back(head[i]);
    }
    else
    {
        // We're not sure how many typeArguments are produced by the right-side
        // expressions.  We'll use an UnpackConstraint to defer this until
        // later.
        for (size_t i = 0; i < assign->vars.size; ++i)
            valueTypes.push_back(arena->addType(BlockedType{}));

        auto uc = addConstraint(scope, assign->location, UnpackConstraint{valueTypes, resultPack});

        for (TypeId t : valueTypes)
            getMutable<BlockedType>(t)->setOwner(uc);
    }

    for (size_t i = 0; i < assign->vars.size; ++i)
    {
        visitLValue(scope, assign->vars.data[i], valueTypes[i]);
    }

    return ControlFlow::None;
}

// Luwu Push and Pop Operators (rfcs/push-pop-operators.md): see PushConstraint
ControlFlow ConstraintGenerator::visit(const ScopePtr& scope, AstStatPush* push)
{
    InConditionalContext inContext(&typeContext, TypeContext::Default);

    TypeId containerType = check(scope, push->target).ty;

    // A container with a declared element type (`const comments: { Comment } = {}`) is what each value is checked
    // against, so a table literal is inferred against it like an annotated local's value is.
    std::optional<TypeId> elementType;
    const TableType* containerTable = get<TableType>(follow(containerType));
    if (containerTable && containerTable->indexer && follow(containerTable->indexer->indexType) == builtinTypes->numberType)
        elementType = containerTable->indexer->indexResultType;

    // The values settle first: an expected type they take on the way (a literal's singletons) is part of what's pushed
    std::vector<std::optional<TypeId>> expectedTypes(push->values.size, elementType);
    Checkpoint valuesStart = checkpoint(this);
    TypePackId valuesPack = checkPack(scope, push->values, expectedTypes).tp;
    Checkpoint valuesEnd = checkpoint(this);

    // A container whose type isn't known yet passes its element type to the values through the solver, before their own
    // constraints run, as a parameter's type reaches an argument. A call's values are fixed by its own constraints (a
    // bundle literal's), so only a call needs it: anything else still takes the element type when it's pushed.
    bool pushesCall = std::any_of(push->values.begin(), push->values.end(), [](AstExpr* value) { return value->is<AstExprCall>(); });
    if (!elementType && pushesCall)
    {
        TypeId element = arena->addType(BlockedType{});
        NotNull<Constraint> indexer =
            addConstraint(scope, push->target->location, HasIndexerConstraint{element, containerType, builtinTypes->numberType});
        getMutable<BlockedType>(element)->setOwner(indexer);

        for (AstExpr* value : push->values)
        {
            TypeId* valueType = module->astTypes.find(value);
            if (!valueType)
                continue;
            NotNull<Constraint> expected = addConstraint(
                scope,
                value->location,
                PushTypeConstraint{element, *valueType, NotNull{&module->astTypes}, NotNull{&module->astExpectedTypes}, NotNull{value}}
            );
            addAllAsReverseDependencies(valuesStart, valuesEnd, this, expected);
        }
    }

    NotNull<Constraint> pushConstraint = addConstraint(scope, push->location, PushConstraint{containerType, valuesPack});
    addAllAsDependencies(valuesStart, valuesEnd, this, pushConstraint);

    return ControlFlow::None;
}

// Luwu bundles: the type a bundle literal assigned to `target` is expected to have, so its positions take their expected
// types as in a declaration (`later = .("coal", 3)` keeps "coal" a singleton where an `.(ItemId, number)` goes): an
// annotated local's type, or the type of a local's property. nullopt for any other value or target, which are checked
// without an expected type as before.
std::optional<TypeId> ConstraintGenerator::expectedTypeOfAssignedBundle(const ScopePtr& scope, AstExpr* target, AstExpr* value)
{
    const AstExprCall* call = value->as<AstExprCall>();
    if (!call || !isBundlePackCall(call))
        return std::nullopt;

    if (const AstExprLocal* local = target->as<AstExprLocal>())
        return local->local->annotation ? scope->lookup(local->local) : std::nullopt;

    const AstExprIndexName* property = target->as<AstExprIndexName>();
    const AstExprLocal* object = property ? property->expr->as<AstExprLocal>() : nullptr;
    std::optional<TypeId> objectType = object ? scope->lookup(object->local) : std::nullopt;
    if (!objectType)
        return std::nullopt;

    TypeId propertyType = arena->addType(BlockedType{});
    NotNull<Constraint> hasProp = addConstraint(
        scope,
        property->location,
        HasPropConstraint{propertyType, *objectType, property->index.value, ValueContext::LValue, inConditional(typeContext)}
    );
    getMutable<BlockedType>(propertyType)->setOwner(hasProp);
    return propertyType;
}

ControlFlow ConstraintGenerator::visit(const ScopePtr& scope, AstStatCompoundAssign* assign)
{
    TypeId resultTy = checkAstExprBinary(scope, assign->location, assign->op, assign->var, assign->value, std::nullopt).ty;
    module->astCompoundAssignResultTypes[assign] = resultTy;
    // NOTE: We do not update lvalues for compound assignments. This is
    // intentional.
    return ControlFlow::None;
}

// Luwu If Local (rfcs/control-flow/if-local.md): the scope a `when` chain's bindings and refinements live in. It spans the chain
// and the branch it guards, so code in a later clause sees the bindings before it. The branch's own scope is a child.
ScopePtr ConstraintGenerator::ifClausesScope(const AstArray<AstIfClause>& clauses, AstNode* branch, const ScopePtr& parent)
{
    LUAU_ASSERT(clauses.size != 0);
    const AstIfClause& first = clauses.data[0];
    AstNode* firstNode = first.declaration ? static_cast<AstNode*>(first.declaration) : first.expr;

    ScopePtr scope = childScope(firstNode, parent);
    Location location{firstNode->location, branch->location};
    scope->location = location;
    scopes.back().first = location;

    return scope;
}

// Luwu If Local (rfcs/control-flow/if-local.md): checks a `when` chain in `chainScope` (see ifClausesScope). A
// binding is declared like a `local` and narrowed to truthy (an untested one only declared); a plain condition's
// refinement applies to the clauses after it and to the branch. Returns what the else branch may assume the negation
// of: for a chain of plain conditions and untested bindings, the conditions' conjunction (the same as `a and b`); for a
// chain with a tested binding, nothing, since any of its clauses may be the one that failed.
RefinementId ConstraintGenerator::checkIfClauses(const ScopePtr& chainScope, const AstArray<AstIfClause>& clauses)
{
    RefinementId conditions = nullptr;
    bool binds = false;

    for (const AstIfClause& clause : clauses)
    {
        if (clause.declaration)
        {
            visit(chainScope, clause.declaration);
            if (!clause.tested)
                continue;

            binds = true;
            if (const RefinementKey* key = dfg->getRefinementKey(clause.local))
                applyRefinements(chainScope, clause.local->location, refinementArena.proposition(key, builtinTypes->truthyType));
        }
        else
        {
            InConditionalContext flipper{&typeContext};
            RefinementId refinement = check(chainScope, clause.expr).refinement;
            applyRefinements(chainScope, clause.expr->location, refinement);
            conditions = conditions ? refinementArena.conjunction(conditions, refinement) : refinement;
        }
    }

    return binds ? nullptr : conditions;
}

// Luwu ok operators: after `x ?= v`, x holds its old value's ok part or v
ControlFlow ConstraintGenerator::visit(const ScopePtr& scope, AstStatOkAssign* assign)
{
    TypeId oldTy = check(scope, assign->read).ty;
    TypeId valueTy = check(scope, assign->value).ty;

    TypeId resultTy = makeUnion({refineOk(scope, assign->location, oldTy, /* ok= */ true), valueTy});
    visitLValue(scope, assign->var, resultTy);
    return ControlFlow::None;
}

ControlFlow ConstraintGenerator::visit(const ScopePtr& scope, AstStatIf* ifStatement)
{
    if (FFlag::DebugLuauCFG)
    {
        ScopePtr thenParent = scope;
        if (ifStatement->clauses.size != 0)
        {
            thenParent = ifClausesScope(ifStatement->clauses, ifStatement->thenbody, scope);
            checkIfClauses(thenParent, ifStatement->clauses);
        }
        else
        {
            check(scope, ifStatement->condition, std::nullopt);
        }
        ScopePtr thenScope = childScope(ifStatement->thenbody, thenParent);
        visit(thenScope, ifStatement->thenbody);
        if (ifStatement->elsebody)
        {
            ScopePtr elseScope = childScope(ifStatement->elsebody ? ifStatement->elsebody : ifStatement, scope);
            visit(elseScope, ifStatement->elsebody);
        }
        return ControlFlow::None;
    }
    else
    {
        ScopePtr thenScope;
        ScopePtr chainScope;
        RefinementId refinement = nullptr;

        if (ifStatement->clauses.size != 0)
        {
            chainScope = ifClausesScope(ifStatement->clauses, ifStatement->thenbody, scope);
            refinement = checkIfClauses(chainScope, ifStatement->clauses);
            thenScope = childScope(ifStatement->thenbody, chainScope);
        }
        else
        {
            refinement = [&]()
            {
                InConditionalContext flipper{&typeContext};
                return check(scope, ifStatement->condition, std::nullopt).refinement;
            }();

            thenScope = childScope(ifStatement->thenbody, scope);
            applyRefinements(thenScope, ifStatement->condition->location, refinement);
        }

        ScopePtr elseScope = childScope(ifStatement->elsebody ? ifStatement->elsebody : ifStatement, scope);
        applyRefinements(elseScope, ifStatement->elseLocation.value_or(ifStatement->condition->location), refinementArena.negation(refinement));

        if (!ifStatement->elsebody)
        {
            if (const AstStatIf* const* head = tailBranches.find(ifStatement))
                recordSkipPathTypes(elseScope, ifStatement, chainTestedLocals(*dfg, *head));
        }

        ControlFlow thencf = visit(thenScope, ifStatement->thenbody);
        ControlFlow elsecf = ControlFlow::None;
        if (ifStatement->elsebody)
            elsecf = visit(elseScope, ifStatement->elsebody);

        return joinBranches(scope, BranchScopes{chainScope, thenScope, refinement}, elseScope, thencf, elsecf);
    }
}

// What the code after a two-way branch sees: the refinements of the branch that falls through when the other one
// leaves, the assignments of each branch that falls through, and how the whole statement leaves
ControlFlow ConstraintGenerator::joinBranches(
    const ScopePtr& scope,
    const BranchScopes& then,
    const ScopePtr& elseScope,
    ControlFlow thencf,
    ControlFlow elsecf
)
{
    if (thencf != ControlFlow::None && elsecf == ControlFlow::None)
        scope->inheritRefinements(elseScope);
    else if (thencf == ControlFlow::None && elsecf != ControlFlow::None)
    {
        // Luwu If Local (rfcs/control-flow/if-local.md): every clause passed, so what the chain refined holds after the `if`
        if (then.chain)
            scope->inheritRefinements(then.chain);

        scope->inheritRefinements(then.body);
    }

    if (thencf == ControlFlow::None)
        scope->inheritAssignments(then.body);
    if (elsecf == ControlFlow::None)
        scope->inheritAssignments(elseScope);

    if (thencf == elsecf)
        return thencf;
    else if (matches(thencf, ControlFlow::Returns | ControlFlow::Throws) && matches(elsecf, ControlFlow::Returns | ControlFlow::Throws))
        return ControlFlow::Returns;
    else
        return ControlFlow::None;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): checks `arm`'s condition (a plain one, or its `when`
// chain) in `scope`. `branch` is the arm's value or block, which gets the scope with the condition's refinement.
ConstraintGenerator::BranchScopes ConstraintGenerator::checkMatchArmCondition(const ScopePtr& scope, const AstMatchArm& arm, AstNode* branch)
{
    BranchScopes result;

    if (arm.clauses.size != 0)
    {
        result.chain = ifClausesScope(arm.clauses, branch, scope);
        result.refinement = checkIfClauses(result.chain, arm.clauses);
        result.body = childScope(branch, result.chain);
        return result;
    }

    {
        InConditionalContext flipper{&typeContext};
        result.refinement = check(scope, arm.condition).refinement;
    }

    result.body = childScope(branch, scope);
    applyRefinements(result.body, arm.condition->location, result.refinement);
    return result;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the scope the arms after `arms[index]` are checked in,
// which assumes that arm didn't match. It spans from the next arm's keyword to the end of the `match`.
ScopePtr ConstraintGenerator::matchRestScope(
    const ScopePtr& scope,
    const AstArray<AstMatchArm>& arms,
    size_t index,
    const Location& matchLocation,
    RefinementId refinement
)
{
    Location location{matchLocation.end, matchLocation.end};
    if (index + 1 < arms.size)
        location = Location{arms.data[index + 1].keywordLocation, matchLocation};

    ScopePtr rest = childScope(location, scope);
    applyRefinements(rest, location, refinementArena.negation(refinement));
    return rest;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the header's declaration of the subject, or the local the
// arms test
void ConstraintGenerator::checkMatchSubject(const ScopePtr& scope, const AstMatchSubject& subject)
{
    if (subject.declaration)
        visit(scope, subject.declaration);
    else
        check(scope, subject.value);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the arms are checked like an `if` chain: each arm's block in
// a scope where its condition holds, and the arms after it where that condition failed
ControlFlow ConstraintGenerator::visit(const ScopePtr& scope, AstStatMatch* match)
{
    ScopePtr matchScope = childScope(match, scope);
    checkMatchSubject(matchScope, match->subject);

    ControlFlow flow = visitMatchArms(matchScope, match, 0);

    scope->inheritRefinements(matchScope);
    scope->inheritAssignments(matchScope);
    return flow;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `match->arms[index]` and the arms after it. A value no arm
// matches runs nothing.
ControlFlow ConstraintGenerator::visitMatchArms(const ScopePtr& scope, AstStatMatch* match, size_t index)
{
    if (index == match->arms.size)
    {
        // Luwu exhaustive fallthrough: here no arm matched
        if (tailBranches.contains(match))
            recordSkipPathTypes(scope, match, matchSubjectDefs(*dfg, match->subject));

        return ControlFlow::None;
    }

    const AstMatchArm& arm = match->arms.data[index];
    if (!arm.condition)
        return visit(scope, arm.body);

    BranchScopes then = checkMatchArmCondition(scope, arm, arm.body);
    ScopePtr rest = matchRestScope(scope, match->arms, index, match->location, then.refinement);

    ControlFlow thencf = visit(then.body, arm.body);
    ControlFlow restcf = visitMatchArms(rest, match, index + 1);

    return joinBranches(scope, then, rest, thencf, restcf);
}

void ConstraintGenerator::resolveGenericDefaultParameters(const ScopePtr& defnScope, AstStatTypeAlias* alias, const TypeFun& fun)
{
    resolveGenericDefaultParameters(defnScope, alias->generics, alias->genericPacks, fun.typeParams, fun.typePackParams);
}

void ConstraintGenerator::resolveGenericDefaultParameters(
    const ScopePtr& defnScope,
    AstArray<AstGenericType*> generics,
    AstArray<AstGenericTypePack*> genericPacks,
    const std::vector<GenericTypeDefinition>& typeParams,
    const std::vector<GenericTypePackDefinition>& typePackParams
)
{
    LUAU_ASSERT(generics.size == typeParams.size());
    for (size_t i = 0; i < generics.size; i++)
    {
        auto astTy = generics.data[i];
        auto param = typeParams[i];
        if (param.defaultValue && astTy->defaultValue != nullptr)
        {
            auto resolvesTo = astTy->defaultValue;
            auto toUnblock = *param.defaultValue;
            emplaceType<BoundType>(asMutable(toUnblock), resolveType(defnScope, resolvesTo, /*  inTypeArguments */ false));
        }
        defnScope->privateTypeBindings[astTy->name.value] = TypeFun{param.ty};
    }

    LUAU_ASSERT(genericPacks.size == typePackParams.size());
    for (size_t i = 0; i < genericPacks.size; i++)
    {
        auto astPack = genericPacks.data[i];
        auto param = typePackParams[i];
        if (param.defaultValue && astPack->defaultValue != nullptr)
        {
            auto resolvesTo = astPack->defaultValue;
            auto toUnblock = *param.defaultValue;
            emplaceTypePack<BoundTypePack>(asMutable(toUnblock), resolveTypePack(defnScope, resolvesTo, /*  inTypeArguments */ false));
        }
        defnScope->privateTypePackBindings[astPack->name.value] = param.tp;
    }
}

ControlFlow ConstraintGenerator::visit(const ScopePtr& scope, AstStatTypeAlias* alias)
{
    if (alias->name == kParseNameError)
        return ControlFlow::None;

    // Luwu Nested Declarations (rfcs/nested-declarations.md): `type Response.Success = T`
    if (alias->qualifiers.size > 0)
    {
        resolveMemberType(alias);
        return ControlFlow::None;
    }

    if (alias->name == "typeof")
    {
        reportError(alias->location, ReservedIdentifier{"typeof"});
        return ControlFlow::None;
    }

    scope->typeAliasLocations[alias->name.value] = alias->location;
    scope->typeAliasNameLocations[alias->name.value] = alias->nameLocation;

    ScopePtr* defnScopePtr = astTypeAliasDefiningScopes.find(alias);

    std::unordered_map<Name, TypeFun>* typeBindings;
    if (alias->exported)
        typeBindings = &scope->exportedTypeBindings;
    else
        typeBindings = &scope->privateTypeBindings;

    // These will be undefined if the alias was a duplicate definition, in which
    // case we just skip over it.
    auto bindingIt = typeBindings->find(alias->name.value);
    if (bindingIt == typeBindings->end() || defnScopePtr == nullptr)
        return ControlFlow::None;

    ScopePtr defnScope = *defnScopePtr;

    // Luwu Destructuring (rfcs/destructuring.md): `type .{List} = mod` is written without type arguments, so a generic
    // `mod.List` is aliased whole: the alias takes its type and its generics.
    if (std::optional<TypeFun> imported = importedGenericOfDestructuredAlias(*scope, alias))
    {
        TypeId aliasTy = bindingIt->second.type;
        LUAU_ASSERT(get<BlockedType>(aliasTy));
        emplaceType<BoundType>(asMutable(aliasTy), imported->type);
        bindingIt->second.typeParams = imported->typeParams;
        bindingIt->second.typePackParams = imported->typePackParams;
        return ControlFlow::None;
    }

    resolveGenericDefaultParameters(defnScope, alias, bindingIt->second);

    // Luwu literal types: `type Alias = V<literal<B>>` (or `literal<B>`, or a union with one of those as a member) names a
    // literal annotation
    TypeId ty = nullptr;
    if (FFlag::DebugLuwuLiteralTypes && hasLiteralMember(*defnScope, alias->type))
    {
        polarity = Polarity::Positive;
        ty = resolveLiteralAliasBody(defnScope, alias->type);
    }
    else
        ty = resolveType(
            defnScope,
            alias->type,
            /* inTypeArguments */ false,
            /* replaceErrorWithFresh */ false
        );

    // Luwu: a table or function type written out here is this alias's own, so the comments around the alias are about it
    if (alias->type->is<AstTypeTable>() || alias->type->is<AstTypeFunction>())
        attachDeclarationComments(ty, alias->location);
    // Luwu doc references: so is one written as a type function's argument (`type Lib = Freeze<{ ... }>`), which the type
    // function then sees in its argument's metadata. The declaration runs to the end of that argument, so a comment after
    // its closing brace is beside it.
    else if (AstType* literal = typeFunctionLiteralArgument(*defnScope, alias->type))
    {
        if (TypeId* literalTy = module->astResolvedTypes.find(literal))
            attachDeclarationComments(*literalTy, Location{alias->location.begin, literal->location.end});
    }

    // Luwu Generic Nominals (rfcs/generics-on-extern-types.md): a non-generic alias of a generic class instantiation prints
    // as its name (see PendingExpansionType::aliasName)
    // An alias of another alias (`type B = A`) is bound to that alias's type, which keeps its own name.
    bool generic = alias->generics.size > 0 || alias->genericPacks.size > 0;
    if (PendingExpansionType* body = generic ? nullptr : get_if<PendingExpansionType>(&asMutable(ty)->ty))
        body->aliasName = alias->name.value;

    TypeId aliasTy = bindingIt->second.type;
    LUAU_ASSERT(get<BlockedType>(aliasTy));
    if (occursCheck(aliasTy, ty))
    {
        emplaceType<BoundType>(asMutable(aliasTy), builtinTypes->anyType);
        reportError(alias->nameLocation, OccursCheckFailed{});
    }
    else
        emplaceType<BoundType>(asMutable(aliasTy), ty);

    // Luwu try expressions: the hint resolves like the type, with the alias's generics in scope
    if (alias->errorHint && bindingIt->second.errorHint)
    {
        TypeId hint = resolveType(defnScope, alias->errorHint, /* inTypeArguments */ false, /* replaceErrorWithFresh */ false);
        emplaceType<BoundType>(asMutable(*bindingIt->second.errorHint), hint);
    }

    std::vector<TypeId> typeParams;
    for (const auto& tyParam : createGenerics(defnScope, alias->generics, /* useCache */ true, /* addTypes */ false))
        typeParams.push_back(tyParam.second.ty);

    std::vector<TypePackId> typePackParams;
    for (const auto& tpParam : createGenericPacks(defnScope, alias->genericPacks, /* useCache */ true, /* addTypes */ false))
        typePackParams.push_back(tpParam.second.tp);

    addConstraint(
        scope,
        alias->type->location,
        NameConstraint{
            ty,
            alias->name.value,
            /*synthetic=*/false,
            std::move(typeParams),
            std::move(typePackParams),
        }
    );

    return ControlFlow::None;
}

ControlFlow ConstraintGenerator::visit(const ScopePtr& scope, AstStatTypeFunction* function)
{
    if (function->name == "typeof")
    {
        reportError(function->location, ReservedIdentifier{"typeof"});
    }

    auto scopeIt = astTypeFunctionEnvironmentScopes.find(function);
    LUAU_ASSERT(scopeIt);

    ScopePtr environmentScope = *scopeIt;

    Checkpoint startCheckpoint = checkpoint(this);
    FunctionSignature sig = checkFunctionSignature(environmentScope, nullptr, function->body, /* expectedType */ std::nullopt);

    // Place this function as a child of the non-type function scope
    scope->children.emplace_back(sig.signatureScope.get());
    interiorFreeTypes.emplace_back();
    checkFunctionBody(sig.bodyScope, function->body);
    Checkpoint endCheckpoint = checkpoint(this);

    TypeId generalizedTy = arena->addType(BlockedType{});
    NotNull<Constraint> gc = addConstraint(
        sig.signatureScope,
        function->location,
        GeneralizationConstraint{
            generalizedTy,
            sig.signature,
            std::vector<TypeId>{},
        }
    );

    sig.signatureScope->interiorFreeTypes = std::move(interiorFreeTypes.back().types);
    sig.signatureScope->interiorFreeTypePacks = std::move(interiorFreeTypes.back().typePacks);

    getMutable<BlockedType>(generalizedTy)->setOwner(gc);
    interiorFreeTypes.pop_back();

    addAllAsDependencies(startCheckpoint, endCheckpoint, this, gc);
    std::optional<TypeId> existingFunctionTy = environmentScope->lookup(function->name);

    if (!existingFunctionTy)
        ice->ice("checkAliases did not populate type function name", function->nameLocation);

    TypeId unpackedTy = follow(*existingFunctionTy);

    if (auto bt = get<BlockedType>(unpackedTy); bt && nullptr == bt->getOwner())
        emplaceType<BoundType>(asMutable(unpackedTy), generalizedTy);

    return ControlFlow::None;
}

ControlFlow ConstraintGenerator::visit(const ScopePtr& scope, AstStatDeclareGlobal* global)
{
    // Luwu Declare Statements (rfcs/declare-statements.md): `declare name` says the global exists and keeps the type
    // the environment gives it, or `any` where the environment doesn't declare it. A script can then declare what its
    // host's definitions already describe without losing their types where they are loaded.
    TypeId globalTy = builtinTypes->anyType;
    if (global->type)
        globalTy = resolveType(scope, global->type, /* inTypeArguments */ false);
    else if (std::optional<TypeId> environmentTy = rootScope->parent ? rootScope->parent->lookup(Symbol{global->name}) : std::nullopt)
        globalTy = *environmentTy;
    Name globalName(global->name.value);

    if (declaresFileGlobals())
        bindDeclaration(global->name, globalTy);
    else
        module->declaredGlobals[globalName] = globalTy;
    rootScope->bindings[global->name] = Binding{globalTy, global->location};

    DefId def = dfg->getDef(global);
    rootScope->lvalueTypes[def] = globalTy;
    updateRValueRefinements(rootScope, def, globalTy);

    return ControlFlow::None;
}

static bool isMetamethod(const Name& name)
{
    return name == "__index" || name == "__newindex" || name == "__call" || name == "__concat" || name == "__unm" || name == "__add" ||
           name == "__sub" || name == "__mul" || name == "__div" || name == "__mod" || name == "__pow" || name == "__tostring" ||
           name == "__metatable" || name == "__eq" || name == "__lt" || name == "__le" || name == "__mode" || name == "__iter" || name == "__len" ||
           name == "__idiv" || isPushOrPopMetamethod(name);
}

ControlFlow ConstraintGenerator::visit(const ScopePtr& scope, AstStatDeclareExternType* declaredExternType)
{
    // If a class with the same name was already defined, we skip over
    // Luwu Declare Statements (rfcs/declare-statements.md): outside definition files, the file's own scope holds it.
    Scope& bindingScope = declaresFileGlobals() ? *rootScope : *scope;
    std::unordered_map<Name, TypeFun>& bindings = externTypeBindings(bindingScope, declaredExternType);
    auto bindingIt = bindings.find(declaredExternType->name.value);
    if (bindingIt == bindings.end())
        return ControlFlow::None;

    std::optional<TypeId> superTy = std::make_optional(builtinTypes->externType);
    if (declaredExternType->superName)
    {
        // Luwu: an error about the supertype underlines its name; upstream underlines the whole declaration.
        Location superNameLocation = declaredExternType->superNameLocation.value_or(declaredExternType->location);
        Name superName = Name(declaredExternType->superName->value);
        std::optional<TypeFun> lookupType = scope->lookupType(superName);

        if (!lookupType)
        {
            reportError(superNameLocation, UnknownSymbol{std::move(superName), UnknownSymbol::Type});
            return ControlFlow::None;
        }

        if (FFlag::LuwuGenericNominals && (lookupType->typeParams.size() != 0 || lookupType->typePackParams.size() != 0))
        {
            // `extends Base<T>` isn't supported yet -- the parser doesn't even accept type
            // arguments after a supertype name -- so the only way to reach this is a generic
            // supertype referenced without any arguments, which we don't allow.
            reportError(
                superNameLocation,
                GenericError{format("Generic extern type '%s' cannot be used as a supertype without type arguments", superName.c_str())}
            );

            emplaceType<BoundType>(asMutable(bindingIt->second.type), builtinTypes->errorType);

            return ControlFlow::None;
        }
        else if (!FFlag::LuwuGenericNominals)
        {
            // We don't have generic extern typeArguments, so this assertion _should_ never be hit.
            LUAU_ASSERT(lookupType->typeParams.size() == 0 && lookupType->typePackParams.size() == 0);
        }

        superTy = follow(lookupType->type);

        if (!get<ExternType>(follow(*superTy)))
        {
            reportError(
                superNameLocation,
                GenericError{
                    // Luwu: upstream calls these classes, from the legacy `declare class` spelling; Luwu classes have no
                    // superclasses, so the message says extern type
                    format("Cannot use non-extern type '%s' as the supertype of extern type '%s'", superName.c_str(), declaredExternType->name.value)
                }
            );

            // If we don't emplace an error type here, then later we'll be
            // exposing a blocked type in this file's type interface. This
            // is _normally_ harmless.
            emplaceType<BoundType>(asMutable(bindingIt->second.type), builtinTypes->errorType);

            return ControlFlow::None;
        }
    }

    Name className(declaredExternType->name.value);

    TypeId externTy =
        arena->addType(ExternType(std::move(className), {}, superTy, std::nullopt, {}, {}, module->name, declaredExternType->location));
    attachDeclarationComments(externTy, declaredExternType->location);
    ExternType* etv = getMutable<ExternType>(externTy);

    TypeId metaTy = arena->addType(TableType{TableState::Sealed, scope->level, scope.get()});
    TableType* metatable = getMutable<TableType>(metaTy);

    etv->metatable = metaTy;

    TypeId classBindTy = bindingIt->second.type;
    emplaceType<BoundType>(asMutable(classBindTy), externTy);

    // Indexer and property types are resolved against the extern type's own definition scope
    // (rather than the enclosing scope) so that per-property type references - e.g. a generic
    // method's own type parameters - nest under it instead of becoming sibling scopes that
    // TypeChecker2's location-based scope lookup can never find. See LuwuExternTypeUseDefinitionScope.
    ScopePtr bodyScope = scope;
    if (FFlag::LuwuExternTypeUseDefinitionScope || FFlag::LuwuGenericNominals)
    {
        if (ScopePtr* defnScopePtr = astExternTypeDefiningScopes.find(declaredExternType))
            bodyScope = *defnScopePtr;
    }

    // Bind the extern type's own generics (e.g. the `T` in `declare extern type Box<T> with ... end`)
    // into its definition scope, so that references to `T` inside the indexer, properties, and
    // methods resolve to these type-level generics rather than erroring or (worse) accidentally
    // resolving to an unrelated same-named generic elsewhere in the file.
    if (FFlag::LuwuGenericNominals)
    {
        // This also resolves any defaults the parameter list was written with
        // (`declare extern type Box<T = string> with ... end`).
        resolveGenericDefaultParameters(
            bodyScope,
            declaredExternType->generics,
            declaredExternType->genericPacks,
            bindingIt->second.typeParams,
            bindingIt->second.typePackParams
        );

        // Methods implicitly take `self`, typed below as the bare extern type (externTy). For a
        // generic extern type, `self` needs to be `Box<T>` (applied to the type's own generics),
        // not the bare, unparameterized `Box` -- otherwise calling a method on `Box<number>`
        // fails to match against `self`, since neither side would look like the other nominally.
        for (const GenericTypeDefinition& param : bindingIt->second.typeParams)
            etv->instantiatedTypeParams.push_back(param.ty);
        for (const GenericTypePackDefinition& param : bindingIt->second.typePackParams)
            etv->instantiatedTypePackParams.push_back(param.tp);
        etv->hasUnresolvedGenerics = !etv->instantiatedTypeParams.empty() || !etv->instantiatedTypePackParams.empty();
    }

    if (declaredExternType->indexer)
    {
        if (recursionCount >= DFInt::LuauConstraintGeneratorRecursionLimit)
        {
            reportCodeTooComplex(declaredExternType->indexer->location);
        }
        else
        {
            // I don't think extern types can *be* generic, but if they
            // have an indexer over those generics, the polarity is
            // mixed.
            //
            // mluau fork note (deviaze): extern types can now be generic, behind
            // LuwuGenericNominals. When enabled, this indexer's index/result types
            // may reference the extern type's own generics, bound into bodyScope above.
            etv->indexer = TableIndexer{
                resolveType(
                    bodyScope,
                    declaredExternType->indexer->indexType,
                    /* inTypeArguments */ false,
                    /* replaceErrorWithFresh */ false,
                    /* initialPolarity */ Polarity::Mixed
                ),
                resolveType(
                    bodyScope,
                    declaredExternType->indexer->resultType,
                    /* inTypeArguments */ false,
                    /* replaceErrorWithFresh */ false,
                    /* initialPolarity */ Polarity::Mixed
                ),
            };
        }
    }

    for (const AstDeclaredExternTypeProperty& externProp : declaredExternType->props)
    {
        Name propName(externProp.name.value);
        TypeId propTy = resolveType(
            bodyScope, externProp.ty, /* inTypeArguments */ false, /* replaceErrorWithFresh */ false, /* initialPolarity */ Polarity::Mixed
        );

        bool assignToMetatable = isMetamethod(propName);

        // Function typeArguments always take 'self', but this isn't reflected in the
        // parsed annotation. Add it here.
        if (externProp.isMethod)
        {
            if (FunctionType* ftv = getMutable<FunctionType>(propTy))
            {
                ftv->argNames.insert(ftv->argNames.begin(), FunctionArgument{"self", {}});
                ftv->argTypes = addTypePack({externTy}, ftv->argTypes);

                ftv->hasSelf = true;

                FunctionDefinition defn;

                defn.definitionModuleName = module->name;
                defn.definitionLocation = externProp.location;
                // No data is preserved for varargLocation
                defn.originalNameLocation = externProp.nameLocation;

                ftv->definition = defn;
            }
        }

        TableType::Props& props = assignToMetatable ? metatable->props : etv->props();

        if (props.count(propName) == 0)
        {
            Property tableProp;

            if (externProp.access == AstTableAccess::Read)
                tableProp = Property::readonly(propTy);
            else if (externProp.access == AstTableAccess::Write)
                tableProp = Property::writeonly(propTy);
            else
                tableProp = Property::rw(propTy);

            tableProp.location = externProp.location;

            props[propName] = tableProp;
        }
        else
        {
            Luau::Property& prop = props[propName];
            bool addedWriteTypeByOverload = false;

            if (auto readTy = prop.readTy)
            {
                // We special-case this logic to keep the intersection flat; otherwise we
                // would create a ton of nested intersection typeArguments.
                if (const IntersectionType* itv = get<IntersectionType>(*readTy))
                {
                    std::vector<TypeId> options = itv->parts;
                    options.push_back(propTy);
                    TypeId newItv = arena->addType(IntersectionType{std::move(options)});

                    prop.readTy = newItv;
                }
                else if (get<FunctionType>(*readTy))
                {
                    TypeId intersection = arena->addType(IntersectionType{{*readTy, propTy}});

                    prop.readTy = intersection;
                }
                else if (externProp.access == AstTableAccess::Write && !prop.writeTy.has_value())
                {
                    prop.writeTy = propTy;
                    addedWriteTypeByOverload = true;
                }
                else
                    reportError(
                        externProp.location,
                        GenericError{format("Cannot overload read type of non-function extern type member '%s'", propName.c_str())}
                    );
            }

            if (auto writeTy = prop.writeTy; writeTy && !addedWriteTypeByOverload)
            {
                // We special-case this logic to keep the intersection flat; otherwise we
                // would create a ton of nested intersection typeArguments.
                if (const IntersectionType* itv = get<IntersectionType>(*writeTy))
                {
                    std::vector<TypeId> options = itv->parts;
                    options.push_back(propTy);
                    TypeId newItv = arena->addType(IntersectionType{std::move(options)});

                    prop.writeTy = newItv;
                }
                else if (get<FunctionType>(*writeTy))
                {
                    TypeId intersection = arena->addType(IntersectionType{{*writeTy, propTy}});

                    prop.writeTy = intersection;
                }
                else if (externProp.access == AstTableAccess::Read && !prop.readTy.has_value())
                    prop.readTy = propTy;
                else
                    reportError(
                        externProp.location,
                        GenericError{format("Cannot overload write type of non-function extern type member '%s'", propName.c_str())}
                    );
            }
        }
    }

    return ControlFlow::None;
}

// Luwu try expressions: whether a written error hint is closed, `! never` or a union whose last member is `never`
// (`! NotFound | never`). A closed hint says the function raises nothing else, so `try` gets no weakunknown. It's read
// from what was written: an alias that holds `never` doesn't close a hint.
static bool closesErrorHint(AstType* hint)
{
    auto isNever = [](AstType* type)
    {
        AstTypeReference* reference = type ? type->as<AstTypeReference>() : nullptr;
        return reference && !reference->prefix && !reference->hasParameterList && reference->name == "never";
    };

    if (AstTypeUnion* options = hint ? hint->as<AstTypeUnion>() : nullptr)
        return options->types.size > 0 && isNever(options->types.data[options->types.size - 1]);
    return isNever(hint);
}

ControlFlow ConstraintGenerator::visit(const ScopePtr& scope, AstStatDeclareFunction* global)
{
    std::vector<std::pair<Name, GenericTypeDefinition>> generics = createGenerics(scope, global->generics);
    std::vector<std::pair<Name, GenericTypePackDefinition>> genericPacks = createGenericPacks(scope, global->genericPacks);

    std::vector<TypeId> genericTys;
    genericTys.reserve(generics.size());
    for (auto& [name, generic] : generics)
    {
        genericTys.push_back(generic.ty);
    }

    std::vector<TypePackId> genericTps;
    genericTps.reserve(genericPacks.size());
    for (auto& [name, generic] : genericPacks)
    {
        genericTps.push_back(generic.tp);
    }

    ScopePtr funScope = scope;
    if (!generics.empty() || !genericPacks.empty())
        funScope = childScope(global, scope);

    TypePackId paramPack = resolveTypePack(
        funScope, global->params, /* inTypeArguments */ false, /* replaceErrorWithFresh */ false, /* initialPolarity */ Polarity::Negative
    );
    TypePackId retPack = resolveReturnTypePack(
        funScope, global->retTypes, /* inTypeArguments */ false, /* replaceErrorWithFresh */ false, /* initialPolarity */ Polarity::Positive
    );

    FunctionDefinition defn;

    defn.definitionModuleName = module->name;
    defn.definitionLocation = global->location;
    defn.varargLocation = global->vararg ? std::make_optional(global->varargLocation) : std::nullopt;
    defn.originalNameLocation = global->nameLocation;

    TypeId fnType = arena->addType(FunctionType{TypeLevel{}, std::move(genericTys), std::move(genericTps), paramPack, retPack, defn});

    FunctionType* ftv = getMutable<FunctionType>(fnType);
    ftv->isCheckedFunction = global->isCheckedFunction();
    AstAttr* deprecatedAttr = global->getAttribute(AstAttr::Type::Deprecated);
    ftv->isDeprecatedFunction = deprecatedAttr != nullptr;
    if (deprecatedAttr)
    {
        ftv->deprecatedInfo = std::make_shared<AstAttr::DeprecatedInfo>(deprecatedAttr->deprecatedInfo());
    }

    // Luwu: `@nodiscard declare function ...`
    if (AstAttr* nodiscard = global->getAttribute(AstAttr::Type::Nodiscard))
    {
        ftv->isNodiscard = true;
        ftv->nodiscardReason = nodiscardReasonOf(nodiscard);
    }

    ftv->argNames.reserve(global->paramNames.size);
    for (const auto& el : global->paramNames)
        ftv->argNames.emplace_back(FunctionArgument{el.first.value, el.second});

    // Luwu try expressions
    std::optional<TypeId> declaredHint;
    if (global->errorHint)
        declaredHint = resolveType(funScope, global->errorHint, /* inTypeArguments */ false);
    ftv->errorHint = returnErrorHint(funScope, global->retTypes, declaredHint, /* inTypeArguments */ false);
    ftv->errorHintClosed = closesErrorHint(global->errorHint);

    Name fnName(global->name.value);

    if (declaresFileGlobals())
    {
        bindDeclaration(global->name, fnType);
        rootScope->bindings[global->name] = Binding{fnType, global->location};
    }
    else
    {
        module->declaredGlobals[fnName] = fnType;
        scope->bindings[global->name] = Binding{fnType, global->location};
    }

    DefId def = dfg->getDef(global);
    rootScope->lvalueTypes[def] = fnType;
    updateRValueRefinements(rootScope, def, fnType);

    return ControlFlow::None;
}

// Luwu: puts the comments directly above `declaration` (each starting its own line, with no gap) and the first one to the
// right of its first line into `ty`'s metadata, as
// `comments = { { prefix = "--", message = "...", location = "above" | "side" }, ... }`, top to bottom. Only a type
// the declaration made gets them: one shared with other declarations (builtins, an alias of an alias) is left alone.
void ConstraintGenerator::attachDeclarationComments(TypeId ty, const Location& declaration)
{
    ty = follow(ty);
    bool declaredHere = get<TableType>(ty) || get<FunctionType>(ty) || get<MetatableType>(ty) || get<ExternType>(ty);
    if (!declaredHere || ty->persistent || ty->metadata)
        return;

    if (std::shared_ptr<TypeMetadataTable> metadata = declarationComments(declaration))
        asMutable(ty)->metadata = std::move(metadata);
}

std::shared_ptr<TypeMetadataTable> ConstraintGenerator::declarationComments(const Location& declaration)
{
    if (!sourceComments || sourceComments->empty())
        return nullptr;

    const std::vector<SourceComment>& comments = *sourceComments;
    auto onDeclarationLine = std::lower_bound(
        comments.begin(),
        comments.end(),
        declaration.begin.line,
        [](const SourceComment& comment, unsigned line)
        {
            return comment.location.begin.line < line;
        }
    );

    std::vector<const SourceComment*> found;
    size_t aboveCount = 0;
    unsigned nextLine = declaration.begin.line;
    for (auto it = onDeclarationLine; it != comments.begin(); --it)
    {
        const SourceComment& above = *std::prev(it);
        if (!above.startsLine || above.location.end.line + 1 != nextLine)
            break;

        found.push_back(&above);
        nextLine = above.location.begin.line;
    }
    std::reverse(found.begin(), found.end());
    aboveCount = found.size();

    for (auto it = onDeclarationLine; it != comments.end() && it->location.begin.line == declaration.begin.line; ++it)
    {
        if (!it->startsLine && it->location.begin.column > declaration.begin.column)
        {
            found.push_back(&*it);
            break;
        }
    }

    // and the first comment after a multi-line declaration's end, on its last line (`} --- the config`)
    if (declaration.end.line > declaration.begin.line)
    {
        auto onLastLine = std::lower_bound(
            comments.begin(),
            comments.end(),
            declaration.end.line,
            [](const SourceComment& comment, unsigned line)
            {
                return comment.location.begin.line < line;
            }
        );
        for (auto it = onLastLine; it != comments.end() && it->location.begin.line == declaration.end.line; ++it)
        {
            if (it->location.begin.column >= declaration.end.column)
            {
                found.push_back(&*it);
                break;
            }
        }
    }

    if (found.empty())
        return nullptr;

    auto list = std::make_shared<TypeMetadataTable>();
    for (size_t i = 0; i < found.size(); ++i)
    {
        auto entry = std::make_shared<TypeMetadataTable>();
        entry->entries.emplace_back(std::string("prefix"), found[i]->prefix);
        entry->entries.emplace_back(std::string("message"), found[i]->message);
        entry->entries.emplace_back(std::string("location"), std::string(i < aboveCount ? "above" : "side"));
        list->entries.emplace_back(double(i + 1), std::shared_ptr<const TypeMetadataTable>(std::move(entry)));
    }

    auto metadata = std::make_shared<TypeMetadataTable>();
    metadata->entries.emplace_back(std::string("comments"), std::shared_ptr<const TypeMetadataTable>(std::move(list)));
    metadata->docContext = MetadataDocContext{module->name, declaration};
    return metadata;
}

ControlFlow ConstraintGenerator::visit(const ScopePtr& scope, AstStatClass* statClass)
{
    LUAU_ASSERT(FFlag::LuwuClasses);
    visitClass(scope, statClass, /* declared= */ false);
    return ControlFlow::None;
}

// Luwu Declare Statements (rfcs/declare-statements.md): a declared class's members get the types a class's would, from
// its annotations alone.
ControlFlow ConstraintGenerator::visit(const ScopePtr& scope, AstStatDeclareClass* declaredClass)
{
    visitClass(scope, declaredClass->shape, /* declared= */ true);
    return ControlFlow::None;
}

void ConstraintGenerator::visitClass(const ScopePtr& scope, AstStatClass* statClass, bool declared)
{
    // Luwu Nested Declarations (rfcs/nested-declarations.md): the member types, classes and traits declared in the body
    for (const AstClassNestedDeclaration& nested : statClass->nestedDeclarations)
    {
        if (nested.typeAlias)
            resolveMemberType(nested.typeAlias);
        else if (nested.classDecl)
            visitClass(scope, nested.classDecl, declared);
    }

    auto* classDeclRecordPtr = classDeclRecords.find(statClass->name);
    // TODO CLI-199124: This is unpopulated in fragment autocomplete.
    if (classDeclRecordPtr == nullptr)
        return;

    auto classDeclRecord = classDeclRecordPtr->get();

    // Property and method type annotations are resolved against the class's own definition scope
    // (rather than the enclosing scope), so that references to the class's own generics (e.g. the
    // `T` in `class Box<T> ... end`) resolve to these type-level generics.
    ScopePtr bodyScope = scope;
    if (FFlag::LuwuGenericNominals)
    {
        if (ScopePtr* defnScopePtr = astClassDefiningScopes.find(statClass))
            bodyScope = *defnScopePtr;

        // This also resolves any defaults the parameter list was written with (`class Box<T = string>`).
        resolveGenericDefaultParameters(
            bodyScope, statClass->generics, statClass->genericPacks, classDeclRecord->ownTypeParams(), classDeclRecord->ownTypePackParams()
        );
    }

    // Luwu Traits (rfcs/classes/traits.md): before anything uses the class's members. This is the second pass, so a trait
    // from a required module is resolvable now, which it isn't while prototyping.
    std::map<Name, TypeId> traitFieldTypes;
    if (FFlag::LuwuTraits && statClass->implements.size > 0)
        traitFieldTypes = implementTraits(bodyScope, statClass, classDeclRecord);

    // Luwu Classes (rfcs/classes): a primary constructor's parameters are in scope for the class's
    // field initializer expressions and nowhere else, so they are bound in a scope of their own that
    // the methods below are deliberately not checked in.
    ScopePtr initializerScope = bodyScope;
    std::vector<TypeId> primaryCtorParamTypes;
    // Luwu literal types: the constructor's literal parameters, counting the class value (or, for `__init`, the instance)
    std::vector<FunctionType::LiteralParameter> primaryCtorLiteralParams;

    // Luwu Traits (rfcs/classes/traits.md): the object `Self` in a trait's defaults is the class of, known by the trait
    if (AstLocal* initSelf = statClass->initSelf)
    {
        bodyScope->bindings[initSelf] = Binding{classDeclRecord->ty, initSelf->location};
        if (!FFlag::DebugLuauCFG)
            bodyScope->lvalueTypes[dfg->getDef(initSelf)] = classDeclRecord->ty;
    }

    if (const AstClassPrimaryConstructor* primaryConstructor = statClass->primaryConstructor)
    {
        // Deliberately not childScope(): that would register the scope under the *class's* location,
        // and TypeChecker2's findInnermostScope would then hand it to everything inside the class,
        // method bodies included -- which loses their return types. Registering it under the
        // parameter list's own location keeps it owned (so types referring to it stay valid) without
        // it enclosing anything it has no business enclosing.
        initializerScope = std::make_shared<Scope>(bodyScope);
        initializerScope->location = primaryConstructor->argLocation;
        initializerScope->returnType = bodyScope->returnType;
        initializerScope->varargPack = bodyScope->varargPack;
        bodyScope->children.emplace_back(initializerScope.get());
        scopes.emplace_back(primaryConstructor->argLocation, initializerScope);

        for (size_t i = 0; i < primaryConstructor->args.size; ++i)
        {
            AstLocal* param = primaryConstructor->args.data[i];
            AstExpr* paramDefault = primaryConstructor->argsDefaults.data[i];

            TypeId paramTy;

            if (param->annotation)
            {
                polarity = Polarity::Positive;
                size_t literalsBefore = primaryCtorLiteralParams.size();
                paramTy = resolveParameterAnnotation(
                    bodyScope,
                    param->annotation,
                    i + 1,
                    /* variadic */ false,
                    primaryCtorLiteralParams,
                    /* inTypeArguments */ false,
                    /* replaceErrorWithFresh */ false
                );
                if (primaryCtorLiteralParams.size() > literalsBefore)
                    module->literalLocals[param] = primaryCtorLiteralParams.back();

                // as with a default function argument, the default has to fit the annotation
                if (paramDefault)
                {
                    Inference found = check(bodyScope, paramDefault, paramTy);
                    addConstraint(bodyScope, paramDefault->location, SubtypeConstraint{found.ty, paramTy});
                }
            }
            else if (paramDefault)
                paramTy = check(bodyScope, paramDefault).ty;
            else
                paramTy = builtinTypes->anyType;

            primaryCtorParamTypes.push_back(paramTy);

            initializerScope->bindings[param] = Binding{paramTy, param->location};

            if (!FFlag::DebugLuauCFG)
                initializerScope->lvalueTypes[dfg->getDef(param)] = paramTy;
        }

        // Autocomplete, hover and go-to-definition find a scope by position, so every expression that can read the
        // parameters registers this scope too
        for (const AstClassTraitRef& ref : statClass->implements)
        {
            for (AstExpr* arg : ref.args)
                scopes.emplace_back(initializerExpressionLocation(arg), initializerScope);
        }

        for (const AstClassMember& member : statClass->members)
        {
            const AstClassProperty* prop = get_if<AstClassProperty>(&member);
            if (prop && prop->defaultValue && !prop->qualifiedTrait && isObjectField(*prop))
                scopes.emplace_back(initializerExpressionLocation(prop->defaultValue), initializerScope);
        }
    }

    if (FFlag::LuwuTraits && statClass->implements.size > 0)
        checkTraitArguments(initializerScope, statClass);

    if (FFlag::LuwuTraits)
        checkScopedExpectations(bodyScope, statClass);

    // Which parameter, if any, a class member restates -- `class Card(hash: string) private const hash
    // end` names one field, declared by the parameter and given its access by the restatement.
    auto primaryCtorParamIndex = [&](const AstName& name) -> std::optional<size_t>
    {
        if (!statClass->primaryConstructor)
            return std::nullopt;

        for (size_t i = 0; i < statClass->primaryConstructor->args.size; ++i)
            if (statClass->primaryConstructor->args.data[i]->name == name)
                return i;

        return std::nullopt;
    };

    for (const auto& member : statClass->members)
    {
        Luau::visit(
            overloaded{
                [&](const AstClassProperty& classProp)
                {
                    // `__type` isn't a field (prototypeClass)
                    if (classProp.name == "__type")
                        return;

                    if (classProp.qualifiedTrait)
                    {
                        checkQualifiedField(bodyScope, statClass, classDeclRecord, classProp);
                        return;
                    }

                    auto entry = memberTypesFor(
                                     writtenClassOnly(classProp.placement, classProp.inheritPattern),
                                     classProp.scopedLocation.has_value(),
                                     classDeclRecord->memberTypes,
                                     classDeclRecord->staticMemberTypes,
                                     classDeclRecord->scopedMemberTypes
                    )
                                     .find(classProp.name);
                    if (entry == nullptr)
                    {
                        LUAU_ASSERT(!"Unexpected missing class property type");
                        return;
                    }

                    auto blockedTy = follow(*entry);
                    if (!is<BlockedType>(blockedTy))
                        return;

                    // Luwu Traits (rfcs/classes/traits.md): a field on the class value gets its value as the class statement
                    // runs, where no constructor parameter is in scope
                    bool onClassValue = !isObjectField(classProp);
                    const ScopePtr& fieldScope = onClassValue ? bodyScope : initializerScope;

                    // With no explicit type annotation, infer the property's type from its default
                    // value expression (if any) rather than falling back to `any`. When there IS
                    // an annotation, the property keeps that type, but the default value must
                    // still be checked against it (mirrors default function argument checking
                    // in checkFunctionSignature).
                    TypeId target;
                    if (classProp.ty)
                    {
                        if (FFlag::LuwuTraits && statClass->isTrait && typeNamesSelf(classProp.ty) && isOwnSelf(*bodyScope, classDeclRecord))
                            resolveSelfFieldTemplate(bodyScope, classDeclRecord, classProp);

                        target = resolveType(bodyScope, classProp.ty, false);
                        if (classProp.defaultValue)
                        {
                            Inference found = check(fieldScope, classProp.defaultValue, target);
                            addConstraint(fieldScope, classProp.defaultValue->location, SubtypeConstraint{found.ty, target});
                        }
                        else if (std::optional<size_t> paramIndex = primaryCtorParamIndex(classProp.name))
                        {
                            // a bare restatement (`private breed: number`) is still initialized from the
                            // parameter it names, so the parameter's type has to fit the annotation the
                            // restatement gives the field -- there just isn't an expression to blame
                            addConstraint(
                                initializerScope, classProp.nameLocation, SubtypeConstraint{primaryCtorParamTypes[*paramIndex], target}
                            );
                        }
                    }
                    else if (classProp.defaultValue)
                    {
                        // Luwu Traits (rfcs/classes/traits.md): a field a trait expects is inferred against the trait's type
                        // a static field is never one of a trait's object fields, even when it shares a name with one
                        auto traitFieldType = traitFieldTypes.find(classProp.name.value);
                        std::optional<TypeId> expectedType;
                        if (traitFieldType != traitFieldTypes.end() && !writtenClassOnly(classProp.placement, classProp.inheritPattern))
                            expectedType = traitFieldType->second;

                        target = check(fieldScope, classProp.defaultValue, expectedType).ty;
                    }
                    else if (std::optional<size_t> paramIndex = primaryCtorParamIndex(classProp.name))
                        // a bare restatement (`private const hash`) is initialized from the parameter
                        // it names, so it has that parameter's type
                        target = primaryCtorParamTypes[*paramIndex];
                    else
                        target = builtinTypes->anyType;
                    emplaceType<BoundType>(asMutable(blockedTy), target);
                },
                [&](const AstClassMethod& method)
                {
                    if (method.qualifiedTrait)
                    {
                        checkQualifiedImplementation(bodyScope, statClass, classDeclRecord, method, declared);
                        return;
                    }

                    DenseHashMap<AstName, TypeId>* types = &classDeclRecord->valueMetamethodTypes;
                    if (!isValueMetamethod(method))
                        types = &memberTypesFor(
                            writtenClassOnly(method.placement, method.inheritPattern),
                            method.scopedLocation.has_value(),
                            classDeclRecord->memberTypes,
                            classDeclRecord->staticMemberTypes,
                            classDeclRecord->scopedMemberTypes
                        );
                    auto entry = types->find(method.functionName);
                    if (entry == nullptr)
                    {
                        LUAU_ASSERT(!"Unexpected missing class method type");
                        return;
                    }

                    auto functionType = follow(*entry);

                    // TODO: This might have strange behavior if you ever
                    // copy a method.
                    if (!is<BlockedType>(functionType))
                        return;

                    // Luwu Traits (rfcs/classes/traits.md): an unannotated `__create` returns the trait, so its returns are
                    // checked against it; an annotation can make it return anything
                    std::optional<TypeId> expectedType;
                    bool unannotatedTraitCreate = statClass->isTrait && method.functionName == "__create" && !method.function->returnAnnotation;
                    if (unannotatedTraitCreate)
                        expectedType = arena->addType(FunctionType{arena->addTypePack({}), arena->addTypePack({classDeclRecord->ty})});

                    // Luwu Traits (rfcs/classes/traits.md): `__implemented` is given each implementing class, a `class<Trait>`
                    const ExternType* hookTrait = get<ExternType>(follow(classDeclRecord->ty));
                    bool isImplementedHook = statClass->isTrait && method.functionName == "__implemented" && hookTrait && hookTrait->traitInfo &&
                                             hookTrait->traitInfo->implementorClass;
                    if (isImplementedHook)
                        expectedType = arena->addType(
                            FunctionType{arena->addTypePack({*hookTrait->traitInfo->implementorClass}), builtinTypes->emptyTypePack}
                        );

                    // Luwu Traits (rfcs/classes/traits.md): an override takes what it leaves unannotated from the function it
                    // overrides, so it doesn't restate the signature
                    const ExternType* overriding = get<ExternType>(follow(classDeclRecord->ty));
                    bool mayOverride = FFlag::LuwuTraits && !expectedType && overriding && hasUnannotatedSignature(method.function);
                    bool overrides = false;
                    if (mayOverride && method.functionName != "__create")
                    {
                        expectedType = overriddenTraitFunction(overriding, method.functionName.value, traitFunctionSignatures);
                        overrides = expectedType.has_value();
                    }

                    FunctionSignature sig;
                    {
                        ScopedMemberValue<bool> override{checkingOverride, overrides};
                        sig = checkFunctionSignature(bodyScope, classDeclRecord, method.function, expectedType, method.function->location);
                    }

                    if (statClass->isTrait)
                        traitFunctionSignatures[follow(classDeclRecord->ty)][method.functionName.value] = sig.signature;

                    // Luwu Traits (rfcs/classes/traits.md): what an implementing class replaces in its copy (implementTraits)
                    ExternType* selfTrait = sig.traitSelf ? getMutable<ExternType>(follow(classDeclRecord->ty)) : nullptr;
                    if (selfTrait && selfTrait->traitInfo)
                    {
                        ExternType::TraitInfo& info = *selfTrait->traitInfo;
                        auto& functions = method.scopedLocation ? info.scopedSelfFunctions : info.selfFunctions;
                        functions[method.functionName.value] = {sig.traitSelf, sig.traitSelfType};
                    }

                    Checkpoint start = checkpoint(this);
                    // a declared method, and a trait's expected function (Luwu Traits (rfcs/classes/traits.md)), are only a signature
                    if (!declared && !method.expectLocation)
                        checkFunctionBody(sig.bodyScope, method.function);
                    Checkpoint end = checkpoint(this);

                    // Luwu Traits (rfcs/classes/traits.md): calling the trait calls `__create` with the same arguments; unannotated, it returns
                    // the trait (TypeChecker2 checks the body against that)
                    bool isTraitCreate = statClass->isTrait && method.functionName == "__create" && !method.expectLocation;
                    const FunctionType* createSig = isTraitCreate ? get<FunctionType>(follow(sig.signature)) : nullptr;
                    if (createSig && classDeclRecord->ctorTy && is<BlockedType>(follow(classDeclRecord->ctorTy)))
                    {
                        auto [argHead, argTail] = flatten(createSig->argTypes);

                        std::vector<TypeId> ctorArgs{builtinTypes->unknownType};
                        ctorArgs.insert(ctorArgs.end(), argHead.begin(), argHead.end());

                        TypePackId ctorArgsPack = argTail ? arena->addTypePack(std::move(ctorArgs), *argTail) : arena->addTypePack(std::move(ctorArgs));
                        TypePackId ctorRets = method.function->returnAnnotation ? createSig->retTypes : arena->addTypePack({classDeclRecord->ty});

                        TypeId ctor = arena->addType(FunctionType{
                            createSig->generics, createSig->genericPacks, ctorArgsPack, ctorRets, /* defn */ std::nullopt, /* hasSelf */ true
                        });

                        if (FunctionType* ctorFtv = getMutable<FunctionType>(ctor))
                        {
                            ctorFtv->argNames.push_back(std::nullopt);
                            ctorFtv->argNames.insert(ctorFtv->argNames.end(), createSig->argNames.begin(), createSig->argNames.end());
                        }

                        emplaceType<BoundType>(asMutable(follow(classDeclRecord->ctorTy)), ctor);
                    }

                    // Luwu Traits (rfcs/classes/traits.md): a trait's expected `__init` is how `class<Trait>` is called: with its arguments after
                    // `self`, returning the trait
                    if (statClass->isTrait && method.functionName == "__init")
                        bindTraitImplementorConstructor(classDeclRecord, sig.signature);

                    if (method.functionName == "__init" && !statClass->isTrait)
                    {
                        if (FFlag::LuwuClasses)
                        {
                            if (ExternType* classInstanceEtv = getMutable<ExternType>(follow(classDeclRecord->ty)))
                                classInstanceEtv->initLocation = method.function->location;
                        }

                        if (const FunctionType* initSig = get<FunctionType>(follow(sig.signature)); initSig && is<BlockedType>(follow(classDeclRecord->ctorTy)))
                        {
                            auto [argHead, argTail] = flatten(initSig->argTypes);

                            std::vector<TypeId> ctorArgs;
                            ctorArgs.push_back(builtinTypes->unknownType);
                            if (argHead.size() > 1)
                                ctorArgs.insert(ctorArgs.end(), argHead.begin() + 1, argHead.end());

                            TypePackId ctorArgsPack =
                                argTail ? arena->addTypePack(std::move(ctorArgs), *argTail) : arena->addTypePack(std::move(ctorArgs));

                            std::vector<TypeId> ctorGenerics;
                            std::vector<TypePackId> ctorGenericPacks;
                            for (const GenericTypeDefinition& param : classDeclRecord->typeParams)
                                ctorGenerics.push_back(param.ty);
                            for (const GenericTypePackDefinition& param : classDeclRecord->typePackParams)
                                ctorGenericPacks.push_back(param.tp);

                            TypeId newCtorTy = arena->addType(FunctionType{
                                std::move(ctorGenerics),
                                std::move(ctorGenericPacks),
                                ctorArgsPack,
                                arena->addTypePack({classDeclRecord->ty}),
                                /* defn */ std::nullopt,
                                /* hasSelf */ true
                            });

                            // Preserve `__init`'s parameter names (e.g. `name`, `age`) on the
                            // synthesized constructor type, so tooling that prints the
                            // constructor's signature (e.g. hover) shows `Cat(name: string, age:
                            // number)` rather than unnamed parameters.
                            if (FunctionType* newCtorFtv = getMutable<FunctionType>(newCtorTy))
                                newCtorFtv->argNames = initSig->argNames;

                            emplaceType<BoundType>(asMutable(follow(classDeclRecord->ctorTy)), newCtorTy);
                        }
                    }

                    NotNull<Scope> constraintScope{sig.signatureScope ? sig.signatureScope.get() : sig.bodyScope.get()};
                    std::unique_ptr<Constraint> c = std::make_unique<Constraint>(
                        constraintScope, method.function->location, GeneralizationConstraint{functionType, sig.signature}
                    );

                    propagateDeprecatedAttributeToConstraint(c->c, method.function);

                    TypeId* classValueMethodTy = classDeclRecord->classValueMethodTypes.find(method.functionName);
                    if (classValueMethodTy)
                    {
                        GeneralizationConstraint* gc = get_if<GeneralizationConstraint>(&c->c);
                        LUAU_ASSERT(gc);
                        gc->classValueMethodType = *classValueMethodTy;
                        for (const GenericTypeDefinition& param : classDeclRecord->typeParams)
                            gc->classGenerics.push_back(param.ty);
                        for (const GenericTypePackDefinition& param : classDeclRecord->typePackParams)
                            gc->classGenericPacks.push_back(param.tp);
                    }

                    addAllAsDependencies(start, end, this, NotNull{c.get()});

                    NotNull<Constraint> generalization = addConstraint(scope, std::move(c));
                    getMutable<BlockedType>(functionType)->setOwner(generalization);
                    if (classValueMethodTy)
                        getMutable<BlockedType>(*classValueMethodTy)->setOwner(generalization);
                }
            },
            member
        );
    }

    // Luwu Classes (rfcs/classes): with the parameters' types resolved, the constructor a primary
    // constructor implies can be built -- `Cat(name: string, age: number)` -- along with the `__init`
    // the RFC says it defines, and the field each parameter the class body didn't restate declares.
    if (const AstClassPrimaryConstructor* primaryConstructor = statClass->primaryConstructor)
    {
        std::vector<TypeId> ctorArgs;
        std::vector<TypeId> initArgs;
        std::vector<std::optional<FunctionArgument>> argNames;

        // the constructor is reached as the class value's `__call`, so its first argument is the
        // class itself; `__init` takes the instance instead
        ctorArgs.push_back(builtinTypes->unknownType);
        initArgs.push_back(classDeclRecord->ty);
        argNames.push_back(std::nullopt);

        for (size_t i = 0; i < primaryConstructor->args.size; ++i)
        {
            AstLocal* param = primaryConstructor->args.data[i];
            TypeId paramTy = primaryCtorParamTypes[i];

            // An argument for a parameter with a default may be left out; what the field ends up with
            // is the default rather than nil, so only the *signature* is optional here, not the type
            // the parameter has inside the class.
            // A declared class writes a default as `name = T`: no expression, just the `=`.
            bool declaredDefault = primaryConstructor->argsQualifiers.size == primaryConstructor->args.size &&
                                   primaryConstructor->argsQualifiers.data[i].declaredDefaultLocation;
            bool hasDefault = primaryConstructor->argsDefaults.data[i] || declaredDefault;
            TypeId argTy = hasDefault ? makeOption(builtinTypes, *arena, paramTy) : paramTy;

            ctorArgs.push_back(argTy);
            initArgs.push_back(argTy);
            argNames.push_back(FunctionArgument{param->name.value, param->location});

            // the parameter's own field, when the class body doesn't restate it (a restatement
            // resolves the member type itself, above)
            if (TypeId* memberTy = classDeclRecord->memberTypes.find(param->name))
            {
                TypeId blockedTy = follow(*memberTy);
                if (is<BlockedType>(blockedTy))
                    emplaceType<BoundType>(asMutable(blockedTy), paramTy);
            }
        }

        std::vector<TypeId> ctorGenerics;
        std::vector<TypePackId> ctorGenericPacks;
        for (const GenericTypeDefinition& param : classDeclRecord->typeParams)
            ctorGenerics.push_back(param.ty);
        for (const GenericTypePackDefinition& param : classDeclRecord->typePackParams)
            ctorGenericPacks.push_back(param.tp);

        TypeId newCtorTy = arena->addType(FunctionType{
            ctorGenerics,
            ctorGenericPacks,
            arena->addTypePack(std::move(ctorArgs)),
            arena->addTypePack({classDeclRecord->ty}),
            /* defn */ std::nullopt,
            /* hasSelf */ true
        });

        // keep the parameter names, so tooling prints `Cat(name: string, age: number)`
        if (FunctionType* newCtorFtv = getMutable<FunctionType>(newCtorTy))
        {
            newCtorFtv->argNames = argNames;
            newCtorFtv->literalParameters = primaryCtorLiteralParams;
        }

        if (classDeclRecord->ctorTy && is<BlockedType>(follow(classDeclRecord->ctorTy)))
            emplaceType<BoundType>(asMutable(follow(classDeclRecord->ctorTy)), newCtorTy);

        TypeId newInitTy = arena->addType(FunctionType{
            std::move(ctorGenerics),
            std::move(ctorGenericPacks),
            arena->addTypePack(std::move(initArgs)),
            arena->addTypePack({}),
            /* defn */ std::nullopt,
            /* hasSelf */ true
        });

        if (FunctionType* newInitFtv = getMutable<FunctionType>(newInitTy))
        {
            newInitFtv->argNames = std::move(argNames);
            newInitFtv->literalParameters = std::move(primaryCtorLiteralParams);
        }

        if (classDeclRecord->primaryInitTy && is<BlockedType>(follow(classDeclRecord->primaryInitTy)))
            emplaceType<BoundType>(asMutable(follow(classDeclRecord->primaryInitTy)), newInitTy);

        if (ExternType* classInstanceEtv = getMutable<ExternType>(follow(classDeclRecord->ty)))
            classInstanceEtv->initLocation = primaryConstructor->argLocation;
    }
}

ControlFlow ConstraintGenerator::visit(const ScopePtr& scope, AstStatError* error)
{
    for (AstStat* stat : error->statements)
        visit(scope, stat);
    for (AstExpr* expr : error->expressions)
        check(scope, expr);

    return ControlFlow::None;
}

InferencePack ConstraintGenerator::checkPack(const ScopePtr& scope, AstArray<AstExpr*> exprs, const std::vector<std::optional<TypeId>>& expectedTypes)
{
    std::vector<TypeId> head;
    std::optional<TypePackId> tail;

    for (size_t i = 0; i < exprs.size; ++i)
    {
        AstExpr* expr = exprs.data[i];
        if (i < exprs.size - 1)
        {
            std::optional<TypeId> expectedType;
            if (i < expectedTypes.size())
                expectedType = expectedTypes[i];
            head.push_back(check(scope, expr, expectedType).ty);
        }
        else
        {
            std::vector<std::optional<TypeId>> expectedTailTypes;
            if (i < expectedTypes.size())
                expectedTailTypes.assign(begin(expectedTypes) + i, end(expectedTypes));
            tail = checkPack(scope, expr, expectedTailTypes).tp;
        }
    }

    return InferencePack{addTypePack(std::move(head), tail)};
}

InferencePack ConstraintGenerator::checkPack(
    const ScopePtr& scope,
    AstExpr* expr,
    const std::vector<std::optional<TypeId>>& expectedTypes,
    bool generalize
)
{
    RecursionCounter counter{&recursionCount};

    if (recursionCount >= DFInt::LuauConstraintGeneratorRecursionLimit)
    {
        reportCodeTooComplex(expr->location);
        return InferencePack{builtinTypes->errorTypePack};
    }

    InferencePack result;

    if (AstExprCall* call = expr->as<AstExprCall>())
    {
        std::optional<TypeId> expectedType;
        if (FFlag::LuwuGenericNominals && !expectedTypes.empty())
            expectedType = expectedTypes[0];
        result = checkPack(scope, call, expectedType);
    }
    else if (expr->is<AstExprVarargs>())
    {
        if (scope->varargPack)
            result = InferencePack{*scope->varargPack};
        else
            result = InferencePack{builtinTypes->errorTypePack};
    }
    else
    {
        std::optional<TypeId> expectedType;
        if (!expectedTypes.empty())
            expectedType = expectedTypes[0];
        TypeId t = check(scope, expr, expectedType, /*forceSingletons*/ false, generalize).ty;
        result = InferencePack{arena->addTypePack({t})};
    }

    LUAU_ASSERT(result.tp);
    module->astTypePacks[expr] = result.tp;
    return result;
}

// If `declaredParamTy` is exactly `genericTy`, the concrete argument type at that position
// resolves the generic directly. If `declaredParamTy` is `{genericTy}` (an array of the
// generic), the concrete argument's own array element type resolves the generic. This covers
// the common `f<V>(container: {V}, value: V)` shape (e.g. `table.insert`) so that a later
// argument's expected type can be refined using an earlier, already-checked sibling argument.
static std::optional<TypeId> tryResolveGenericFromArrayArg(TypeId genericTy, TypeId declaredParamTy, TypeId concreteArgTy)
{
    declaredParamTy = follow(declaredParamTy);
    concreteArgTy = follow(concreteArgTy);

    if (declaredParamTy == genericTy)
        return concreteArgTy;

    if (const TableType* declaredTable = get<TableType>(declaredParamTy))
    {
        if (declaredTable->indexer && follow(declaredTable->indexer->indexResultType) == genericTy)
        {
            if (const TableType* concreteTable = get<TableType>(concreteArgTy))
            {
                if (concreteTable->indexer)
                    return concreteTable->indexer->indexResultType;
            }
        }
    }

    return std::nullopt;
}

// True if `ty` is itself a bare generic, or a union containing one. Used to detect when the
// coarse, syntax-directed expected type for a call argument (computed without knowledge of
// sibling arguments) is uninformative because it still mentions an unresolved generic.
static bool isOrContainsBareGeneric(TypeId ty)
{
    ty = follow(ty);
    if (get<GenericType>(ty))
        return true;
    if (auto utv = get<UnionType>(ty))
    {
        for (TypeId opt : utv)
            if (get<GenericType>(follow(opt)))
                return true;
    }
    return false;
}

InferencePack ConstraintGenerator::checkPack(const ScopePtr& scope, AstExprCall* call, std::optional<TypeId> expectedType)
{
    Checkpoint funcBeginCheckpoint = checkpoint(this);

    TypeId fnType = nullptr;
    {
        InConditionalContext icc2{&typeContext, TypeContext::Default};
        fnType = check(scope, call->func).ty;
    }

    // Luwu collections: an empty `Vec()` or `VecDeque()` constructs with the element type its first push binds
    if (TypeId* elementType = firstPushElementTypes.find(call))
    {
        TypeId placeholder = arena->addType(BlockedType{});
        TypeInstantiationConstraint instantiation{fnType, placeholder, {*elementType}, {}};
        instantiation.fromFirstPush = true;
        NotNull<Constraint> constraint = addConstraint(scope, call->func->location, std::move(instantiation));
        getMutable<BlockedType>(placeholder)->setOwner(constraint);
        fnType = placeholder;
    }

    Checkpoint funcEndCheckpoint = checkpoint(this);

    InferencePack result = checkExprCall(scope, call, fnType, funcBeginCheckpoint, funcEndCheckpoint, expectedType);

    // Luwu collections: the first push onto an empty `Vec()` or `VecDeque()` binds its element type
    if (const FirstPush* push = firstPushes.find(call))
    {
        // A call's values are recorded as a pack, any other expression's as a type
        AstExpr* value = call->args.data[push->valueIndex];
        TypePackId source = builtinTypes->unknownTypePack;
        if (TypePackId* values = module->astTypePacks.find(value))
            source = *values;
        else if (TypeId* valueType = module->astTypes.find(value))
            source = arena->addTypePack({*valueType});
        NotNull<Constraint> constraint = addConstraint(scope, value->location, UnpackConstraint{{push->elementType}, source});
        getMutable<BlockedType>(push->elementType)->setOwner(constraint);
    }

    // Luwu Traits (rfcs/classes/traits.md): `class.of(self)(...)` in a trait method generic over `Self` constructs another
    // object of self's class, whatever the trait's constructor says it makes
    if (AstLocal* of = FFlag::LuwuTraits ? newOfClassOf(call) : nullptr)
    {
        std::optional<TypeId> selfType = scope->lookup(of);
        if (selfType && traitSelfTypes.contains(*selfType))
            result = InferencePack{arena->addTypePack({*selfType})};
    }

    // Luwu bundles: a bundle literal `.(a, b)` takes its positions' expected types (BidirectionalTypePusher). The pusher
    // reads the expression's type, but a call as an argument or a local's value is recorded as a pack only. A bundle
    // literal is always one value, so record that too.
    if (isBundlePackCall(call) && !module->astTypes.contains(call))
        module->astTypes[call] = flattenPack(scope, call->location, result).ty;

    // Where the expected type is known here (an annotated local), the push comes before the call builds the bundle's
    // type from its arguments. An argument's comes from the function check.
    if (expectedType && isBundlePackCall(call))
    {
        TypeId bundleType = module->astTypes[call];
        Checkpoint callEndCheckpoint = checkpoint(this);
        NotNull<Constraint> push = addConstraint(
            scope,
            call->location,
            PushTypeConstraint{
                /* expectedType */ *expectedType,
                /* targetType */ bundleType,
                /* astTypes */ NotNull{&module->astTypes},
                /* astExpectedTypes */ NotNull{&module->astExpectedTypes},
                /* expr */ NotNull{call},
            }
        );
        addAllAsReverseDependencies(funcBeginCheckpoint, callEndCheckpoint, this, push);
    }

    // Luwu: every call's values, not only those of a call in a place that takes them all, so the DiscardedValues lint
    // can see what a call that keeps one value drops.
    module->astTypePacks[call] = result.tp;
    return result;
}

InferencePack ConstraintGenerator::checkExprCall(
    const ScopePtr& scope,
    AstExprCall* call,
    TypeId fnType,
    Checkpoint funcBeginCheckpoint,
    Checkpoint funcEndCheckpoint,
    std::optional<TypeId> expectedType
)
{
    std::vector<AstExpr*> exprArgs;

    std::vector<RefinementId> returnRefinements;
    std::vector<std::optional<TypeId>> discriminantTypes;
    std::vector<std::optional<TypeId>> negativeDiscriminantTypes;

    // Each argument the call could refine gets a discriminant the solver binds once it knows the function.
    // Luwu user-defined refinements: and, with DebugLuwuUserDefinedRefinements on, one for when the call is falsy.
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a pattern's test gets one too. `x is LIMIT` failing
    // says nothing about `x`'s type.
    bool refinesWhenFalsy = FFlag::DebugLuwuUserDefinedRefinements || call->fromPattern;
    auto addArgument = [&](AstExpr* arg)
    {
        exprArgs.push_back(arg);

        const RefinementKey* key = dfg->getRefinementKey(arg);
        if (!key)
        {
            discriminantTypes.emplace_back(std::nullopt);
            negativeDiscriminantTypes.emplace_back(std::nullopt);
            return;
        }

        TypeId discriminantTy = arena->addType(BlockedType{});
        TypeId negativeDiscriminantTy = refinesWhenFalsy ? arena->addType(BlockedType{}) : nullptr;
        returnRefinements.push_back(refinementArena.implicitProposition(key, discriminantTy, negativeDiscriminantTy));
        discriminantTypes.emplace_back(discriminantTy);
        negativeDiscriminantTypes.emplace_back(negativeDiscriminantTy ? std::optional<TypeId>{negativeDiscriminantTy} : std::nullopt);
    };

    if (call->self)
    {
        AstExprIndexName* indexExpr = call->func->as<AstExprIndexName>();
        if (!indexExpr)
            ice->ice("method call expression has no 'self'");

        addArgument(indexExpr->expr);
    }

    for (AstExpr* arg : call->args)
        addArgument(arg);

    std::vector<std::optional<TypeId>> expectedTypesForCall = getExpectedCallTypesForFunctionOverloads(fnType);

    // Luwu Destructuring (rfcs/destructuring.md): a `.(...)` value destructured by an annotated positional pattern
    if (const std::vector<std::optional<TypeId>>* elements = call->fromDotPositional ? dotPositionalElementTypes.find(call) : nullptr)
        expectedTypesForCall.assign(elements->begin(), elements->end());

    module->astOriginalCallTypes[call->func] = fnType;

    Checkpoint argBeginCheckpoint = checkpoint(this);

    std::vector<TypeId> args;
    std::optional<TypePackId> argTail;
    std::vector<RefinementId> argumentRefinements;

    for (size_t i = 0; i < exprArgs.size(); ++i)
    {
        AstExpr* arg = exprArgs[i];
        // Luwu bundles: a bundle literal `.(a, b)` is a call that's always one value, so as the last argument it's an
        // ordinary one, which the function check pushes the parameter's type into
        const AstExprCall* argCall = arg->as<AstExprCall>();
        bool spreads = (argCall && !isBundlePackCall(argCall)) || arg->is<AstExprVarargs>();

        if (i == 0 && call->self)
        {
            // The self type has already been computed as a side effect of
            // computing fnType.  If computing that did not cause us to exceed a
            // recursion limit, we can fetch it from astTypes rather than
            // recomputing it.
            TypeId* selfTy = module->astTypes.find(exprArgs[0]);
            if (selfTy)
                args.push_back(*selfTy);
            else
                args.push_back(freshType(scope, Polarity::Negative));
        }
        else if (i < exprArgs.size() - 1 || !spreads)
        {
            std::optional<TypeId> expectedType = std::nullopt;
            if (i < expectedTypesForCall.size())
            {
                expectedType = expectedTypesForCall[i];
            }

            // Luwu try expressions: `error(v)` in a function with an annotated hint expects the hint, so `error("NaN")`
            // is the singleton and `error("` completes the hint's strings
            if (std::optional<TypeId> hint = annotatedHintFor(call, i))
                expectedType = hint;

            // Example: `table.insert<V>(t: {V}, value: V)`. `expectedType` for `value` is just
            // the bare generic `V` here, since it was computed before any argument was checked.
            // `t` (arg 0) has already been checked by this point though, so if it's a `{Foo}`,
            // we can plug `Foo` in for `V` and get a real expected type for `value`.
            if (i > 0 && expectedType && isOrContainsBareGeneric(*expectedType))
            {
                std::vector<TypeId> candidateOverloads;
                TypeId followedFn = follow(fnType);
                if (auto itv = get<IntersectionType>(followedFn))
                {
                    for (TypeId part : itv)
                        candidateOverloads.push_back(part);
                }
                else
                    candidateOverloads.push_back(followedFn);

                std::vector<TypeId> resolvedOptions;
                for (TypeId overload : candidateOverloads)
                {
                    const FunctionType* ov = get<FunctionType>(follow(overload));
                    if (!ov || ov->generics.empty())
                        continue;

                    // `exprArgs` (and `args`) already start with the `self` argument of a `:` call,
                    // so argument `i` lines up with parameter `i` whether or not `ov` has `self`.
                    auto [ovArgsHead, ovArgsTail] = flatten(ov->argTypes);
                    if (i >= ovArgsHead.size())
                        continue;

                    TypeId declaredParamTy = follow(ovArgsHead[i]);

                    bool isBareGenericParam = false;
                    for (TypeId g : ov->generics)
                    {
                        if (follow(g) == declaredParamTy)
                        {
                            isBareGenericParam = true;
                            break;
                        }
                    }
                    if (!isBareGenericParam)
                        continue;

                    for (size_t j = 0; j < i && j < args.size(); ++j)
                    {
                        if (auto resolvedTy = tryResolveGenericFromArrayArg(declaredParamTy, follow(ovArgsHead[j]), follow(args[j])))
                        {
                            resolvedOptions.push_back(*resolvedTy);
                            break;
                        }
                    }
                }

                if (!resolvedOptions.empty())
                {
                    std::vector<TypeId> reduced = reduceUnion(resolvedOptions);
                    if (reduced.size() == 1)
                        expectedType = reduced[0];
                    else if (!reduced.empty())
                        expectedType = makeUnion(std::move(reduced));
                }
            }

            if (i == 0 && matchAssert(*call))
            {
                InConditionalContext flipper{&typeContext};
                auto [ty, refinement] = check(scope, arg, expectedType, /*forceSingleton*/ false, /*generalize*/ false);
                args.push_back(ty);
                argumentRefinements.push_back(refinement);
            }
            else
            {
                auto [ty, refinement] = check(scope, arg, expectedType, /*forceSingleton*/ false, /*generalize*/ false);
                args.push_back(ty);
                argumentRefinements.push_back(refinement);
            }
        }
        else
        {
            std::vector<std::optional<Luau::TypeId>> expectedTypes = {};
            if (i < expectedTypesForCall.size())
            {
                expectedTypes.insert(expectedTypes.end(), expectedTypesForCall.begin() + int(i), expectedTypesForCall.end());
            }
            auto [tp, refis] = checkPack(scope, arg, expectedTypes);
            argTail = tp;
            argumentRefinements.insert(argumentRefinements.end(), refis.begin(), refis.end());
        }
    }

    Checkpoint argEndCheckpoint = checkpoint(this);

    recordRaisedError(scope, call, args, argTail);

    // Luwu: upstream refines `x` in `class.isinstance(x, C)` here, matching the call by its spelling (a global's
    // `.isinstance`). Luwu does it in MagicClassInstanceCheck::refine, by the callee's type, so an alias (`const is =
    // class.isinstance`) refines like the original, as it already compiled like it.
    if (matchSetMetatable(*call))
    {
        TypePack argTailPack;
        if (argTail && args.size() < 2)
            argTailPack = extendTypePack(*arena, builtinTypes, *argTail, 2 - args.size());

        TypeId target = nullptr;
        TypeId mt = nullptr;

        if (args.size() + argTailPack.head.size() == 2)
        {
            target = args.size() > 0 ? args[0] : argTailPack.head[0];
            mt = args.size() > 1 ? args[1] : argTailPack.head[args.size() == 0 ? 1 : 0];
        }
        else
        {
            std::vector<TypeId> unpackedTypes;
            if (args.size() > 0)
                target = follow(args[0]);
            else
            {
                target = arena->addType(BlockedType{});
                unpackedTypes.emplace_back(target);
            }

            mt = arena->addType(BlockedType{});
            unpackedTypes.emplace_back(mt);

            auto c = addConstraint(scope, call->location, UnpackConstraint{std::move(unpackedTypes), *argTail});
            getMutable<BlockedType>(mt)->setOwner(c);
            if (auto b = getMutable<BlockedType>(target); b && b->getOwner() == nullptr)
                b->setOwner(c);
        }

        LUAU_ASSERT(target);
        LUAU_ASSERT(mt);

        target = follow(target);

        // Luwu Classes (rfcs/classes): setmetatable raises on an object, class or trait value, and
        // MagicSetMetatable::typeCheck reports it. Leave the target's binding alone, so later uses don't see a metatable
        // wrapped around an object. A target whose type isn't known yet here (a local initialized from a call) still
        // gets one.
        if (luwuNominalKind(target))
            return InferencePack{arena->addTypePack({target}), {refinementArena.variadic(returnRefinements)}};

        AstExpr* targetExpr = call->args.data[0];

        TypeId resultTy = nullptr;

        if (isTableUnion(target))
        {
            const UnionType* targetUnion = get<UnionType>(target);
            UnionBuilder ub{arena, builtinTypes};

            for (TypeId ty : targetUnion)
                ub.add(arena->addType(MetatableType{ty, mt}));

            resultTy = ub.build();
        }
        else
            resultTy = arena->addType(MetatableType{target, mt});

        if (AstExprLocal* targetLocal = targetExpr->as<AstExprLocal>())
        {
            scope->bindings[targetLocal->local].typeId = resultTy;

            DefId def = dfg->getDef(targetLocal);
            scope->lvalueTypes[def] = resultTy;            // TODO: typestates: track this as an assignment
            updateRValueRefinements(scope, def, resultTy); // TODO: typestates: track this as an assignment

            // HACK: If we have a targetLocal, it has already been added to the
            // inferredBindings table.  We want to replace it so that we don't
            // infer a weird union like tbl | { @metatable something, tbl }
            if (InferredBinding* ib = inferredBindings.find(targetLocal->local))
                ib->types.erase(target);

            recordInferredBinding(targetLocal->local, resultTy);
        }

        return InferencePack{arena->addTypePack({resultTy}), {refinementArena.variadic(returnRefinements)}};
    }

    if (shouldTypestateForFirstArgument(*call) && call->args.size > 0 && isLValue(call->args.data[0]))
    {
        AstExpr* targetExpr = call->args.data[0];
        auto resultTy = arena->addType(BlockedType{});

        if (auto def = dfg->getDefOptional(targetExpr))
        {
            scope->lvalueTypes[*def] = resultTy;
            updateRValueRefinements(scope, *def, resultTy);
        }
    }

    if (matchAssert(*call) && !argumentRefinements.empty())
        applyRefinements(scope, call->args.data[0]->location, argumentRefinements[0]);

    // TODO: How do expectedTypes play into this?  Do they?
    TypePackId rets = arena->addTypePack(BlockedTypePack{});
    TypePackId argPack = addTypePack(std::move(args), argTail);
    FunctionType ftv(TypeLevel{}, argPack, rets, std::nullopt, call->self);

    auto [explicitTypeIds, explicitTypePackIds] =
        call->typeArguments.size ? resolveTypeArguments(scope, call->typeArguments) : std::pair<std::vector<TypeId>, std::vector<TypePackId>>();

    /*
     * To make bidirectional type checking work, we need to solve these constraints in a particular order:
     *
     * 1. Solve the function type
     * 2. Propagate type information from the function type to the argument typeArguments
     * 3. Solve the argument typeArguments
     * 4. Solve the call
     */

    NotNull<Constraint> checkConstraint = addConstraint(
        scope,
        call->func->location,
        FunctionCheckConstraint{
            fnType,
            argPack,
            call,
            NotNull{&module->astTypes},
            NotNull{&module->astExpectedTypes},
            FFlag::LuwuGenericNominals ? expectedType : std::nullopt,
        }
    );

    addAllAsDependencies(funcBeginCheckpoint, funcEndCheckpoint, this, checkConstraint);

    FunctionCallConstraint callConstraintData{
        fnType,
        argPack,
        rets,
        call,
        std::move(discriminantTypes),
        std::move(explicitTypeIds),
        std::move(explicitTypePackIds),
        &module->astOverloadResolvedTypes,
        FFlag::LuwuGenericNominals ? expectedType : std::nullopt,
    };
    if (refinesWhenFalsy)
        callConstraintData.negativeDiscriminantTypes = std::move(negativeDiscriminantTypes);

    NotNull<Constraint> callConstraint = addConstraint(scope, call->func->location, std::move(callConstraintData));

    getMutable<BlockedTypePack>(rets)->owner = callConstraint.get();

    cgraph->addDependencyOf(checkConstraint, callConstraint);
    forEachConstraint(
        argBeginCheckpoint,
        argEndCheckpoint,
        this,
        [this, checkConstraint, callConstraint](const ConstraintPtr& constraint)
        {
            cgraph->addDependencyOf(checkConstraint, constraint.get());
            cgraph->addDependencyOf(constraint.get(), callConstraint);
        }
    );

    return InferencePack{rets, {refinementArena.variadic(returnRefinements)}};
}

Inference ConstraintGenerator::check(const ScopePtr& scope, AstExpr* expr, std::optional<TypeId> expectedType, bool forceSingleton, bool generalize)
{
    RecursionCounter counter{&recursionCount};

    if (recursionCount >= DFInt::LuauConstraintGeneratorRecursionLimit)
    {
        reportCodeTooComplex(expr->location);
        return Inference{builtinTypes->errorType};
    }

    // We may recurse a given expression more than once when checking compound
    // assignment, so we store and cache expressions here s.t. when we generate
    // constraints for something like:
    //
    //   a[b] += c
    //
    // We only solve _one_ set of constraints for `b`.
    if (inferredExprCache.contains(expr))
        return inferredExprCache[expr];

    Inference result;

    if (auto group = expr->as<AstExprGroup>())
        result = check(scope, group->expr, expectedType, forceSingleton, generalize);
    else if (auto stringExpr = expr->as<AstExprConstantString>())
        result = check(scope, stringExpr, expectedType, forceSingleton);
    else if (expr->is<AstExprConstantNumber>())
        result = Inference{builtinTypes->numberType};
    else if (auto integer = expr->as<AstExprConstantInteger>())
        result = Inference{integerLiteralType(integer)};
    else if (auto boolExpr = expr->as<AstExprConstantBool>())
        result = check(scope, boolExpr, expectedType, forceSingleton);
    else if (expr->is<AstExprConstantNil>())
        result = Inference{builtinTypes->nilType};
    else if (auto local = expr->as<AstExprLocal>())
        result = check(scope, local);
    else if (auto global = expr->as<AstExprGlobal>())
        result = check(scope, global);
    else if (expr->is<AstExprVarargs>())
        result = flattenPack(scope, expr->location, checkPack(scope, expr));
    else if (auto call = expr->as<AstExprCall>())
        result = flattenPack(scope, expr->location, checkPack(scope, call, expectedType));
    else if (auto a = expr->as<AstExprFunction>())
        result = check(scope, a, expectedType, generalize);
    else if (auto indexName = expr->as<AstExprIndexName>())
        result = check(scope, indexName);
    else if (auto indexExpr = expr->as<AstExprIndexExpr>())
        result = check(scope, indexExpr);
    else if (auto table = expr->as<AstExprTable>())
        result = check(scope, table, expectedType);
    else if (auto unary = expr->as<AstExprUnary>())
        result = check(scope, unary);
    else if (auto pop = expr->as<AstExprPop>())
        result = check(scope, pop);
    else if (auto binary = expr->as<AstExprBinary>())
        result = check(scope, binary, expectedType);
    else if (auto ifElse = expr->as<AstExprIfElse>())
        result = check(scope, ifElse, expectedType);
    else if (auto doExpr = expr->as<AstExprDo>())
        result = check(scope, doExpr, expectedType);
    else if (auto match = expr->as<AstExprMatch>())
        result = check(scope, match, expectedType);
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a pattern is checked as what it means in plain code
    else if (auto pattern = expr->as<AstExprMatchPattern>())
        result = check(scope, pattern->checked);
    else if (auto comprehension = expr->as<AstExprTableComprehension>())
        result = check(scope, comprehension, expectedType);
    else if (auto typeAssert = expr->as<AstExprTypeAssertion>())
        result = check(scope, typeAssert);
    else if (auto interpString = expr->as<AstExprInterpString>())
        result = check(scope, interpString);
    else if (auto explicitTypeInstantiation = expr->as<AstExprInstantiate>())
        result = check(scope, explicitTypeInstantiation);
    // Luwu Traits (rfcs/classes/traits.md): `Self` in a trait method is its `class.of(self)` call
    else if (auto selfClass = expr->as<AstExprSelfClass>())
        result = check(scope, selfClass->classOf, std::nullopt, forceSingleton);
    else if (auto tryExpr = expr->as<AstExprTry>())
        result = check(scope, tryExpr);
    else if (auto step = expr->as<AstExprOkStep>())
        result = check(scope, step);
    else if (auto test = expr->as<AstExprOkTest>())
        result = check(scope, test);
    else if (auto chain = expr->as<AstExprOkChain>())
        result = check(scope, chain);
    else if (auto coalesce = expr->as<AstExprOkCoalesce>())
        result = check(scope, coalesce, expectedType);
    else if (auto err = expr->as<AstExprError>())
    {
        // Open question: Should we traverse into this?
        for (AstExpr* subExpr : err->expressions)
            check(scope, subExpr);

        result = Inference{builtinTypes->errorType};
    }
    else
    {
        LUAU_ASSERT(0);
        result = Inference{freshType(scope)};
    }

    inferredExprCache[expr] = result;

    LUAU_ASSERT(result.ty);
    module->astTypes[expr] = result.ty;
    if (expectedType)
        module->astExpectedTypes[expr] = *expectedType;
    return result;
}

Inference ConstraintGenerator::check(const ScopePtr& scope, AstExprConstantString* string, std::optional<TypeId> expectedType, bool forceSingleton)
{

    if (forceSingleton)
        return Inference{arena->addType(SingletonType{StringSingleton{std::string{string->value.data, string->value.size}}})};

    // Consider a table like:
    //
    //  local DICTIONARY = { "aback", "abacus", "abandon", --[[ so on and so forth ]] }
    //
    // The intent is (probably) not for this to be an array-like table with a massive
    // union for the value, but instead a `{ string }`.
    if (largeTableDepth > 0)
        return Inference{builtinTypes->stringType};

    TypeId freeTy = freshType(scope, Polarity::Positive);
    FreeType* ft = getMutable<FreeType>(freeTy);
    LUAU_ASSERT(ft);
    ft->lowerBound = arena->addType(SingletonType{StringSingleton{std::string{string->value.data, string->value.size}}});
    ft->upperBound = builtinTypes->stringType;
    if (FFlag::LuauRemovePrimitiveTypeConstraintAndSubtypingUnifier)
    {
        ft->primitiveType = builtinTypes->stringType;
        if (expectedType)
            addConstraint(scope, string->location, SubtypeConstraint{freeTy, *expectedType});
    }
    else
    {
        addConstraint(scope, string->location, DEPRECATED_PrimitiveTypeConstraint{freeTy, expectedType, builtinTypes->stringType});
    }
    return Inference{freeTy};
}

Inference ConstraintGenerator::check(const ScopePtr& scope, AstExprConstantBool* boolExpr, std::optional<TypeId> expectedType, bool forceSingleton)
{
    const TypeId singletonType = boolExpr->value ? builtinTypes->trueType : builtinTypes->falseType;
    if (forceSingleton)
        return Inference{singletonType};

    // Consider a table like:
    //
    //  local FLAGS = {
    //      Foo = true,
    //      Bar = false,
    //      Baz = true,
    //      -- so on and so forth
    //  }
    //
    // The intent is (probably) not for this to be a table where each element
    // is potentially `true` or `false` as a singleton, but just `boolean`.
    if (largeTableDepth > 0)
        return Inference{builtinTypes->booleanType};

    TypeId freeTy = freshType(scope, Polarity::Positive);
    FreeType* ft = getMutable<FreeType>(freeTy);
    LUAU_ASSERT(ft);
    ft->lowerBound = singletonType;
    ft->upperBound = builtinTypes->booleanType;
    if (FFlag::LuauRemovePrimitiveTypeConstraintAndSubtypingUnifier)
    {
        ft->primitiveType = builtinTypes->booleanType;
        if (expectedType)
            addConstraint(scope, boolExpr->location, SubtypeConstraint{freeTy, *expectedType});
    }
    else
    {
        addConstraint(scope, boolExpr->location, DEPRECATED_PrimitiveTypeConstraint{freeTy, expectedType, builtinTypes->booleanType});
    }
    return Inference{freeTy};
}

Inference ConstraintGenerator::check(const ScopePtr& scope, AstExprLocal* local)
{
    if (FFlag::DebugLuauCFG)
        return Inference{resolveRHSType(scope, local->location, local), nullptr};
    else
    {
        const RefinementKey* key = dfg->getRefinementKey(local);
        LUAU_ASSERT(key);

        std::optional<TypeId> maybeTy;

        // if we have a refinement key, we can look up its type.
        if (key)
            maybeTy = lookup(scope, local->location, key->def);

        if (maybeTy)
        {
            TypeId ty = follow(*maybeTy);

            recordInferredBinding(local->local, ty);

            return Inference{ty, refinementArena.proposition(key, builtinTypes->truthyType)};
        }
        else
            ice->ice("CG: AstExprLocal came before its declaration?");
    }
}

Inference ConstraintGenerator::check(const ScopePtr& scope, AstExprGlobal* global)
{
    const RefinementKey* key = dfg->getRefinementKey(global);
    LUAU_ASSERT(key);

    DefId def = key->def;

    /* prepopulateGlobalScope() has already added all global functions to the environment by this point, so any
     * global that is not already in-scope is definitely an unknown symbol.
     */
    if (auto ty = lookup(scope, global->location, def, /*prototype=*/false))
    {
        return Inference{*ty, refinementArena.proposition(key, builtinTypes->truthyType)};
    }

    // A control-flow join produces a phi def that nothing has bound a type to, and `lookup` can't
    // resolve a phi def. Ordinary globals never need this: `prepopulateGlobalScope` walks every
    // `AstExprGlobal` in the module up front and maps its def, join phis included, to the global's
    // binding.
    // A Luwu class is also referenced as a global, but its binding is only created by the class
    // prepass in visitBlockWithoutChildScope, which runs *after* that walk. So a class referenced
    // after an `if` that also mentions it has no mapping and would get `errorType`. Globals carry no
    // typestate, so the class's binding is exactly what prepopulation would have returned.
    //
    // This applies only to classes; any other global that reaches here keeps `errorType`. For
    // example, a user-defined type function that calls itself inside a loop (`for _, x in f(t) do`)
    // reads its own name through a loop phi. Returning its binding there would give it its own
    // still-unsolved type, which blocks every call made with the result ("outstanding free or
    // blocked type in function call").
    if (FFlag::LuwuClasses && get<Phi>(def) && classGlobalNames.contains(global->name))
    {
        if (auto ty = scope->lookup(global->name))
            return Inference{*ty, refinementArena.proposition(key, builtinTypes->truthyType)};
    }

    return Inference{builtinTypes->errorType};
}

Inference ConstraintGenerator::checkIndexName(
    const ScopePtr& scope,
    const RefinementKey* key,
    AstExpr* indexee,
    const std::string& index,
    Location indexLocation
)
{
    TypeId obj = check(scope, indexee).ty;
    TypeId result = nullptr;

    // We optimize away the HasProp constraint in simple cases so that we can
    // reason about updates to unsealed tables more accurately.

    const TableType* tt = getTableType(obj);

    // This is a little bit iffy but I *believe* it is okay because, if the
    // local's domain is going to be extended at all, it will be someplace after
    // the current lexical position within the script.
    if (!tt)
    {
        if (TypeIds* localDomain = localTypes.find(obj); localDomain && 1 == localDomain->size())
            tt = getTableType(*localDomain->begin());
    }

    if (tt)
    {
        auto it = tt->props.find(index);
        if (it != tt->props.end() && it->second.readTy.has_value())
            result = *it->second.readTy;
    }

    if (auto cachedHasPropResult = propIndexPairsSeen.find({obj, index}))
        result = *cachedHasPropResult;

    if (!result)
    {
        result = arena->addType(BlockedType{});

        auto c = addConstraint(scope, indexee->location, HasPropConstraint{result, obj, index, ValueContext::RValue, inConditional(typeContext)});
        getMutable<BlockedType>(result)->setOwner(c);
        propIndexPairsSeen[{obj, index}] = result;
    }

    if (key)
    {
        if (auto ty = lookup(scope, indexLocation, key->def, false))
            return Inference{*ty, refinementArena.proposition(key, builtinTypes->truthyType)};

        updateRValueRefinements(scope, key->def, result);
    }

    if (key)
        return Inference{result, refinementArena.proposition(key, builtinTypes->truthyType)};
    else
        return Inference{result};
}

// Luwu Traits (rfcs/classes/traits.md): the object type of a qualified read's receiver when it's a class or an object of
// one, and not a trait or an object typed as one: the class a scoped function's `Self` is
static std::optional<TypeId> receiverClassObject(NotNull<BuiltinTypes> builtinTypes, TypeId receiver)
{
    std::optional<TypeId> object = objectTypeOfClassValue(builtinTypes, receiver);
    if (!object)
    {
        const ExternType* type = get<ExternType>(follow(receiver));
        bool isObject = type && type->relation && type->relation->get_if<Klass>();
        object = isObject ? std::optional<TypeId>{receiver} : std::nullopt;
    }

    const ExternType* objectType = object ? get<ExternType>(follow(*object)) : nullptr;
    if (!objectType || objectType->traitInfo)
        return std::nullopt;

    return object;
}

// Luwu Traits (rfcs/classes/traits.md): a trait's member of type `member` as a qualified read through `receiver` gets
// it: a function generic over `Self` has the receiver's class for it when that's known, as an implementing class's copy
// of the function does. `scoped` says the member is a scoped one.
TypeId ConstraintGenerator::qualifiedMemberFor(
    const ScopePtr& scope,
    AstExprIndexName* indexName,
    TypeId trait,
    TypeId member,
    TypeId receiver,
    bool scoped
)
{
    const ExternType::TraitInfo& info = *get<ExternType>(follow(trait))->traitInfo;
    const auto& functions = scoped ? info.scopedSelfFunctions : info.selfFunctions;
    auto self = functions.find(indexName->index.value);
    std::optional<TypeId> object = self != functions.end() ? receiverClassObject(builtinTypes, receiver) : std::nullopt;
    if (!object)
        return member;

    TraitInstantiation instantiation;
    instantiation.instantiated = trait;
    instantiation.params.push_back(self->second.generic);
    instantiation.args.push_back(*object);
    if (self->second.selfType)
    {
        instantiation.params.push_back(self->second.selfType);
        instantiation.args.push_back(*object);
    }

    return instantiateTraitMember(scope, indexName->location, trait, instantiation, member);
}

Inference ConstraintGenerator::check(const ScopePtr& scope, AstExprIndexName* indexName)
{
    // Luwu Traits (rfcs/classes/traits.md): `obj:Trait:name` and `Class:Trait.name` have the type of `Trait.name`. A call
    // passes `obj` as the first argument, which the method's `self` checks.
    if (indexName->qualifiedTrait)
    {
        TypeId receiver = check(scope, indexName->expr).ty;

        // `obj:[expr].name` and a path that names no imported trait (`obj:formats.Json:name()`) are typed through the trait
        // value's type once it's known
        AstExpr* traitExpr = indexName->traitExpr();
        TypeId trait = indexName->dynamicTrait ? nullptr : resolveTraitRef(scope, qualifierTraitRef(traitExpr));
        bool typedByValue = indexName->dynamicTrait || (!trait && traitExpr->is<AstExprIndexName>());
        if (typedByValue)
        {
            TypeId traitValue = check(scope, traitExpr).ty;
            TypeId name = arena->addType(SingletonType{StringSingleton{indexName->index.value}});
            TypeId member = createTypeFunctionInstance(builtinTypes->typeFunctions->qualifiedFunc, {traitValue, name}, {}, scope, indexName->location);
            return Inference{member};
        }

        const ExternType* traitType = trait ? get<ExternType>(trait) : nullptr;
        if (traitType && traitType->traitInfo)
        {
            auto scoped = traitType->traitInfo->scopedMembers.find(indexName->index.value);
            if (scoped != traitType->traitInfo->scopedMembers.end())
            {
                check(scope, traitExpr);
                return Inference{qualifiedMemberFor(scope, indexName, trait, scoped->second, receiver, /* scoped= */ true)};
            }
        }

        Inference read = checkIndexName(scope, nullptr, traitExpr, indexName->index.value, indexName->indexLocation);
        if (traitType && traitType->traitInfo)
            return Inference{qualifiedMemberFor(scope, indexName, trait, read.ty, receiver, /* scoped= */ false)};
        return read;
    }

    const RefinementKey* key = dfg->getRefinementKey(indexName);
    return checkIndexName(scope, key, indexName->expr, indexName->index.value, indexName->indexLocation);
}

Inference ConstraintGenerator::check(const ScopePtr& scope, AstExprIndexExpr* indexExpr)
{
    if (auto constantString = indexExpr->index->as<AstExprConstantString>())
    {
        module->astTypes[indexExpr->index] = builtinTypes->stringType;
        const RefinementKey* key = dfg->getRefinementKey(indexExpr);
        return checkIndexName(scope, key, indexExpr->expr, constantString->value.data, indexExpr->location);
    }

    TypeId obj = check(scope, indexExpr->expr).ty;
    TypeId indexType = check(scope, indexExpr->index).ty;

    TypeId result = arena->addType(BlockedType{});

    const RefinementKey* key = dfg->getRefinementKey(indexExpr);
    if (key)
    {
        if (auto ty = lookup(scope, indexExpr->location, key->def))
            return Inference{*ty, refinementArena.proposition(key, builtinTypes->truthyType)};
        updateRValueRefinements(scope, key->def, result);
    }

    if (key && indexExpr->positional && !positionReadTypes.contains(key->def))
        positionReadTypes[key->def] = result;

    std::optional<size_t> position;
    if (indexExpr->positional)
    {
        // Luwu Destructuring (rfcs/destructuring.md): the parser writes the position as a constant
        const AstExprConstantNumber* number = indexExpr->index->as<AstExprConstantNumber>();
        LUAU_ASSERT(number && number->value >= 1);
        if (number)
            position = size_t(number->value) - 1;
    }

    auto c = addConstraint(scope, indexExpr->expr->location, HasIndexerConstraint{result, obj, indexType, position});
    getMutable<BlockedType>(result)->setOwner(c);

    if (key)
        return Inference{result, refinementArena.proposition(key, builtinTypes->truthyType)};
    else
        return Inference{result};
}

Inference ConstraintGenerator::check(const ScopePtr& scope, AstExprFunction* func, std::optional<TypeId> expectedType, bool generalize)
{
    InConditionalContext inContext(&typeContext, TypeContext::Default);

    Checkpoint startCheckpoint = checkpoint(this);
    FunctionSignature sig = checkFunctionSignature(scope, nullptr, func, expectedType);

    interiorFreeTypes.emplace_back();
    checkFunctionBody(sig.bodyScope, func);
    Checkpoint endCheckpoint = checkpoint(this);

    TypeId generalizedTy = arena->addType(BlockedType{});
    NotNull<Constraint> gc = addConstraint(
        sig.signatureScope,
        func->location,
        GeneralizationConstraint{
            generalizedTy,
            sig.signature,
            std::vector<TypeId>{},
        }
    );

    propagateDeprecatedAttributeToConstraint(gc->c, func);

    sig.signatureScope->interiorFreeTypes = std::move(interiorFreeTypes.back().types);
    sig.signatureScope->interiorFreeTypePacks = std::move(interiorFreeTypes.back().typePacks);
    interiorFreeTypes.pop_back();

    getMutable<BlockedType>(generalizedTy)->setOwner(gc);

    addAllAsDependencies(startCheckpoint, endCheckpoint, this, gc);
    if (generalize && hasFreeType(sig.signature))
    {
        return Inference{generalizedTy};
    }
    else
    {
        return Inference{sig.signature};
    }
}

// Luwu Push and Pop Operators (rfcs/push-pop-operators.md): see popTypeFunction
Inference ConstraintGenerator::check(const ScopePtr& scope, AstExprPop* pop)
{
    InConditionalContext inContext(&typeContext, TypeContext::Default);

    TypeId containerType = check(scope, pop->expr).ty;
    TypeId resultType = createTypeFunctionInstance(builtinTypes->typeFunctions->popFunc, {containerType}, {}, scope, pop->location);

    return Inference{resultType};
}

Inference ConstraintGenerator::check(const ScopePtr& scope, AstExprUnary* unary)
{
    std::optional<InConditionalContext> inContext;
    if (unary->op != AstExprUnary::Op::Not)
        inContext.emplace(&typeContext, TypeContext::Default);

    auto [operandType, refinement] = check(scope, unary->expr);

    switch (unary->op)
    {
    case AstExprUnary::Op::Not:
    {
        TypeId resultType = createTypeFunctionInstance(builtinTypes->typeFunctions->notFunc, {operandType}, {}, scope, unary->location);
        return Inference{resultType, refinementArena.negation(refinement)};
    }
    case AstExprUnary::Op::Len:
    {
        TypeId resultType = createTypeFunctionInstance(builtinTypes->typeFunctions->lenFunc, {operandType}, {}, scope, unary->location);
        return Inference{resultType, std::move(refinement)};
    }
    case AstExprUnary::Op::Minus:
    {
        TypeId resultType = createTypeFunctionInstance(builtinTypes->typeFunctions->unmFunc, {operandType}, {}, scope, unary->location);
        return Inference{resultType, std::move(refinement)};
    }
    default: // msvc can't prove that this is exhaustive.
        LUAU_UNREACHABLE();
    }
}

Inference ConstraintGenerator::check(const ScopePtr& scope, AstExprBinary* binary, std::optional<TypeId> expectedType)
{
    Inference result = checkAstExprBinary(scope, binary->location, binary->op, binary->left, binary->right, expectedType);
    if (RefinementId size = bundleSizeRefinement(scope, binary))
        result.refinement = result.refinement ? refinementArena.conjunction(result.refinement, size) : size;
    return result;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a bundle pattern's size test (`#value == 2`) narrows
// `value` to the bundles of that size, so `.(x, y) | .(x, y, z)` reads `z` only from the bundles that have it. Its
// discriminant is the bundle class of that size with every position `unknown`, which every bundle of the size is. Bundles
// past the fixed sizes, and `..` patterns, keep what `typeof(value) == "bundle"` narrowed them to.
RefinementId ConstraintGenerator::bundleSizeRefinement(const ScopePtr& scope, AstExprBinary* binary)
{
    static const char* const kBundles[] = {"Bundle0", "Bundle1", "Bundle2", "Bundle3", "Bundle4", "Bundle5", "Bundle6"};
    static constexpr size_t kBundleCount = sizeof(kBundles) / sizeof(kBundles[0]);

    if (!binary->fromBundlePattern || binary->op != AstExprBinary::CompareEq)
        return nullptr;

    AstExprUnary* size = binary->left->as<AstExprUnary>();
    AstExprConstantNumber* count = binary->right->as<AstExprConstantNumber>();
    if (!size || size->op != AstExprUnary::Op::Len || !count || count->value < 0 || count->value >= double(kBundleCount))
        return nullptr;

    const RefinementKey* key = dfg->getRefinementKey(size->expr);
    std::optional<TypeFun> sized = key ? globalScope->lookupImportedType("bundle", kBundles[size_t(count->value)]) : std::nullopt;
    if (!sized)
        return nullptr;

    TypeId sizedTemplate = follow(sized->type);
    std::vector<TypeId> positions(size_t(count->value), builtinTypes->unknownType);
    if (positions.empty())
        return refinementArena.proposition(key, sizedTemplate);

    std::vector<TypeId> copiedReferences;
    TypeId anyOfSize = instantiateGenericNominal(arena, sizedTemplate, std::move(positions), {}, copiedReferences);
    for (TypeId reference : copiedReferences)
        addConstraint(scope, binary->location, TypeAliasExpansionConstraint{reference});
    return refinementArena.proposition(key, anyOfSize);
}

Inference ConstraintGenerator::checkAstExprBinary(
    const ScopePtr& scope,
    const Location& location,
    AstExprBinary::Op op,
    AstExpr* left,
    AstExpr* right,
    std::optional<TypeId> expectedType
)
{
    auto [leftType, rightType, refinement] = checkBinary(scope, op, left, right, expectedType);

    switch (op)
    {
    case AstExprBinary::Op::Add:
    {
        TypeId resultType = createTypeFunctionInstance(builtinTypes->typeFunctions->addFunc, {leftType, rightType}, {}, scope, location);
        return Inference{resultType, std::move(refinement)};
    }
    case AstExprBinary::Op::Sub:
    {
        TypeId resultType = createTypeFunctionInstance(builtinTypes->typeFunctions->subFunc, {leftType, rightType}, {}, scope, location);
        return Inference{resultType, std::move(refinement)};
    }
    case AstExprBinary::Op::Mul:
    {
        TypeId resultType = createTypeFunctionInstance(builtinTypes->typeFunctions->mulFunc, {leftType, rightType}, {}, scope, location);
        return Inference{resultType, std::move(refinement)};
    }
    case AstExprBinary::Op::Div:
    {
        TypeId resultType = createTypeFunctionInstance(builtinTypes->typeFunctions->divFunc, {leftType, rightType}, {}, scope, location);
        return Inference{resultType, std::move(refinement)};
    }
    case AstExprBinary::Op::FloorDiv:
    {
        TypeId resultType = createTypeFunctionInstance(builtinTypes->typeFunctions->idivFunc, {leftType, rightType}, {}, scope, location);
        return Inference{resultType, std::move(refinement)};
    }
    case AstExprBinary::Op::Pow:
    {
        TypeId resultType = createTypeFunctionInstance(builtinTypes->typeFunctions->powFunc, {leftType, rightType}, {}, scope, location);
        return Inference{resultType, std::move(refinement)};
    }
    case AstExprBinary::Op::Mod:
    {
        TypeId resultType = createTypeFunctionInstance(builtinTypes->typeFunctions->modFunc, {leftType, rightType}, {}, scope, location);
        return Inference{resultType, std::move(refinement)};
    }
    case AstExprBinary::Op::Concat:
    {
        TypeId resultType = createTypeFunctionInstance(builtinTypes->typeFunctions->concatFunc, {leftType, rightType}, {}, scope, location);
        return Inference{resultType, std::move(refinement)};
    }
    case AstExprBinary::Op::And:
    {
        TypeId resultType = createTypeFunctionInstance(builtinTypes->typeFunctions->andFunc, {leftType, rightType}, {}, scope, location);
        return Inference{resultType, std::move(refinement)};
    }
    case AstExprBinary::Op::Or:
    {
        TypeId resultType = createTypeFunctionInstance(builtinTypes->typeFunctions->orFunc, {leftType, rightType}, {}, scope, location);
        return Inference{resultType, std::move(refinement)};
    }
    case AstExprBinary::Op::CompareLt:
    {
        addConstraint(scope, location, EqualityConstraint{leftType, rightType});
        return Inference{builtinTypes->booleanType, std::move(refinement)};
    }
    case AstExprBinary::Op::CompareGe:
    {
        addConstraint(scope, location, EqualityConstraint{leftType, rightType});
        return Inference{builtinTypes->booleanType, std::move(refinement)};
    }
    case AstExprBinary::Op::CompareLe:
    {
        addConstraint(scope, location, EqualityConstraint{leftType, rightType});
        return Inference{builtinTypes->booleanType, std::move(refinement)};
    }
    case AstExprBinary::Op::CompareGt:
    {
        addConstraint(scope, location, EqualityConstraint{leftType, rightType});
        return Inference{builtinTypes->booleanType, std::move(refinement)};
    }
    case AstExprBinary::Op::CompareEq:
    case AstExprBinary::Op::CompareNe:
        return Inference{builtinTypes->booleanType, std::move(refinement)};
    case AstExprBinary::Op::Op__Count:
        ice->ice("Op__Count should never be generated in an AST.");
    default: // msvc can't prove that this is exhaustive.
        LUAU_UNREACHABLE();
    }
}

Inference ConstraintGenerator::check(const ScopePtr& scope, AstExprIfElse* ifElse, std::optional<TypeId> expectedType)
{
    InConditionalContext inContext(&typeContext, TypeContext::Default);

    ScopePtr thenScope;
    RefinementId refinement = nullptr;

    if (ifElse->clauses.size != 0)
    {
        ScopePtr chainScope = ifClausesScope(ifElse->clauses, ifElse->trueExpr, scope);
        refinement = checkIfClauses(chainScope, ifElse->clauses);
        thenScope = childScope(ifElse->trueExpr, chainScope);
    }
    else
    {
        refinement = [&]()
        {
            InConditionalContext flipper{&typeContext};
            ScopePtr condScope = childScope(ifElse->condition, scope);
            return check(condScope, ifElse->condition).refinement;
        }();

        thenScope = childScope(ifElse->trueExpr, scope);
        applyRefinements(thenScope, ifElse->trueExpr->location, refinement);
    }

    TypeId thenType = check(thenScope, ifElse->trueExpr, expectedType).ty;

    ScopePtr elseScope = childScope(ifElse->falseExpr, scope);
    applyRefinements(elseScope, ifElse->falseExpr->location, refinementArena.negation(refinement));
    TypeId elseType = check(elseScope, ifElse->falseExpr, expectedType).ty;

    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): a `do` in a branch can assign, and the code after the expression reads
    // the join of both branches (see DataFlowGraphBuilder::visitExpr(AstExprIfElse*))
    scope->inheritAssignments(thenScope);
    scope->inheritAssignments(elseScope);

    return Inference{makeUnion(scope, ifElse->location, thenType, elseType)};
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the union of the arms' values, each checked where its
// condition holds and every condition before it failed
Inference ConstraintGenerator::check(const ScopePtr& scope, AstExprMatch* match, std::optional<TypeId> expectedType)
{
    InConditionalContext inContext(&typeContext, TypeContext::Default);

    ScopePtr matchScope = childScope(match, scope);
    checkMatchSubject(matchScope, match->subject);

    // Luwu ok operators: the arms of `x ? case ...` see only the part of x that isn't ok, and the rest is the match's value
    std::optional<TypeId> okTy;
    if (match->okPosition)
        okTy = narrowOkMatchSubject(matchScope, match);

    Inference result = checkMatchArms(matchScope, match, 0, expectedType);

    scope->inheritAssignments(matchScope);
    if (okTy)
        return Inference{makeUnion(scope, match->location, *okTy, result.ty)};
    return result;
}

// Luwu ok operators: narrows the subject of `x ? case ...` to the part of x that isn't ok, and gives the part that is
TypeId ConstraintGenerator::narrowOkMatchSubject(const ScopePtr& scope, AstExprMatch* match)
{
    // The parser gives these matches a hidden local for their subject (parseMatchSubject)
    AstLocal* subject = match->subject.local;
    if (!subject)
        return builtinTypes->errorType;

    DefId def = dfg->getDef(subject);
    std::optional<TypeId> subjectTy = scope->lookup(def);
    if (!subjectTy)
        return builtinTypes->errorType;

    updateRValueRefinements(scope, def, refineOk(scope, match->location, *subjectTy, /* ok= */ false));
    return refineOk(scope, match->location, *subjectTy, /* ok= */ true);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the union of `match->arms[index]`'s value and the values of
// the arms after it
Inference ConstraintGenerator::checkMatchArms(const ScopePtr& scope, AstExprMatch* match, size_t index, std::optional<TypeId> expectedType)
{
    if (index == match->arms.size)
        return Inference{builtinTypes->neverType};

    const AstMatchArm& arm = match->arms.data[index];
    if (!arm.condition)
        return check(scope, arm.value, expectedType);

    BranchScopes then = checkMatchArmCondition(scope, arm, arm.value);
    TypeId thenType = check(then.body, arm.value, expectedType).ty;
    scope->inheritAssignments(then.body);

    if (index + 1 == match->arms.size)
        return Inference{thenType};

    ScopePtr rest = matchRestScope(scope, match->arms, index, match->location, then.refinement);
    TypeId restType = checkMatchArms(rest, match, index + 1, expectedType).ty;
    scope->inheritAssignments(rest);

    return Inference{makeUnion(scope, match->location, thenType, restType)};
}

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): a `do` expression's type is the union of what its `give`s give. One
// that never gives (every path returns, breaks or continues) is `never`, so `x or do return nil` is `x` made truthy.
Inference ConstraintGenerator::check(const ScopePtr& scope, AstExprDo* doExpr, std::optional<TypeId> expectedType)
{
    InConditionalContext inContext(&typeContext, TypeContext::Default);

    ScopePtr bodyScope = childScope(doExpr->body, scope);

    // `x or give v` gives from the enclosing `do` expression, and has no value of its own
    if (doExpr->shorthand)
    {
        visitBlockWithoutChildScope(bodyScope, doExpr->body);
        return Inference{builtinTypes->neverType};
    }

    giveContexts.push_back({scope.get(), expectedType, {}});
    visitBlockWithoutChildScope(bodyScope, doExpr->body);

    std::vector<TypeId> gives = std::move(giveContexts.back().gives);
    giveContexts.pop_back();

    TypeId result = builtinTypes->neverType;
    for (TypeId give : gives)
        result = makeUnion(scope, doExpr->location, result, give);

    return Inference{result};
}

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): `give` leaves its block like `return` does, so the statements after it
// in the block don't see what it skipped. Code after the whole `do` expression does run after a `give`, though: the
// assignments made on its way there are copied to the scope the expression is checked in, where the data flow graph
// joins them (DataFlowGraphBuilder::visit(AstStatGive*)).
ControlFlow ConstraintGenerator::visit(const ScopePtr& scope, AstStatGive* give)
{
    if (giveContexts.empty())
    {
        // The parser only accepts `give` inside a `do` expression
        check(scope, give->value);
        return ControlFlow::None;
    }

    // Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): `give [k] = v` gives no value; its item adds to the table
    if (give->item)
    {
        visit(scope, give->item);
    }
    else
    {
        // Checking the value can push and pop nested contexts, so nothing holds a reference into giveContexts across it
        std::optional<TypeId> expectedType = giveContexts.back().expectedType;
        TypeId ty = check(scope, give->value, expectedType).ty;
        giveContexts.back().gives.push_back(ty);
    }

    Scope* outer = giveContexts.back().outer;
    for (Scope* path = scope.get(); path && path != outer; path = path->parent.get())
    {
        for (const auto& [def, assigned] : path->lvalueTypes)
            outer->lvalueTypes[def] = assigned;
    }

    return ControlFlow::Returns;
}

// Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): the table's indexer. An annotation decides it when there is
// one (`local xs: {string} = { for ... }`), so the item is checked against it the way a table literal's items are;
// otherwise it is inferred from the item. Either way a nil value adds nothing, so the value type excludes nil:
// `{ for ... do maybe(x) }` is `{X}`.
Inference ConstraintGenerator::check(const ScopePtr& scope, AstExprTableComprehension* comprehension, std::optional<TypeId> expectedType)
{
    InConditionalContext inContext(&typeContext, TypeContext::Default);

    AstStatComprehensionItem* item = comprehension->item;
    bool isMap = item->isMap();

    // The expected indexer, from an expected table type or a table member of an expected union (`{T}?`)
    std::optional<TableIndexer> expectedIndexer;
    if (expectedType)
    {
        auto tableIndexer = [](TypeId ty) -> std::optional<TableIndexer>
        {
            if (const TableType* ttv = get<TableType>(follow(ty)); ttv && ttv->indexer)
                return ttv->indexer;
            return std::nullopt;
        };

        expectedIndexer = tableIndexer(*expectedType);

        if (const UnionType* ut = get<UnionType>(follow(*expectedType)); ut && !expectedIndexer)
        {
            for (TypeId option : ut)
            {
                expectedIndexer = tableIndexer(option);
                if (expectedIndexer)
                    break;
            }
        }
    }

    ComprehensionContext context;
    if (expectedIndexer)
    {
        context.expectedKey = expectedIndexer->indexType;
        context.expectedValue = expectedIndexer->indexResultType;
    }

    comprehensionContexts.push_back(context);

    // `it` has the table's type while the loop runs; the indexer is filled in once the items are checked
    TypeId ty = arena->addType(TableType{TableState::Sealed, TypeLevel{}, scope.get()});
    ScopePtr loopScope = childScope(comprehension, scope);
    if (AstLocal* it = comprehension->it)
    {
        loopScope->bindings[it] = Binding{ty, it->location};
        DefId def = dfg->getDef(it);
        loopScope->lvalueTypes[def] = ty;
        updateRValueRefinements(loopScope, def, ty);
    }

    visit(loopScope, comprehension->loop);

    ComprehensionContext checked = comprehensionContexts.back();
    comprehensionContexts.pop_back();

    TypeId keyType = builtinTypes->numberType;
    TypeId valueType = builtinTypes->neverType;

    if (expectedIndexer)
    {
        keyType = expectedIndexer->indexType;
        valueType = expectedIndexer->indexResultType;
    }
    else
    {
        auto withoutNil = [&](TypeId ty, const Location& location)
        {
            TypeId refined = createTypeFunctionInstance(builtinTypes->typeFunctions->refineFunc, {ty, builtinTypes->notNilType}, {}, scope, location);
            addConstraint(scope, location, ReduceConstraint{refined});
            return refined;
        };

        if (isMap && checked.keyType)
            keyType = withoutNil(*checked.keyType, item->key ? item->key->location : item->location);

        if (checked.valueType)
            valueType = withoutNil(*checked.valueType, item->value->location);

        // `[k] ..= v` stores the first value as is and strings after that
        bool concatenates = item->accumulate == AstExprBinary::Concat;
        for (AstStatComprehensionItem* given : item->givenItems)
            concatenates = concatenates || given->accumulate == AstExprBinary::Concat;

        if (concatenates)
            valueType = makeUnion(scope, item->value->location, valueType, builtinTypes->stringType);
    }

    TableType* ttv = getMutable<TableType>(ty);
    LUAU_ASSERT(ttv);

    ttv->definitionModuleName = module->name;
    ttv->definitionLocation = comprehension->location;
    ttv->indexer = TableIndexer{keyType, valueType};

    return Inference{ty};
}

// Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): checks the item against the expected element types, and
// records its types for the table's indexer
ControlFlow ConstraintGenerator::visit(const ScopePtr& scope, AstStatComprehensionItem* item)
{
    if (comprehensionContexts.empty())
    {
        // The parser only makes items inside a comprehension
        if (item->key)
            check(scope, item->key);
        check(scope, item->value);
        return ControlFlow::None;
    }

    // A `do` item whose `give`s write keys: each `give [k] = v` adds its item's types (visit(AstStatGive*))
    if (item->givenItems.size != 0)
    {
        check(scope, item->value);
        return ControlFlow::None;
    }

    // Checking can push and pop nested contexts, so nothing holds a reference into comprehensionContexts across it
    std::optional<TypeId> expectedKey = comprehensionContexts.back().expectedKey;
    std::optional<TypeId> expectedValue = comprehensionContexts.back().expectedValue;

    std::optional<TypeId> keyType;
    if (item->key)
        keyType = check(scope, item->key, expectedKey).ty;

    TypeId valueType = check(scope, item->value, expectedValue).ty;

    // Several `give [k] = v`s in one `do` item each add an item
    ComprehensionContext& context = comprehensionContexts.back();
    if (keyType && context.keyType)
        keyType = makeUnion(scope, item->location, *context.keyType, *keyType);
    if (context.valueType)
        valueType = makeUnion(scope, item->location, *context.valueType, valueType);

    context.keyType = keyType;
    context.valueType = valueType;

    return ControlFlow::None;
}

Inference ConstraintGenerator::check(const ScopePtr& scope, AstExprTypeAssertion* typeAssert)
{
    check(scope, typeAssert->expr, std::nullopt);

    // Luwu literal types: a cast to a literal type is a `B` that passes as a literal (Module::literalAssertions)
    std::optional<ResolvedLiteral> literal;
    if (AstTypeReference* literalRef = findLiteralReference(*scope, typeAssert->annotation))
    {
        polarity = Polarity::Positive;
        literal = resolveLiteralAnnotation(scope, typeAssert->annotation, literalRef, /* inTypeArguments */ false, false);
    }
    else
    {
        TypeId asserted = resolveType(scope, typeAssert->annotation, /* inTypeArguments */ false);
        literal = literalOfType(asserted);
        if (!literal)
            return Inference{asserted};
    }

    module->astResolvedTypes[typeAssert->annotation] = literal->base;
    module->literalAssertions.insert(typeAssert);
    return Inference{literal->base};
}

Inference ConstraintGenerator::check(const ScopePtr& scope, AstExprInterpString* interpString)
{
    InConditionalContext inContext(&typeContext, TypeContext::Default);

    for (AstExpr* expr : interpString->expressions)
        check(scope, expr);

    return Inference{builtinTypes->stringType};
}

// Luwu try expressions: `try expr` is `Result<T, E>`, with T expr's type. It's expanded like that annotation, but looked
// up in the global scope, so a module's own `Result` type can't change it. E is weakunknown, joined with the callee's
// error hints when expr is a call.
Inference ConstraintGenerator::check(const ScopePtr& scope, AstExprTry* tryExpr)
{
    TypeId valueTy = check(scope, tryExpr->expr).ty;

    TypeId errorTy = builtinTypes->weakUnknownType;
    if (AstExprCall* call = tryExpr->expr->as<AstExprCall>())
    {
        if (TypeId* callee = module->astOriginalCallTypes.find(call->func))
            errorTy = createTypeFunctionInstance(builtinTypes->typeFunctions->raisesFunc, {*callee}, {}, scope, tryExpr->location);
    }

    const AstName result{"Result"};
    if (!globalScope->lookupType(result.value))
    {
        const char* message = "'try' gives a Result, which needs the LuwuNonePrimitive, LuwuDeclareStatements and "
                              "LuwuGenericNominals flags";
        reportError(tryExpr->tryLocation, GenericError{message});
        return Inference{builtinTypes->errorType};
    }

    TypeId resultTy = arena->addType(PendingExpansionType{std::nullopt, result, {valueTy, errorTy}, {}});
    addConstraint(globalScope, tryExpr->location, TypeAliasExpansionConstraint{/* target */ resultTy});
    return Inference{resultTy};
}

TypeId ConstraintGenerator::refineOk(const ScopePtr& scope, const Location& location, TypeId ty, bool ok)
{
    const BuiltinTypeFunctions& functions = *builtinTypes->typeFunctions;
    if (ok)
    {
        TypeId notNone = arena->addType(NegationType{builtinTypes->noneType});
        TypeId something = createTypeFunctionInstance(functions.refineFunc, {ty, builtinTypes->notNilType, notNone}, {}, scope, location);
        return createTypeFunctionInstance(functions.okpartFunc, {something}, {}, scope, location);
    }

    TypeId nothing = arena->addType(UnionType{{builtinTypes->nilType, builtinTypes->noneType}});
    TypeId empty = createTypeFunctionInstance(functions.refineFunc, {ty, nothing}, {}, scope, location);
    TypeId notOk = createTypeFunctionInstance(functions.notokpartFunc, {ty}, {}, scope, location);
    return makeUnion({empty, notOk});
}

// Luwu ok operators: `x?` is x's ok part, and the chain around it can give the rest
Inference ConstraintGenerator::check(const ScopePtr& scope, AstExprOkStep* step)
{
    TypeId ty = check(scope, step->expr).ty;

    if (!okChainFallbacks.empty())
        okChainFallbacks.back().push_back(refineOk(scope, step->location, ty, /* ok= */ false));

    return Inference{refineOk(scope, step->location, ty, /* ok= */ true)};
}

// Luwu ok operators: `x?` is a boolean. When it's true, x is its ok part, and otherwise the part that isn't ok.
Inference ConstraintGenerator::check(const ScopePtr& scope, AstExprOkTest* test)
{
    TypeId ty = check(scope, test->expr).ty;

    TypeId okTy = refineOk(scope, test->location, ty, /* ok= */ true);
    TypeId notOkTy = refineOk(scope, test->location, ty, /* ok= */ false);
    RefinementId refinement = refinementArena.proposition(dfg->getRefinementKey(test->expr), okTy, notOkTy);
    return Inference{builtinTypes->booleanType, refinement};
}

// Luwu ok operators: a chain is the type of its last step, or what any failed step gives
Inference ConstraintGenerator::check(const ScopePtr& scope, AstExprOkChain* chain)
{
    struct PopFallbacks
    {
        std::vector<std::vector<TypeId>>& stack;
        ~PopFallbacks()
        {
            stack.pop_back();
        }
    };

    okChainFallbacks.emplace_back();
    PopFallbacks pop{okChainFallbacks};

    TypeId ty = check(scope, chain->expr).ty;

    std::vector<TypeId> options = std::move(okChainFallbacks.back());
    options.insert(options.begin(), ty);
    return Inference{makeUnion(std::move(options))};
}

// Luwu ok operators: `a ? b` is a's ok part, or b
Inference ConstraintGenerator::check(const ScopePtr& scope, AstExprOkCoalesce* coalesce, std::optional<TypeId> expectedType)
{
    TypeId leftTy = check(scope, coalesce->left).ty;
    TypeId rightTy = check(scope, coalesce->right, expectedType).ty;

    TypeId okTy = refineOk(scope, coalesce->location, leftTy, /* ok= */ true);
    if (asLeave(coalesce->right))
        okLeaveTypes[coalesce] = okTy;

    return Inference{makeUnion({okTy, rightTy})};
}

Inference ConstraintGenerator::check(const ScopePtr& scope, AstExprInstantiate* explicitTypeInstantiation)
{
    TypeId functionType = check(scope, explicitTypeInstantiation->expr, std::nullopt).ty;

    auto [explicitTypeIds, explicitTypePackIds] = resolveTypeArguments(scope, explicitTypeInstantiation->typeArguments);

    TypeId placeholderType = arena->addType(BlockedType{});

    NotNull<Constraint> constraint = addConstraint(
        scope,
        explicitTypeInstantiation->location,
        TypeInstantiationConstraint{functionType, placeholderType, std::move(explicitTypeIds), std::move(explicitTypePackIds)}
    );

    getMutable<BlockedType>(placeholderType)->setOwner(constraint);

    return Inference{placeholderType};
}

std::pair<std::vector<TypeId>, std::vector<TypePackId>> ConstraintGenerator::resolveTypeArguments(
    const ScopePtr& scope,
    const AstArray<AstTypeOrPack>& typeArguments
)
{
    std::vector<TypeId> resolvedTypeArguments;
    std::vector<TypePackId> resolvedTypePackArguments;

    for (const AstTypeOrPack& typeOrPack : typeArguments)
    {
        if (typeOrPack.type)
        {
            resolvedTypeArguments.push_back(resolveType(
                scope,
                typeOrPack.type,
                /* inTypeArguments = */ false
            ));
        }
        else
        {
            LUAU_ASSERT(typeOrPack.typePack);
            resolvedTypePackArguments.push_back(resolveTypePack(
                scope,
                typeOrPack.typePack,
                /* inTypeArguments = */ false
            ));
        }
    }

    return {std::move(resolvedTypeArguments), std::move(resolvedTypePackArguments)};
}

// The global type `typeof` can name `name`, if any. We're only interested in a type that `typeof` can actually name.
// For userdata that's a datatype root (a direct child of the `userdata` root, e.g. `Instance`); `typeof` returns those
// by name. For classes `typeof` returns "object"/"class" uniformly, so the only nameable discriminants there are the
// `object`/`class` roots themselves -- never an individual class (whose typeof is "object").
static std::optional<TypeId> typeofNameableGlobalType(const Scope* globalScope, NotNull<BuiltinTypes> builtinTypes, const std::string& name)
{
    std::optional<TypeFun> typeFun = globalScope->lookupType(name);
    if (!typeFun)
        return std::nullopt;

    bool nominal = FFlag::LuwuGenericNominals ? get<ExternType>(follow(typeFun->type)) != nullptr
                                              : (typeFun->typeParams.empty() && typeFun->typePackParams.empty());
    if (!nominal)
        return std::nullopt;

    TypeId ty = follow(typeFun->type);
    const ExternType* etv = get<ExternType>(ty);
    bool nameable = etv && (etv->parent == builtinTypes->externType || ty == builtinTypes->objectType || ty == builtinTypes->classType ||
                            hasTag(ty, kTypeofRootTag));
    if (!nameable)
        return std::nullopt;

    return ty;
}

std::tuple<TypeId, TypeId, RefinementId> ConstraintGenerator::checkBinary(
    const ScopePtr& scope,
    AstExprBinary::Op op,
    AstExpr* left,
    AstExpr* right,
    std::optional<TypeId> expectedType
)
{
    std::optional<InConditionalContext> inContext;
    if (op != AstExprBinary::And && op != AstExprBinary::Or && op != AstExprBinary::CompareEq && op != AstExprBinary::CompareNe)
        inContext.emplace(&typeContext, TypeContext::Default);

    if (op == AstExprBinary::And)
    {
        std::optional<TypeId> relaxedExpectedLhs;

        if (expectedType)
            relaxedExpectedLhs = arena->addType(UnionType{{builtinTypes->falsyType, *expectedType}});

        auto [leftType, leftRefinement] = check(scope, left, relaxedExpectedLhs);

        ScopePtr rightScope = childScope(right, scope);
        applyRefinements(rightScope, right->location, leftRefinement);
        auto [rightType, rightRefinement] = check(rightScope, right, expectedType);

        // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): `x and break` only completes when `x` is falsy
        if (asLeave(right))
            orLeaveRefinements[right] = refinementArena.negation(leftRefinement);

        return {leftType, rightType, refinementArena.conjunction(leftRefinement, rightRefinement)};
    }
    else if (op == AstExprBinary::Or)
    {
        std::optional<TypeId> relaxedExpectedLhs;

        if (expectedType)
            relaxedExpectedLhs = arena->addType(UnionType{{builtinTypes->falsyType, *expectedType}});

        auto [leftType, leftRefinement] = check(scope, left, relaxedExpectedLhs);

        ScopePtr rightScope = childScope(right, scope);
        applyRefinements(rightScope, right->location, refinementArena.negation(leftRefinement));
        auto [rightType, rightRefinement] = check(rightScope, right, expectedType);

        // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): `x or return` only has a value when `x` is truthy
        if (asLeave(right))
        {
            orLeaveRefinements[right] = leftRefinement;

            // `x and continue or break` never completes: `x` would have to be both truthy and falsy
            AstExprBinary* leftGuard = asLeaveGuard(withoutGroups(left));
            RefinementId* falsy = leftGuard && leftGuard->op == AstExprBinary::And ? orLeaveRefinements.find(leftGuard->right) : nullptr;
            if (falsy && *falsy)
                orLeaveRefinements[right] = refinementArena.conjunction(get<Negation>(*falsy)->refinement, *falsy);

            return {leftType, rightType, orLeaveRefinements[right]};
        }

        return {leftType, rightType, refinementArena.disjunction(leftRefinement, rightRefinement)};
    }
    else if (auto typeguard = matchTypeGuard(op, left, right))
    {
        TypeId leftType = check(scope, left).ty;
        TypeId rightType = check(scope, right).ty;

        const RefinementKey* key = dfg->getRefinementKey(typeguard->target);
        if (!key)
            return {leftType, rightType, nullptr};

        // Luwu builtin classes: `typeof` names an object of one after what it is ("bundle", "vec")
        std::optional<TypeId> builtinClass;
        if (typeguard->isTypeof)
        {
            std::vector<TypeId> copiedReferences;
            builtinClass = builtinClassTypeofType(arena, builtinTypes, globalScope.get(), typeguard->type, copiedReferences);
            for (TypeId reference : copiedReferences)
                addConstraint(scope, typeguard->target->location, TypeAliasExpansionConstraint{reference});
        }

        TypeId discriminantTy = builtinTypes->neverType;
        if (typeguard->type == "nil")
            discriminantTy = builtinTypes->nilType;
        else if (typeguard->type == "string")
            discriminantTy = builtinTypes->stringType;
        else if (typeguard->type == "number")
            discriminantTy = builtinTypes->numberType;
        else if (typeguard->type == "integer")
            discriminantTy = builtinTypes->integerType;
        // Luwu Integers (rfcs/integers.md): `typeof` gives an integer's mode
        else if (std::optional<IntegerMode> mode = integerModeNamed(typeguard->type); mode && typeguard->isTypeof && FFlag::DebugLuwuIntegers)
            discriminantTy = builtinTypes->integerModeTypes[*mode];
        else if (typeguard->type == "boolean")
            discriminantTy = builtinTypes->booleanType;
        else if (typeguard->type == "thread")
            discriminantTy = builtinTypes->threadType;
        else if (typeguard->type == "buffer")
            discriminantTy = builtinTypes->bufferType;
        else if (typeguard->type == "none")
            discriminantTy = builtinTypes->noneType;
        else if (typeguard->type == "table")
            discriminantTy = builtinTypes->tableType;
        else if (typeguard->type == "function")
            discriminantTy = builtinTypes->functionType;
        else if (typeguard->type == "userdata")
        {
            // For now, we don't really care about being accurate with userdata if the typeguard was using typeof.
            discriminantTy = builtinTypes->externType;
        }
        // Luwu Classes (rfcs/classes): `type` and `typeof` both answer "class", "object" and "trait" (for a trait's value)
        else if (FFlag::LuwuClasses && typeguard->type == "class")
            discriminantTy = builtinTypes->classType;
        else if (FFlag::LuwuClasses && typeguard->type == "object")
            discriminantTy = builtinTypes->objectType;
        else if (FFlag::LuwuClasses && FFlag::LuwuTraits && typeguard->type == "trait")
            discriminantTy = builtinTypes->traitType;
        else if (builtinClass)
        {
            // Luwu builtin classes: a userdata can report the same `typeof` name. When the definitions declare an extern
            // type by that name, the check narrows to either, and `type(v) == "object"` tells them apart.
            discriminantTy = *builtinClass;
            if (std::optional<TypeId> sameName = typeofNameableGlobalType(globalScope.get(), builtinTypes, typeguard->type))
                discriminantTy = arena->addType(UnionType{{*builtinClass, *sameName}});
        }
        else if (typeguard->type == "vector" && !typeguard->isTypeof)
        {
            // `vector` is defined in EmbeddedBuiltinDefinitions, not as an actual built-in type
            auto typeFun = globalScope->lookupType("vector");
            if (typeFun)
                discriminantTy = follow(typeFun->type);
        }
        else if (!typeguard->isTypeof)
            discriminantTy = builtinTypes->neverType;
        else if (std::optional<TypeId> nameable = typeofNameableGlobalType(globalScope.get(), builtinTypes, typeguard->type))
            discriminantTy = *nameable;

        RefinementId proposition = refinementArena.proposition(key, discriminantTy);
        if (op == AstExprBinary::CompareEq)
            return {leftType, rightType, proposition};
        else if (op == AstExprBinary::CompareNe)
            return {leftType, rightType, refinementArena.negation(proposition)};
        else
            ice->ice("matchTypeGuard should only return a Some under `==` or `~=`!");
    }
    else if (op == AstExprBinary::CompareEq || op == AstExprBinary::CompareNe)
    {
        // We are checking a binary expression of the form a op b
        // Just because a op b is expected to return a bool, doesn't mean a, b are expected to be bools too
        TypeId leftType = check(scope, left, {}, true).ty;
        TypeId rightType = check(scope, right, {}, true).ty;

        RefinementId leftRefinement = refinementArena.proposition(dfg->getRefinementKey(left), rightType);
        RefinementId rightRefinement = refinementArena.proposition(dfg->getRefinementKey(right), leftType);

        if (op == AstExprBinary::CompareNe)
        {
            leftRefinement = refinementArena.negation(leftRefinement);
            rightRefinement = refinementArena.negation(rightRefinement);
        }

        return {leftType, rightType, refinementArena.equivalence(leftRefinement, rightRefinement)};
    }
    else
    {
        TypeId leftType = check(scope, left).ty;
        TypeId rightType = check(scope, right).ty;
        return {leftType, rightType, nullptr};
    }
}

void ConstraintGenerator::visitLValue(const ScopePtr& scope, AstExpr* expr, TypeId rhsType)
{
    if (auto e = expr->as<AstExprLocal>())
        visitLValue(scope, e, rhsType);
    else if (auto e = expr->as<AstExprGlobal>())
        visitLValue(scope, e, rhsType);
    else if (auto e = expr->as<AstExprIndexName>())
        visitLValue(scope, e, rhsType);
    else if (auto e = expr->as<AstExprIndexExpr>())
        visitLValue(scope, e, rhsType);
    else if (auto e = expr->as<AstExprError>())
    {
        // If we end up with some sort of error expression in an lvalue
        // position, at least go and check the expressions so that when
        // we visit them later, there aren't any invalid assumptions.
        for (auto subExpr : e->expressions)
        {
            check(scope, subExpr);
        }
    }
    else
        ice->ice("Unexpected lvalue expression", expr->location);
}

void ConstraintGenerator::visitLValue(const ScopePtr& scope, AstExprLocal* local, TypeId rhsType)
{
    if (FFlag::DebugLuauCFG)
    {
        TypeId assignTy = resolveLHSType(scope, local->location, CFG::LValue{static_cast<AstExpr*>(local)});
        localTypes.try_insert(assignTy, {});
        localTypes[assignTy].insert(rhsType);

        std::optional<TypeId> annotatedTy = scope->lookup(local->local);
        if (annotatedTy)
            addConstraint(scope, local->location, SubtypeConstraint{rhsType, *annotatedTy});

        return;
    }

    std::optional<TypeId> annotatedTy = scope->lookup(local->local);
    LUAU_ASSERT(annotatedTy);

    const DefId defId = dfg->getDef(local);
    std::optional<TypeId> ty = scope->lookupUnrefinedType(defId);

    if (ty)
    {
        TypeIds* localDomain = localTypes.find(*ty);
        if (localDomain && !local->upvalue)
            localDomain->insert(rhsType);
    }
    else
    {
        ty = arena->addType(BlockedType{});
        localTypes[*ty].insert(rhsType);

        if (annotatedTy)
        {
            switch (shouldSuppressErrors(normalizer, *annotatedTy))
            {
            case ErrorSuppression::DoNotSuppress:
                break;
            case ErrorSuppression::Suppress:
                ty = simplifyUnion(scope, local->location, *ty, builtinTypes->errorType);
                break;
            case ErrorSuppression::NormalizationFailed:
                reportError(local->local->annotation->location, NormalizationTooComplex{});
                break;
            }
        }

        scope->lvalueTypes[defId] = *ty;
    }

    recordInferredBinding(local->local, *ty);

    if (annotatedTy)
        addConstraint(scope, local->location, SubtypeConstraint{rhsType, *annotatedTy});
}

void ConstraintGenerator::visitLValue(const ScopePtr& scope, AstExprGlobal* global, TypeId rhsType)
{
    std::optional<TypeId> annotatedTy = scope->lookup(Symbol{global->name});
    if (annotatedTy)
    {
        DefId def = dfg->getDef(global);
        rootScope->lvalueTypes[def] = rhsType;

        // Ignore possible self-assignment, it doesn't create a new constraint
        if (annotatedTy == follow(rhsType))
            return;

        auto followedAnnotation = follow(*annotatedTy);
        if (auto bt = get<BlockedType>(followedAnnotation); bt && uninitializedGlobals.contains(global->name))
        {
            LUAU_ASSERT(bt->getOwner() == nullptr);
            uninitializedGlobals.erase(global->name);
            emplaceType<BoundType>(asMutable(followedAnnotation), rhsType);
        }


        addConstraint(scope, global->location, SubtypeConstraint{rhsType, *annotatedTy});
    }
}

void ConstraintGenerator::visitLValue(const ScopePtr& scope, AstExprIndexName* expr, TypeId rhsType)
{
    // Luwu Traits (rfcs/classes/traits.md): `obj:Trait.name = value` has the scoped field's type, which TypeChecker2 checks
    // the value against
    if (expr->qualifiedTrait)
    {
        module->astTypes[expr] = check(scope, expr).ty;
        return;
    }

    TypeId lhsTy = check(scope, expr->expr).ty;
    TypeId propTy = arena->addType(BlockedType{});
    module->astTypes[expr] = propTy;

    bool incremented = recordPropertyAssignment(lhsTy);

    auto apc =
        addConstraint(scope, expr->location, AssignPropConstraint{lhsTy, expr->index.value, rhsType, expr->indexLocation, propTy, incremented});
    getMutable<BlockedType>(propTy)->setOwner(apc);

    forgetPropertyTests(scope, expr, expr->expr, expr->index.value);
}

// Luwu: an assigned property (`h.enc = make()`) reads as its declared type afterwards, not as what an earlier test on it
// refined it to. Upstream keeps the test (`not h.enc` still makes `h.enc` `nil`), so the usual lazy initialization,
// `if not h.enc then h.enc = make() end`, reads `h.enc` as `nil` inside the `if`.
void ConstraintGenerator::forgetPropertyTests(const ScopePtr& scope, AstExpr* assigned, AstExpr* table, const std::string& name)
{
    std::optional<DefId> tableDef = dfg->getDefOptional(table);
    std::optional<DefId> propertyDef = dfg->getDefOptional(assigned);
    if (!tableDef || !propertyDef)
        return;

    const Scope::PropertyTests* tests = scope->lookupPropertyTests(*tableDef);
    std::optional<TypeId> base = scope->lookupPropertyRefinementBase(*tableDef);
    if (!tests || !base || !tests->count(name))
        return;

    TypeId declared = arena->addType(BlockedType{});
    NotNull<Constraint> hasProp =
        addConstraint(scope, assigned->location, HasPropConstraint{declared, *base, name, ValueContext::RValue, inConditional(typeContext)});
    getMutable<BlockedType>(declared)->setOwner(hasProp);
    updateRValueRefinements(scope, *propertyDef, declared);
}

void ConstraintGenerator::visitLValue(const ScopePtr& scope, AstExprIndexExpr* expr, TypeId rhsType)
{
    if (auto constantString = expr->index->as<AstExprConstantString>())
    {
        TypeId lhsTy = check(scope, expr->expr).ty;
        TypeId propTy = arena->addType(BlockedType{});
        module->astTypes[expr] = propTy;
        module->astTypes[expr->index] = builtinTypes->stringType; // FIXME? Singleton strings exist.
        std::string propName{constantString->value.data, constantString->value.size};

        bool incremented = recordPropertyAssignment(lhsTy);

        auto apc = addConstraint(
            scope, expr->location, AssignPropConstraint{lhsTy, propName, rhsType, expr->index->location, propTy, incremented}
        );
        getMutable<BlockedType>(propTy)->setOwner(apc);

        forgetPropertyTests(scope, expr, expr->expr, propName);
        return;
    }

    TypeId lhsTy = check(scope, expr->expr).ty;
    TypeId indexTy = check(scope, expr->index).ty;
    TypeId propTy = arena->addType(BlockedType{});
    module->astTypes[expr] = propTy;
    auto aic = addConstraint(scope, expr->location, AssignIndexConstraint{lhsTy, indexTy, rhsType, propTy});
    getMutable<BlockedType>(propTy)->setOwner(aic);
}

Inference ConstraintGenerator::check(const ScopePtr& scope, AstExprTable* expr, std::optional<TypeId> expectedType)
{
    InConditionalContext inContext(&typeContext, TypeContext::Default);

    TypeId ty = arena->addType(TableType{});
    TableType* ttv = getMutable<TableType>(ty);
    LUAU_ASSERT(ttv);

    ttv->state = TableState::Unsealed;
    ttv->definitionModuleName = module->name;
    ttv->definitionLocation = expr->location;
    ttv->scope = scope.get();

    if (FInt::LuauPrimitiveInferenceInTableLimit > 0 && expr->items.size > size_t(FInt::LuauPrimitiveInferenceInTableLimit))
        largeTableDepth++;

    interiorFreeTypes.back().types.push_back(ty);

    TypeIds indexKeyLowerBound;
    TypeIds indexValueLowerBound;

    auto createIndexer = [&indexKeyLowerBound, &indexValueLowerBound](const Location& location, TypeId currentIndexType, TypeId currentResultType)
    {
        indexKeyLowerBound.insert(follow(currentIndexType));
        indexValueLowerBound.insert(follow(currentResultType));
    };

    TypeIds valuesLowerBound;

    Checkpoint start = checkpoint(this);

    for (const AstExprTable::Item& item : expr->items)
    {
        // Expected typeArguments are threaded through table literals separately via the
        // function matchLiteralType.

        // generalize is false here as we want to be able to push typeArguments into lambdas in a situation like:
        //
        //  type Callback = (string) -> ()
        //
        //  local t: { Callback } = {
        //      function (s)
        //          -- s should have type `string` here
        //      end
        //  }
        TypeId itemTy = check(scope, item.value, /* expectedType */ std::nullopt, /* forceSingleton */ false, /* generalize */ false).ty;

        if (item.key)
        {
            // Even though we don't need to use the type of the item's key if
            // it's a string constant, we still want to check it to populate
            // astTypes.
            TypeId keyTy = check(scope, item.key).ty;

            if (AstExprConstantString* key = item.key->as<AstExprConstantString>())
            {
                std::string propName{key->value.data, key->value.size};
                // `@deprecated` on the entry. The lint checks a Property's own deprecation before it
                // looks at the value's type, which is what gives the RFC's rule that an attribute on
                // the field wins over one on the value bound to it.
                ttv->props[propName] = {itemTy, /*deprecated*/ false, {}, key->location};
                applyDeprecatedAttribute(ttv->props[propName], item.attributes);
            }
            else
            {
                createIndexer(item.key->location, keyTy, itemTy);
            }
        }
        else
        {
            TypeId numberType = builtinTypes->numberType;
            // FIXME?  The location isn't quite right here.  Not sure what is
            // right.
            createIndexer(item.value->location, numberType, itemTy);
        }
    }

    Checkpoint end = checkpoint(this);

    if (!indexKeyLowerBound.empty())
    {
        LUAU_ASSERT(!indexValueLowerBound.empty());

        TypeId indexKey = nullptr;
        TypeId indexValue = nullptr;

        if (indexKeyLowerBound.size() == 1)
        {
            indexKey = *indexKeyLowerBound.begin();
        }
        else
        {
            indexKey = arena->addType(UnionType{std::vector(indexKeyLowerBound.begin(), indexKeyLowerBound.end())});
            unionsToSimplify.push_back(indexKey);
        }

        if (indexValueLowerBound.size() == 1)
        {
            indexValue = *indexValueLowerBound.begin();
        }
        else
        {
            indexValue = arena->addType(UnionType{std::vector(indexValueLowerBound.begin(), indexValueLowerBound.end())});
            unionsToSimplify.push_back(indexValue);
        }

        ttv->indexer = TableIndexer{indexKey, indexValue};
    }

    if (expectedType)
    {
        auto ptc = addConstraint(
            scope,
            expr->location,
            PushTypeConstraint{
                /* expectedType */ *expectedType,
                /* targetType */ ty,
                /* astTypes */ NotNull{&module->astTypes},
                /* astExpectedTypes */ NotNull{&module->astExpectedTypes},
                /* expr */ NotNull{expr},
            }
        );

        addAllAsReverseDependencies(start, end, this, ptc);
    }

    if (FInt::LuauPrimitiveInferenceInTableLimit > 0 && expr->items.size > size_t(FInt::LuauPrimitiveInferenceInTableLimit))
        largeTableDepth--;

    return Inference{ty};
}

ConstraintGenerator::FunctionSignature ConstraintGenerator::checkFunctionSignature(
    const ScopePtr& parent,
    ClassDeclRecord* enclosingClass,
    AstExprFunction* fn,
    std::optional<TypeId> expectedType,
    std::optional<Location> originalName
)
{
    LUAU_ASSERT(FFlag::LuwuClasses || enclosingClass == nullptr);
    ScopePtr signatureScope = nullptr;
    ScopePtr bodyScope = nullptr;
    TypePackId returnType = nullptr;

    std::vector<TypeId> genericTypes;
    std::vector<TypePackId> genericTypePacks;

    if (expectedType)
        expectedType = follow(*expectedType);

    bool hasGenerics = fn->generics.size > 0 || fn->genericPacks.size > 0;

    signatureScope = childScope(fn, parent);

    // We need to assign returnType before creating bodyScope so that the
    // return type gets propagated to bodyScope.
    returnType = freshTypePack(signatureScope, Polarity::Positive);
    signatureScope->returnType = returnType;
    if (std::optional<ReturnShape> shape = inferredReturnShape(fn))
        inferredReturnShapes[returnType] = *shape;

    bodyScope = childScope(fn->body, signatureScope);

    if (hasGenerics)
    {
        std::vector<std::pair<Name, GenericTypeDefinition>> genericDefinitions = createGenerics(signatureScope, fn->generics);
        std::vector<std::pair<Name, GenericTypePackDefinition>> genericPackDefinitions = createGenericPacks(signatureScope, fn->genericPacks);

        // We do not support default values on function generics, so we only
        // care about the typeArguments involved.
        for (const auto& [name, g] : genericDefinitions)
        {
            genericTypes.push_back(g.ty);
        }

        for (const auto& [name, g] : genericPackDefinitions)
        {
            genericTypePacks.push_back(g.tp);
        }

        // Local variable works around an odd gcc 11.3 warning: <anonymous> may be used uninitialized
        std::optional<TypeId> none = std::nullopt;
        expectedType = none;
    }

    std::vector<TypeId> argTypes;
    std::vector<std::optional<FunctionArgument>> argNames;
    std::vector<FunctionType::LiteralParameter> literalParameters;
    TypePack expectedArgPack;

    const FunctionType* expectedFunction = expectedType ? get<FunctionType>(*expectedType) : nullptr;
    // This check ensures that expectedType is precisely optional and not any (since any is also an optional type)
    if (expectedType && isOptional(*expectedType) && !get<AnyType>(*expectedType))
    {
        if (auto ut = get<UnionType>(*expectedType))
        {
            for (auto u : ut)
            {
                if (get<FunctionType>(u) && !isNil(u))
                {
                    expectedFunction = get<FunctionType>(u);
                    break;
                }
            }
        }
    }

    if (expectedFunction)
    {
        expectedArgPack = extendTypePack(*arena, builtinTypes, expectedFunction->argTypes, fn->args.size);

        genericTypes = expectedFunction->generics;
        genericTypePacks = expectedFunction->genericPacks;
    }


    // Luwu Traits (rfcs/classes/traits.md): a trait method whose signature names `Self`, or that returns `self` with its
    // return type left out, is generic over it. `self` is `Self & Trait`, so a call infers `Self` from the receiver: the
    // implementing class, or the trait for a value typed as the trait.
    TypeId traitSelf = nullptr;
    TypeId traitSelfType = nullptr;
    bool inferredSelfReturn = !fn->returnAnnotation && returnsOnlySelf(fn, methodSelf(fn));
    // An override of a function generic over its trait's `Self` (its expected type) is generic over its own
    std::vector<TypeId> overriddenSelves;
    if (expectedFunction)
    {
        for (TypeId generic : expectedFunction->generics)
        {
            const GenericType* gt = get<GenericType>(follow(generic));
            if (gt && gt->traitSelf)
                overriddenSelves.push_back(generic);
        }
    }
    bool usesSelf = signatureNamesSelf(fn) || inferredSelfReturn || !overriddenSelves.empty();
    if (FFlag::LuwuTraits && isTraitRecord(enclosingClass) && usesSelf && isOwnSelf(*signatureScope, enclosingClass))
    {
        traitSelf = arena->addType(GenericType{signatureScope.get(), "Self", Polarity::Mixed});
        getMutable<GenericType>(traitSelf)->traitSelf = true;
        genericTypes.push_back(traitSelf);
        signatureScope->privateTypeBindings["Self"] = TypeFun{traitSelf};
    }

    // Luwu Traits (rfcs/classes/traits.md): the overridden function's `Self` is this function's `Self` in a trait, or the
    // class in a class
    if (!overriddenSelves.empty() && enclosingClass)
    {
        TypeId ownSelf = traitSelf ? traitSelf : enclosingClass->ty;

        DenseHashMap<TypeId, TypeId> replacements{nullptr};
        DenseHashMap<TypePackId, TypePackId> packReplacements{nullptr};
        for (TypeId generic : overriddenSelves)
            replacements[generic] = ownSelf;

        Replacer replacer{arena, NotNull{&replacements}, NotNull{&packReplacements}};
        std::optional<TypePackId> args = replacer.substitute(expectedFunction->argTypes);
        std::optional<TypePackId> rets = replacer.substitute(expectedFunction->retTypes);
        if (args && rets)
        {
            TypeId substituted = arena->addType(FunctionType{*args, *rets});
            expectedFunction = get<FunctionType>(substituted);
            expectedArgPack = extendTypePack(*arena, builtinTypes, expectedFunction->argTypes, fn->args.size);
        }

        genericTypes.erase(
            std::remove_if(
                genericTypes.begin(),
                genericTypes.end(),
                [&](TypeId generic)
                {
                    return std::find(overriddenSelves.begin(), overriddenSelves.end(), generic) != overriddenSelves.end();
                }
            ),
            genericTypes.end()
        );
    }

    bool hasExplicitSelf = false;
    bool hasSelf = false;

    if (FFlag::LuwuClasses)
    {
        hasExplicitSelf = enclosingClass != nullptr && fn->args.size > 0 && fn->args.data[0]->name == "self";
        hasSelf = hasExplicitSelf || fn->self != nullptr;

        if (hasSelf)
        {
            TypeId selfType = nullptr;
            if (traitSelf)
            {
                selfType = arena->addType(IntersectionType{{traitSelf, enclosingClass->ty}});
                traitSelfTypes.insert(selfType);
                traitSelfType = selfType;
            }
            else if (enclosingClass != nullptr)
            {
                // A declaration can annotate `self` to limit a method to some instantiations of a generic class. In a
                // class body it's a parse error.
                AstType* annotation = hasExplicitSelf && enclosingClass->declared ? fn->args.data[0]->annotation : nullptr;
                selfType = annotation ? resolveType(signatureScope, annotation, /* inTypeArguments */ false) : enclosingClass->ty;
            }
            else
                selfType = freshType(signatureScope, Polarity::Negative);

            AstLocal* selfLocal = fn->self ? fn->self : hasExplicitSelf ? fn->args.data[0] : nullptr;
            LUAU_ASSERT(selfLocal);

            argTypes.push_back(selfType);
            argNames.emplace_back(FunctionArgument{selfLocal->name.value, selfLocal->location});

            signatureScope->bindings[selfLocal] = Binding{selfType, selfLocal->location};

            DefId def = dfg->getDef(selfLocal);
            signatureScope->lvalueTypes[def] = selfType;
            updateRValueRefinements(signatureScope, def, selfType);
        }
    }
    else
    {
        if (fn->self)
        {
            TypeId selfType = freshType(signatureScope, Polarity::Negative);
            argTypes.push_back(selfType);
            argNames.emplace_back(FunctionArgument{fn->self->name.value, fn->self->location});
            signatureScope->bindings[fn->self] = Binding{selfType, fn->self->location};

            DefId def = dfg->getDef(fn->self);
            signatureScope->lvalueTypes[def] = selfType;
            updateRValueRefinements(signatureScope, def, selfType);
        }
    }


    // Luwu Traits (rfcs/classes/traits.md): a class method's `Self` (`function f(Self)`) is the class value: the class's own,
    // or in a trait, that of any class implementing it
    std::optional<TypeId> classMethodSelf;
    if (FFlag::LuwuTraits && enclosingClass && fn->args.size > 0 && fn->args.data[0]->name == "Self")
    {
        const ExternType* objectType = get<ExternType>(follow(enclosingClass->ty));
        const Klass* klass = objectType && objectType->relation ? get_if<Klass>(&*objectType->relation) : nullptr;
        bool forTraitsOnly = forTraitsOnlyFunctions.contains(fn);
        if (objectType && objectType->traitInfo && forTraitsOnly)
            classMethodSelf = objectType->traitInfo->implementorTrait;
        else if (objectType && objectType->traitInfo)
            classMethodSelf = objectType->traitInfo->implementorClass;
        else if (klass)
            classMethodSelf = klass->ty;
    }

    for (size_t i = 0; i < fn->args.size; ++i)
    {
        if (FFlag::LuwuClasses)
        {
            if (hasExplicitSelf && i == 0)
            {
                // It is forbidden to put a type annotation on the self
                // parameter of a class method, but we still need to populate
                // astResolvedTypes for TC2.
                if (AstType* annotation = fn->args.data[0]->annotation)
                    resolveType(signatureScope, annotation, /* inTypeArguments */ false, /* replaceErrorWithFresh */ true, Polarity::Negative);
                continue;
            }
        }

        AstLocal* local = fn->args.data[i];

        TypeId argTy = nullptr;
        bool hasSpecifiedArgTy = false;
        if (i == 0 && classMethodSelf)
        {
            // the parser refuses an annotation here, but TypeChecker2 still expects it resolved
            if (local->annotation)
                resolveType(signatureScope, local->annotation, /* inTypeArguments */ false, /* replaceErrorWithFresh */ true, Polarity::Negative);

            argTy = *classMethodSelf;
            hasSpecifiedArgTy = true;
        }
        else if (local->annotation)
        {
            polarity = Polarity::Negative;
            size_t literalsBefore = literalParameters.size();
            argTy = resolveParameterAnnotation(
                signatureScope,
                local->annotation,
                argTypes.size(),
                /* variadic */ false,
                literalParameters,
                /* inTypeArguments */ false,
                /* replaceErrorWithFresh*/ true
            );
            if (literalParameters.size() > literalsBefore)
                module->literalLocals[local] = literalParameters.back();
            hasSpecifiedArgTy = true;
        }
        else
        {
            if (i < expectedArgPack.head.size())
            {
                argTy = expectedArgPack.head[i];
                hasSpecifiedArgTy = true;
            }
        }

        if (FFlag::LuwuDefaultArguments)
        {
            AstExpr* argDefault = fn->argsDefaults.data[i];
            if (argDefault)
            {
                std::optional<TypeId> expectedArgTy;
                if (hasSpecifiedArgTy)
                    expectedArgTy = argTy;

                Inference found = check(signatureScope, argDefault, expectedArgTy);

                if (hasSpecifiedArgTy)
                    addConstraint(signatureScope, argDefault->location, SubtypeConstraint{found.ty, argTy});
                else
                    argTy = found.ty;
            }

            if (!argTy)
                argTy = freshType(signatureScope, Polarity::Negative);

            argTypes.push_back(argDefault ? makeUnion(signatureScope, argDefault->location, builtinTypes->nilType, argTy) : argTy);
        }
        else
        {
            if (!argTy)
                argTy = freshType(signatureScope, Polarity::Negative);

            argTypes.push_back(argTy);
        }
        argNames.emplace_back(FunctionArgument{local->name.value, local->location});

        signatureScope->bindings[local] = Binding{argTy, local->location};

        DefId def = dfg->getDef(local);
        signatureScope->lvalueTypes[def] = argTy;
        updateRValueRefinements(signatureScope, def, argTy);
    }

    TypePackId varargPack = nullptr;

    if (fn->vararg)
    {
        // Luwu literal types: also an alias of one, which only resolving it tells apart, so any `...: T` goes this way
        AstType* variadicAnnotation = FFlag::DebugLuwuLiteralTypes ? variadicParameterAnnotation(fn->varargAnnotation) : nullptr;
        if (variadicAnnotation)
        {
            // The polarity resolveTypePack gives the variadic annotation below
            polarity = Polarity::Positive;
            TypeId base = resolveParameterAnnotation(
                signatureScope,
                variadicAnnotation,
                argTypes.size(),
                /* variadic */ true,
                literalParameters,
                /* inTypeArguments */ false,
                /* replaceErrorWithFresh */ true
            );
            varargPack = arena->addTypePack(TypePackVar{VariadicTypePack{base}});
            module->astResolvedTypePacks[fn->varargAnnotation] = varargPack;
        }
        else if (fn->varargAnnotation)
        {
            TypePackId annotationType =
                resolveTypePack(signatureScope, fn->varargAnnotation, /* inTypeArguments */ false, /* replaceErrorWithFresh */ true);
            varargPack = annotationType;
        }
        else if (expectedArgPack.tail && get<VariadicTypePack>(*expectedArgPack.tail))
            varargPack = *expectedArgPack.tail;
        else if (std::optional<TypePackId> overriddenVariadic = checkingOverride ? variadicTailOf(expectedFunction) : std::nullopt)
            varargPack = *overriddenVariadic;
        else
            varargPack = builtinTypes->anyTypePack;

        signatureScope->varargPack = varargPack;
        bodyScope->varargPack = varargPack;
    }
    else
    {
        varargPack = arena->addTypePack(VariadicTypePack{builtinTypes->anyType, /*hidden*/ true});
        // We do not add to signatureScope->varargPack because ... is not valid
        // in functions without an explicit ellipsis.

        signatureScope->varargPack = std::nullopt;
        bodyScope->varargPack = std::nullopt;
    }

    LUAU_ASSERT(nullptr != varargPack);

    // Some of the unannotated parameters in argTypes will eventually be
    // generics, and some will not. The ones that are not generic will be
    // pruned when GeneralizationConstraint dispatches.

    // The self parameter never has an annotation and so could always become generic.
    if (fn->self)
        genericTypes.push_back(argTypes[0]);

    size_t typeIndex = fn->self ? 1 : 0;
    for (auto astArg : fn->args)
    {
        TypeId argTy = argTypes.at(typeIndex);
        if (!astArg->annotation)
            genericTypes.push_back(argTy);

        ++typeIndex;
    }

    varargPack = follow(varargPack);
    returnType = follow(returnType);
    if (!fn->varargAnnotation)
        genericTypePacks.push_back(varargPack);
    if (!fn->returnAnnotation)
        genericTypePacks.push_back(returnType);

    // If there is both an annotation and an expected type, the annotation wins.
    // Type checking will sort out any discrepancies later.
    if (fn->returnAnnotation)
    {
        TypePackId annotatedRetType =
            resolveReturnTypePack(signatureScope, fn->returnAnnotation, /* inTypeArguments */ false, /* replaceErrorWithFresh*/ true, Polarity::Positive);
        // We bind the annotated type directly here so that, when we need to
        // generate constraints for return typeArguments, we have a guarantee that we
        // know the annotated return type already, if one was provided.
        LUAU_ASSERT(get<FreeTypePack>(returnType));
        emplaceTypePack<BoundTypePack>(asMutable(returnType), annotatedRetType);
    }
    else if (traitSelf && inferredSelfReturn)
    {
        // Luwu Traits (rfcs/classes/traits.md): a trait method that only ever returns `self` (or a new object of its
        // class) returns `Self`, as if written
        emplaceTypePack<BoundTypePack>(asMutable(returnType), arena->addTypePack({traitSelf}));
    }
    else if (expectedFunction)
    {
        emplaceTypePack<BoundTypePack>(asMutable(returnType), expectedFunction->retTypes);
    }

    // TODO: Preserve argument names in the function's type.

    FunctionType actualFunction{TypeLevel{}, arena->addTypePack(std::move(argTypes), varargPack), returnType};
    actualFunction.generics = std::move(genericTypes);
    actualFunction.genericPacks = std::move(genericTypePacks);
    actualFunction.argNames = std::move(argNames);
    actualFunction.literalParameters = std::move(literalParameters);
    actualFunction.hasSelf = FFlag::LuwuClasses ? hasSelf : fn->self != nullptr;

    FunctionDefinition defn;
    defn.definitionModuleName = module->name;
    defn.definitionLocation = fn->location;
    defn.varargLocation = fn->vararg ? std::make_optional(fn->varargLocation) : std::nullopt;
    defn.originalNameLocation = originalName.value_or(Location(fn->location.begin, 0));
    actualFunction.definition = defn;

    if (FFlag::DebugLuwuUserDefinedRefinements)
        actualFunction.truthyRefinement = resolveTruthyRefinement(signatureScope, fn);

    // Luwu try expressions: the declared hint, and the hint of an alias the return type names. checkFunctionBody joins
    // the inferred one onto them.
    std::optional<TypeId> declaredHint;
    if (fn->errorHint)
        declaredHint = resolveType(signatureScope, fn->errorHint, /* inTypeArguments */ false);
    actualFunction.errorHint = returnErrorHint(signatureScope, fn->returnAnnotation, declaredHint, /* inTypeArguments */ false);
    actualFunction.errorHintClosed = closesErrorHint(fn->errorHint);

    TypeId actualFunctionType = arena->addType(std::move(actualFunction));
    LUAU_ASSERT(actualFunctionType);
    module->astTypes[fn] = actualFunctionType;

    if (expectedType && get<FreeType>(*expectedType))
        bindFreeType(*expectedType, actualFunctionType);

    if (FFlag::DebugLuauCyclicRequireTypeInference)
        cgraph->scopeToFunction[signatureScope.get()] = actualFunctionType;
    else
        scopeToFunction[signatureScope.get()] = actualFunctionType;

    return {
        /* signature */ actualFunctionType,
        /* signatureScope */ std::move(signatureScope),
        /* bodyScope */ std::move(bodyScope),
        /* traitSelf */ traitSelf,
        /* traitSelfType */ traitSelfType,
    };
}

// Luwu user-defined refinements: `@[truthy(param, Type)]` on `fn`, as the index of
// `param` among the function's parameters (`self` first when it has one) and the resolved `Type`
std::optional<FunctionType::TruthyRefinement> ConstraintGenerator::resolveTruthyRefinement(const ScopePtr& signatureScope, AstExprFunction* fn)
{
    AstAttr* truthy = fn->getAttribute(AstAttr::Type::Truthy);
    if (!truthy || !truthy->refinedType)
        return std::nullopt;

    // resolved even when the parameter is wrong, so the type's own errors are reported and it has a resolved type
    TypeId refined = resolveType(signatureScope, truthy->refinedType, /* inTypeArguments */ false);

    std::optional<size_t> argIndex;
    size_t selfOffset = fn->self ? 1 : 0;
    if (fn->self && truthy->refinedParam == fn->self->name)
        argIndex = 0;

    for (size_t i = 0; i < fn->args.size && !argIndex; ++i)
    {
        if (fn->args.data[i]->name == truthy->refinedParam)
            argIndex = selfOffset + i;
    }

    if (!argIndex)
    {
        reportError(
            truthy->refinedParamLocation, GenericError{format("'%s' is not a parameter of this function", truthy->refinedParam.value)}
        );
        return std::nullopt;
    }

    return FunctionType::TruthyRefinement{*argIndex, refined};
}

TypeId ConstraintGenerator::resolveParameterAnnotation(
    const ScopePtr& scope,
    AstType* annotation,
    size_t argIndex,
    bool variadic,
    std::vector<FunctionType::LiteralParameter>& literalParameters,
    bool inTypeArguments,
    bool replaceErrorWithFresh
)
{
    ResolvedAnnotation resolved = resolveLiteralCheckAnnotation(scope, annotation, inTypeArguments, replaceErrorWithFresh);
    if (resolved.check)
        literalParameters.push_back(FunctionType::LiteralParameter{*resolved.check, argIndex, variadic});
    return resolved.type;
}

// Luwu literal types: whether `annotation` is a literal annotation, or a union (in parentheses or not) with one as a member
bool ConstraintGenerator::hasLiteralMember(const Scope& scope, AstType* annotation)
{
    if (findLiteralReference(scope, annotation))
        return true;
    if (AstTypeGroup* group = annotation->as<AstTypeGroup>())
        return hasLiteralMember(scope, group->type);
    if (AstTypeUnion* options = annotation->as<AstTypeUnion>())
    {
        for (AstType* option : options->types)
        {
            if (hasLiteralMember(scope, option))
                return true;
        }
    }
    return false;
}

TypeId ConstraintGenerator::resolveLiteralAliasBody(const ScopePtr& scope, AstType* annotation)
{
    TypeId result = nullptr;
    if (AstTypeReference* literalRef = findLiteralReference(*scope, annotation))
    {
        ResolvedLiteral literal = resolveLiteralAnnotation(scope, annotation, literalRef, /* inTypeArguments */ false, false);
        result = literal.validator ? literal.validator : literal.placeholder;
    }
    else if (AstTypeGroup* group = annotation->as<AstTypeGroup>())
        result = resolveLiteralAliasBody(scope, group->type);
    else if (AstTypeUnion* options = annotation->as<AstTypeUnion>())
    {
        std::vector<TypeId> members;
        bool seenLiteral = false;
        for (AstType* option : options->types)
        {
            // A member can be an alias of a literal annotation (`CssLength`), so it's resolved before it's counted
            TypeId member = resolveLiteralAliasBody(scope, option);
            bool literal = literalOfType(member) || literalUnionOfType(member);
            if (literal && seenLiteral)
                reportError(option->location, GenericError{kOneLiteralMemberMessage});
            seenLiteral = seenLiteral || literal;
            members.push_back(member);
        }
        result = arena->addType(UnionType{std::move(members)});
    }
    else
        return resolveType_(scope, annotation, /* inTypeArguments */ false);

    module->astResolvedTypes[annotation] = result;
    return result;
}

std::optional<ConstraintGenerator::ResolvedAnnotation> ConstraintGenerator::literalUnionOfType(TypeId ty)
{
    const UnionType* options = get<UnionType>(follow(ty));
    if (!options)
        return std::nullopt;

    std::optional<LiteralCheck> check;
    std::vector<TypeId> members;
    std::vector<TypeId> alternatives;
    for (TypeId option : options)
    {
        std::optional<ResolvedLiteral> literal = literalOfType(option);
        if (!literal)
        {
            members.push_back(option);
            alternatives.push_back(option);
            continue;
        }

        // Two literal members were reported where the alias is written
        if (check)
            return std::nullopt;

        TypeId placeholder = literal->validator ? literal->placeholder : nullptr;
        check = LiteralCheck{literal->base, literal->validator, placeholder};
        members.push_back(literal->base);
    }

    if (!check)
        return std::nullopt;

    if (alternatives.size() == 1)
        check->alternatives = alternatives.front();
    else if (alternatives.size() > 1)
        check->alternatives = arena->addType(UnionType{std::move(alternatives)});
    return ResolvedAnnotation{arena->addType(UnionType{std::move(members)}), check};
}

ConstraintGenerator::ResolvedAnnotation ConstraintGenerator::resolveLiteralCheckAnnotation(
    const ScopePtr& scope,
    AstType* annotation,
    bool inTypeArguments,
    bool replaceErrorWithFresh
)
{
    // A union with a literal annotation among its members (`V<literal<B>>?`, `V<literal<B>> | Token | number`): a value
    // that fits the other members passes unchecked
    if (AstTypeUnion* options = annotation->as<AstTypeUnion>(); options && options->types.size > 1)
    {
        std::optional<LiteralCheck> check;
        std::vector<TypeId> members;
        std::vector<TypeId> alternatives;
        for (AstType* option : options->types)
        {
            ResolvedAnnotation member = resolveLiteralCheckAnnotation(scope, option, inTypeArguments, replaceErrorWithFresh);
            members.push_back(member.type);
            if (!member.check)
                alternatives.push_back(member.type);
            else if (check)
                reportError(option->location, GenericError{kOneLiteralMemberMessage});
            else
            {
                // A nested union's own alternatives (`(V<literal<B>> | Token)?`) are this one's too
                check = member.check;
                if (check->alternatives)
                    alternatives.push_back(check->alternatives);
            }
        }

        weakenUnknownMembers(options, members);
        TypeId unionTy = arena->addType(UnionType{std::move(members)});
        module->astResolvedTypes[options] = unionTy;
        // Every member literal (reported above) leaves no alternatives
        if (check && alternatives.size() == 1)
            check->alternatives = alternatives.front();
        else if (check && alternatives.size() > 1)
            check->alternatives = arena->addType(UnionType{std::move(alternatives)});
        return ResolvedAnnotation{unionTy, check};
    }

    if (AstTypeGroup* group = annotation->as<AstTypeGroup>())
    {
        ResolvedAnnotation inner = resolveLiteralCheckAnnotation(scope, group->type, inTypeArguments, replaceErrorWithFresh);
        module->astResolvedTypes[group] = inner.type;
        return inner;
    }

    std::optional<ResolvedLiteral> literal;
    if (AstTypeReference* literalRef = findLiteralReference(*scope, annotation))
        literal = resolveLiteralAnnotation(scope, annotation, literalRef, inTypeArguments, replaceErrorWithFresh);
    else
    {
        // An alias of one (`type Alias = V<literal<string>>`, then `name: Alias`), or of a union with one as a member
        TypeId resolved = resolveType_(scope, annotation, inTypeArguments, replaceErrorWithFresh);
        literal = literalOfType(resolved);
        if (!literal)
        {
            std::optional<ResolvedAnnotation> fromUnion = literalUnionOfType(resolved);
            if (!fromUnion)
                return ResolvedAnnotation{resolved, std::nullopt};

            module->astResolvedTypes[annotation] = fromUnion->type;
            return *fromUnion;
        }
    }

    // The annotation declares the value's type, which is `B`. TypeChecker2 checks the value against it.
    module->astResolvedTypes[annotation] = literal->base;

    TypeId placeholder = literal->validator ? literal->placeholder : nullptr;
    return ResolvedAnnotation{literal->base, LiteralCheck{literal->base, literal->validator, placeholder}};
}

ConstraintGenerator::ResolvedLiteral ConstraintGenerator::resolveLiteralAnnotation(
    const ScopePtr& scope,
    AstType* annotation,
    AstTypeReference* literalRef,
    bool inTypeArguments,
    bool replaceErrorWithFresh
)
{
    TypeId base = resolveLiteralBase(scope, literalRef, inTypeArguments, replaceErrorWithFresh);

    // A generic so that the solver leaves a validator unreduced: nothing can be known about it until a call supplies the
    // argument. TypeChecker2::checkLiteralParameters substitutes it. Named as written, so a validator prints as
    // `V<literal<string>>`.
    TypeId placeholder = arena->addType(GenericType{scope.get(), "literal<" + toString(base) + ">"});
    getMutable<GenericType>(placeholder)->literalBase = base;

    if (literalRef == annotation)
    {
        module->astResolvedTypes[annotation] = placeholder;
        return ResolvedLiteral{base, placeholder, nullptr};
    }

    ScopedMemberValue<std::optional<PendingLiteral>> pending(pendingLiteral, PendingLiteral{literalRef, placeholder});
    TypeId validator = resolveType_(scope, annotation, inTypeArguments, replaceErrorWithFresh);
    return ResolvedLiteral{base, placeholder, validator};
}

TypeId ConstraintGenerator::resolveLiteralBase(const ScopePtr& scope, AstTypeReference* literalRef, bool inTypeArguments, bool replaceErrorWithFresh)
{
    TypeId base = builtinTypes->errorType;
    if (literalRef->parameters.size == 1 && literalRef->parameters.data[0].type)
        base = resolveType_(scope, literalRef->parameters.data[0].type, inTypeArguments, replaceErrorWithFresh);
    else
        reportError(literalRef->location, GenericError{"literal<T> takes exactly one type argument, the type the literal belongs to"});

    module->astResolvedTypes[literalRef] = base;
    return base;
}

TypePackId ConstraintGenerator::resolveParameterAnnotations(
    const ScopePtr& scope,
    const AstTypeList& params,
    std::vector<FunctionType::LiteralParameter>& literalParameters,
    bool inTypeArguments,
    bool replaceErrorWithFresh
)
{
    std::vector<TypeId> head;
    for (AstType* param : params.types)
    {
        TypeId paramTy =
            resolveParameterAnnotation(scope, param, head.size(), /* variadic */ false, literalParameters, inTypeArguments, replaceErrorWithFresh);
        head.push_back(paramTy);
    }

    std::optional<TypePackId> tail;
    if (AstType* variadic = variadicParameterAnnotation(params.tailType))
    {
        TypeId base =
            resolveParameterAnnotation(scope, variadic, head.size(), /* variadic */ true, literalParameters, inTypeArguments, replaceErrorWithFresh);
        tail = arena->addTypePack(TypePackVar{VariadicTypePack{base}});
        module->astResolvedTypePacks[params.tailType] = *tail;
    }
    else if (params.tailType)
        tail = resolveTypePack_(scope, params.tailType, inTypeArguments, replaceErrorWithFresh);

    return addTypePack(std::move(head), tail);
}

// Luwu try expressions: `X | unknown` means `X | weakunknown`. Plain `unknown` would absorb X, which can't be what
// someone who wrote the union meant. `unknown?` stays as it is. `members` are the resolved types of `annotation`'s.
void ConstraintGenerator::weakenUnknownMembers(AstTypeUnion* annotation, std::vector<TypeId>& members)
{
    if (!FFlag::DebugLuwuTryExpressions || members.size() != annotation->types.size)
        return;

    bool hasOtherMember = false;
    for (size_t i = 0; i < members.size(); ++i)
    {
        bool isNil = annotation->types.data[i]->is<AstTypeOptional>();
        hasOtherMember |= !isNil && follow(members[i]) != builtinTypes->unknownType;
    }
    if (!hasOtherMember)
        return;

    for (TypeId& member : members)
    {
        if (follow(member) == builtinTypes->unknownType)
            member = builtinTypes->weakUnknownType;
    }
}

void ConstraintGenerator::checkFunctionBody(const ScopePtr& scope, AstExprFunction* fn)
{
    if (FFlag::DebugLuwuTryExpressions)
    {
        RaisedErrors raised;
        raised.unreachableError = finalErrorCall(fn);
        TypeId* signature = module->astTypes.find(fn);
        const FunctionType* function = signature ? get<FunctionType>(follow(*signature)) : nullptr;
        if (function && fn->errorHint)
            raised.declared = function->errorHint;
        raisedErrors.push_back(std::move(raised));
    }

    findTailBranches(fn->body, nullptr, tailBranches);

    // If it is possible for execution to reach the end of the function, the return type must be compatible with ()
    ControlFlow cf = visitBlockWithoutChildScope(scope, fn->body);
    if (cf == ControlFlow::None)
        addConstraint(scope, fn->location, PackSubtypeConstraint{builtinTypes->emptyTypePack, scope->returnType});

    if (!FFlag::DebugLuwuTryExpressions)
        return;

    // Luwu try expressions: a function without a `! E` annotation gets a hint inferred from its body, joined with the one
    // its return alias declares
    std::vector<TypeId> raised = std::move(raisedErrors.back().types);
    raisedErrors.pop_back();

    TypeId* signature = module->astTypes.find(fn);
    FunctionType* function = signature ? getMutable<FunctionType>(follow(*signature)) : nullptr;
    if (!function || raised.empty())
        return;

    if (function->errorHint)
        raised.insert(raised.begin(), *function->errorHint);
    // One member per type, so a hint the body also raises isn't listed twice, and `error("a")` and `error("b")` give
    // `string` once
    TypeIds unique;
    for (TypeId ty : raised)
    {
        ty = follow(ty);
        const UnionType* options = get<UnionType>(ty);
        if (!options)
        {
            unique.insert(ty);
            continue;
        }
        for (TypeId option : options)
            unique.insert(follow(option));
    }
    raised.assign(unique.begin(), unique.end());
    if (raised.size() == 1)
        function->errorHint = raised[0];
    else
        function->errorHint = arena->addType(UnionType{std::move(raised)});
}

// Luwu try expressions: what `error(v)` raises in a function without an annotated hint. A string literal raises `string`,
// widened like a local's initializer. A call as the only argument (`error(message())`) is in `argTail`, and raises its
// first value.
TypeId ConstraintGenerator::raisedErrorType(
    const ScopePtr& scope,
    AstExprCall* call,
    const std::vector<TypeId>& args,
    std::optional<TypePackId> argTail
)
{
    if (call->args.size == 0)
        return builtinTypes->nilType;

    bool stringLiteral = call->args.data[0]->is<AstExprConstantString>();
    if (stringLiteral)
        return builtinTypes->stringType;

    if (!args.empty())
        return args[0];
    if (argTail)
        return flattenPack(scope, call->args.data[0]->location, InferencePack{*argTail}).ty;
    return builtinTypes->nilType;
}

// Luwu try expressions: the annotated hint of the function `call` is in, when `call` is `error(...)` and argument `index`
// is what it raises
std::optional<TypeId> ConstraintGenerator::annotatedHintFor(AstExprCall* call, size_t index)
{
    if (index != 0 || raisedErrors.empty() || call == raisedErrors.back().unreachableError || !isErrorCall(call))
        return std::nullopt;
    return raisedErrors.back().declared;
}

// Luwu try expressions: `error(v)` raises v's type, and `assert(...)` raises a string. Each joins the inferred hint of the
// function the call is in, when that function's hint isn't annotated.
void ConstraintGenerator::recordRaisedError(
    const ScopePtr& scope,
    AstExprCall* call,
    const std::vector<TypeId>& args,
    std::optional<TypePackId> argTail
)
{
    // an annotated hint is the function's whole hint
    if (raisedErrors.empty() || raisedErrors.back().declared || call == raisedErrors.back().unreachableError)
        return;

    AstExprGlobal* callee = call->func->as<AstExprGlobal>();
    if (!callee)
        return;

    if (callee->name == "error")
        raisedErrors.back().types.push_back(raisedErrorType(scope, call, args, argTail));
    else if (callee->name == "assert")
        raisedErrors.back().types.push_back(builtinTypes->stringType);
}

// Luwu try expressions: the alias a return annotation is, when it's exactly one alias reference (`(): Result<string>`)
static AstTypeReference* soleReturnReference(AstTypePack* returns)
{
    AstTypePackExplicit* explicitReturns = returns ? returns->as<AstTypePackExplicit>() : nullptr;
    if (!explicitReturns || explicitReturns->typeList.tailType || explicitReturns->typeList.types.size != 1)
        return nullptr;

    AstType* type = explicitReturns->typeList.types.data[0];
    while (AstTypeGroup* group = type->as<AstTypeGroup>())
        type = group->type;

    return type->as<AstTypeReference>();
}

// Luwu try expressions: resolves a function's return annotation, the one place an alias with an error hint may go
TypePackId ConstraintGenerator::resolveReturnTypePack(
    const ScopePtr& scope,
    AstTypePack* returns,
    bool inTypeArguments,
    bool replaceErrorWithFresh,
    std::optional<Polarity> initialPolarity
)
{
    AstTypeReference* outer = hintedAliasReturn;
    hintedAliasReturn = soleReturnReference(returns);

    TypePackId result = initialPolarity ? resolveTypePack(scope, returns, inTypeArguments, replaceErrorWithFresh, *initialPolarity)
                                        : resolveTypePack_(scope, returns, inTypeArguments, replaceErrorWithFresh);

    hintedAliasReturn = outer;
    return result;
}

// Luwu try expressions: a function's error hint, from its declared one and the hint of an alias its return annotation is
// (`type Result<T> = T ! IoError` and `function read(): Result<string>`). The alias's hint is expanded with the arguments
// the return annotation gives it. `returns` is already resolved.
std::optional<TypeId> ConstraintGenerator::returnErrorHint(
    const ScopePtr& scope,
    AstTypePack* returns,
    std::optional<TypeId> declared,
    bool inTypeArguments
)
{
    AstTypeReference* ref = soleReturnReference(returns);
    if (!ref)
        return declared;

    std::optional<TypeFun> alias = ref->prefix ? scope->lookupImportedType(ref->prefix->value, ref->name.value) : scope->lookupType(ref->name.value);
    if (!alias || !alias->errorHint)
        return declared;

    TypeId hint = *alias->errorHint;
    TypeId* resolved = module->astResolvedTypes.find(ref);
    if (const PendingExpansionType* expansion = resolved ? get<PendingExpansionType>(follow(*resolved)) : nullptr)
    {
        hint = arena->addType(PendingExpansionType{expansion->prefix, expansion->name, expansion->typeArguments, expansion->packArguments});
        getMutable<PendingExpansionType>(hint)->errorHint = true;
        if (!inTypeArguments)
            addConstraint(scope, ref->location, TypeAliasExpansionConstraint{/* target */ hint});
    }

    if (!declared)
        return hint;

    return arena->addType(UnionType{{*declared, hint}});
}

void ConstraintGenerator::recordSkipPathTypes(const ScopePtr& skipScope, const AstStat* statement, const std::vector<DefId>& tested)
{
    std::vector<TypeId>& types = module->skipPathTypes[statement];
    for (DefId def : tested)
    {
        if (std::optional<TypeId> ty = skipScope->lookup(def))
            types.push_back(*ty);
    }
}

TypeId ConstraintGenerator::resolveReferenceType(
    const ScopePtr& scope,
    AstType* ty,
    AstTypeReference* ref,
    bool inTypeArguments,
    bool replaceErrorWithFresh
)
{
    TypeId result = nullptr;

    if (FFlag::DebugLuauMagicTypes)
    {
        if (ref->name == "_luau_ice")
            ice->ice("_luau_ice encountered", ty->location);
        else if (ref->name == "_luau_print")
        {
            if (ref->parameters.size != 1 || !ref->parameters.data[0].type)
            {
                reportError(ty->location, GenericError{"_luau_print requires one generic parameter"});
                module->astResolvedTypes[ty] = builtinTypes->errorType;
                return builtinTypes->errorType;
            }
            else
                return resolveType_(scope, ref->parameters.data[0].type, inTypeArguments);
        }
        else if (ref->name == "_luau_blocked_type")
        {
            return arena->addType(BlockedType{});
        }
    }

    // `class` is bound as the zero-parameter top type of all classes (GlobalTypes.cpp), so the
    // applied form `class<Cat>` can't be registered as an ordinary builtin type function without
    // clobbering that binding. Route it to the type function here and leave bare `class` alone.
    if (FFlag::LuwuClasses && !ref->prefix.has_value() && ref->name == "class" && ref->hasParameterList)
    {
        if (ref->parameters.size != 1 || !ref->parameters.data[0].type)
        {
            reportError(ty->location, GenericError{"class<T> requires exactly one type argument, the object type of a class"});
            module->astResolvedTypes[ty] = builtinTypes->errorType;
            return builtinTypes->errorType;
        }

        // Luwu Classes (rfcs/classes): `class<List>` for a generic class `List` is the generic class itself, the type
        // `List`'s own class value has, whose constructor infers `T`. `List` without its type arguments is no object
        // type, so the type function below can't produce it.
        if (std::optional<TypeId> genericClass = genericClassValueType(*scope, ref->parameters.data[0].type))
        {
            module->astResolvedTypes[ty] = *genericClass;
            return *genericClass;
        }

        // Resolved outside a type-argument context on purpose: the argument may itself be a generic
        // alias (`class<List<number>>`), and only the non-type-argument path queues the
        // TypeAliasExpansionConstraint that turns its PendingExpansionType into a real type. Without
        // that, the reducer below is handed a pending type nothing will ever expand.
        TypeId objectTy = resolveType_(scope, ref->parameters.data[0].type, /*inTypeArguments*/ false);

        // Luwu Traits (rfcs/classes/traits.md): `class<Trait>` is the class value of any class implementing the trait
        const ExternType* traitType = get<ExternType>(follow(objectTy));
        if (traitType && traitType->traitInfo && traitType->traitInfo->implementorClass)
        {
            module->astResolvedTypes[ty] = *traitType->traitInfo->implementorClass;
            return *traitType->traitInfo->implementorClass;
        }

        // createTypeFunctionInstance already queues the ReduceConstraint.
        return createTypeFunctionInstance(builtinTypes->typeFunctions->classFunc, {objectTy}, {}, scope, ty->location);
    }

    // Luwu Traits (rfcs/classes/traits.md): `trait<Trait>` is the trait value itself, `typeof(Trait)`
    if (FFlag::LuwuTraits && !ref->prefix.has_value() && ref->name == "trait" && ref->hasParameterList)
    {
        TypeId traitValueTy = builtinTypes->errorType;

        if (ref->parameters.size == 1 && ref->parameters.data[0].type)
        {
            TypeId objectTy = follow(resolveType_(scope, ref->parameters.data[0].type, /*inTypeArguments*/ false));
            const ExternType* traitType = get<ExternType>(objectTy);
            const Klass* klass = traitType && traitType->traitInfo && traitType->relation ? get_if<Klass>(&*traitType->relation) : nullptr;

            if (klass)
                traitValueTy = klass->ty;
        }

        if (traitValueTy == builtinTypes->errorType)
            reportError(ty->location, GenericError{"trait<T> requires exactly one type argument, a trait"});

        module->astResolvedTypes[ty] = traitValueTy;
        return traitValueTy;
    }
    // Luwu Classes (rfcs/classes): `object<C>` is the type of a class or trait value's objects, the inverse of
    // `class<T>`. Like `class`, bare `object` stays the top type, of all objects.
    if (FFlag::LuwuClasses && !ref->prefix.has_value() && ref->name == "object" && ref->hasParameterList)
    {
        if (ref->parameters.size != 1 || !ref->parameters.data[0].type)
        {
            reportError(ty->location, GenericError{"object<C> requires exactly one type argument, a class or trait value"});
            module->astResolvedTypes[ty] = builtinTypes->errorType;
            return builtinTypes->errorType;
        }

        // Outside a type-argument context for the same reason as `class<T>` above
        TypeId valueTy = resolveType_(scope, ref->parameters.data[0].type, /*inTypeArguments*/ false);
        return createTypeFunctionInstance(builtinTypes->typeFunctions->objectFunc, {valueTy}, {}, scope, ty->location);
    }

    // Luwu literal types: resolveParameterAnnotation has already resolved `B` and made the placeholder this stands for
    if (isLiteralTypeReference(*scope, ref))
    {
        if (pendingLiteral && pendingLiteral->ref == ref)
        {
            module->astResolvedTypes[ty] = pendingLiteral->placeholder;
            return pendingLiteral->placeholder;
        }

        reportError(ty->location, GenericError{literalNotSupportedHereMessage()});
        module->astResolvedTypes[ty] = builtinTypes->errorType;
        return builtinTypes->errorType;
    }

    // Luwu Integers (rfcs/integers.md): `integer<T>` is an integer of mode `T`, while bare `integer` stays every mode
    if (isIntegerWithMode(builtinTypes, *scope, ref))
        return resolveIntegerType(scope, ty, ref);

    std::optional<TypeFun> alias;
    // Luwu Nested Declarations (rfcs/nested-declarations.md): `Response.Success.Animal` is `Animal` in the prefix
    // `Response.Success`
    std::optional<AstName> prefix = ref->prefix;
    if (ref->qualifiers.size > 0)
        prefix = module->names->getOrAdd(ref->prefixKey().c_str());

    if (prefix.has_value())
    {
        alias = scope->lookupImportedType(prefix->value, ref->name.value);
    }
    else
    {
        alias = scope->lookupType(ref->name.value);
    }

    // Luwu try expressions: an alias with a hint only means something as a function's whole return type
    if (alias && alias->errorHint && ref != hintedAliasReturn)
        reportError(ty->location, GenericError{format("'%s' has an error hint, so it can only be a function's return type", ref->name.value)});

    if (alias.has_value())
    {
        // If the alias is not generic, we don't need to set up a blocked type and an instantiation constraint
        if (alias.has_value() && alias->typeParams.empty() && alias->typePackParams.empty() && !ref->hasAnyParameterList())
        {
            result = alias->type;
        }
        else
        {
            std::vector<TypeId> parameters;
            std::vector<TypePackId> packParameters;

            // a member type takes its outer types' parameters first
            std::vector<AstTypeOrPack> qualifiedParameters;
            for (const AstTypeOrPack& p : ref->allParameters(qualifiedParameters))
            {
                // We do not enforce the ordering of typeArguments vs. type packs here;
                // that is done in the parser.
                if (p.type)
                {
                    parameters.push_back(resolveType_(scope, p.type, /* inTypeArguments */ true));
                }
                else if (p.typePack)
                {
                    TypePackId tp = resolveTypePack_(scope, p.typePack, /*inTypeArguments*/ true);

                    // If we need more regular typeArguments, we can use single element type packs to fill those in
                    if (parameters.size() < alias->typeParams.size() && size(tp) == 1 && finite(tp) && first(tp))
                        parameters.push_back(*first(tp));
                    else
                        packParameters.push_back(tp);
                }
                else
                {
                    // This indicates a parser bug: one of these two pointers
                    // should be set.
                    LUAU_ASSERT(false);
                }
            }

            result = arena->addType(PendingExpansionType{prefix, ref->name, std::move(parameters), std::move(packParameters)});

            // If we're not in a type argument context, we need to create a constraint that expands this.
            // The dispatching of the above constraint will queue up additional constraints for nested
            // type function applications.
            if (!inTypeArguments)
                addConstraint(scope, ty->location, TypeAliasExpansionConstraint{/* target */ result});
        }
    }
    else
    {
        result = builtinTypes->errorType;
        if (replaceErrorWithFresh)
            result = freshType(scope, Polarity::Mixed);
    }

    // Luwu: only a reference that names a type function itself is unapplied (`local a: create_table` for `type function
    // create_table()`). Upstream reports any reference that resolves to an instance, which includes an alias of an applied
    // one: `type C = class<Box<number>>` then `local d: C`. Upstream's own type functions never reach that, because
    // `keyof<X>` and friends are expanded through a pending alias reference, while `class<X>` is an instance from the start.
    const TypeFunctionInstanceType* tfit = get<TypeFunctionInstanceType>(follow(result));
    if (tfit)
    {
        const bool namesTypeFunction = tfit->userFuncName && *tfit->userFuncName == ref->name;
        if (namesTypeFunction)
            reportError(ty->location, UnappliedTypeFunction{});
        addConstraint(scope, ty->location, ReduceConstraint{result});
    }

    if (auto genericType = getMutable<GenericType>(follow(result)))
        genericType->polarity = (genericType->polarity & Polarity::Mixed) | polarity;

    return result;
}

TypeId ConstraintGenerator::resolveIntegerType(const ScopePtr& scope, AstType* ty, AstTypeReference* ref)
{
    if (ref->parameters.size != 1 || !ref->parameters.data[0].type)
    {
        reportError(ty->location, GenericError{"integer<T> requires exactly one type argument, a mode such as \"u8\" or integer.u8"});
        module->astResolvedTypes[ty] = builtinTypes->errorType;
        return builtinTypes->errorType;
    }

    // Outside a type-argument context for the same reason as `class<T>`: `integer.Mode<"u8">` has to be expanded
    TypeId modeTy = follow(resolveType_(scope, ref->parameters.data[0].type, /*inTypeArguments*/ false));
    bool modeKnownLater = get<BlockedType>(modeTy) || get<PendingExpansionType>(modeTy) || get<TypeFunctionInstanceType>(modeTy);
    if (modeKnownLater)
        return createTypeFunctionInstance(builtinTypes->typeFunctions->integerFunc, {modeTy}, {}, scope, ty->location);

    std::optional<TypeId> integerTy = integerTypeWithMode(builtinTypes, *arena, modeTy);
    if (!integerTy)
    {
        reportError(ty->location, GenericError{format("%s isn't an integer mode; write one such as \"u8\" or integer.u8", toString(modeTy).c_str())});
        return builtinTypes->errorType;
    }
    return *integerTy;
}

TypeId ConstraintGenerator::integerLiteralType(AstExprConstantInteger* literal)
{
    bool knownMode = FFlag::DebugLuwuIntegers && literal->mode < kIntegerModeCount;
    return knownMode ? builtinTypes->integerModeTypes[literal->mode] : builtinTypes->integerType;
}

namespace
{
Polarity polarityOfAccess(AstTableAccess access, Polarity p)
{
    switch (access)
    {
    case AstTableAccess::Read:
        return p;
    case AstTableAccess::Write:
        return invert(p);
    case AstTableAccess::ReadWrite:
        return Polarity::Mixed;
    default:
        return Polarity::Unknown;
    }
}
} // namespace

TypeId ConstraintGenerator::resolveTableType(const ScopePtr& outerScope, AstType* ty, AstTypeTable* tab, bool inTypeArguments, bool replaceErrorWithFresh)
{
    TableType::Props props;
    std::optional<TableIndexer> indexer;
    std::vector<std::pair<Name, LiteralCheck>> literalFields;

    // Luwu Nested Declarations (rfcs/nested-declarations.md): a type alias's entries are its member types, prototyped with
    // it. Anywhere else, only the table's braces name its entries.
    ScopePtr scope = outerScope;
    bool hasLocalEntries = false;
    for (AstStatTypeAlias* entry : tab->declarations)
        hasLocalEntries |= !memberTypeDeclarations.contains(entry);

    if (ScopePtr* entryScope = tableEntryScopes.find(tab))
    {
        scope = *entryScope;
    }
    else if (hasLocalEntries)
    {
        scope = childScope(tab, outerScope);
        tableEntryScopes[tab] = scope;
        MemberTypeParent parent{scope, {}, {}, /* exported */ false};
        MemberTypeParents parents;

        for (AstStatTypeAlias* entry : tab->declarations)
            prototypeMemberType(scope, scope, "", parent, entry, /* exported */ false, scope, parents);
    }

    for (AstStatTypeAlias* entry : tab->declarations)
        resolveMemberType(entry);

    // Luwu Nested Declarations (rfcs/nested-declarations.md): a type alias's entries are its member types, prototyped with
    // it. Anywhere else, only the table's braces name its entries.
    ScopePtr scope = outerScope;
    bool hasLocalEntries = false;
    for (AstStatTypeAlias* entry : tab->declarations)
        hasLocalEntries |= !memberTypeDeclarations.contains(entry);

    if (ScopePtr* entryScope = tableEntryScopes.find(tab))
    {
        scope = *entryScope;
    }
    else if (hasLocalEntries)
    {
        scope = childScope(tab, outerScope);
        tableEntryScopes[tab] = scope;
        MemberTypeParent parent{scope, {}, {}, /* exported */ false};
        MemberTypeParents parents;

        for (AstStatTypeAlias* entry : tab->declarations)
            prototypeMemberType(scope, scope, "", parent, entry, /* exported */ false, scope, parents);
    }

    for (AstStatTypeAlias* entry : tab->declarations)
        resolveMemberType(entry);

    Polarity p = polarity;
    for (const AstTableProp& prop : tab->props)
    {
        Property& propRef = props[prop.name.value];

        // Set the polarity for the inner type
        polarity = polarityOfAccess(prop.access, p);

        TypeId propTy;
        if (FFlag::DebugLuwuLiteralTypes)
        {
            ResolvedAnnotation resolved = resolveLiteralCheckAnnotation(scope, prop.type, inTypeArguments, /* replaceErrorWithFresh */ false);
            propTy = resolved.type;
            if (resolved.check)
                literalFields.emplace_back(prop.name.value, *resolved.check);
        }
        else
            propTy = resolveType_(scope, prop.type, inTypeArguments);

        propRef.typeLocation = prop.location;

        // Luwu doc references: the comments around a field are the property's (Property::metadata), whatever its type. A
        // table or function type written out as the field's type is the field's own too, so it gets them as well (a value
        // of it keeps them when it leaves the table).
        propRef.metadata = declarationComments(prop.location);
        if (prop.type->is<AstTypeTable>() || prop.type->is<AstTypeFunction>())
            attachDeclarationComments(propTy, prop.location);

        // `@deprecated` on a field of a table type: the DeprecatedApi lint already reports on a
        // Property marked this way, so the attribute only has to reach it.
        applyDeprecatedAttribute(propRef, prop.attributes);

        switch (prop.access)
        {
        case AstTableAccess::ReadWrite:
            propRef.readTy = propTy;
            propRef.writeTy = propTy;
            break;
        case AstTableAccess::Read:
            propRef.readTy = propTy;
            break;
        case AstTableAccess::Write:
            propRef.writeTy = propTy;
            break;
        default:
            ice->ice("Unexpected property access " + std::to_string(int(prop.access)));
            break;
        }
    }

    if (AstTableIndexer* astIndexer = tab->indexer)
    {
        if (astIndexer->access == AstTableAccess::Read)
        {
            polarity = p;
            indexer = TableIndexer{
                resolveType_(scope, astIndexer->indexType, inTypeArguments),
                resolveType_(scope, astIndexer->resultType, inTypeArguments),
                /*isReadOnly*/ true
            };
        }
        else if (astIndexer->access == AstTableAccess::Write)
            reportError(astIndexer->accessLocation.value_or(Location{}), GenericError{"write keyword is illegal here"});
        else if (astIndexer->access == AstTableAccess::ReadWrite)
        {
            polarity = Polarity::Mixed;
            indexer = TableIndexer{
                resolveType_(scope, astIndexer->indexType, inTypeArguments),
                resolveType_(scope, astIndexer->resultType, inTypeArguments),
            };
        }
        else
            ice->ice("Unexpected property access " + std::to_string(int(astIndexer->access)));
    }

    polarity = p;


    TypeId tableTy = arena->addType(TableType{props, indexer, scope->level, scope.get(), TableState::Sealed});
    TableType* ttv = getMutable<TableType>(tableTy);

    ttv->definitionModuleName = module->name;
    ttv->definitionLocation = tab->location;
    ttv->literalFields = std::move(literalFields);

    return tableTy;
}

TypeId ConstraintGenerator::resolveFunctionType(
    const ScopePtr& scope,
    AstType* ty,
    AstTypeFunction* fn,
    bool inTypeArguments,
    bool replaceErrorWithFresh
)
{
    bool hasGenerics = fn->generics.size > 0 || fn->genericPacks.size > 0;
    ScopePtr signatureScope = nullptr;

    std::vector<TypeId> genericTypes;
    std::vector<TypePackId> genericTypePacks;

    // If we don't have generics, we do not need to generate a child scope
    // for the generic bindings to live on.
    if (hasGenerics)
    {
        signatureScope = childScope(fn, scope);

        std::vector<std::pair<Name, GenericTypeDefinition>> genericDefinitions = createGenerics(signatureScope, fn->generics);
        std::vector<std::pair<Name, GenericTypePackDefinition>> genericPackDefinitions = createGenericPacks(signatureScope, fn->genericPacks);

        for (const auto& [name, g] : genericDefinitions)
        {
            genericTypes.push_back(g.ty);
        }

        for (const auto& [name, g] : genericPackDefinitions)
        {
            genericTypePacks.push_back(g.tp);
        }
    }
    else
    {
        // To eliminate the need to branch on hasGenerics below, we say that
        // the signature scope is the parent scope if we don't have
        // generics.
        signatureScope = scope;
    }

    AstTypePackExplicit tempArgTypes{Location{}, fn->argTypes};

    Polarity p = polarity;
    polarity = invert(polarity);
    std::vector<FunctionType::LiteralParameter> literalParameters;
    TypePackId argTypes = nullptr;
    // Luwu literal types: a parameter annotated as one, or as an alias of one, which only resolving it tells apart
    if (FFlag::DebugLuwuLiteralTypes)
        argTypes = resolveParameterAnnotations(signatureScope, fn->argTypes, literalParameters, inTypeArguments, replaceErrorWithFresh);
    else
        argTypes = resolveTypePack_(signatureScope, &tempArgTypes, inTypeArguments, replaceErrorWithFresh);
    polarity = p;
    TypePackId returnTypes = resolveReturnTypePack(signatureScope, fn->returnTypes, inTypeArguments, replaceErrorWithFresh);

    // TODO: FunctionType needs a pointer to the scope so that we know
    // how to quantify/instantiate it.
    FunctionType ftv{TypeLevel{}, {}, {}, argTypes, returnTypes};
    // Luwu try expressions
    std::optional<TypeId> declaredHint;
    if (fn->errorHint)
        declaredHint = resolveType_(signatureScope, fn->errorHint, inTypeArguments, replaceErrorWithFresh);
    ftv.errorHint = returnErrorHint(signatureScope, fn->returnTypes, declaredHint, inTypeArguments);
    ftv.errorHintClosed = closesErrorHint(fn->errorHint);
    ftv.isCheckedFunction = fn->isCheckedFunction();
    ftv.literalParameters = std::move(literalParameters);
    AstAttr* deprecatedAttr = fn->getAttribute(AstAttr::Type::Deprecated);
    ftv.isDeprecatedFunction = deprecatedAttr != nullptr;
    if (deprecatedAttr)
    {
        ftv.deprecatedInfo = std::make_shared<AstAttr::DeprecatedInfo>(deprecatedAttr->deprecatedInfo());
    }


    // This replicates the behavior of the appropriate FunctionType
    // constructors.
    ftv.generics = std::move(genericTypes);
    ftv.genericPacks = std::move(genericTypePacks);

    ftv.argNames.reserve(fn->argNames.size);
    for (const auto& el : fn->argNames)
    {
        if (el)
        {
            const auto& [name, location] = *el;
            ftv.argNames.emplace_back(FunctionArgument{name.value, location});
        }
        else
            ftv.argNames.emplace_back(std::nullopt);
    }

    return arena->addType(std::move(ftv));
}

TypeId ConstraintGenerator::resolveType(
    const ScopePtr& scope,
    AstType* ty,
    bool inTypeArguments,
    bool replaceErrorWithFresh,
    Polarity initialPolarity
)
{
    // Reset the polarity
    polarity = initialPolarity;
    return resolveType_(scope, ty, inTypeArguments, replaceErrorWithFresh);
}

TypeId ConstraintGenerator::resolveType_(const ScopePtr& scope, AstType* ty, bool inTypeArguments, bool replaceErrorWithFresh)
{
    TypeId result = nullptr;

    if (auto ref = ty->as<AstTypeReference>())
    {
        result = resolveReferenceType(scope, ty, ref, inTypeArguments, replaceErrorWithFresh);
    }
    else if (auto tab = ty->as<AstTypeTable>())
    {
        result = resolveTableType(scope, ty, tab, inTypeArguments, replaceErrorWithFresh);
    }
    else if (auto fn = ty->as<AstTypeFunction>())
    {
        result = resolveFunctionType(scope, ty, fn, inTypeArguments, replaceErrorWithFresh);
    }
    else if (auto tof = ty->as<AstTypeTypeof>())
    {
        TypeId exprType = check(scope, tof->expr).ty;
        result = exprType;
    }
    else if (ty->is<AstTypeOptional>())
    {
        result = builtinTypes->nilType;
    }
    else if (auto unionAnnotation = ty->as<AstTypeUnion>())
    {
        if (unionAnnotation->types.size == 1)
            result = resolveType_(scope, unionAnnotation->types.data[0], inTypeArguments);
        else
        {
            std::vector<TypeId> parts;
            for (AstType* part : unionAnnotation->types)
            {
                parts.push_back(resolveType_(scope, part, inTypeArguments));
            }

            weakenUnknownMembers(unionAnnotation, parts);
            result = arena->addType(UnionType{std::move(parts)});
        }
    }
    else if (auto intersectionAnnotation = ty->as<AstTypeIntersection>())
    {
        if (intersectionAnnotation->types.size == 1)
            result = resolveType_(scope, intersectionAnnotation->types.data[0], inTypeArguments);
        else
        {
            std::vector<TypeId> parts;
            for (AstType* part : intersectionAnnotation->types)
            {
                parts.push_back(resolveType_(scope, part, inTypeArguments));
            }

            result = arena->addType(IntersectionType{std::move(parts)});
        }
    }
    else if (auto typeGroupAnnotation = ty->as<AstTypeGroup>())
    {
        result = resolveType_(scope, typeGroupAnnotation->type, inTypeArguments);
    }
    else if (auto boolAnnotation = ty->as<AstTypeSingletonBool>())
    {
        if (boolAnnotation->value)
            result = builtinTypes->trueType;
        else
            result = builtinTypes->falseType;
    }
    else if (auto stringAnnotation = ty->as<AstTypeSingletonString>())
    {
        result = arena->addType(SingletonType(StringSingleton{std::string(stringAnnotation->value.data, stringAnnotation->value.size)}));
    }
    else if (ty->is<AstTypeError>())
    {
        result = builtinTypes->errorType;
        if (replaceErrorWithFresh)
            result = freshType(scope, polarity);
    }
    else
    {
        LUAU_ASSERT(0);
        result = builtinTypes->errorType;
    }

    module->astResolvedTypes[ty] = result;
    return result;
}

TypePackId ConstraintGenerator::resolveTypePack(
    const ScopePtr& scope,
    AstTypePack* tp,
    bool inTypeArgument,
    bool replaceErrorWithFresh,
    Polarity initialPolarity
)
{
    polarity = initialPolarity;
    return resolveTypePack_(scope, tp, inTypeArgument, replaceErrorWithFresh);
}

TypePackId ConstraintGenerator::resolveTypePack_(const ScopePtr& scope, AstTypePack* tp, bool inTypeArgument, bool replaceErrorWithFresh)
{
    TypePackId result;
    if (auto expl = tp->as<AstTypePackExplicit>())
    {
        result = resolveTypePack_(scope, expl->typeList, inTypeArgument, replaceErrorWithFresh);
    }
    else if (auto var = tp->as<AstTypePackVariadic>())
    {
        TypeId ty = resolveType_(scope, var->variadicType, inTypeArgument, replaceErrorWithFresh);
        result = arena->addTypePack(TypePackVar{VariadicTypePack{ty}});
    }
    else if (auto gen = tp->as<AstTypePackGeneric>())
    {
        if (std::optional<TypePackId> lookup = scope->lookupPack(gen->genericName.value))
        {
            result = *lookup;
        }
        else
        {
            reportError(tp->location, UnknownSymbol{gen->genericName.value, UnknownSymbol::Context::Type});
            result = builtinTypes->errorTypePack;
        }
    }
    else
    {
        LUAU_ASSERT(0);
        result = builtinTypes->errorTypePack;
    }

    if (auto gtp = getMutable<GenericTypePack>(follow(result)))
    {
        // The initial polarity is unknown, so we flip that bit off
        // by saying that we are at most Mixed, and then add in the
        // polarity we're currently processing.
        gtp->polarity = (gtp->polarity & Polarity::Mixed) | polarity;
    }

    module->astResolvedTypePacks[tp] = result;
    return result;
}

TypePackId ConstraintGenerator::resolveTypePack_(const ScopePtr& scope, const AstTypeList& list, bool inTypeArguments, bool replaceErrorWithFresh)
{
    std::vector<TypeId> head;

    for (AstType* headTy : list.types)
    {
        head.push_back(resolveType_(scope, headTy, inTypeArguments, replaceErrorWithFresh));
    }

    std::optional<TypePackId> tail = std::nullopt;
    if (list.tailType)
    {
        tail = resolveTypePack_(scope, list.tailType, inTypeArguments, replaceErrorWithFresh);
    }

    return addTypePack(std::move(head), tail);
}

TypePackId ConstraintGenerator::resolveTypePack(
    const ScopePtr& scope,
    const AstTypeList& list,
    bool inTypeArguments,
    bool replaceErrorWithFresh,
    Polarity initialPolarity
)
{
    polarity = initialPolarity;
    return resolveTypePack_(scope, list, inTypeArguments, replaceErrorWithFresh);
}

std::vector<std::pair<Name, GenericTypeDefinition>> ConstraintGenerator::createGenerics(
    const ScopePtr& scope,
    AstArray<AstGenericType*> generics,
    bool useCache,
    bool addTypes
)
{
    std::vector<std::pair<Name, GenericTypeDefinition>> result;
    for (const auto* generic : generics)
    {
        TypeId genericTy = nullptr;

        if (auto it = scope->parent->typeAliasTypeParameters.find(generic->name.value);
            useCache && it != scope->parent->typeAliasTypeParameters.end())
        {
            genericTy = it->second;
        }
        else
        {
            genericTy = arena->addType(GenericType{scope.get(), generic->name.value, Polarity::None});
            scope->parent->typeAliasTypeParameters[generic->name.value] = genericTy;
        }

        std::optional<TypeId> defaultTy = std::nullopt;

        if (generic->defaultValue)
            defaultTy = arena->addType(BlockedType{});

        if (addTypes)
            scope->privateTypeBindings[generic->name.value] = TypeFun{genericTy};

        result.emplace_back(generic->name.value, GenericTypeDefinition{genericTy, defaultTy});
    }

    return result;
}

std::vector<std::pair<Name, GenericTypePackDefinition>> ConstraintGenerator::createGenericPacks(
    const ScopePtr& scope,
    AstArray<AstGenericTypePack*> generics,
    bool useCache,
    bool addTypes
)
{
    std::vector<std::pair<Name, GenericTypePackDefinition>> result;
    for (const auto* generic : generics)
    {
        TypePackId genericTy;

        if (auto it = scope->parent->typeAliasTypePackParameters.find(generic->name.value);
            useCache && it != scope->parent->typeAliasTypePackParameters.end())
            genericTy = it->second;
        else
        {
            genericTy = arena->addTypePack(TypePackVar{GenericTypePack{scope.get(), generic->name.value, Polarity::None}});
            scope->parent->typeAliasTypePackParameters[generic->name.value] = genericTy;
        }

        std::optional<TypePackId> defaultTy = std::nullopt;

        if (generic->defaultValue)
            defaultTy = arena->addTypePack(BlockedTypePack{});

        if (addTypes)
            scope->privateTypePackBindings[generic->name.value] = genericTy;

        result.emplace_back(generic->name.value, GenericTypePackDefinition{genericTy, defaultTy});
    }

    return result;
}

Inference ConstraintGenerator::flattenPack(const ScopePtr& scope, Location location, InferencePack pack)
{
    const auto& [tp, refinements] = pack;
    RefinementId refinement = nullptr;
    if (!refinements.empty())
        refinement = refinements[0];

    if (auto f = first(tp))
        return Inference{*f, refinement};

    TypeId typeResult = arena->addType(BlockedType{});
    auto c = addConstraint(scope, location, UnpackConstraint{{typeResult}, tp});
    getMutable<BlockedType>(typeResult)->setOwner(c);

    return Inference{typeResult, refinement};
}

void ConstraintGenerator::reportError(Location location, TypeErrorData err)
{
    errors.emplace_back(location, module->name, std::move(err));
    if (logger)
        logger->captureGenerationError(errors.back());
}

void ConstraintGenerator::reportCodeTooComplex(Location location)
{
    errors.emplace_back(location, module->name, CodeTooComplex{});
    if (logger)
        logger->captureGenerationError(errors.back());

    recursionLimitMet = true;
}

TypeId ConstraintGenerator::makeUnion(const ScopePtr& scope, Location location, TypeId lhs, TypeId rhs)
{
    if (get<NeverType>(follow(lhs)))
        return rhs;
    if (get<NeverType>(follow(rhs)))
        return lhs;

    TypeId result = simplifyUnion(scope, location, lhs, rhs);
    if (is<UnionType>(follow(result)))
        unionsToSimplify.push_back(result);
    return result;
}

TypeId ConstraintGenerator::makeUnion(std::vector<TypeId> options)
{
    UnionBuilder ub{arena, builtinTypes};
    ub.reserve(options.size());

    for (auto option : options)
        ub.add(option);

    TypeId unionTy = ub.build();

    if (is<UnionType>(unionTy))
        unionsToSimplify.push_back(unionTy);

    return unionTy;
}

TypeId ConstraintGenerator::makeIntersect(const ScopePtr& scope, Location location, TypeId lhs, TypeId rhs)
{
    TypeId resultType = createTypeFunctionInstance(builtinTypes->typeFunctions->intersectFunc, {lhs, rhs}, {}, scope, location);

    return resultType;
}

struct GlobalPrepopulator : AstVisitor
{
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a pattern is checked as what it means in plain code
    bool visitsPatternChecks() const override
    {
        return true;
    }

    const NotNull<Scope> globalScope;
    const NotNull<TypeArena> arena;
    const NotNull<const DataFlowGraph> dfg;

    DenseHashSet<AstName> uninitializedGlobals{{}};

    GlobalPrepopulator(NotNull<Scope> globalScope, NotNull<TypeArena> arena, NotNull<const DataFlowGraph> dfg)
        : globalScope(globalScope)
        , arena(arena)
        , dfg(dfg)
    {
    }

    bool visit(AstExprGlobal* global) override
    {
        if (auto ty = globalScope->lookup(global->name))
        {
            DefId def = dfg->getDef(global);
            globalScope->lvalueTypes[def] = *ty;
        }

        return true;
    }

    bool visit(AstStatAssign* assign) override
    {
        for (const Luau::AstExpr* expr : assign->vars)
        {
            if (const AstExprGlobal* g = expr->as<AstExprGlobal>())
            {
                if (!globalScope->lookup(g->name))
                    globalScope->globalsToWarn.insert(g->name.value);

                if (globalScope->bindings.find(g->name) == globalScope->bindings.end())
                {
                    TypeId bt = arena->addType(BlockedType{});
                    uninitializedGlobals.insert(g->name);
                    globalScope->bindings[g->name] = Binding{bt, g->location};
                }
            }
        }

        return true;
    }

    bool visit(AstStatFunction* function) override
    {
        if (AstExprGlobal* g = function->name->as<AstExprGlobal>())
        {
            TypeId bt = arena->addType(BlockedType{});
            uninitializedGlobals.insert(g->name);
            globalScope->bindings[g->name] = Binding{bt};
        }

        return true;
    }

    bool visit(AstType*) override
    {
        return true;
    }

    bool visit(class AstTypePack* node) override
    {
        return true;
    }
};

void ConstraintGenerator::prepopulateGlobalScopeForFragmentTypecheck(const ScopePtr& globalScope, const ScopePtr& resumeScope, AstStatBlock* program)
{
    // Handle type function globals as well, without preparing a module scope since they have a separate environment
    GlobalPrepopulator tfgp{NotNull{typeFunctionRuntime->rootScope.get()}, arena, dfg};
    program->visit(&tfgp);

    for (auto name : tfgp.uninitializedGlobals)
        uninitializedGlobals.insert(name);
}

void ConstraintGenerator::prepopulateGlobalScope(const ScopePtr& globalScope, AstStatBlock* program)
{
    GlobalPrepopulator gp{NotNull{globalScope.get()}, arena, dfg};

    if (prepareModuleScope)
        prepareModuleScope(module->name, globalScope);

    program->visit(&gp);

    for (auto name : gp.uninitializedGlobals)
        uninitializedGlobals.insert(name);

    // Handle type function globals as well, without preparing a module scope since they have a separate environment
    GlobalPrepopulator tfgp{NotNull{typeFunctionRuntime->rootScope.get()}, arena, dfg};
    program->visit(&tfgp);

    for (auto name : tfgp.uninitializedGlobals)
        uninitializedGlobals.insert(name);
}

// Luwu Declare Statements (rfcs/declare-statements.md): a declaration outside a definition file declares a global for
// its own file only. Upstream only has definition files, whose declarations become globals for every module
// (`declaredGlobals`, persisted by the Frontend).
bool ConstraintGenerator::declaresFileGlobals() const
{
    return FFlag::LuwuDeclareStatements && module->mode != Mode::Definition;
}

// A declaration applies to the whole file, including code above it, so its name is bound before anything is visited.
// Its type isn't resolved yet (a type alias it names may come later in the file), so it starts as a placeholder that
// bindDeclaration fills in. The parser only accepts declarations at the top level and in `do` blocks there.
void ConstraintGenerator::hoistDeclarations(AstStatBlock* block)
{
    for (AstStat* stat : block->body)
    {
        if (AstStatBlock* inner = stat->as<AstStatBlock>())
        {
            hoistDeclarations(inner);
            continue;
        }

        AstName name;
        Location location;
        if (AstStatDeclareGlobal* global = stat->as<AstStatDeclareGlobal>())
        {
            name = global->name;
            location = global->location;
        }
        else if (AstStatDeclareFunction* function = stat->as<AstStatDeclareFunction>())
        {
            name = function->name;
            location = function->location;
        }
        else
            continue;

        // A second declaration of a name is a parse error; the first one keeps the placeholder.
        if (hoistedDeclarations.contains(name))
            continue;

        TypeId placeholder = arena->addType(BlockedType{});
        hoistedDeclarations[name] = placeholder;
        rootScope->bindings[name] = Binding{placeholder, location};
    }
}

void ConstraintGenerator::collectNestedTypeDeclarations(AstStatBlock* block, std::vector<AstStat*>& out)
{
    for (AstStat* stat : block->body)
    {
        if (AstStatBlock* inner = stat->as<AstStatBlock>())
            collectNestedTypeDeclarations(inner, out);
        else if (stat->is<AstStatDeclareExternType>() || stat->is<AstStatDeclareClass>())
            out.push_back(stat);
    }
}

// Upstream binds every extern type as exported: a definition file's exported types become global types. Outside
// definition files an extern type is scoped like a type alias, private unless it is declared `export`.
std::unordered_map<Name, TypeFun>& ConstraintGenerator::externTypeBindings(Scope& scope, const AstStatDeclareExternType* declaration)
{
    if (declaresFileGlobals() && !declaration->exportLocation)
        return scope.privateTypeBindings;

    return scope.exportedTypeBindings;
}

void ConstraintGenerator::bindDeclaration(AstName name, TypeId declaredTy)
{
    TypeId* placeholder = hoistedDeclarations.find(name);
    if (!placeholder)
        return;

    auto blocked = get<BlockedType>(*placeholder);
    if (!blocked || blocked->getOwner())
        return;

    // `declare x: typeof(x)` resolves to the placeholder itself.
    if (follow(declaredTy) == *placeholder)
        declaredTy = builtinTypes->errorType;

    emplaceType<BoundType>(asMutable(*placeholder), declaredTy);
}

bool ConstraintGenerator::recordPropertyAssignment(TypeId ty)
{
    DenseHashSet<TypeId> seen{nullptr};
    VecDeque<TypeId> queue;

    queue.push_back(ty);

    bool incremented = false;

    while (!queue.empty())
    {
        const TypeId t = follow(queue.front());
        queue.pop_front();

        if (seen.find(t))
            continue;
        seen.insert(t);

        if (auto tt = getMutable<TableType>(t); tt && tt->state == TableState::Unsealed)
        {
            tt->remainingProps += 1;
            incremented = true;
        }
        else if (auto mt = get<MetatableType>(t))
            queue.push_back(mt->table);
        else if (TypeIds* localDomain = localTypes.find(t))
        {
            for (TypeId domainTy : *localDomain)
                queue.push_back(domainTy);
        }
        else if (auto ut = get<UnionType>(t))
        {
            for (TypeId part : ut)
                queue.push_back(part);
        }
    }

    return incremented;
}

void ConstraintGenerator::recordInferredBinding(AstLocal* local, TypeId ty)
{
    if (InferredBinding* ib = inferredBindings.find(local))
        ib->types.insert(ty);
}

void ConstraintGenerator::fillInInferredBindings(const ScopePtr& globalScope, AstStatBlock* block)
{
    for (const auto& [symbol, p] : inferredBindings)
    {
        const auto& [scope, location, types] = p;

        std::vector<TypeId> tys(types.begin(), types.end());
        if (tys.size() == 1)
            scope->bindings[symbol] = Binding{tys.front(), location};
        else
        {
            TypeId ty = makeUnion(std::move(tys));
            scope->bindings[symbol] = Binding{ty, location};
        }
    }
}

std::vector<std::optional<TypeId>> ConstraintGenerator::getExpectedCallTypesForFunctionOverloads(const TypeId fnType)
{
    std::vector<TypeId> funTys;
    if (auto it = get<IntersectionType>(follow(fnType)))
    {
        for (TypeId intersectionComponent : it)
        {
            funTys.push_back(intersectionComponent);
        }
    }

    std::vector<std::optional<TypeId>> expectedTypes;
    // For a list of functions f_0 : e_0 -> r_0, ... f_n : e_n -> r_n,
    // emit a list of arguments that the function could take at each position
    // by unioning the arguments at each place
    auto assignOption = [this, &expectedTypes](size_t index, TypeId ty)
    {
        if (index == expectedTypes.size())
        {
            expectedTypes.emplace_back(ty);
        }
        else if (ty)
        {
            auto& el = expectedTypes[index];

            if (!el)
                el = ty;
            else
            {
                std::vector<TypeId> result = reduceUnion({*el, ty});
                if (result.empty())
                    el = builtinTypes->neverType;
                else if (result.size() == 1)
                    el = result[0];
                else
                    el = makeUnion(std::move(result));
            }
        }
    };

    for (const TypeId overload : funTys)
    {
        if (const FunctionType* ftv = get<FunctionType>(follow(overload)))
        {
            auto [argsHead, argsTail] = flatten(ftv->argTypes);
            size_t start = ftv->hasSelf ? 1 : 0;
            size_t index = 0;
            for (size_t i = start; i < argsHead.size(); ++i)
                assignOption(index++, argsHead[i]);
            if (argsTail)
            {
                argsTail = follow(*argsTail);
                if (const VariadicTypePack* vtp = get<VariadicTypePack>(*argsTail))
                {
                    while (index < funTys.size())
                        assignOption(index++, vtp->ty);
                }
            }
        }
    }

    // TODO vvijay Feb 24, 2023 apparently we have to demote the typeArguments here?

    return expectedTypes;
}

TypeId ConstraintGenerator::createTypeFunctionInstance(
    const TypeFunction& function,
    std::vector<TypeId> typeArguments,
    std::vector<TypePackId> packArguments,
    const ScopePtr& scope,
    Location location
)
{
    TypeId result = arena->addTypeFunction(function, std::move(typeArguments), std::move(packArguments));
    addConstraint(scope, location, ReduceConstraint{result});
    return result;
}

TypeId ConstraintGenerator::simplifyUnion(const ScopePtr& scope, Location location, TypeId left, TypeId right)
{
    return ::Luau::simplifyUnion(builtinTypes, arena, left, right).result;
}

void ConstraintGenerator::updateRValueRefinements(const ScopePtr& scope, DefId def, TypeId ty) const
{
    updateRValueRefinements(scope.get(), def, ty);
}

void ConstraintGenerator::updateRValueRefinements(Scope* scope, DefId def, TypeId ty) const
{
    scope->rvalueRefinements[def] = ty;
    if (auto sym = dfg->getSymbolFromDef(def))
        scope->refinements[*sym] = ty;
}


} // namespace Luau
