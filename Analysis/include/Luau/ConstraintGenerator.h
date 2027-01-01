// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Ast.h"
#include "Luau/Constraint.h"
#include "Luau/ConstraintGraph.h"
#include "Luau/ConstraintSet.h"
#include "Luau/ControlFlow.h"
#include "Luau/ControlFlowGraph.h"
#include "Luau/DataFlowGraph.h"
#include "Luau/HashUtil.h"
#include "Luau/InsertionOrderedMap.h"
#include "Luau/Module.h"
#include "Luau/ModuleResolver.h"
#include "Luau/NotNull.h"
#include "Luau/Polarity.h"
#include "Luau/Refinement.h"
#include "Luau/Set.h"
#include "Luau/Symbol.h"
#include "Luau/TraitResolver.h"
#include "Luau/TypeFwd.h"
#include "Luau/TypeIds.h"
#include "Luau/TypeStateMap.h"
#include "Luau/TypeUtils.h"

#include <memory>
#include <vector>

namespace Luau
{

struct Scope;
using ScopePtr = std::shared_ptr<Scope>;

struct DcrLogger;
struct TypeFunctionRuntime;

struct Inference
{
    TypeId ty = nullptr;
    RefinementId refinement = nullptr;

    Inference() = default;

    explicit Inference(TypeId ty, RefinementId refinement = nullptr)
        : ty(ty)
        , refinement(refinement)
    {
    }
};

struct InferencePack
{
    TypePackId tp = nullptr;
    std::vector<RefinementId> refinements;

    InferencePack() = default;

    explicit InferencePack(TypePackId tp, const std::vector<RefinementId>& refinements = {})
        : tp(tp)
        , refinements(refinements)
    {
    }
};

struct Checkpoint
{
    size_t offset = 0;
};

// Luwu Traits (rfcs/classes/traits.md): the types of the members a class or trait declares. There's a map for each
// kind of reader because members with different readers may share a name.
struct ClassMemberTypes
{
    // members objects read, and in a class the ones tags read
    DenseHashMap<AstName, TypeId> onObjects{AstName{""}};
    // Luwu Tags (rfcs/tags.md): a trait's members that tags read and objects don't
    DenseHashMap<AstName, TypeId> onTags{AstName{""}};
    // `static` and `own` members
    DenseHashMap<AstName, TypeId> onValue{AstName{""}};
    // `inherit(traits)` members
    DenseHashMap<AstName, TypeId> onTraits{AstName{""}};
    // a trait's scoped members
    DenseHashMap<AstName, TypeId> scoped{AstName{""}};

    // The map that has the type of a member with these modifiers
    DenseHashMap<AstName, TypeId>& mapFor(const AstClassMemberModifiers& modifiers);
};

struct ClassDeclRecord
{
    TypeId ty = nullptr;
    ClassMemberTypes memberTypes;
    // The type of the class's constructor (the `__call` metamethod on the
    // class value). Blocked until `__init`'s signature is known, if the class
    // defines `__init` or a primary constructor; otherwise resolved eagerly to
    // the default POD constructor's type.
    TypeId ctorTy = nullptr;

    // Luwu Classes (rfcs/classes): the `__init` a primary constructor implies. Blocked until the
    // parameters' annotations have been resolved, alongside ctorTy. Null when the class has no
    // primary constructor -- a POD class's `__init` is resolved eagerly, and an explicit one is a
    // member like any other.
    TypeId primaryInitTy = nullptr;

    // The class's own generics (e.g. the `T` in `class Box<T> ... end`), under
    // LuwuGenericNominals. Empty for non-generic classes.
    // Luwu Nested Declarations (rfcs/nested-declarations.md): a nested class's start with the generics of the classes
    // it's declared in, `outerTypeParamCount` of them. Its own come after.
    std::vector<GenericTypeDefinition> typeParams;
    std::vector<GenericTypePackDefinition> typePackParams;

    // Luwu Classes (rfcs/classes): for a generic class, the type of each instance method as read
    // through the class value, blocked until the method is generalized (see GeneralizationConstraint).
    // A non-generic class shares the instance member's type instead. Keyed by the method's function: a method only objects
    // read may share its name.
    DenseHashMap<const AstExprFunction*, TypeId> classValueMethodTypes{nullptr};

    // Luwu Traits (rfcs/classes/traits.md): the types of the class or trait value's own metamethods (`function
    // __tostring(Self)`), which are in the value's metatable rather than members
    DenseHashMap<AstName, TypeId> valueMetamethodTypes{AstName{""}};

    // Luwu Traits (rfcs/classes/traits.md): the members the class or trait declares, by name
    AstClassMemberIndex members;

    // Luwu Declare Statements (rfcs/declare-statements.md): a declaration (`class type`, `declare class`), whose methods
    // may annotate `self`
    bool declared = false;

    size_t outerTypeParamCount = 0;
    size_t outerTypePackParamCount = 0;

    // Luwu Tags (rfcs/tags.md): for the `with` body of one tag, that tag's type. Null for every other declaration.
    TypeId bodyOfTag = nullptr;
    // the type of `Self` in that body's class methods (`function make(Self)`): the constructor, or the tag when it holds nothing
    TypeId bodyOfTagValue = nullptr;

    // the type of `self` in the declaration's functions
    TypeId selfType() const
    {
        return bodyOfTag ? bodyOfTag : ty;
    }

    // the generics the class declares, without its outer classes'
    std::vector<GenericTypeDefinition> ownTypeParams() const;
    std::vector<GenericTypePackDefinition> ownTypePackParams() const;
};

struct ConstraintGenerator final : TraitConstraints
{
    // A list of all the scopes in the module. This vector holds ownership of the
    // scope pointers; the scopes themselves borrow pointers to other scopes to
    // define the scope hierarchy.
    std::vector<std::pair<Location, ScopePtr>> scopes;

    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): the `do` expressions being checked, innermost last. `outer` is the
    // scope the expression is checked in; `gives` collects the type of each `give` in its block. `exitScopes` lists each
    // scope a `give` leaves through once, and `exitScopeSet` holds the same scopes for lookups.
    struct GiveContext
    {
        Scope* outer;
        std::optional<TypeId> expectedType;
        std::vector<TypeId> gives;
        std::vector<Scope*> exitScopes;
        DenseHashSet<Scope*> exitScopeSet{nullptr};
    };
    std::vector<GiveContext> giveContexts;

    // The scopes of an if-else expression's `then` and `else`, with the types its condition narrows
    struct ConditionScopes
    {
        ScopePtr thenScope;
        ScopePtr elseScope;
    };
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the scopes of each AstExprIfElse::conditionOwner. The
    // values of the if-else expressions that repeat its condition are checked in them, so each condition narrows once.
    DenseHashMap<const AstExprIfElse*, ConditionScopes> conditionOwnerScopes{nullptr};
    // The scope of each AstExprDo::declarationOwner, which holds the hidden local that the later `do`s read
    DenseHashMap<const AstExprDo*, ScopePtr> declarationOwnerScopes{nullptr};

    // Luwu try expressions: the scope around the outermost `try` being checked, or null
    Scope* tryScope = nullptr;

    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): for `x or return` and `x and return`, keyed by the right operand, what
    // holds when the expression completes: `x`'s truthiness refinement, or its negation after `and`. A statement whose
    // whole value (or a declaration's or assignment's value) is such an expression applies it to the code after it
    // (applyOrLeaveRefinements).
    DenseHashMap<const AstExpr*, RefinementId> orLeaveRefinements{nullptr};
    // Luwu ok operators: the ok part of the left side of each `x ? <leave>`, which `x` has once the guard passes
    DenseHashMap<const AstExprOkCoalesce*, TypeId> okLeaveTypes{nullptr};
    void applyOrLeaveRefinements(const ScopePtr& scope, const AstArray<AstExpr*>& values);

    // Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): the comprehensions being checked, innermost last. The
    // expected key and value types come from an annotation; the item's types are collected when there is none.
    struct ComprehensionContext
    {
        std::optional<TypeId> expectedKey;
        std::optional<TypeId> expectedValue;
        std::optional<TypeId> keyType;
        std::optional<TypeId> valueType;
    };
    std::vector<ComprehensionContext> comprehensionContexts;

    ModulePtr module;
    NotNull<BuiltinTypes> builtinTypes;
    const NotNull<TypeArena> arena;
    // The root scope of the module we're generating constraints for.
    // This is null when the CG is initially constructed.
    Scope* rootScope;

    TypeContext typeContext = TypeContext::Default;

    struct InferredBinding
    {
        Scope* scope;
        Location location;
        TypeIds types;
    };

    // Some locals have multiple type states.  We wish for Scope::bindings to
    // map each local name onto the union of every type that the local can have
    // over its lifetime, so we use this map to accumulate the set of types it
    // might have.
    //
    // See the functions recordInferredBinding and fillInInferredBindings.
    DenseHashMap<Symbol, InferredBinding> inferredBindings{{}};

    // Remove constraints, freeTypes, and scopeToFunction with DebugLuauCyclicRequireTypeInference: these move to ConstraintGraph (cgraph).
    // Constraints that go straight to the solver.
    std::vector<ConstraintPtr> constraints;

    // The set of all free types introduced during constraint generation.
    TypeIds freeTypes;

    // Map a function's signature scope back to its signature type.
    DenseHashMap<Scope*, TypeId> scopeToFunction{nullptr};
    // Luwu Destructuring (rfcs/destructuring.md): the type of each position read (`b.1`) the first time it's checked,
    // by its definition (applyRefinements)
    DenseHashMap<const Def*, TypeId> positionReadTypes{nullptr};
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the type each refined definition had before its first
    // refinement (recordPatternSubject)
    DenseHashMap<const Def*, TypeId> unrefinedTypes{nullptr};

    // Luwu try expressions: the failures that the functions being checked raise with `error`, innermost last.
    // checkFunctionBody joins a function's onto its error hint.
    struct RaisedErrors
    {
        // the function's `! E` hint: its body's errors are checked against it instead of joining it
        std::optional<TypeId> declared;
        std::vector<TypeId> types;
    };
    std::vector<RaisedErrors> raisedErrors;

    // Luwu ok operators: for each chain being checked, innermost last, the types its failed steps give
    std::vector<std::vector<TypeId>> okChainFallbacks;

    // The private scope of type aliases for which the type parameters belong to.
    DenseHashMap<const AstStatTypeAlias*, ScopePtr> astTypeAliasDefiningScopes{nullptr};

    // The private scope of an extern type declaration, used to resolve type references
    // (e.g. a generic method's own type parameters) within its body. See LuwuExternTypeUseDefinitionScope.
    DenseHashMap<const AstStatDeclareExternType*, ScopePtr> astExternTypeDefiningScopes{nullptr};

    // The classes and traits of the blocks prototyped so far
    struct ClassDeclarations
    {
        DenseHashMap<Symbol, AstStatClass*> bySymbol{Symbol{}};
        DenseHashMap<const AstStatClass*, ScopePtr> definingScopes{nullptr};
    };
    ClassDeclarations classDeclarations;

    // Luwu Nested Declarations (rfcs/nested-declarations.md): a member type (a table type's `type Slot = T` entry, a
    // dotted `type Response.Success = T` or a class's `type UserId = T`), prototyped with the block's other types and
    // resolved where it's written (resolveMemberType)
    struct MemberTypeDeclaration
    {
        // `Response.Success`
        std::string qualifiedName;
        // a BlockedType until resolveMemberType binds it
        TypeId type = nullptr;
        // the outer types' parameters come first, then the parameters the member declares
        std::vector<GenericTypeDefinition> typeParams;
        std::vector<GenericTypePackDefinition> typePackParams;
        std::vector<GenericTypeDefinition> ownTypeParams;
        std::vector<GenericTypePackDefinition> ownTypePackParams;
        bool resolved = false;
    };
    DenseHashMap<const AstStatTypeAlias*, MemberTypeDeclaration> memberTypeDeclarations{nullptr};

    // Luwu Nested Declarations (rfcs/nested-declarations.md): a type that may have member types, while a block's types
    // are prototyped (prototypeMemberTypes)
    struct MemberTypeParent
    {
        ScopePtr defnScope;
        std::vector<GenericTypeDefinition> typeParams;
        std::vector<GenericTypePackDefinition> typePackParams;
        bool exported = false;
    };
    using MemberTypeParents = std::unordered_map<std::string, MemberTypeParent>;
    // Luwu Nested Declarations (rfcs/nested-declarations.md): the scope where a table type outside a type alias names its
    // entries (resolveTableType)
    DenseHashMap<const AstTypeTable*, ScopePtr> tableEntryScopes{nullptr};

    // Luwu Classes (rfcs/classes): names bound by a class declaration. `checkGlobal` resolves a
    // class referenced past a control-flow join by its binding, and must not do that for any other
    // global: see the comment there.
    DenseHashSet<AstName> classGlobalNames{AstName{}};

    // Luwu: what the `return` statements of a function whose return type is inferred from them give
    struct ReturnShape
    {
        // Positions where a `return` gives `x :: any` and another gives a value of its own. There the cast is left out
        // of the join. Where only casts give a value, the value is `any`.
        std::vector<bool> ignoredAnyCasts;
    };

    // Luwu: by return pack, the shape of each function whose return type is inferred from its `return` statements
    DenseHashMap<TypePackId, ReturnShape> inferredReturnShapes{nullptr};

    // Luwu Declare Statements (rfcs/declare-statements.md): the placeholder type of each global a non-definition
    // module declares. The whole file sees a declaration, so hoistDeclarations binds these before any code is
    // visited, and the declaration's visit binds its placeholder to the declared type.
    DenseHashMap<AstName, TypeId> hoistedDeclarations{AstName{}};

    // Luwu exhaustive fallthrough: each statement that can end a function's body by running none of its branches. An
    // `if` without an `else` maps to the `if` that starts its `elseif` chain. Only these record their skip path's types
    // (Module::skipPathTypes).
    DenseHashMap<const AstStat*, const AstStatIf*> tailBranches{nullptr};

    NotNull<const DataFlowGraph> dfg;
    RefinementArena refinementArena;

    int recursionCount = 0;

    // It is pretty uncommon for constraint generation to itself produce errors, but it can happen.
    std::vector<TypeError> errors;

    // Needed to be able to enable error-suppression preservation for immediate refinements.
    NotNull<Normalizer> normalizer;

    // Needed to register all available type functions for execution at later stages.
    NotNull<TypeFunctionRuntime> typeFunctionRuntime;
    DenseHashMap<const AstStatTypeFunction*, ScopePtr> astTypeFunctionEnvironmentScopes{nullptr};

    // Luwu collections: an empty `Vec()` or `VecDeque()` whose local's next use is a push takes its element type from
    // that push (findFirstPushes), the way the runtime fixes it from the first value. The constructor call's element
    // type, bound by the push.
    DenseHashMap<const AstExprCall*, TypeId> firstPushElementTypes{nullptr};
    struct FirstPush
    {
        TypeId elementType;
        // Which argument of the push holds the value
        size_t valueIndex;
    };
    DenseHashMap<const AstExprCall*, FirstPush> firstPushes{nullptr};

    // Needed to resolve modules to make 'require' import types properly.
    NotNull<ModuleResolver> moduleResolver;
    // Occasionally constraint generation needs to produce an ICE.
    const NotNull<InternalErrorReporter> ice;

    ScopePtr globalScope;
    ScopePtr typeFunctionScope;

    std::function<void(const ModuleName&, const ScopePtr&)> prepareModuleScope;
    std::vector<RequireCycle> requireCycles;

    // Luwu: keeps insertion order. Each blocked type in it is bound to a union that can hold the others. Upstream binds
    // them ordered by the addresses of the types.
    InsertionOrderedMap<TypeId, TypeIds> localTypes;

    DenseHashMap<AstExpr*, Inference> inferredExprCache{nullptr};

    DenseHashMap<AstLocal*, std::unique_ptr<ClassDeclRecord>> classDeclRecords{nullptr};
    // Luwu Traits (rfcs/classes/traits.md): the functions of traits whose `Self` isn't the value of an implementing class
    struct TraitValueFunctions
    {
        // Only the traits needing the declaring one get these (`inherit(traits)` without `classes`). `Self` is `trait<Trait>`
        // (TraitInfo::implementorTrait).
        DenseHashSet<AstExprFunction*> forTraitsOnly{nullptr};
        // `own` functions. `Self` is the value of the declaring trait.
        DenseHashSet<AstExprFunction*> own{nullptr};
    };
    TraitValueFunctions traitValueFunctions;
    // Luwu Destructuring (rfcs/destructuring.md): locals bindImportedTypes gave an imported type
    DenseHashSet<const AstLocal*> importedTypeLocals{nullptr};

    DcrLogger* logger;

    // Luwu Nested Declarations (rfcs/nested-declarations.md): locals like `const Entry = lib.Entry`. The types nested in the
    // class, trait, or enum they hold are imported under the local's name.
    DenseHashSet<const AstLocal*> memberTypeLocals{nullptr};

    bool recursionLimitMet = false;

    // Luwu: the module's comments, for the `comments` metadata of the types it declares (attachDeclarationComments)
    const std::vector<SourceComment>* sourceComments = nullptr;

    // True when `run` stopped partway through the module because of a recursion limit. Some of the module's types can then never be solved.
    bool hitRecursionLimitException = false;

    NotNull<ConstraintGraph> cgraph;

    CFG::TypeStateMap* typestate = nullptr;
    ConstraintGenerator(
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
        CFG::TypeStateMap* typestate = nullptr
    );

    ConstraintSet run(AstStatBlock* block);
    ConstraintSet runOnFragment(const ScopePtr& resumeScope, AstStatBlock* block);

    /**
     * The entry point to the ConstraintGenerator. This will construct a set
     * of scopes, constraints, and free types that can be solved later.
     * @param block the root block to generate constraints for.
     */
    void visitModuleRoot(AstStatBlock* block);

    void visitFragmentRoot(const ScopePtr& resumeScope, AstStatBlock* block);

private:
    struct InteriorFreeTypes
    {
        std::vector<TypeId> types;
        std::vector<TypePackId> typePacks;
    };

    std::vector<InteriorFreeTypes> interiorFreeTypes;

    std::vector<TypeId> unionsToSimplify;

    Set<AstName> uninitializedGlobals{{}};

    Polarity polarity = Polarity::None;

    DenseHashMap<std::pair<TypeId, std::string>, TypeId, PairHash<TypeId, std::string>> propIndexPairsSeen{{nullptr, ""}};

    // Luwu: the unsolved type found in each type function instance and union that applyRefinements searched, or null
    // if it has none
    DenseHashMap<TypeId, TypeId> simplificationBlockers{nullptr};

    // Used to keep track of when we are inside a large table and should
    // opt *not* to do type inference for singletons.
    size_t largeTableDepth = 0;

    /**
     * Fabricates a new free type belonging to a given scope.
     * @param scope the scope the free type belongs to.
     */
    TypeId freshType(const ScopePtr& scope, Polarity polarity = Polarity::Unknown);

    /**
     * Fabricates a new free type pack belonging to a given scope.
     * @param scope the scope the free type pack belongs to.
     */
    TypePackId freshTypePack(const ScopePtr& scope, Polarity polarity = Polarity::Unknown);

    /**
     * Allocate a new TypePack with the given head and tail.
     *
     * Avoids allocating 0-length type packs:
     *
     * If the head is non-empty, allocate and return a type pack with the given
     * head and tail.
     * If the head is empty and tail is non-empty, return *tail.
     * If both the head and tail are empty, return an empty type pack.
     */
    TypePackId addTypePack(std::vector<TypeId> head, std::optional<TypePackId> tail);

    /**
     * Fabricates a scope that is a child of another scope.
     * @param node the lexical node that the scope belongs to.
     * @param parent the parent scope of the new scope. Must not be null.
     */
    ScopePtr childScope(AstNode* node, const ScopePtr& parent);
    // Luwu: a child scope of `parent` for something that isn't an AST node, like a primary constructor's parameter list,
    // a trait's `needs` entry or the rest of a `match`'s arms. It is registered under `location` alone.
    ScopePtr childScope(Location location, const ScopePtr& parent);

    std::optional<TypeId> lookup(const ScopePtr& scope, Location location, DefId def, bool prototype = true);

    /**
     * Adds a new constraint with no dependencies to a given scope.
     * @param scope the scope to add the constraint to.
     * @param cv the constraint variant to add.
     * @return the pointer to the inserted constraint
     */
    TypeId resolveRHSType(const ScopePtr& scope, Location location, AstExpr* expr);
    TypeId resolveLHSType(const ScopePtr& scope, Location location, const CFG::LValue& lv);

    NotNull<Constraint> addConstraint(const ScopePtr& scope, const Location& location, ConstraintV cv);

    // Luwu Enums (rfcs/nested-declarations.md): the type a field or parameter without an annotation gets from its default
    // (see typeOfDefaultValue)
    TypeId inferFromDefault(const ScopePtr& scope, const AstExpr* defaultValue, TypeId defaultType);

    /**
     * Adds a constraint to a given scope.
     * @param scope the scope to add the constraint to. Must not be null.
     * @param c the constraint to add.
     * @return the pointer to the inserted constraint
     */
    NotNull<Constraint> addConstraint(const ScopePtr& scope, std::unique_ptr<Constraint> c);

    struct RefinementPartition
    {
        // Types that we want to intersect against the type of the expression.
        std::vector<TypeId> discriminantTypes;

        // Sometimes the type we're discriminating against is implicitly nil.
        bool shouldAppendNilType = false;

        // Luwu: the refined value is a table's property (`event.kind`)
        bool isProperty = false;

        // Luwu: the tests on properties that refine this def: the path from it to the property (`enc` for `h` in
        // `not h.enc`, empty for `h.enc` itself) and the property's discriminant (`falsy`)
        std::vector<std::pair<std::string, TypeId>> propertyTests;
    };

    using RefinementContext = InsertionOrderedMap<DefId, RefinementPartition>;

    // Luwu If Local (rfcs/control-flow/if-local.md): what a chain of conditions says about one value when at least one of them failed
    struct FailedConditions
    {
        // The union of the discriminant types that can be simplified right away
        TypeId simplified;

        // The discriminant types that are type function instances. The solver has to run before any of them simplifies.
        // They go in one union after the last condition because a union per condition would copy every earlier member.
        std::vector<TypeId> unsolved = {};

        // The same as in RefinementPartition
        bool shouldAppendNilType = false;
        bool isProperty = false;
    };

    TypeId intersectDiscriminants(const ScopePtr& scope, Location location, const std::vector<TypeId>& types);
    void addFailedCondition(
        const ScopePtr& scope,
        Location location,
        const RefinementPartition& partition,
        FailedConditions& failed
    );
    void refineFailedChain(
        const ScopePtr& scope,
        Location location,
        const std::vector<RefinementId>& conditions,
        RefinementContext& refis,
        bool eq,
        std::vector<ConstraintV>* constraints
    );
    void unionRefinements(
        const ScopePtr& scope,
        Location location,
        const RefinementContext& lhs,
        const RefinementContext& rhs,
        RefinementContext& dest,
        std::vector<ConstraintV>* constraints
    );
    void computeRefinement(
        const ScopePtr& scope,
        Location location,
        RefinementId refinement,
        RefinementContext* refis,
        bool sense,
        bool eq,
        std::vector<ConstraintV>* constraints
    );
    void applyRefinements(const ScopePtr& scope, Location location, RefinementId refinement);
    void forgetPropertyTests(const ScopePtr& scope, AstExpr* assigned, AstExpr* table, const std::string& name);
    TypeId refineUnlessContradicted(
        const ScopePtr& scope,
        Location location,
        DefId def,
        TypeId unrefined,
        TypeId refined,
        const RefinementPartition& partition
    );
    TypeId intersectPropertyTests(const ScopePtr& scope, Location location, const Scope::PropertyTest& last);

    LUAU_NOINLINE void prototypeTypeDefinitions(const ScopePtr& scope, AstStatBlock* block);
    // Luwu Traits (rfcs/classes/traits.md): links and implements traits, calling back here for the parts that add constraints
    TraitResolver traitResolver();

    // Luwu Classes (rfcs/classes): a class's constructor `(class, params...) -> objectType` and its `__init`
    // `(objectType, params...) -> ()`, generic over the class's generics
    std::pair<TypeId, TypeId> constructorAndInit(
        TypeId objectType,
        std::vector<TypeId> params,
        std::vector<std::optional<FunctionArgument>> argNames,
        std::vector<TypeId> generics,
        std::vector<TypePackId> genericPacks
    );
    void recordNeededTypeArguments(AstStatClass* trait, const AstClassTraitRef& ref, TypeId needed, ExternType* traitType) override;
    // Luwu Traits (rfcs/classes/traits.md): reports the `implements`/`needs` entries of a block whose type arguments grow
    // without end, and records them in `expandingTraitRefs`
    void reportExpandingTraitRefs(const AstArray<AstStat*>& statements);
    // the reported entries: their type arguments stand for the error type
    DenseHashSet<const AstClassTraitRef*> expandingTraitRefs{nullptr};
    // Luwu Traits (rfcs/classes/traits.md): the trait an `implements`/`needs` entry names, as its object type, or nullptr.
    std::optional<TypeFun> lookupTraitRef(const ScopePtr& scope, const AstClassTraitRef& ref) override;
    TypeId resolveTraitRef(const ScopePtr& scope, const AstClassTraitRef& ref) override;
    std::optional<TraitInstantiation> instantiateTraitRef(
        const ScopePtr& scope,
        const AstClassTraitRef& ref,
        const std::optional<TypeFun>& traitFun
    ) override;
    // Luwu Traits (rfcs/classes/traits.md): the type of `self` in each trait method generic over `Self` (`Self & Trait`).
    // `class.of(self)(...)` there makes another object of self's class, so it has that type too (checkPack).
    DenseHashSet<TypeId> traitSelfTypes{nullptr};

    // Luwu Traits (rfcs/classes/traits.md): set while checking the signature of an override, whose expected type is the
    // function it overrides. Its unannotated `...` then takes that function's variadic type too, which upstream leaves
    // `any` for a lambda's.
    bool checkingOverride = false;

    // Luwu Traits (rfcs/classes/traits.md): the signature of each trait function in this module, by its member in TraitInfo, as
    // checkFunctionSignature made it. A function's member type is blocked until the solver generalizes it, so an
    // override in this module reads the function it overrides from here.
    DenseHashMap<const ExternType::Member*, TypeId> traitFunctionSignatures{nullptr};

    // Luwu Traits (rfcs/classes/traits.md): records the template of a trait field naming `Self` (Member::SelfTypes)
    void resolveSelfFieldTemplate(const ScopePtr& traitScope, ClassDeclRecord* trait, const AstClassProperty& field);
    TraitInstantiation instantiateImpliedTrait(
        const ScopePtr& scope,
        Location location,
        TypeId trait,
        std::vector<TypeId> args,
        std::vector<TypeId> copiedReferences
    ) override;
    TypeId instantiateTraitMember(
        const ScopePtr& scope,
        Location location,
        TypeId trait,
        const TraitInstantiation& instantiation,
        TypeId ty
    ) override;
    // Luwu Traits (rfcs/classes/traits.md): checks the arguments of each `implements` entry against its trait's parameters,
    // in the scope the class's field initializers are checked in
    // Luwu Traits (rfcs/classes/traits.md): checks the trait arguments of a class's `implements` entries. `implemented` is
    // the type each entry names.
    // Luwu Traits (rfcs/classes/traits.md): what a class says about a primary constructor parameter without an annotation
    struct InferredClassParameter
    {
        TypeId fieldTy;
        // nil may be passed because a trait's default replaces it
        bool acceptsNil = false;
        // `fieldTy` is the type of the field named like the parameter. Otherwise that field has the parameter's type.
        bool declaresField = false;
    };

    // Finds the type of `param` in the class body, then in the trait field with the same name, then in the trait parameter
    // it is passed to
    std::optional<InferredClassParameter> inferClassParameter(
        AstStatClass* cls,
        ClassDeclRecord* record,
        AstLocal* param,
        const std::vector<std::optional<TypeFun>>& implemented,
        const std::map<Name, TypeId>& traitFieldTypes
    );
    void checkTraitArguments(const ScopePtr& initializerScope, AstStatClass* cls, const std::vector<std::optional<TypeFun>>& implemented);
    // Luwu Traits (rfcs/classes/traits.md): a class's `function Json.name`, checked like an override of trait Json's `name`
    // with `self` the class
    void checkQualifiedImplementation(const ScopePtr& scope, AstStatClass* cls, ClassDeclRecord* record, const AstClassMethod& method, bool declared);
    // Luwu Traits (rfcs/classes/traits.md): a class's `Animal.species = value`, which has to set a scoped field of trait Animal
    // with a value of its type
    void checkQualifiedField(const ScopePtr& scope, AstStatClass* cls, ClassDeclRecord* record, const AstClassProperty& prop);
    void checkDeclaredTypeName(const AstClassProperty& property, const Name& className);
    // `outerTypeParams` and `outerTypePackParams` are a nested class's outer classes' generics, which it sees
    void prototypeClass(
        const ScopePtr& scope,
        AstStatClass* classDecl,
        DenseHashMap<Name, Location>& typeNameLocations,
        bool declared,
        const std::vector<GenericTypeDefinition>& outerTypeParams = {},
        const std::vector<GenericTypePackDefinition>& outerTypePackParams = {}
    );

    // Luwu Nested Declarations (rfcs/nested-declarations.md): prototypes the member types of the block's aliases and
    // classes, and its dotted declarations, once every type the block declares is prototyped
    void prototypeMemberTypes(const ScopePtr& scope, AstArray<AstStat*> statements);
    // Prototypes `member` as a member type of the type `parentName`, and its entries as member types of `member`.
    // `bindingScope` is where the qualified name resolves, `scope` is the block's scope, which exports it, and
    // `unqualifiedScope` is where the member resolves by its name alone, or nullptr.
    void prototypeMemberType(
        const ScopePtr& scope,
        const ScopePtr& bindingScope,
        const std::string& parentName,
        const MemberTypeParent& parent,
        AstStatTypeAlias* member,
        bool exported,
        const ScopePtr& unqualifiedScope,
        MemberTypeParents& parents
    );
    // the member types a class or trait declares, and those of the classes and traits nested in it
    void prototypeClassMemberTypes(
        const ScopePtr& scope,
        AstStatClass* classDecl,
        bool exported,
        MemberTypeParents& parents
    );
    // fills in Scope::nestedDeclarations for the body of `classDecl` and of the classes nested in it
    void bindNestedNames(const ScopePtr& scope, AstStatClass* classDecl, bool declared, const Scope* enclosingBody);
    // the entries of the table types in `type`, but not the entries of those entries
    static std::vector<AstStatTypeAlias*> collectTypeEntries(AstType* type);
    void resolveMemberType(AstStatTypeAlias* member);
    // the classes and traits declared in a class's body. Each is a const member that `staticProps`, the objects of
    // `classInstanceTy` and a trait's TraitInfo get by its placement (`own` when none is written).
    std::optional<TypeId> nestedClassValue(const ScopePtr& scope, AstStatClass* inner, bool declared);
    void prototypeNestedClasses(
        const ScopePtr& scope,
        const ScopePtr& defnScope,
        AstStatClass* classDecl,
        bool declared,
        DenseHashMap<Name, Location>& typeNameLocations,
        TableType::Props& staticProps,
        TypeId classInstanceTy,
        const std::vector<GenericTypeDefinition>& typeParams,
        const std::vector<GenericTypePackDefinition>& typePackParams
    );

    ControlFlow visitBlockWithoutChildScope(const ScopePtr& scope, AstStatBlock* block);
    void findFirstPushes(AstStatBlock* block);

    ControlFlow visit(const ScopePtr& scope, AstStat* stat);
    ControlFlow visit(const ScopePtr& scope, AstStatBlock* block);
    TypeId getDeclaredLocalType(const ScopePtr& scope, AstLocal* local);
    ControlFlow visit(const ScopePtr& scope, AstStatLocal* local);
    void importRequiredTypes(const ScopePtr& scope, AstStatLocal* statLocal);
    // Luwu Traits (rfcs/classes/traits.md): the `local`s whose required types are imported. A block's prologue imports them
    // before linking its traits: a trait can need a trait from a required module.
    DenseHashSet<AstStatLocal*> importedRequires{nullptr};
    void bindImportedTypes(const ScopePtr& scope, AstStatLocal* statLocal);
    std::optional<TypeFun> importedFieldType(const ScopePtr& scope, const AstExprIndexName* index);
    // Imports the types a module exports under `path`. A nested type (`List.Node`) is also imported as `Node` under
    // `path.List`. Returns every path it filled.
    std::vector<Name> importTypes(const ScopePtr& scope, const Name& path, const std::unordered_map<Name, TypeFun>& types);
    // the path that the types nested in `expr` are imported under, when it's a module, class, trait, or enum
    std::optional<Name> memberTypePath(const ScopePtr& scope, const AstExpr* expr);
    void copyMemberTypes(const ScopePtr& scope, const Name& from, const Name& to, bool exported);
    void exportReturnedTypes(const ScopePtr& scope, AstStatReturn* ret);
    void bindModuleAliases(const ScopePtr& scope, AstStatLocal* statLocal);
    void importExportedModules(const ScopePtr& scope, const Name& alias, const ModulePtr& imported, const ModuleName& importedName);
    std::optional<Name> importedModulePath(const ScopePtr& scope, const AstExpr* expr);
    std::optional<ModuleName> findImportedModule(const ScopePtr& scope, const Name& path);
    // the types imported under `path` by this scope or one around it
    const std::unordered_map<Name, TypeFun>* findImportedTypes(const ScopePtr& scope, const Name& path);
    ControlFlow visit(const ScopePtr& scope, AstStatFor* for_);
    ControlFlow visit(const ScopePtr& scope, AstStatForIn* forIn);
    ControlFlow visit(const ScopePtr& scope, AstStatWhile* while_);
    ControlFlow visit(const ScopePtr& scope, AstStatRepeat* repeat);
    ControlFlow visit(const ScopePtr& scope, AstStatLocalFunction* function);
    ControlFlow visit(const ScopePtr& scope, AstStatFunction* function);
    ControlFlow visit(const ScopePtr& scope, AstStatReturn* ret);
    ControlFlow visit(const ScopePtr& scope, AstStatGive* give);
    ControlFlow visit(const ScopePtr& scope, AstStatComprehensionItem* item);
    ControlFlow visit(const ScopePtr& scope, AstStatAssign* assign);
    ControlFlow visit(const ScopePtr& scope, AstStatCompoundAssign* assign);
    ControlFlow visit(const ScopePtr& scope, AstStatPush* push);
    ControlFlow visit(const ScopePtr& scope, AstStatOkAssign* assign);
    ControlFlow visit(const ScopePtr& scope, AstStatIf* ifStatement);

    // The scopes of a branch with a condition: `chain` for a `when` chain's bindings (null without one), `body` for
    // the branch, and the refinement the code after a failed condition may assume the negation of
    struct BranchScopes
    {
        ScopePtr chain;
        ScopePtr body;
        RefinementId refinement = nullptr;
    };
    ControlFlow joinBranches(const ScopePtr& scope, const BranchScopes& then, const ScopePtr& elseScope, ControlFlow thencf, ControlFlow elsecf);

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md)
    ControlFlow visit(const ScopePtr& scope, AstStatMatch* match);
    ControlFlow visitMatchArms(const ScopePtr& scope, AstStatMatch* match);
    BranchScopes checkMatchArmCondition(const ScopePtr& scope, const AstMatchArm& arm, AstNode* branch);
    ScopePtr matchRestScope(const ScopePtr& scope, const AstArray<AstMatchArm>& arms, size_t index, const Location& matchLocation, RefinementId refinement);
    void checkMatchSubject(const ScopePtr& scope, const AstMatchSubject& subject);
    Inference checkMatchArms(const ScopePtr& scope, AstExprMatch* match, std::optional<TypeId> expectedType);
    ScopePtr ifClausesScope(const AstArray<AstIfClause>& clauses, AstNode* branch, const ScopePtr& parent);
    RefinementId checkIfClauses(const ScopePtr& chainScope, const AstArray<AstIfClause>& clauses);
    ControlFlow visit(const ScopePtr& scope, AstStatTypeAlias* alias);
    ControlFlow visit(const ScopePtr& scope, AstStatTypeFunction* function);
    ControlFlow visit(const ScopePtr& scope, AstStatDeclareGlobal* declareGlobal);
    ControlFlow visit(const ScopePtr& scope, AstStatDeclareClass* declaredClass);
    void visitClass(const ScopePtr& scope, AstStatClass* statClass, bool declared);

    void attachDeclarationComments(TypeId ty, const Location& declaration);
    // Luwu doc references: the comments around a declaration as metadata (`comments`), or null when there are none
    std::shared_ptr<TypeMetadataTable> declarationComments(const Location& declaration);

    // Luwu Tags (rfcs/tags.md): `self` and `Self` in the `with` body of one tag are that tag
    void bindTagBodySelf(const ScopePtr& bodyScope, const AstStatClass* statClass, ClassDeclRecord* record);
    // Luwu Tags (rfcs/tags.md): types a call on a tag whose `with` body has a `__wrap`. It runs `__wrap` with the same
    // arguments and returns a tag. TypeChecker2 checks that what `__wrap` returns fits the tag's field.
    void bindTagWrapConstructor(const AstStatClass* statClass, const ClassDeclRecord* record, const AstClassMethod& method, TypeId signature);
    ControlFlow visit(const ScopePtr& scope, AstStatDeclareExternType* declaredExternType);
    ControlFlow visit(const ScopePtr& scope, AstStatDeclareFunction* global);
    ControlFlow visit(const ScopePtr& scope, AstStatClass* statClass);
    ControlFlow visit(const ScopePtr& scope, AstStatError* error);

    InferencePack checkPack(const ScopePtr& scope, AstArray<AstExpr*> exprs, const std::vector<std::optional<TypeId>>& expectedTypes = {});
    InferencePack checkPack(
        const ScopePtr& scope,
        AstExpr* expr,
        const std::vector<std::optional<TypeId>>& expectedTypes = {},
        bool generalize = true
    );

    InferencePack checkPack(const ScopePtr& scope, AstExprCall* call, std::optional<TypeId> expectedType = std::nullopt);
    InferencePack checkExprCall(
        const ScopePtr& scope,
        AstExprCall* call,
        TypeId fnType,
        Checkpoint funcBeginCheckpoint,
        Checkpoint funcEndCheckpoint,
        std::optional<TypeId> expectedType = std::nullopt
    );

    /**
     * Checks an expression that is expected to evaluate to one type.
     * @param scope the scope the expression is contained within.
     * @param expr the expression to check.
     * @param expectedType the type of the expression that is expected from its
     *      surrounding context.  Used to implement bidirectional type checking.
     * @param generalize If true, generalize any lambdas that are encountered.
     * @return the type of the expression.
     */
    Inference check(
        const ScopePtr& scope,
        AstExpr* expr,
        std::optional<TypeId> expectedType = {},
        bool forceSingleton = false,
        bool generalize = true
    );

    Inference check(const ScopePtr& scope, AstExprConstantString* string, std::optional<TypeId> expectedType, bool forceSingleton);
    Inference check(const ScopePtr& scope, AstExprConstantBool* boolExpr, std::optional<TypeId> expectedType, bool forceSingleton);
    Inference check(const ScopePtr& scope, AstExprLocal* local);
    Inference check(const ScopePtr& scope, AstExprGlobal* global);
    Inference checkIndexName(
        const ScopePtr& scope,
        const RefinementKey* key,
        AstExpr* indexee,
        const std::string& index,
        Location indexLocation,
        std::optional<TypeId> patternSubject = std::nullopt
    );
    std::optional<TypeId> recordPatternSubject(const ScopePtr& scope, AstExpr* read, AstExpr* table, AstPatternRead patternRead);
    Inference check(const ScopePtr& scope, AstExprIndexName* indexName);
    TypeId qualifiedMemberFor(
        const ScopePtr& scope,
        AstExprIndexName* indexName,
        TypeId trait,
        TypeId member,
        TypeId receiver,
        bool scoped
    );
    Inference check(const ScopePtr& scope, AstExprIndexExpr* indexExpr);
    Inference check(const ScopePtr& scope, AstExprFunction* func, std::optional<TypeId> expectedType, bool generalize);
    Inference check(const ScopePtr& scope, AstExprUnary* unary);
    Inference check(const ScopePtr& scope, AstExprPop* pop);
    Inference check(const ScopePtr& scope, AstExprBinary* binary, std::optional<TypeId> expectedType);
    RefinementId bundleSizeRefinement(const ScopePtr& scope, AstExprBinary* binary);
    Inference checkAstExprBinary(
        const ScopePtr& scope,
        const Location& location,
        AstExprBinary::Op op,
        AstExpr* left,
        AstExpr* right,
        std::optional<TypeId> expectedType
    );
    Inference check(const ScopePtr& scope, AstExprCompareChain* chain);
    Inference check(const ScopePtr& scope, AstExprIfElse* ifElse, std::optional<TypeId> expectedType);
    Inference check(const ScopePtr& scope, AstExprDo* doExpr, std::optional<TypeId> expectedType);
    Inference check(const ScopePtr& scope, AstExprMatch* match, std::optional<TypeId> expectedType);
    Inference check(const ScopePtr& scope, AstExprTableComprehension* comprehension, std::optional<TypeId> expectedType);
    Inference check(const ScopePtr& scope, AstExprTypeAssertion* typeAssert);
    Inference check(const ScopePtr& scope, AstExprInterpString* interpString);
    Inference check(const ScopePtr& scope, AstExprInstantiate* explicitTypeInstantiation);
    Inference check(const ScopePtr& scope, AstExprTry* tryExpr);
    void setAssignedType(const ScopePtr& scope, DefId def, TypeId ty);
    Inference check(const ScopePtr& scope, AstExprOkStep* step);
    Inference check(const ScopePtr& scope, AstExprOkTest* test);
    Inference check(const ScopePtr& scope, AstExprOkChain* chain);
    Inference check(const ScopePtr& scope, AstExprOkCoalesce* coalesce, std::optional<TypeId> expectedType);
    // Luwu ok operators: the part of `ty` that's ok (`ok`), or the part that isn't. `nil`, `none` and values whose
    // `__ok` is `false` aren't ok. A value whose `__ok` is a function or a `boolean` can be either.
    TypeId refineOk(const ScopePtr& scope, const Location& location, TypeId ty, bool ok);
    TypeId narrowOkMatchSubject(const ScopePtr& scope, AstExprMatch* match);
    Inference check(const ScopePtr& scope, AstExprTable* expr, std::optional<TypeId> expectedType);
    std::tuple<TypeId, TypeId, RefinementId> checkBinary(
        const ScopePtr& scope,
        AstExprBinary::Op op,
        AstExpr* left,
        AstExpr* right,
        std::optional<TypeId> expectedType
    );

    std::optional<TypeId> expectedTypeOfAssignedBundle(const ScopePtr& scope, AstExpr* target, AstExpr* value);
    // `objectType` is the type of `t` in `t.x = value` when it has been checked already. `deprecatedInfo` is the
    // `@deprecated` attribute above the assignment, which applies to the assigned property.
    using DeprecatedInfoPtr = std::shared_ptr<const AstAttr::DeprecatedInfo>;
    void visitLValue(
        const ScopePtr& scope,
        AstExpr* expr,
        TypeId rhsType,
        std::optional<TypeId> objectType = std::nullopt,
        const DeprecatedInfoPtr& deprecatedInfo = nullptr
    );
    void visitLValue(const ScopePtr& scope, AstExprLocal* local, TypeId rhsType);
    void visitLValue(const ScopePtr& scope, AstExprGlobal* global, TypeId rhsType);
    void visitLValue(const ScopePtr& scope, AstExprIndexName* expr, TypeId rhsType, std::optional<TypeId> objectType, const DeprecatedInfoPtr& deprecatedInfo);
    void visitLValue(const ScopePtr& scope, AstExprIndexExpr* indexExpr, TypeId rhsType, std::optional<TypeId> objectType, const DeprecatedInfoPtr& deprecatedInfo);

    struct FunctionSignature
    {
        // The type of the function.
        TypeId signature;
        // The scope that encompasses the function's signature. May be nullptr
        // if there was no need for a signature scope (the function has no
        // generics).
        ScopePtr signatureScope;
        // The scope that encompasses the function's body. Is a child scope of
        // signatureScope, if present.
        ScopePtr bodyScope;
        // Luwu Traits (rfcs/classes/traits.md): for a trait method generic over `Self`, that generic and the type of
        // `self` (`Self & Trait`)
        TypeId traitSelf = nullptr;
        TypeId traitSelfType = nullptr;
    };

    // Luwu Traits (rfcs/classes/traits.md): a trait function's body reads a `Self` or `Self?` parameter with the trait's
    // members added to it. Returns `type` with them added
    TypeId withTraitMembers(
        TypeId type,
        TypeId traitSelf,
        TypeId traitType
    );

    FunctionSignature checkFunctionSignature(
        const ScopePtr& parent,
        ClassDeclRecord* enclosingClass,
        AstExprFunction* fn,
        std::optional<TypeId> expectedType = {},
        std::optional<Location> originalName = {}
    );

    // Luwu Traits (rfcs/classes/traits.md): a class's or trait's function signature. When `overrides` is set, the function
    // takes what it leaves unannotated from `expectedType`, the function it overrides.
    FunctionSignature checkMemberSignature(
        const ScopePtr& scope,
        ClassDeclRecord* record,
        AstExprFunction* fn,
        std::optional<TypeId> expectedType,
        bool overrides
    );
    // Luwu Classes (rfcs/classes): adds `generalization` of the function `fn`, after the constraints its body added between
    // `bodyStart` and `bodyEnd`, and makes it the owner of the blocked type it generalizes into
    NotNull<Constraint> addGeneralization(
        const ScopePtr& scope,
        AstExprFunction* fn,
        const FunctionSignature& sig,
        GeneralizationConstraint generalization,
        Checkpoint bodyStart,
        Checkpoint bodyEnd
    );

    /**
     * Checks the body of a function expression.
     * @param scope the interior scope of the body of the function.
     * @param fn the function expression to check.
     */
    void checkFunctionBody(const ScopePtr& scope, AstExprFunction* fn);
    void recordRaisedError(
        const ScopePtr& scope,
        AstExprCall* call,
        const std::vector<TypeId>& args,
        std::optional<TypePackId> argTail
    );
    TypeId raisedErrorType(
        const ScopePtr& scope,
        AstExprCall* call,
        const std::vector<TypeId>& args,
        std::optional<TypePackId> argTail
    );
    std::optional<TypeId> annotatedHintFor(AstExprCall* call, size_t index);
    void weakenUnknownMembers(AstTypeUnion* annotation, std::vector<TypeId>& members);
    std::optional<FunctionType::TruthyRefinement> resolveTruthyRefinement(const ScopePtr& signatureScope, AstExprFunction* fn);

    // Luwu literal types: a parameter's, local's or table field's annotation, resolved. For `literal<B>`, `V<literal<B>>`,
    // an alias of either, or one of those followed by `?`, `type` is `B` (or `B?`) and `check` is what a value given for
    // it must be. Any other annotation resolves as usual, with no check.
    struct ResolvedAnnotation
    {
        TypeId type;
        std::optional<LiteralCheck> check;
    };
    ResolvedAnnotation resolveLiteralCheckAnnotation(const ScopePtr& scope, AstType* annotation, bool inTypeArguments, bool replaceErrorWithFresh);
    // A local's annotation, resolved once: an element of a positional pattern on a `.(...)` value has it resolved
    // early, for the bundle's expected type (expectedBundleType)
    ResolvedAnnotation resolveLocalAnnotation(const ScopePtr& scope, AstLocal* local);
    DenseHashMap<AstLocal*, ResolvedAnnotation> bundleElementAnnotations{nullptr};
    std::optional<TypeId> expectedBundleType(const ScopePtr& scope, AstStatLocal* statLocal);
    // The element annotations of the positional pattern a `.(...)` value is destructured by: each value's expected type
    DenseHashMap<const AstExprCall*, std::vector<std::optional<TypeId>>> dotPositionalElementTypes{nullptr};
    void expectDotPositionalElements(AstExpr* expr, const std::vector<std::optional<TypeId>>& elements);
    // Luwu literal types: an alias of a union with a literal member (`type Length = CssLength | Token | number`), as
    // resolveLiteralCheckAnnotation resolves the union written out
    std::optional<ResolvedAnnotation> literalUnionOfType(TypeId ty);
    // Luwu literal types: an alias body that is a literal annotation or a union with one among its members. A literal
    // member resolves to its validator (or its placeholder), which use sites recognize (literalOfType).
    static bool hasLiteralMember(const Scope& scope, AstType* annotation);
    TypeId resolveLiteralAliasBody(const ScopePtr& scope, AstType* annotation);

    // Luwu literal types: resolves a parameter's annotation (resolveLiteralCheckAnnotation), recording its check in
    // `literalParameters`
    TypeId resolveParameterAnnotation(
        const ScopePtr& scope,
        AstType* annotation,
        size_t argIndex,
        bool variadic,
        std::vector<FunctionType::LiteralParameter>& literalParameters,
        bool inTypeArguments,
        bool replaceErrorWithFresh
    );
    // Luwu literal types: resolveParameterAnnotation for each parameter of a function type `(a: A, ...: B) -> R`
    TypePackId resolveParameterAnnotations(
        const ScopePtr& scope,
        const AstTypeList& params,
        std::vector<FunctionType::LiteralParameter>& literalParameters,
        bool inTypeArguments,
        bool replaceErrorWithFresh
    );
    // Luwu literal types: an annotation that is `literal<B>` or has it as a type argument (`V<literal<B>>`), resolved. The
    // placeholder is the generic `literal<B>` stands for, marked with `B`; `validator` is the annotation around it (null for
    // a bare `literal<B>`).
    struct ResolvedLiteral
    {
        TypeId base;
        TypeId placeholder;
        TypeId validator;
    };
    // Luwu literal types: what a type an annotation resolved to says about it being a literal parameter: the placeholder of
    // an alias of `literal<B>`, or a validator applied to one (an alias of `V<literal<B>>`)
    static std::optional<ResolvedLiteral> literalOfType(TypeId ty);
    ResolvedLiteral resolveLiteralAnnotation(
        const ScopePtr& scope,
        AstType* annotation,
        AstTypeReference* literalRef,
        bool inTypeArguments,
        bool replaceErrorWithFresh
    );

    // Luwu literal types: `B` of `literal<B>`, reporting a `literal` without exactly one type argument
    TypeId resolveLiteralBase(const ScopePtr& scope, AstTypeReference* literalRef, bool inTypeArguments, bool replaceErrorWithFresh);
    // Luwu literal types: the `literal<B>` that resolves to the placeholder while a validator is being resolved
    struct PendingLiteral
    {
        AstTypeReference* ref;
        TypeId placeholder;
    };
    std::optional<PendingLiteral> pendingLiteral;

    // Luwu exhaustive fallthrough: records in Module::skipPathTypes the types that `tested` have in `skipScope`, the
    // scope where `statement` runs none of its branches
    void recordSkipPathTypes(const ScopePtr& skipScope, const AstStat* statement, const std::vector<DefId>& tested);

    // Specializations of 'resolveType' below
    TypeId resolveReferenceType(const ScopePtr& scope, AstType* ty, AstTypeReference* ref, bool inTypeArguments, bool replaceErrorWithFresh);
    // Luwu Integers (rfcs/integers.md): `integer<T>`, and the type of an integer literal (`5u8` is a `u8`)
    TypeId resolveIntegerType(const ScopePtr& scope, AstType* ty, AstTypeReference* ref);
    TypeId integerLiteralType(AstExprConstantInteger* literal);
    // Luwu try expressions: the return annotation being resolved, when it's exactly one alias reference: the one place an
    // alias with an error hint may go
    AstTypeReference* hintedAliasReturn = nullptr;
    TypePackId resolveReturnTypePack(
        const ScopePtr& scope,
        AstTypePack* returns,
        bool inTypeArguments,
        bool replaceErrorWithFresh,
        std::optional<Polarity> initialPolarity = std::nullopt
    );
    std::optional<TypeId> returnErrorHint(const ScopePtr& scope, AstTypePack* returns, std::optional<TypeId> declared, bool inTypeArguments);
    TypeId resolveTableType(const ScopePtr& scope, AstType* ty, AstTypeTable* tab, bool inTypeArguments, bool replaceErrorWithFresh);
    TypeId resolveFunctionType(const ScopePtr& scope, AstType* ty, AstTypeFunction* fn, bool inTypeArguments, bool replaceErrorWithFresh);

public:
    /**
     * Resolves a type from its AST annotation.
     * @param scope the scope that the type annotation appears within.
     * @param ty the AST annotation to resolve.
     * @param inTypeArguments whether we are resolving a type that's contained within type arguments, `<...>`.
     * @return the type of the AST annotation.
     **/
    TypeId resolveType(
        const ScopePtr& scope,
        AstType* ty,
        bool inTypeArguments,
        bool replaceErrorWithFresh = false,
        Polarity initialPolarity = Polarity::Positive
    );

private:
    // resolveType() is recursive, but we only want to invoke
    // inferGenericPolarities() once at the very end.  We thus isolate the
    // recursive part of the algorithm to this internal helper.
    TypeId resolveType_(const ScopePtr& scope, AstType* ty, bool inTypeArguments, bool replaceErrorWithFresh = false);

    /**
     * Resolves a type pack from its AST annotation.
     * @param scope the scope that the type annotation appears within.
     * @param tp the AST annotation to resolve.
     * @param inTypeArguments whether we are resolving a type that's contained within type arguments, `<...>`.
     * @return the type pack of the AST annotation.
     **/
    TypePackId resolveTypePack(
        const ScopePtr& scope,
        AstTypePack* tp,
        bool inTypeArguments,
        bool replaceErrorWithFresh = false,
        Polarity initialPolarity = Polarity::Positive
    );

    // Inner helper for resolveTypePack
    TypePackId resolveTypePack_(const ScopePtr& scope, AstTypePack* tp, bool inTypeArguments, bool replaceErrorWithFresh = false);

    /**
     * Resolves a type pack from its AST annotation.
     * @param scope the scope that the type annotation appears within.
     * @param list the AST annotation to resolve.
     * @param inTypeArguments whether we are resolving a type that's contained within type arguments, `<...>`.
     * @return the type pack of the AST annotation.
     **/
    TypePackId resolveTypePack(
        const ScopePtr& scope,
        const AstTypeList& list,
        bool inTypeArguments,
        bool replaceErrorWithFresh = false,
        Polarity initialPolarity = Polarity::Positive
    );

    TypePackId resolveTypePack_(const ScopePtr& scope, const AstTypeList& list, bool inTypeArguments, bool replaceErrorWithFresh);

    /**
     * Creates generic types given a list of AST definitions, resolving default
     * types as required.
     * @param scope the scope that the generics should belong to.
     * @param generics the AST generics to create types for.
     * @param useCache whether to use the generic type cache for the given
     * scope.
     * @param addTypes whether to add the types to the scope's
     * privateTypeBindings map.
     **/
    std::vector<std::pair<Name, GenericTypeDefinition>> createGenerics(
        const ScopePtr& scope,
        AstArray<AstGenericType*> generics,
        bool useCache = false,
        bool addTypes = true
    );

    /**
     * Creates generic type packs given a list of AST definitions, resolving
     * default type packs as required.
     * @param scope the scope that the generic packs should belong to.
     * @param generics the AST generics to create type packs for.
     * @param useCache whether to use the generic type pack cache for the given
     * scope.
     * @param addTypes whether to add the types to the scope's
     * privateTypePackBindings map.
     **/
    std::vector<std::pair<Name, GenericTypePackDefinition>> createGenericPacks(
        const ScopePtr& scope,
        AstArray<AstGenericTypePack*> generics,
        bool useCache = false,
        bool addTypes = true
    );

    Inference flattenPack(const ScopePtr& scope, Location location, InferencePack pack);

    void reportError(Location location, TypeErrorData err) override;
    void reportCodeTooComplex(Location location);

    // make a union type function of these two types
    TypeId makeUnion(const ScopePtr& scope, Location location, TypeId lhs, TypeId rhs);

    // Make a union type and add it to `unionsToSimplify`, ensuring that
    // later we will attempt to simplify this union in order to keep types
    // small.
    TypeId makeUnion(std::vector<TypeId> options);

    // make an intersect type function of these two types
    TypeId makeIntersect(const ScopePtr& scope, Location location, TypeId lhs, TypeId rhs);
    void prepopulateGlobalScopeForFragmentTypecheck(const ScopePtr& globalScope, const ScopePtr& resumeScope, AstStatBlock* program);

    /** Scan the program for global definitions.
     *
     * ConstraintGenerator needs to differentiate between globals and accesses to undefined symbols. Doing this "for
     * real" in a general way is going to be pretty hard, so we are choosing not to tackle that yet. For now, we do an
     * initial scan of the AST and note what globals are defined.
     */
    void prepopulateGlobalScope(const ScopePtr& globalScope, AstStatBlock* program);

    bool declaresFileGlobals() const;
    void hoistDeclarations(AstStatBlock* block);
    void bindDeclaration(AstName name, TypeId declaredTy);
    void collectNestedTypeDeclarations(AstStatBlock* block, std::vector<AstStat*>& out);
    std::unordered_map<Name, TypeFun>& externTypeBindings(Scope& scope, const AstStatDeclareExternType* declaration);

    // Luwu forwarded module types: a module root returning another module's value exports that module's types too
    void forwardRequiredTypes(AstStatBlock* block);

    bool recordPropertyAssignment(TypeId ty);

    // Record the fact that a particular local has a particular type in at least
    // one of its states.
    void recordInferredBinding(AstLocal* local, TypeId ty);

    void fillInInferredBindings(const ScopePtr& globalScope, AstStatBlock* block);

    std::pair<std::vector<TypeId>, std::vector<TypePackId>> resolveTypeArguments(const ScopePtr& scope, const AstArray<AstTypeOrPack>& typeArguments);

    /** Given a function type annotation, return a vector describing the expected types of the calls to the function
     *  For example, calling a function with annotation ((number) -> string & ((string) -> number))
     *  yields a vector of size 1, with value: [number | string]
     */
    std::vector<std::optional<TypeId>> getExpectedCallTypesForFunctionOverloads(const TypeId fnType);

    TypeId createTypeFunctionInstance(
        const TypeFunction& function,
        std::vector<TypeId> typeArguments,
        std::vector<TypePackId> packArguments,
        const ScopePtr& scope,
        Location location
    );

    TypeId simplifyUnion(const ScopePtr& scope, Location location, TypeId left, TypeId right);

    void updateRValueRefinements(const ScopePtr& scope, DefId def, TypeId ty) const;
    void updateRValueRefinements(Scope* scope, DefId def, TypeId ty) const;
    void resolveGenericDefaultParameters(const ScopePtr& defnScope, AstStatTypeAlias* alias, const TypeFun& fun);

    // Binds a generic parameter list's names into `defnScope` and, for each parameter that was
    // written with a default (`<T = string>`), resolves that default and unblocks the placeholder
    // `createGenerics`/`createGenericPacks` left in the corresponding GenericTypeDefinition.
    //
    // Binding and resolution are interleaved in declaration order so that a later default can refer
    // to an earlier parameter, as in `<A, B = A>`.
    void resolveGenericDefaultParameters(
        const ScopePtr& defnScope,
        AstArray<AstGenericType*> generics,
        AstArray<AstGenericTypePack*> genericPacks,
        const std::vector<GenericTypeDefinition>& typeParams,
        const std::vector<GenericTypePackDefinition>& typePackParams
    );
};

} // namespace Luau
