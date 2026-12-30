// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

// Do not include LValue. It should never be used here.
#include "Luau/Ast.h"
#include "Luau/ControlFlow.h"
#include "Luau/DenseHash.h"
#include "Luau/Def.h"
#include "Luau/NeverReturns.h"
#include "Luau/NotNull.h"
#include "Luau/Symbol.h"
#include "Luau/TypedAllocator.h"

#include <unordered_map>

namespace Luau
{

template<typename F>
void forEachClassLocal(AstStatClass* cls, F callback)
{
    if (cls->bindsLocal())
        callback(cls->name);

    for (const AstClassNestedDeclaration& nested : cls->nestedDeclarations)
    {
        if (nested.classDecl)
            forEachClassLocal(nested.classDecl, callback);
    }
}

// Luwu Final Bindings (rfcs/final-bindings.md): calls `callback` with every final binding that `block` declares, and with the
// local of every class, trait, enum, and tag declared in it
template<typename F>
void forEachFinalLocal(AstStatBlock* block, F callback)
{
    for (AstStat* stat : block->body)
    {
        if (AstStatLocal* declaration = stat->as<AstStatLocal>())
        {
            for (AstLocal* local : declaration->vars)
            {
                if (local->isFinal)
                    callback(local);
            }
        }
        else if (AstStatLocalFunction* function = stat->as<AstStatLocalFunction>(); function && function->name->isFinal)
        {
            callback(function->name);
        }
        else if (AstStatClass* cls = stat->as<AstStatClass>())
        {
            forEachClassLocal(cls, callback);
        }
    }
}

struct RefinementKey
{
    const RefinementKey* parent = nullptr;
    DefId def;
    std::optional<std::string> propName;
};

struct RefinementKeyArena
{
    TypedAllocator<RefinementKey> allocator;

    const RefinementKey* leaf(DefId def);
    const RefinementKey* node(const RefinementKey* parent, DefId def, const std::string& propName);
};

struct DataFlowGraph
{
    DataFlowGraph(DataFlowGraph&&) = default;
    DataFlowGraph& operator=(DataFlowGraph&&) = default;

    DefId getDef(const AstExpr* expr) const;
    // Look up the definition optionally, knowing it may not be present.
    std::optional<DefId> getDefOptional(const AstExpr* expr) const;

    DefId getDef(const AstLocal* local) const;

    DefId getDef(const AstStatDeclareGlobal* global) const;
    DefId getDef(const AstStatDeclareFunction* func) const;

    const RefinementKey* getRefinementKey(const AstExpr* expr) const;
    // Luwu If Local (rfcs/control-flow/if-local.md): the key that refines a `when` chain's binding to truthy in the clauses after
    // it and in its branch. Null for any other local.
    const RefinementKey* getRefinementKey(const AstLocal* local) const;

    std::optional<Symbol> getSymbolFromDef(const Def* def) const;

    // Luwu never-returning calls: whether a call statement ends its code path. The constraint generator asks this
    // instead of `callNeverReturns` so that it decides every call the way the graph did.
    bool callNeverReturns(const AstExprCall* call) const;

    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): whether `right` is the right side of an `and` or `or` and holds a
    // `do` that assigns. The code after such a right side reads the join of running it and not running it
    bool isAssigningRightSide(const AstExpr* right) const;

    // Luwu: how many values the module's scope holds the properties of. Tests read it.
    size_t countModulePropertyOwners() const;

    // Luwu: the same count added up over every scope the builder made. Tests read it.
    size_t countScopePropertyOwners() const;

private:
    DataFlowGraph(NotNull<DefArena> defArena, NotNull<RefinementKeyArena> keyArena);

    DataFlowGraph(const DataFlowGraph&) = delete;
    DataFlowGraph& operator=(const DataFlowGraph&) = delete;

    NotNull<DefArena> defArena;
    NotNull<RefinementKeyArena> keyArena;

    DenseHashMap<const AstExpr*, const Def*> astDefs{nullptr};

    // Sometimes we don't have the AstExprLocal* but we have AstLocal*, and sometimes we need to extract that DefId.
    DenseHashMap<const AstLocal*, const Def*> localDefs{nullptr};

    // There's no AstStatDeclaration, and it feels useless to introduce it just to enforce an invariant in one place.
    // All keys in this maps are really only statements that ambiently declares a symbol.
    DenseHashMap<const AstStat*, const Def*> declaredDefs{nullptr};
    DenseHashMap<const Def*, Symbol> defToSymbol{nullptr};
    size_t modulePropertyOwners = 0;
    size_t scopePropertyOwners = 0;

    DenseHashMap<const AstExpr*, const RefinementKey*> astRefinementKeys{nullptr};
    DenseHashMap<const AstLocal*, const RefinementKey*> ifBindingRefinementKeys{nullptr};

    // The expressions `isAssigningRightSide` is true for
    DenseHashSet<const AstExpr*> assigningRightSides{nullptr};

    // Luwu never-returning calls: the calls found from declared types, owned by the module. Null when the graph was
    // built without them, which leaves only `error` and `assert(false)`.
    const NeverReturningCalls* neverReturningCalls = nullptr;

    friend struct DataFlowGraphBuilder;
};

struct OuterDefCache;

struct DfgScope
{
    enum ScopeType
    {
        Linear,
        Loop,
        Function,
    };

    DfgScope* parent;
    ScopeType scopeType;
    // How many scopes enclose this one
    size_t depth = parent ? parent->depth + 1 : 0;

    using Bindings = DenseHashMap<Symbol, const Def*>;
    using Props = DenseHashMap<const Def*, std::unordered_map<std::string, const Def*>>;

    Bindings bindings{Symbol{}};
    Props props{nullptr};

    // Luwu: the defs of the locals this scope declares, and of every local whose scope has ended. Nothing can name such a
    // local, so joins leave its properties behind. Upstream carries them up to the module's scope, which takes quadratic
    // memory in the number of branches of an `if` chain that reads a property of a local in each branch.
    std::vector<const Def*> locals;
    DenseHashSet<const Def*>* endedLocals = parent ? parent->endedLocals : nullptr;

    std::optional<DefId> lookup(Symbol symbol) const;
    std::optional<DefId> lookup(DefId def, const std::string& key) const;

    void inherit(const DfgScope* childScope, OuterDefCache* outerDefs = nullptr);
};

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): remembers what the scopes around a `match` arm hold. Each arm
// of a `match` is visited in a scope nested inside the scope of the arm before it. The arms are then joined from the innermost
// scope to the outermost. Searching every enclosing scope at each join would take cubic time in the number of arms.
//
// A lookup reuses the last result for the same symbol or property. The caller has to follow two rules
// for that result to be right. Each lookup is for the same scope as the last one or for a scope around it. The scopes around
// the one being looked up don't change between lookups.
struct OuterDefCache
{
    std::optional<DefId> lookup(const DfgScope* scope, Symbol symbol);
    std::optional<DefId> lookup(const DfgScope* scope, DefId def, const std::string& key);

private:
    // The nearest enclosing scope that holds a def. A null `scope` means that no enclosing scope does.
    struct Entry
    {
        const DfgScope* scope = nullptr;
        const Def* def = nullptr;
    };

    template<typename Find>
    static void search(Entry& entry, const DfgScope* from, Find find);

    DenseHashMap<Symbol, Entry> bindings{Symbol{}};
    DenseHashMap<const Def*, std::unordered_map<std::string, Entry>> props{nullptr};
};

struct DataFlowResult
{
    DefId def;
    const RefinementKey* parent = nullptr;
};

using ScopeStack = std::vector<DfgScope*>;

struct DataFlowGraphBuilder
{
    static DataFlowGraph build(
        AstStatBlock* block,
        NotNull<DefArena> defArena,
        NotNull<RefinementKeyArena> keyArena,
        NotNull<struct InternalErrorReporter> handle,
        const NeverReturningCalls* neverReturningCalls = nullptr
    );

    static DataFlowGraph empty(NotNull<DefArena> defArena, NotNull<RefinementKeyArena> keyArena);

private:
    DataFlowGraphBuilder(NotNull<DefArena> defArena, NotNull<RefinementKeyArena> keyArena);

    DataFlowGraphBuilder(const DataFlowGraphBuilder&) = delete;
    DataFlowGraphBuilder& operator=(const DataFlowGraphBuilder&) = delete;

    DataFlowGraph graph;
    NotNull<DefArena> defArena;
    NotNull<RefinementKeyArena> keyArena;

    struct InternalErrorReporter* handle = nullptr;

    /// The arena owning all of the scope allocations for the dataflow graph being built.
    std::vector<std::unique_ptr<DfgScope>> scopes;

    /// A stack of scopes used by the visitor to see where we are.
    ScopeStack scopeStack;

    // The scopes of an if-else expression's `then` and `else`
    struct ConditionScopes
    {
        DfgScope* thenScope = nullptr;
        DfgScope* elseScope = nullptr;
    };
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the scopes of each AstExprIfElse::conditionOwner. The
    // if-else expressions that repeat its condition read their values in them.
    DenseHashMap<const AstExprIfElse*, ConditionScopes> conditionOwnerScopes{nullptr};
    // The scope of each AstExprDo::declarationOwner, which holds the hidden local that the later `do`s read
    DenseHashMap<const AstExprDo*, DfgScope*> declarationOwnerScopes{nullptr};
    NotNull<DfgScope> currentScope();

    struct FunctionCapture
    {
        std::vector<DefId> captureDefs;
        std::vector<DefId> allVersions;
        size_t versionOffset = 0;
    };

    DenseHashMap<Symbol, FunctionCapture> captures{Symbol{}};
    void resolveCaptures();

    DfgScope* makeChildScope(DfgScope::ScopeType scopeType = DfgScope::Linear);

    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): the `do` expressions being visited, innermost last. `outer` is the
    // scope around the expression; `joined` merges what each `give` so far saw, relative to `outer`.
    struct GiveExit
    {
        DfgScope* outer;
        DfgScope* joined;
    };
    std::vector<GiveExit> giveExits;

    // Luwu try expressions: a `try` whose expression is being visited. An error can leave it before or after any assignment
    // in it, so the code after the `try` sees every version of the variables it assigned.
    struct OpenTry
    {
        // The scope around the `try`
        DfgScope* outer;
        // Each variable from outside that the `try` assigned, with its def before the `try` and every def after
        DenseHashMap<Symbol, std::vector<DefId>> versions{Symbol{}};
    };
    // Innermost last, within the innermost function
    std::vector<OpenTry> openTries;

    void recordTryAssignment(Symbol symbol, DefId assigned);

    // How many `do` expressions have been visited. An expression held one if visiting it raised the count
    size_t doCount = 0;

    void join(DfgScope* p, DfgScope* a, DfgScope* b, OuterDefCache* outerDefs = nullptr);
    void joinBindings(DfgScope* p, const DfgScope& a, const DfgScope& b, OuterDefCache* outerDefs);
    void joinProps(DfgScope* result, const DfgScope& a, const DfgScope& b, OuterDefCache* outerDefs);

    DefId lookup(Symbol symbol, Location location);
    DefId lookup(DefId def, const std::string& key, Location location);

    ControlFlow visit(AstStatBlock* b);
    ControlFlow visitBlockWithoutChildScope(AstStatBlock* b);

    ControlFlow visit(AstStat* s);
    ControlFlow visit(AstStatIf* i);
    ControlFlow joinBranches(
        DfgScope* thenScope,
        DfgScope* elseScope,
        ControlFlow thencf,
        ControlFlow elsecf,
        OuterDefCache* outerDefs = nullptr
    );
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md)
    ControlFlow visit(AstStatMatch* m);
    void visitMatchSubject(const AstMatchSubject& subject);
    ControlFlow visitMatchArmBlocks(const AstMatchSubject& subject, const AstArray<AstMatchArm>& arms);
    void visitMatchArmValues(const AstMatchSubject& subject, const AstArray<AstMatchArm>& arms);
    ControlFlow visit(AstStatWhile* w);
    ControlFlow visit(AstStatRepeat* r);
    ControlFlow visit(AstStatBreak* b);
    ControlFlow visit(AstStatContinue* c);
    ControlFlow visit(AstStatReturn* r);
    ControlFlow visit(AstStatExpr* e);
    std::optional<DefId> getHoistedDef(AstLocal* local);
    ControlFlow visit(AstStatLocal* l);
    void visitIfClauses(const AstArray<AstIfClause>& clauses);
    ControlFlow visit(AstStatGive* g);
    ControlFlow visit(AstStatComprehensionItem* i);
    ControlFlow visit(AstStatFor* f);
    ControlFlow visit(AstStatForIn* f);
    ControlFlow visit(AstStatAssign* a);
    ControlFlow visit(AstStatCompoundAssign* c);
    ControlFlow visit(AstStatPush* p);
    ControlFlow visit(AstStatOkAssign* o);
    ControlFlow visit(AstStatFunction* f);
    ControlFlow visit(AstStatLocalFunction* l);
    ControlFlow visit(AstStatTypeAlias* t);
    ControlFlow visit(AstStatTypeFunction* f);
    ControlFlow visit(AstStatDeclareGlobal* d);
    ControlFlow visit(AstStatDeclareFunction* d);
    ControlFlow visit(AstStatDeclareExternType* d);
    ControlFlow visit(AstStatClass* d);
    ControlFlow visit(AstStatDeclareClass* d);
    void visitClassShape(AstStatClass* d);
    // Gives the name of a class, trait or tag its def
    void bindClassName(AstStatClass* d);
    ControlFlow visit(AstStatError* error);

    DataFlowResult visitExpr(AstExpr* e);
    DataFlowResult visitExpr(AstExprGroup* group);
    DataFlowResult visitExpr(AstExprLocal* l);
    DataFlowResult visitExpr(AstExprGlobal* g);
    DataFlowResult visitExpr(AstExprCall* c);
    DataFlowResult visitExpr(AstExprIndexName* i);
    DataFlowResult visitExpr(AstExprIndexExpr* i);

    DataFlowResult visitExpr(AstExprFunction* f);
    DataFlowResult visitFunction(AstExprFunction* f, NotNull<DfgScope> signatureScope);

    DataFlowResult visitExpr(AstExprTable* t);
    DataFlowResult visitExpr(AstExprUnary* u);
    DataFlowResult visitExpr(AstExprPop* p);
    DataFlowResult visitExpr(AstExprBinary* b);
    DataFlowResult visitExpr(AstExprCompareChain* c);
    DataFlowResult visitExpr(AstExprTypeAssertion* t);
    DataFlowResult visitExpr(AstExprIfElse* i);
    DataFlowResult visitExpr(AstExprDo* d);
    DataFlowResult visitExpr(AstExprMatch* m);
    DataFlowResult visitExpr(AstExprTableComprehension* c);
    DataFlowResult visitExpr(AstExprInterpString* i);
    DataFlowResult visitExpr(AstExprInstantiate* i);
    DataFlowResult visitExpr(AstExprTry* t);
    DataFlowResult visitExpr(AstExprOkStep* o);
    DataFlowResult visitExpr(AstExprOkTest* o);
    DataFlowResult visitExpr(AstExprOkChain* o);
    DataFlowResult visitExpr(AstExprOkCoalesce* o);
    DataFlowResult visitExpr(AstExprError* error);

    void visitLValue(AstExpr* e, DefId incomingDef);
    DefId visitLValue(AstExprLocal* l, DefId incomingDef);
    DefId visitLValue(AstExprGlobal* g, DefId incomingDef);
    DefId visitLValue(AstExprIndexName* i, DefId incomingDef);
    void forgetPositions(DefId parentDef, const Location& location);
    DefId visitLValue(AstExprIndexExpr* i, DefId incomingDef);
    DefId visitLValue(AstExprError* e, DefId incomingDef);

    void visitType(AstType* t);
    void visitType(AstTypeReference* r);
    void visitType(AstTypeTable* t);
    void visitType(AstTypeFunction* f);
    void visitErrorHint(AstType* errorHint);
    void visitType(AstTypeTypeof* t);
    void visitType(AstTypeUnion* u);
    void visitType(AstTypeIntersection* i);
    void visitType(AstTypeError* error);

    void visitTypePack(AstTypePack* p);
    void visitTypePack(AstTypePackExplicit* e);
    void visitTypePack(AstTypePackVariadic* v);
    void visitTypePack(AstTypePackGeneric* g);

    void visitTypeList(AstTypeList l);

    void visitGenerics(AstArray<AstGenericType*> g);
    void visitGenericPacks(AstArray<AstGenericTypePack*> g);
};

} // namespace Luau
