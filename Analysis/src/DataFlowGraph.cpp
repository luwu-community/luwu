// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/DataFlowGraph.h"

#include "Luau/Ast.h"
#include "Luau/BuiltinDefinitions.h"
#include "Luau/Def.h"
#include "Luau/Common.h"
#include "Luau/Error.h"
#include "Luau/TimeTrace.h"

#include <algorithm>
#include <cmath>
#include <optional>

LUAU_FASTFLAG(DebugLuauFreezeArena)
LUAU_FASTFLAG(LuauSolverV2)
LUAU_FASTFLAG(LuwuClasses)
LUAU_FASTFLAG(LuwuDefaultArguments)

namespace Luau
{


struct PushScope
{
    ScopeStack& stack;
    size_t previousSize;

    PushScope(ScopeStack& stack, DfgScope* scope)
        : stack(stack)
        , previousSize(stack.size())
    {
        // `scope` should never be `nullptr` here.
        LUAU_ASSERT(scope);
        stack.push_back(scope);
    }

    ~PushScope()
    {
        // If somehow this stack has _shrunk_ to be smaller than we expect,
        // something very strange has happened.
        LUAU_ASSERT(stack.size() > previousSize);

        const DfgScope* ending = stack[previousSize];
        for (const Def* def : ending->locals)
            ending->endedLocals->insert(def);

        while (stack.size() > previousSize)
            stack.pop_back();
    }
};

const RefinementKey* RefinementKeyArena::leaf(DefId def)
{
    return allocator.allocate(RefinementKey{nullptr, def, std::nullopt});
}

const RefinementKey* RefinementKeyArena::node(const RefinementKey* parent, DefId def, const std::string& propName)
{
    return allocator.allocate(RefinementKey{parent, def, propName});
}

DataFlowGraph::DataFlowGraph(NotNull<DefArena> defArena, NotNull<RefinementKeyArena> keyArena)
    : defArena{defArena}
    , keyArena{keyArena}
{
}

DefId DataFlowGraph::getDef(const AstExpr* expr) const
{
    auto def = astDefs.find(expr);
    LUAU_ASSERT(def);
    return NotNull{*def};
}

std::optional<DefId> DataFlowGraph::getDefOptional(const AstExpr* expr) const
{
    auto def = astDefs.find(expr);
    if (!def)
        return std::nullopt;
    return NotNull{*def};
}

DefId DataFlowGraph::getDef(const AstLocal* local) const
{
    auto def = localDefs.find(local);
    LUAU_ASSERT(def);
    return NotNull{*def};
}

DefId DataFlowGraph::getDef(const AstStatDeclareGlobal* global) const
{
    auto def = declaredDefs.find(global);
    LUAU_ASSERT(def);
    return NotNull{*def};
}

DefId DataFlowGraph::getDef(const AstStatDeclareFunction* func) const
{
    auto def = declaredDefs.find(func);
    LUAU_ASSERT(def);
    return NotNull{*def};
}

const RefinementKey* DataFlowGraph::getRefinementKey(const AstExpr* expr) const
{
    if (auto key = astRefinementKeys.find(expr))
        return *key;

    return nullptr;
}

const RefinementKey* DataFlowGraph::getRefinementKey(const AstLocal* local) const
{
    if (auto key = ifBindingRefinementKeys.find(local))
        return *key;

    return nullptr;
}

std::optional<Symbol> DataFlowGraph::getSymbolFromDef(const Def* def) const
{
    if (auto ref = defToSymbol.find(def))
        return *ref;

    return std::nullopt;
}

bool DataFlowGraph::isAssigningRightSide(const AstExpr* right) const
{
    return assigningRightSides.contains(right);
}

bool DataFlowGraph::callNeverReturns(const AstExprCall* call) const
{
    return Luau::callNeverReturns(call, neverReturningCalls);
}

std::optional<DefId> DfgScope::lookup(Symbol symbol) const
{
    for (const DfgScope* current = this; current; current = current->parent)
    {
        if (auto def = current->bindings.find(symbol))
            return NotNull{*def};
    }

    return std::nullopt;
}

std::optional<DefId> DfgScope::lookup(DefId def, const std::string& key) const
{
    for (const DfgScope* current = this; current; current = current->parent)
    {
        if (auto props = current->props.find(def))
        {
            if (auto it = props->find(key); it != props->end())
                return NotNull{it->second};
        }
    }

    return std::nullopt;
}

void DfgScope::inherit(const DfgScope* childScope, OuterDefCache* outerDefs)
{
    for (const auto& [k, a] : childScope->bindings)
    {
        if (outerDefs ? outerDefs->lookup(this, k) : lookup(k))
            bindings[k] = a;
    }

    for (const auto& [k1, a1] : childScope->props)
    {
        if (endedLocals->contains(k1))
            continue;

        for (const auto& [k2, a2] : a1)
            props[k1][k2] = a2;
    }
}

template<typename Find>
void OuterDefCache::search(Entry& entry, const DfgScope* from, Find find)
{
    entry = Entry{};
    for (const DfgScope* current = from; current; current = current->parent)
    {
        if (const Def* def = find(current))
        {
            entry = Entry{current, def};
            return;
        }
    }
}

std::optional<DefId> OuterDefCache::lookup(const DfgScope* scope, Symbol symbol)
{
    // Joins write to `scope` itself. Only the results from the scopes around it are remembered.
    if (auto def = scope->bindings.find(symbol))
        return NotNull{*def};

    auto find = [&](const DfgScope* current) -> const Def*
    {
        auto def = current->bindings.find(symbol);
        return def ? *def : nullptr;
    };

    auto [entry, fresh] = bindings.try_insert(symbol, Entry{});
    if (fresh || (entry.scope && entry.scope->depth >= scope->depth))
        search(entry, scope->parent, find);

    if (!entry.def)
        return std::nullopt;
    return NotNull{entry.def};
}

std::optional<DefId> OuterDefCache::lookup(const DfgScope* scope, DefId def, const std::string& key)
{
    auto find = [&](const DfgScope* current) -> const Def*
    {
        auto found = current->props.find(def);
        if (!found)
            return nullptr;

        auto it = found->find(key);
        return it != found->end() ? it->second : nullptr;
    };

    if (const Def* found = find(scope))
        return NotNull{found};

    auto [it, fresh] = props[def].try_emplace(key);
    Entry& entry = it->second;
    if (fresh || (entry.scope && entry.scope->depth >= scope->depth))
        search(entry, scope->parent, find);

    if (!entry.def)
        return std::nullopt;
    return NotNull{entry.def};
}

DataFlowGraphBuilder::DataFlowGraphBuilder(NotNull<DefArena> defArena, NotNull<RefinementKeyArena> keyArena)
    : graph{defArena, keyArena}
    , defArena{defArena}
    , keyArena{keyArena}
{
}

DataFlowGraph DataFlowGraphBuilder::build(
    AstStatBlock* block,
    NotNull<DefArena> defArena,
    NotNull<RefinementKeyArena> keyArena,
    NotNull<struct InternalErrorReporter> handle,
    const NeverReturningCalls* neverReturningCalls
)
{
    LUAU_TIMETRACE_SCOPE("DataFlowGraphBuilder::build", "Typechecking");

    DataFlowGraphBuilder builder(defArena, keyArena);
    builder.handle = handle;
    builder.graph.neverReturningCalls = neverReturningCalls;

    DenseHashSet<const Def*> endedLocals{nullptr};
    DfgScope* moduleScope = builder.scopes.emplace_back(new DfgScope{nullptr, DfgScope::ScopeType::Linear}).get();
    moduleScope->endedLocals = &endedLocals;
    PushScope ps{builder.scopeStack, moduleScope};
    builder.visitBlockWithoutChildScope(block);
    builder.resolveCaptures();

    for (const auto& [_, properties] : moduleScope->props)
        builder.graph.modulePropertyOwners += properties.empty() ? 0 : 1;

    for (const std::unique_ptr<DfgScope>& scope : builder.scopes)
    {
        for (const auto& [_, properties] : scope->props)
            builder.graph.scopePropertyOwners += properties.empty() ? 0 : 1;
    }

    if (FFlag::DebugLuauFreezeArena)
    {
        builder.defArena->allocator.freeze();
        builder.keyArena->allocator.freeze();
    }

    return std::move(builder.graph);
}

size_t DataFlowGraph::countModulePropertyOwners() const
{
    return modulePropertyOwners;
}

size_t DataFlowGraph::countScopePropertyOwners() const
{
    return scopePropertyOwners;
}

DataFlowGraph DataFlowGraphBuilder::empty(NotNull<DefArena> defArena, NotNull<RefinementKeyArena> keyArena)
{
    return DataFlowGraph{defArena, keyArena};
}

void DataFlowGraphBuilder::resolveCaptures()
{
    for (const auto& [_, capture] : captures)
    {
        std::vector<DefId> operands;
        LUAU_ASSERT(capture.versionOffset <= capture.allVersions.size());
        collectOperands({capture.allVersions.begin() + capture.versionOffset, capture.allVersions.end()}, &operands);

        for (DefId captureDef : capture.captureDefs)
        {
            Phi* phi = const_cast<Phi*>(get<Phi>(captureDef));
            LUAU_ASSERT(phi);
            LUAU_ASSERT(phi->operands.empty());
            phi->operands = operands;
        }
    }
}

NotNull<DfgScope> DataFlowGraphBuilder::currentScope()
{
    LUAU_ASSERT(!scopeStack.empty());
    return NotNull{scopeStack.back()};
}

DfgScope* DataFlowGraphBuilder::makeChildScope(DfgScope::ScopeType scopeType)
{
    return scopes.emplace_back(new DfgScope{currentScope(), scopeType}).get();
}

void DataFlowGraphBuilder::join(DfgScope* p, DfgScope* a, DfgScope* b, OuterDefCache* outerDefs)
{
    joinBindings(p, *a, *b, outerDefs);
    joinProps(p, *a, *b, outerDefs);
}

void DataFlowGraphBuilder::joinBindings(DfgScope* p, const DfgScope& a, const DfgScope& b, OuterDefCache* outerDefs)
{
    auto lookup = [&](Symbol sym)
    {
        return outerDefs ? outerDefs->lookup(p, sym) : p->lookup(sym);
    };

    auto join = [&](auto sym, auto def1, auto def2)
    {
        // Refinements are keyed on `DefId`s, meaning that allocating
        // a trivial phi node like this *breaks* refinements.
        if (def1 == def2)
            p->bindings[sym] = def1;
        else
            p->bindings[sym] = defArena->phi(NotNull{def1}, NotNull{def2});
    };

    for (const auto& [sym, def1] : a.bindings)
    {
        if (auto def2 = b.bindings.find(sym))
            join(sym, def1, *def2);
        else if (auto def2 = lookup(sym))
            join(sym, def1, *def2);
    }

    for (const auto& [sym, def1] : b.bindings)
    {
        if (auto def2 = lookup(sym))
            join(sym, def1, *def2);
    }
}

void DataFlowGraphBuilder::joinProps(DfgScope* result, const DfgScope& a, const DfgScope& b, OuterDefCache* outerDefs)
{
    auto lookup = [&](DefId parent, const std::string& key)
    {
        return outerDefs ? outerDefs->lookup(result, parent, key) : result->lookup(parent, key);
    };

    auto phinodify = [&](DfgScope* scope, const auto& a, const auto& b, DefId parent) mutable
    {
        auto& p = scope->props[parent];
        for (const auto& [k, defA] : a)
        {
            if (auto it = b.find(k); it != b.end())
                p[k] = defArena->phi(NotNull{it->second}, NotNull{defA});
            else if (auto it = p.find(k); it != p.end())
                p[k] = defArena->phi(NotNull{it->second}, NotNull{defA});
            else if (auto def2 = lookup(parent, k))
                p[k] = defArena->phi(*def2, NotNull{defA});
            else
                p[k] = defA;
        }

        for (const auto& [k, defB] : b)
        {
            if (auto it = a.find(k); it != a.end())
                continue;
            else if (auto it = p.find(k); it != p.end())
                p[k] = defArena->phi(NotNull{it->second}, NotNull{defB});
            else if (auto def2 = lookup(parent, k))
                p[k] = defArena->phi(*def2, NotNull{defB});
            else
                p[k] = defB;
        }
    };

    for (const auto& [def, a1] : a.props)
    {
        if (result->endedLocals->contains(def))
            continue;

        result->props.try_insert(def, {});
        if (auto a2 = b.props.find(def))
            phinodify(result, a1, *a2, NotNull{def});
        else if (auto a2 = result->props.find(def))
            phinodify(result, a1, *a2, NotNull{def});
    }

    for (const auto& [def, a1] : b.props)
    {
        if (result->endedLocals->contains(def))
            continue;

        result->props.try_insert(def, {});
        if (a.props.find(def))
            continue;
        else if (auto a2 = result->props.find(def))
            phinodify(result, a1, *a2, NotNull{def});
    }
}

DefId DataFlowGraphBuilder::lookup(Symbol symbol, Location location)
{
    DfgScope* scope = currentScope();

    // true if any of the considered scopes are a loop.
    bool outsideLoopScope = false;
    for (DfgScope* current = scope; current; current = current->parent)
    {
        outsideLoopScope = outsideLoopScope || current->scopeType == DfgScope::Loop;

        if (auto found = current->bindings.find(symbol))
            return NotNull{*found};
        else if (current->scopeType == DfgScope::Function)
        {
            FunctionCapture& capture = captures[symbol];
            DefId captureDef = defArena->phi({});
            capture.captureDefs.push_back(captureDef);

            // If we are outside of a loop scope, then we don't want to actually bind
            // uses of `symbol` to this new phi node since it will not get populated.
            if (!outsideLoopScope)
                scope->bindings[symbol] = captureDef;

            return NotNull{captureDef};
        }
    }

    DefId result = defArena->freshCell(symbol, location);
    scope->bindings[symbol] = result;
    captures[symbol].allVersions.push_back(result);
    return result;
}

DefId DataFlowGraphBuilder::lookup(DefId def, const std::string& key, Location location)
{
    DfgScope* scope = currentScope();
    for (DfgScope* current = scope; current; current = current->parent)
    {
        if (auto props = current->props.find(def))
        {
            if (auto it = props->find(key); it != props->end())
                return NotNull{it->second};
        }
        else if (auto phi = get<Phi>(def); phi && phi->operands.empty() && current->scopeType == DfgScope::Function)
        {
            DefId result = defArena->freshCell(def->name, location);
            scope->props[def][key] = result;
            return result;
        }
    }

    if (auto phi = get<Phi>(def))
    {
        std::vector<DefId> defs;
        for (DefId operand : phi->operands)
            defs.push_back(lookup(operand, key, location));

        DefId result = defArena->phi(defs);
        scope->props[def][key] = result;
        return result;
    }
    else if (get<Cell>(def))
    {
        DefId result = defArena->freshCell(def->name, location);
        scope->props[def][key] = result;
        return result;
    }
    else
        handle->ice("Inexhaustive lookup cases in DataFlowGraphBuilder::lookup");
}

ControlFlow DataFlowGraphBuilder::visit(AstStatBlock* b)
{
    DfgScope* child = makeChildScope();

    ControlFlow cf;
    {
        PushScope ps{scopeStack, child};
        cf = visitBlockWithoutChildScope(b);
    }

    currentScope()->inherit(child);
    return cf;
}

ControlFlow DataFlowGraphBuilder::visitBlockWithoutChildScope(AstStatBlock* b)
{
    // Luwu Final Bindings (rfcs/final-bindings.md): code above a final binding, class, or tag in its block can name it
    forEachFinalLocal(
        b,
        [&](AstLocal* local)
        {
            currentScope()->bindings[local] = defArena->freshCell(local, local->location);
        }
    );

    std::optional<ControlFlow> firstControlFlow;
    for (AstStat* stat : b->body)
    {
        ControlFlow cf = visit(stat);
        if (cf != ControlFlow::None && !firstControlFlow)
            firstControlFlow = cf;
    }

    return firstControlFlow.value_or(ControlFlow::None);
}

ControlFlow DataFlowGraphBuilder::visit(AstStat* s)
{
    if (auto b = s->as<AstStatBlock>())
        return visit(b);
    else if (auto i = s->as<AstStatIf>())
        return visit(i);
    else if (auto m = s->as<AstStatMatch>())
        return visit(m);
    else if (auto w = s->as<AstStatWhile>())
        return visit(w);
    else if (auto r = s->as<AstStatRepeat>())
        return visit(r);
    else if (auto b = s->as<AstStatBreak>())
        return visit(b);
    else if (auto c = s->as<AstStatContinue>())
        return visit(c);
    else if (auto r = s->as<AstStatReturn>())
        return visit(r);
    else if (auto g = s->as<AstStatGive>())
        return visit(g);
    else if (auto i = s->as<AstStatComprehensionItem>())
        return visit(i);
    else if (auto e = s->as<AstStatExpr>())
        return visit(e);
    else if (auto l = s->as<AstStatLocal>())
        return visit(l);
    else if (auto f = s->as<AstStatFor>())
        return visit(f);
    else if (auto f = s->as<AstStatForIn>())
        return visit(f);
    else if (auto a = s->as<AstStatAssign>())
        return visit(a);
    else if (auto c = s->as<AstStatCompoundAssign>())
        return visit(c);
    else if (auto p = s->as<AstStatPush>())
        return visit(p);
    else if (auto o = s->as<AstStatOkAssign>())
        return visit(o);
    else if (auto f = s->as<AstStatFunction>())
        return visit(f);
    else if (auto l = s->as<AstStatLocalFunction>())
        return visit(l);
    else if (auto t = s->as<AstStatTypeAlias>())
        return visit(t);
    else if (auto f = s->as<AstStatTypeFunction>())
        return visit(f);
    else if (auto d = s->as<AstStatDeclareGlobal>())
        return visit(d);
    else if (auto d = s->as<AstStatDeclareFunction>())
        return visit(d);
    else if (auto d = s->as<AstStatDeclareExternType>())
        return visit(d);
    else if (auto d = s->as<AstStatDeclareClass>())
        return visit(d);
    else if (auto d = s->as<AstStatClass>())
    {
        LUAU_ASSERT(FFlag::LuwuClasses);
        return visit(d);
    }
    else if (auto error = s->as<AstStatError>())
        return visit(error);
    else
        handle->ice("Unknown AstStat in DataFlowGraphBuilder::visit");
}

// Luwu If Local (rfcs/control-flow/if-local.md): visits a `when` chain in the scope of the branch it guards. A binding's
// declaration is an ordinary `local`; its def also gets the refinement key the binding is narrowed through.
void DataFlowGraphBuilder::visitIfClauses(const AstArray<AstIfClause>& clauses)
{
    for (const AstIfClause& clause : clauses)
    {
        if (!clause.declaration)
        {
            visitExpr(clause.expr);
            continue;
        }

        visit(clause.declaration);

        DefId def = graph.getDef(clause.local);
        graph.ifBindingRefinementKeys[clause.local] = keyArena->leaf(def);
        graph.defToSymbol[def] = clause.local;
    }
}

ControlFlow DataFlowGraphBuilder::visit(AstStatIf* i)
{
    DfgScope* thenScope = makeChildScope();
    DfgScope* elseScope = makeChildScope();

    if (i->clauses.size == 0)
        visitExpr(i->condition);

    ControlFlow thencf;
    {
        PushScope ps{scopeStack, thenScope};
        visitIfClauses(i->clauses);
        thencf = visit(i->thenbody);
    }

    ControlFlow elsecf = ControlFlow::None;
    if (i->elsebody)
    {
        PushScope ps{scopeStack, elseScope};
        elsecf = visit(i->elsebody);
    }

    return joinBranches(thenScope, elseScope, thencf, elsecf);
}

// What the code after a two-way branch sees, and how the whole statement leaves
ControlFlow DataFlowGraphBuilder::joinBranches(
    DfgScope* thenScope,
    DfgScope* elseScope,
    ControlFlow thencf,
    ControlFlow elsecf,
    OuterDefCache* outerDefs
)
{
    DfgScope* scope = currentScope();
    // If the control flow from the `if` or `else` block is non-linear,
    // then we should assume that the _other_ branch is the one taken.
    if (thencf != ControlFlow::None && elsecf == ControlFlow::None)
        scope->inherit(elseScope, outerDefs);
    else if (thencf == ControlFlow::None && elsecf != ControlFlow::None)
        scope->inherit(thenScope, outerDefs);
    else if ((thencf | elsecf) == ControlFlow::None)
        join(scope, thenScope, elseScope, outerDefs);

    // Luwu: nothing reads a branch's properties after this join. Upstream keeps them, so each branch of an `if` chain holds
    // a copy of what all the branches after it read, a global's members included.
    thenScope->props = DfgScope::Props{nullptr};
    elseScope->props = DfgScope::Props{nullptr};

    // Luwu: nothing reads a branch's properties after this join. Upstream keeps them, so each branch of an `if` chain holds
    // a copy of what all the branches after it read, a global's members included.
    thenScope->props = DfgScope::Props{nullptr};
    elseScope->props = DfgScope::Props{nullptr};

    // Luwu: nothing reads a branch's properties after this join. Upstream keeps them, so each branch of an `if` chain holds
    // a copy of what all the branches after it read, a global's members included.
    thenScope->props = DfgScope::Props{nullptr};
    elseScope->props = DfgScope::Props{nullptr};

    // Luwu: nothing reads a branch's properties after this join. Upstream keeps them, so each branch of an `if` chain holds
    // a copy of what all the branches after it read, a global's members included.
    thenScope->props = DfgScope::Props{nullptr};
    elseScope->props = DfgScope::Props{nullptr};

    if (thencf == elsecf)
        return thencf;
    else if (matches(thencf, ControlFlow::Returns | ControlFlow::Throws) && matches(elsecf, ControlFlow::Returns | ControlFlow::Throws))
        return ControlFlow::Returns;
    else
        return ControlFlow::None;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the header's declaration of the subject, or the local the
// arms test
void DataFlowGraphBuilder::visitMatchSubject(const AstMatchSubject& subject)
{
    if (subject.declaration)
        visit(subject.declaration);
    else
        visitExpr(subject.value);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the arms run like an `if` chain, in a scope that holds the
// subject
ControlFlow DataFlowGraphBuilder::visit(AstStatMatch* m)
{
    DfgScope* outer = currentScope();
    DfgScope* matchScope = makeChildScope();

    ControlFlow cf;
    {
        PushScope ps{scopeStack, matchScope};
        visitMatchSubject(m->subject);
        cf = visitMatchArmBlocks(m->subject, m->arms);
    }

    outer->inherit(matchScope);
    return cf;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): each arm and the arms after it run as an `if` whose `else`
// is the rest. This loops over the arms because recursing once per arm overflows the stack on a long `match`.
ControlFlow DataFlowGraphBuilder::visitMatchArmBlocks(const AstMatchSubject& subject, const AstArray<AstMatchArm>& arms)
{
    struct Branch
    {
        DfgScope* thenScope;
        DfgScope* restScope;
        ControlFlow thencf;
    };

    std::vector<Branch> branches;
    // Luwu try expressions: `try` raises the errors that reach the end of arms that take every `Ok`
    bool raisesAfterArms = subject.tried && matchesEveryValue(subject, arms);
    ControlFlow cf = raisesAfterArms ? ControlFlow::Throws : ControlFlow::None;

    for (const AstMatchArm& arm : arms)
    {
        if (!arm.condition)
        {
            cf = visit(arm.body);
            break;
        }

        DfgScope* thenScope = makeChildScope();
        DfgScope* restScope = makeChildScope();

        if (arm.clauses.size == 0)
            visitExpr(arm.condition);

        ControlFlow thencf;
        {
            PushScope ps{scopeStack, thenScope};
            visitIfClauses(arm.clauses);
            thencf = visit(arm.body);
        }

        branches.push_back({thenScope, restScope, thencf});
        // The arms after this one are visited inside `restScope`
        scopeStack.push_back(restScope);
    }

    OuterDefCache outerDefs;
    for (auto branch = branches.rbegin(); branch != branches.rend(); ++branch)
    {
        scopeStack.pop_back();
        cf = joinBranches(branch->thenScope, branch->restScope, branch->thencf, cf, &outerDefs);
    }

    return cf;
}

ControlFlow DataFlowGraphBuilder::visit(AstStatWhile* w)
{
    // FIXME: This is unsound, as it does not consider the _second_ loop
    // iteration. Consider something like:
    //
    //   local function f(_: number) end
    //   local x = 42
    //   while math.random () > 0.5 do
    //       f(x)
    //       x = ""
    //   end
    //
    // While the first iteration is fine, the second iteration would
    // allow a string to flow into a position that expects.
    DfgScope* whileScope = makeChildScope(DfgScope::Loop);

    ControlFlow cf;
    {
        PushScope ps{scopeStack, whileScope};
        // Luwu If Local (rfcs/control-flow/if-local.md): a `when` chain's bindings are declared in the loop's scope
        if (w->clauses.size == 0)
            visitExpr(w->condition);
        else
            visitIfClauses(w->clauses);
        cf = visit(w->body);
    }

    auto scope = currentScope();
    // If the inner loop unconditionally returns or throws we shouldn't
    // consume any type state from the loop body.
    if (!matches(cf, ControlFlow::Returns | ControlFlow::Throws))
        join(scope, scope, whileScope);

    return ControlFlow::None;
}

ControlFlow DataFlowGraphBuilder::visit(AstStatRepeat* r)
{
    // See comment in visit(AstStatWhile*): this is unsound as it
    // does not consider the _second_ loop iteration.
    DfgScope* repeatScope = makeChildScope(DfgScope::Loop);

    ControlFlow cf;

    {
        PushScope ps{scopeStack, repeatScope};
        cf = visitBlockWithoutChildScope(r->body);
        visitExpr(r->condition);
    }

    // Ultimately: the options for a repeat-until loop are more
    // straightforward.
    currentScope()->inherit(repeatScope);

    // `repeat` loops will unconditionally fire: if the internal control
    // flow is unconditionally a break or continue, then we have linear
    // control flow, but if it's throws or returns, then we need to
    // return _that_ to the parent.
    return matches(cf, ControlFlow::Breaks | ControlFlow::Continues) ? ControlFlow::None : cf;
}

ControlFlow DataFlowGraphBuilder::visit(AstStatBreak* b)
{
    return ControlFlow::Breaks;
}

ControlFlow DataFlowGraphBuilder::visit(AstStatContinue* c)
{
    return ControlFlow::Continues;
}

ControlFlow DataFlowGraphBuilder::visit(AstStatReturn* r)
{
    for (AstExpr* e : r->list)
        visitExpr(e);

    return ControlFlow::Returns;
}

ControlFlow DataFlowGraphBuilder::visit(AstStatExpr* e)
{
    visitExpr(e->expr);
    if (auto call = e->expr->as<AstExprCall>(); call && graph.callNeverReturns(call))
        return ControlFlow::Throws;
    else
        return ControlFlow::None;
}

// Luwu Final Bindings (rfcs/final-bindings.md): the def that code above a final binding's declaration reads
std::optional<DefId> DataFlowGraphBuilder::getHoistedDef(AstLocal* local)
{
    const Def* const* hoisted = local->isFinal ? currentScope()->bindings.find(local) : nullptr;
    if (!hoisted || !graph.defToSymbol.contains(*hoisted))
        return std::nullopt;

    return NotNull{*hoisted};
}

ControlFlow DataFlowGraphBuilder::visit(AstStatLocal* l)
{
    // We're gonna need a `visitExprList` and `visitVariadicExpr` (function calls and `...`)
    std::vector<DefId> defs;
    defs.reserve(l->values.size);
    for (AstExpr* e : l->values)
        defs.push_back(visitExpr(e).def);

    for (size_t i = 0; i < l->vars.size; ++i)
    {
        AstLocal* local = l->vars.data[i];
        if (local->annotation)
            visitType(local->annotation);

        // We need to create a new def to intentionally avoid alias tracking, but we'd like to
        // make sure that the non-aliased defs are also marked as a subscript for refinements.
        bool subscripted = i < defs.size() && containsSubscriptedDefinition(defs[i]);
        DefId def = defArena->freshCell(local, local->location, subscripted);
        if (i < l->values.size)
        {
            AstExpr* e = l->values.data[i];
            if (e->is<AstExprTable>())
            {
                def = defs[i];
            }
        }
        def = getHoistedDef(local).value_or(def);
        graph.localDefs[local] = def;
        currentScope()->bindings[local] = def;
        currentScope()->locals.push_back(def);
        captures[local].allVersions.push_back(def);
    }

    return ControlFlow::None;
}

ControlFlow DataFlowGraphBuilder::visit(AstStatFor* f)
{
    // See comment in visit(AstStatWhile*): this is unsound as it
    // does not consider the _second_ loop iteration.
    DfgScope* forScope = makeChildScope(DfgScope::Loop);

    visitExpr(f->from);
    visitExpr(f->to);
    if (f->step)
        visitExpr(f->step);

    ControlFlow cf;
    {
        PushScope ps{scopeStack, forScope};

        if (f->var->annotation)
            visitType(f->var->annotation);

        DefId def = defArena->freshCell(f->var, f->var->location);
        graph.localDefs[f->var] = def;
        currentScope()->bindings[f->var] = def;
        currentScope()->locals.push_back(def);
        captures[f->var].allVersions.push_back(def);

        cf = visit(f->body);
    }

    auto scope = currentScope();
    // If the inner loop unconditionally returns or throws we shouldn't
    // consume any type state from the loop body.
    if (!matches(cf, ControlFlow::Returns | ControlFlow::Throws))
        join(scope, scope, forScope);

    return ControlFlow::None;
}

ControlFlow DataFlowGraphBuilder::visit(AstStatForIn* f)
{
    DfgScope* forScope = makeChildScope(DfgScope::Loop);

    ControlFlow cf;
    {
        PushScope ps{scopeStack, forScope};

        for (AstLocal* local : f->vars)
        {
            if (local->annotation)
                visitType(local->annotation);

            DefId def = defArena->freshCell(local, local->location);
            graph.localDefs[local] = def;
            currentScope()->bindings[local] = def;
            currentScope()->locals.push_back(def);
            captures[local].allVersions.push_back(def);
        }

        // TODO(controlflow): entry point has a back edge from exit point
        // We're gonna need a `visitExprList` and `visitVariadicExpr` (function calls and `...`)
        for (AstExpr* e : f->values)
            visitExpr(e);

        cf = visit(f->body);
    }

    auto scope = currentScope();
    // If the inner loop unconditionally returns or throws we shouldn't
    // consume any type state from the loop body.
    if (!matches(cf, ControlFlow::Returns | ControlFlow::Throws))
        join(scope, scope, forScope);

    return ControlFlow::None;
}

ControlFlow DataFlowGraphBuilder::visit(AstStatAssign* a)
{
    std::vector<DefId> defs;
    defs.reserve(a->values.size);
    for (AstExpr* e : a->values)
        defs.push_back(visitExpr(e).def);

    for (size_t i = 0; i < a->vars.size; ++i)
    {
        AstExpr* v = a->vars.data[i];
        visitLValue(v, i < defs.size() ? defs[i] : defArena->freshCell(Symbol{}, v->location));
    }

    return ControlFlow::None;
}

ControlFlow DataFlowGraphBuilder::visit(AstStatCompoundAssign* c)
{
    (void)visitExpr(c->value);
    (void)visitExpr(c->var);

    return ControlFlow::None;
}

// Luwu Push and Pop Operators (rfcs/push-pop-operators.md): a push changes the container, not the variable holding it, so
// the target is only read
ControlFlow DataFlowGraphBuilder::visit(AstStatPush* p)
{
    (void)visitExpr(p->target);

    for (AstExpr* value : p->values)
        (void)visitExpr(value);

    return ControlFlow::None;
}

// Luwu ok operators: `read` is the old value, and `var` gets a new definition
ControlFlow DataFlowGraphBuilder::visit(AstStatOkAssign* o)
{
    (void)visitExpr(o->read);
    DefId value = visitExpr(o->value).def;
    visitLValue(o->var, value);

    return ControlFlow::None;
}

ControlFlow DataFlowGraphBuilder::visit(AstStatFunction* f)
{
    // In the old solver, we assumed that the name of the function is always a function in the body
    // but this isn't true, e.g. the following example will print `5`, not a function address.
    //
    // local function f() print(f) end
    // local g = f
    // f = 5
    // g() --> 5
    //
    // which is evidence that references to variables must be a phi node of all possible definitions,
    // but for bug compatibility, we'll assume the same thing here.
    visitLValue(f->name, defArena->freshCell(Symbol{}, f->name->location));

    // This logic is for supporting:
    //
    //  local coolmath = {}
    //  function coolmath.factorial(n: number)
    //      if n <= 1 then
    //          return 1
    //      else
    //          return coolmath.factorial(n - 1) * n
    //      end
    //  end
    //
    // We want to ensure that the `coolmath.factorial` inside the function
    // statement uses the ungeneralized function type. Without any
    // intervention we would use the version from the captured `coolmath`
    // upvalue, which would be the generalized type. That would cause
    // the above snippet to _always_ force a constraint, as there is a
    // cycle between the generalization constraint of the function and
    // the constraints related to resolving the recursive call. We add
    // a similar case for global functions, as in:
    //
    //  function walk(n)
    //      if n.tag == "leaf" then
    //          print(n.value)
    //      else
    //          walk(n.left)
    //          print(n.value)
    //          walk(n.right)
    //      end
    //  end
    //
    // NOTE: It is not immediately obvious to me, in DataFlowGraph, if this
    // can be extended to any arbitrary assignment, such as:
    //
    //  function foo.bar.baz.bing()
    //      local _ = foo.bar.baz.bing()
    //  end
    //
    // ... hence us only handling the common case of a single property deep.
    DfgScope* signatureScope = makeChildScope(DfgScope::Function);
    PushScope ps{scopeStack, signatureScope};
    if (auto global = f->name->as<AstExprGlobal>())
    {
        signatureScope->bindings[global->name] = graph.getDef(f->name);
    }
    else if (auto name = f->name->as<AstExprIndexName>(); name && name->expr->is<AstExprLocal>())
    {
        auto receiver = name->expr->as<AstExprLocal>()->local;
        signatureScope->props[lookup(receiver, f->func->location)][name->index.value] = graph.getDef(f->name);
    }
    visitFunction(f->func, NotNull{signatureScope});

    if (auto local = f->name->as<AstExprLocal>())
    {
        // local f
        // function f()
        //   if cond() then
        //     f() -- should reference only the function version and other future version, and nothing prior
        //   end
        // end
        FunctionCapture& capture = captures[local->local];
        // An assignment to a final binding is a syntax error and makes no version
        if (!capture.allVersions.empty())
            capture.versionOffset = capture.allVersions.size() - 1;
    }

    return ControlFlow::None;
}

ControlFlow DataFlowGraphBuilder::visit(AstStatLocalFunction* l)
{
    DefId def = getHoistedDef(l->name).value_or(defArena->freshCell(l->name, l->location));
    graph.localDefs[l->name] = def;
    currentScope()->bindings[l->name] = def;
    currentScope()->locals.push_back(def);
    captures[l->name].allVersions.push_back(def);
    visitExpr(l->func);

    return ControlFlow::None;
}

ControlFlow DataFlowGraphBuilder::visit(AstStatTypeAlias* t)
{
    DfgScope* unreachable = makeChildScope();
    PushScope ps{scopeStack, unreachable};

    visitGenerics(t->generics);
    visitGenericPacks(t->genericPacks);
    visitType(t->type);
    visitErrorHint(t->errorHint);

    return ControlFlow::None;
}

ControlFlow DataFlowGraphBuilder::visit(AstStatTypeFunction* f)
{
    DfgScope* unreachable = makeChildScope();
    PushScope ps{scopeStack, unreachable};

    visitExpr(f->body);

    return ControlFlow::None;
}

ControlFlow DataFlowGraphBuilder::visit(AstStatDeclareGlobal* d)
{
    DefId def = defArena->freshCell(d->name, d->nameLocation);
    graph.declaredDefs[d] = def;
    currentScope()->bindings[d->name] = def;
    captures[d->name].allVersions.push_back(def);

    if (d->type)
        visitType(d->type);

    return ControlFlow::None;
}

ControlFlow DataFlowGraphBuilder::visit(AstStatDeclareFunction* d)
{
    DefId def = defArena->freshCell(d->name, d->nameLocation);
    graph.declaredDefs[d] = def;
    currentScope()->bindings[d->name] = def;
    captures[d->name].allVersions.push_back(def);

    DfgScope* unreachable = makeChildScope();
    PushScope ps{scopeStack, unreachable};

    visitGenerics(d->generics);
    visitGenericPacks(d->genericPacks);
    visitTypeList(d->params);
    visitTypePack(d->retTypes);
    visitErrorHint(d->errorHint);

    return ControlFlow::None;
}

ControlFlow DataFlowGraphBuilder::visit(AstStatDeclareExternType* d)
{
    // This declaration does not "introduce" any bindings in value namespace,
    // so there's no symbolic value to begin with. We'll traverse the properties
    // because their type annotations may depend on something in the value namespace.
    DfgScope* unreachable = makeChildScope();
    PushScope ps{scopeStack, unreachable};

    for (AstDeclaredExternTypeProperty prop : d->props)
        visitType(prop.ty);

    if (d->indexer)
    {
        visitType(d->indexer->indexType);
        visitType(d->indexer->resultType);
    }

    return ControlFlow::None;
}

ControlFlow DataFlowGraphBuilder::visit(AstStatClass* d)
{
    LUAU_ASSERT(FFlag::LuwuClasses);
    bindClassName(d);

    visitClassShape(d);

    return ControlFlow::None;
}

void DataFlowGraphBuilder::bindClassName(AstStatClass* d)
{
    DefId def = getHoistedDef(d->name).value_or(defArena->freshCell(d->name, d->name->location));

    Symbol name = symbolOf(*d);
    graph.localDefs[d->name] = def;
    currentScope()->bindings[name] = def;
    captures[name].allVersions.push_back(def);

    for (const AstClassNestedDeclaration& nested : d->nestedDeclarations)
    {
        if (nested.classDecl && nested.classDecl->isBlockScoped())
            bindClassName(nested.classDecl);
    }
}

// Luwu Declare Statements (rfcs/declare-statements.md): a declared class has no value, so its name gets no def. Its
// primary constructor parameters and method parameters still need defs, for the type checker to bind their types to.
ControlFlow DataFlowGraphBuilder::visit(AstStatDeclareClass* d)
{
    DfgScope* unreachable = makeChildScope();
    PushScope ps{scopeStack, unreachable};

    visitClassShape(d->shape);

    return ControlFlow::None;
}

void DataFlowGraphBuilder::visitClassShape(AstStatClass* d)
{
    // Luwu Classes (rfcs/classes): the base of `class A extends Base` is a syntax error, but other passes still visit it and
    // ask for its defs
    if (d->extendsBase)
        visitExpr(d->extendsBase);

    // Luwu Traits (rfcs/classes/traits.md): the object `Self` in a trait's defaults is the class of
    if (AstLocal* initSelf = d->initSelf)
    {
        DefId def = defArena->freshCell(initSelf, initSelf->location);
        graph.localDefs[initSelf] = def;
        currentScope()->bindings[initSelf] = def;
        captures[initSelf].allVersions.push_back(def);
    }

    // Luwu Classes (rfcs/classes): a primary constructor's parameters are visible to the class's
    // field initializer expressions and to nothing else, so they get a scope of their own that the
    // class's methods are visited outside of. They are compiled into the synthesized `__init`, hence
    // the function-flavored scope, and every parameter needs a def before a field initializer that
    // refers to it is visited.
    DfgScope* primaryConstructorScope = nullptr;

    if (d->primaryConstructor)
    {
        primaryConstructorScope = makeChildScope(DfgScope::Function);
        PushScope ps{scopeStack, primaryConstructorScope};

        for (AstLocal* param : d->primaryConstructor->args)
        {
            if (param->annotation)
                visitType(param->annotation);

            DefId def = defArena->freshCell(param, param->location);
            graph.localDefs[param] = def;
            primaryConstructorScope->bindings[param] = def;
            captures[param].allVersions.push_back(def);
        }

        for (AstExpr* paramDefault : d->primaryConstructor->argsDefaults)
            if (paramDefault)
                visitExpr(paramDefault);
    }

    for (const auto& member : d->members)
    {
        Luau::visit(
            overloaded{
                [&](const AstClassProperty& prop)
                {
                    // Luwu Traits (rfcs/classes/traits.md): the trait of `Animal.species = value`, read by the class statement
                    if (prop.qualifiedTrait)
                        visitExpr(prop.qualifiedTrait);
                    if (prop.ty)
                        visitType(prop.ty);
                    if (prop.defaultValue)
                    {
                        if (primaryConstructorScope)
                        {
                            PushScope ps{scopeStack, primaryConstructorScope};
                            visitExpr(prop.defaultValue);
                        }
                        else
                            visitExpr(prop.defaultValue);
                    }
                },
                [&](const AstClassMethod& method)
                {
                    // Luwu Traits (rfcs/classes/traits.md): the trait of `function Json.name`, read by the class statement
                    if (method.qualifiedTrait)
                        visitExpr(method.qualifiedTrait);

                    visitExpr(method.function);
                }
            },
            member
        );
    }

    // Luwu Traits (rfcs/classes/traits.md): every part of an `implements` or `needs` entry AstStatClass::visitChildren
    // visits gets a def here: the name, the type arguments (`Box<typeof(v)>`) and the trait arguments. Trait arguments
    // see the primary constructor's parameters, like field initializers. A `needs` entry with arguments is a parse
    // error, but analysis still runs on it.
    auto visitTraitRefs = [&](const AstArray<AstClassTraitRef>& refs)
    {
        for (const AstClassTraitRef& ref : refs)
        {
            visitExpr(ref.trait);

            for (const AstTypeOrPack& param : ref.typeArguments)
            {
                if (param.type)
                    visitType(param.type);
                else if (param.typePack)
                    visitTypePack(param.typePack);
            }

            for (AstExpr* arg : ref.args)
            {
                if (primaryConstructorScope)
                {
                    PushScope ps{scopeStack, primaryConstructorScope};
                    visitExpr(arg);
                }
                else
                    visitExpr(arg);
            }
        }
    };

    visitTraitRefs(d->needs);
    visitTraitRefs(d->implements);

    // Luwu Nested Declarations (rfcs/nested-declarations.md): the types, classes and traits declared in the body
    for (const AstClassNestedDeclaration& nested : d->nestedDeclarations)
    {
        if (nested.typeAlias)
            visit(nested.typeAlias);
        else if (nested.classDecl)
            visit(nested.classDecl);
    }
}

ControlFlow DataFlowGraphBuilder::visit(AstStatError* error)
{
    DfgScope* unreachable = makeChildScope();
    PushScope ps{scopeStack, unreachable};

    for (AstStat* s : error->statements)
        visit(s);
    for (AstExpr* e : error->expressions)
        visitExpr(e);

    return ControlFlow::None;
}

DataFlowResult DataFlowGraphBuilder::visitExpr(AstExpr* e)
{
    // Some subexpressions could be visited two times. If we've already seen it, just extract it.
    if (auto def = graph.astDefs.find(e))
    {
        auto key = graph.astRefinementKeys.find(e);
        return {NotNull{*def}, key ? *key : nullptr};
    }

    auto go = [&]() -> DataFlowResult
    {
        if (auto g = e->as<AstExprGroup>())
            return visitExpr(g);
        else if (auto c = e->as<AstExprConstantNil>())
            return {defArena->freshCell(Symbol{}, c->location), nullptr}; // ok
        else if (auto c = e->as<AstExprConstantBool>())
            return {defArena->freshCell(Symbol{}, c->location), nullptr}; // ok
        else if (auto c = e->as<AstExprConstantNumber>())
            return {defArena->freshCell(Symbol{}, c->location), nullptr}; // ok
        else if (auto c = e->as<AstExprConstantInteger>())
            return {defArena->freshCell(Symbol{}, c->location), nullptr}; // ok
        else if (auto c = e->as<AstExprConstantString>())
            return {defArena->freshCell(Symbol{}, c->location), nullptr}; // ok
        else if (auto l = e->as<AstExprLocal>())
            return visitExpr(l);
        else if (auto g = e->as<AstExprGlobal>())
            return visitExpr(g);
        else if (auto v = e->as<AstExprVarargs>())
            return {defArena->freshCell(Symbol{}, v->location), nullptr}; // ok
        else if (auto c = e->as<AstExprCall>())
            return visitExpr(c);
        else if (auto i = e->as<AstExprIndexName>())
            return visitExpr(i);
        else if (auto i = e->as<AstExprIndexExpr>())
            return visitExpr(i);
        else if (auto f = e->as<AstExprFunction>())
            return visitExpr(f);
        else if (auto t = e->as<AstExprTable>())
            return visitExpr(t);
        else if (auto u = e->as<AstExprUnary>())
            return visitExpr(u);
        else if (auto p = e->as<AstExprPop>())
            return visitExpr(p);
        else if (auto b = e->as<AstExprBinary>())
            return visitExpr(b);
        else if (auto c = e->as<AstExprCompareChain>())
            return visitExpr(c);
        else if (auto t = e->as<AstExprTypeAssertion>())
            return visitExpr(t);
        else if (auto i = e->as<AstExprIfElse>())
            return visitExpr(i);
        else if (auto i = e->as<AstExprInterpString>())
            return visitExpr(i);
        else if (auto i = e->as<AstExprInstantiate>())
            return visitExpr(i);
        // Luwu Traits (rfcs/classes/traits.md): `Self` in a trait method is its `class.of(self)` call
        else if (auto s = e->as<AstExprSelfClass>())
            return visitExpr(s->classOf);
        else if (auto d = e->as<AstExprDo>())
            return visitExpr(d);
        else if (auto m = e->as<AstExprMatch>())
            return visitExpr(m);
        // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a pattern is checked as what it means in plain code
        else if (auto p = e->as<AstExprMatchPattern>())
            return visitExpr(p->checked);
        else if (auto c = e->as<AstExprTableComprehension>())
            return visitExpr(c);
        else if (auto t = e->as<AstExprTry>())
            return visitExpr(t);
        else if (auto o = e->as<AstExprOkStep>())
            return visitExpr(o);
        else if (auto o = e->as<AstExprOkTest>())
            return visitExpr(o);
        else if (auto o = e->as<AstExprOkChain>())
            return visitExpr(o);
        else if (auto o = e->as<AstExprOkCoalesce>())
            return visitExpr(o);
        else if (auto glob = e->as<AstExprGlobDestructure>())
        {
            visitExpr(glob->value);
            return {defArena->freshCell(Symbol{}, glob->location), nullptr};
        }
        else if (auto error = e->as<AstExprError>())
            return visitExpr(error);
        else
            handle->ice("Unknown AstExpr in DataFlowGraphBuilder::visitExpr");
    };

    auto [def, key] = go();

    if (!graph.astDefs.contains(e))
    {
        graph.astDefs[e] = def;
        LUAU_ASSERT(!graph.astRefinementKeys.contains(e));
        if (key)
            graph.astRefinementKeys[e] = key;
    }

    return {def, key};
}

DataFlowResult DataFlowGraphBuilder::visitExpr(AstExprGroup* group)
{
    return visitExpr(group->expr);
}

DataFlowResult DataFlowGraphBuilder::visitExpr(AstExprLocal* l)
{
    DefId def = lookup(l->local, l->local->location);
    const RefinementKey* key = keyArena->leaf(def);
    graph.defToSymbol[def] = l->local;
    return {def, key};
}

DataFlowResult DataFlowGraphBuilder::visitExpr(AstExprGlobal* g)
{
    DefId def = lookup(g->name, g->location);
    graph.defToSymbol[def] = g->name;
    return {def, keyArena->leaf(def)};
}

DataFlowResult DataFlowGraphBuilder::visitExpr(AstExprCall* c)
{
    visitExpr(c->func);

    for (const AstTypeOrPack& typeOrPack : c->typeArguments)
    {
        if (typeOrPack.type)
            visitType(typeOrPack.type);
        else
        {
            LUAU_ASSERT(typeOrPack.typePack);
            visitTypePack(typeOrPack.typePack);
        }
    }

    for (AstExpr* arg : c->args)
        visitExpr(arg);

    if (shouldTypestateForFirstArgument(*c) && c->args.size > 1 && isLValue(*c->args.begin()))
    {
        AstExpr* firstArg = *c->args.begin();

        // this logic has to handle the name-like subset of expressions.
        std::optional<DataFlowResult> result;
        if (auto l = firstArg->as<AstExprLocal>())
            result = visitExpr(l);
        else if (auto g = firstArg->as<AstExprGlobal>())
            result = visitExpr(g);
        else if (auto i = firstArg->as<AstExprIndexName>())
            result = visitExpr(i);
        else if (auto i = firstArg->as<AstExprIndexExpr>())
            result = visitExpr(i);
        else
            LUAU_UNREACHABLE(); // This is unreachable because the whole thing is guarded by `isLValue`.

        LUAU_ASSERT(result);

        DfgScope* child = makeChildScope();
        scopeStack.push_back(child);

        auto [def, key] = *result;

        if (!graph.astDefs.contains(firstArg))
        {
            graph.astDefs[firstArg] = def;
            LUAU_ASSERT(!graph.astRefinementKeys.contains(firstArg));
            if (key)
                graph.astRefinementKeys[firstArg] = key;
        }

        visitLValue(firstArg, def);
    }

    // We treat function calls as "subscripted" as they could potentially
    // return a subscripted value, consider:
    //
    //  local function foo(tbl: {[string]: woof)
    //      return tbl["foobarbaz"]
    //  end
    //
    //  local v = foo({})
    //
    // We want to consider `v` to be subscripted here.
    return {defArena->freshCell(Symbol{}, c->location, /*subscripted=*/true)};
}

DataFlowResult DataFlowGraphBuilder::visitExpr(AstExprIndexName* i)
{
    // Luwu Traits (rfcs/classes/traits.md): `obj:Trait:name` reads the trait's member, which nothing refines
    if (i->qualifiedTrait)
    {
        visitExpr(i->expr);
        visitExpr(i->qualifiedTrait);
        return {defArena->freshCell(Symbol{}, i->location), nullptr};
    }

    auto [parentDef, parentKey] = visitExpr(i->expr);
    std::string index = i->index.value;

    DefId def = lookup(parentDef, index, i->location);
    return {def, keyArena->node(parentKey, def, index)};
}

DataFlowResult DataFlowGraphBuilder::visitExpr(AstExprIndexExpr* i)
{
    auto [parentDef, parentKey] = visitExpr(i->expr);
    visitExpr(i->index);

    if (auto string = i->index->as<AstExprConstantString>())
    {
        std::string index{string->value.data, string->value.size};

        DefId def = lookup(parentDef, index, i->location);
        return {def, keyArena->node(parentKey, def, index)};
    }

    // Luwu Destructuring (rfcs/destructuring.md): a position read (`b.1`) is refined like a property, so `if b.1 then`
    // narrows `b` and `b.1` in the branch. Its key is the position's name, `"1"`.
    const AstExprConstantNumber* number = i->positional ? i->index->as<AstExprConstantNumber>() : nullptr;
    if (number && number->value >= 1 && number->value == std::floor(number->value))
    {
        std::string index = std::to_string(size_t(number->value));
        DefId def = lookup(parentDef, index, i->location);
        return {def, keyArena->node(parentKey, def, index)};
    }

    return {defArena->freshCell(Symbol{}, i->location, /* subscripted= */ true), nullptr};
}

// Luwu Destructuring (rfcs/destructuring.md): whether `name` is the key of a position read (`"1"` for `x.1`)
static bool isPositionKey(const std::string& name)
{
    return !name.empty() && name[0] != '0' && std::all_of(name.begin(), name.end(), [](char c) { return c >= '0' && c <= '9'; });
}

// Luwu Destructuring (rfcs/destructuring.md): an object's positions read its class's fields (`cat.1` is `cat.name`), so
// assigning any of its properties forgets what tests of its positions found
void DataFlowGraphBuilder::forgetPositions(DefId parentDef, const Location& location)
{
    DfgScope* scope = currentScope();
    std::vector<std::string> positions;
    for (const DfgScope* enclosing = scope; enclosing; enclosing = enclosing->parent)
    {
        const std::unordered_map<std::string, const Def*>* props = enclosing->props.find(parentDef);
        if (!props)
            continue;
        for (const auto& [name, def] : *props)
        {
            if (isPositionKey(name))
                positions.push_back(name);
        }
    }

    for (const std::string& name : positions)
        scope->props[parentDef][name] = defArena->freshCell(Symbol{}, location);
}

DataFlowResult DataFlowGraphBuilder::visitFunction(AstExprFunction* f, NotNull<DfgScope> signatureScope)
{
    if (AstLocal* self = f->self)
    {
        // There's no syntax for `self` to have an annotation if using `function t:m()`
        LUAU_ASSERT(!self->annotation);

        DefId def = defArena->freshCell(f->debugname, f->location);
        graph.localDefs[self] = def;
        signatureScope->bindings[self] = def;
        captures[self].allVersions.push_back(def);
    }

    for (AstLocal* param : f->args)
    {
        if (param->annotation)
            visitType(param->annotation);

        DefId def = defArena->freshCell(param, param->location);
        graph.localDefs[param] = def;
        signatureScope->bindings[param] = def;
        captures[param].allVersions.push_back(def);
    }

    if (f->varargAnnotation)
        visitTypePack(f->varargAnnotation);

    if (f->returnAnnotation)
        visitTypePack(f->returnAnnotation);
    visitErrorHint(f->errorHint);

    // Luwu user-defined refinements: `@[truthy(param, Type)]`'s type is resolved in the signature like the return
    // annotation, and an expression in it (a `typeof(...)`) needs a def like one there
    for (AstAttr* attr : f->attributes)
    {
        if (attr->refinedType)
            visitType(attr->refinedType);
    }

    // Luwu try expressions: the function runs when it's called, not in the `try` around it
    std::vector<OpenTry> enclosingTries = std::move(openTries);
    openTries.clear();

    if (FFlag::LuwuDefaultArguments)
    {
        for (AstExpr* paramDefault : f->argsDefaults)
            if (paramDefault)
                visitExpr(paramDefault);
    }

    // TODO: function body can be re-entrant, as in mutations that occurs at the end of the function can also be
    // visible to the beginning of the function, so statically speaking, the body of the function has an exit point
    // that points back to itself, e.g.
    //
    // local function f() print(f) f = 5 end
    // local g = f
    // g() --> function: address
    // g() --> 5
    visit(f->body);
    openTries = std::move(enclosingTries);

    return {defArena->freshCell(f->debugname, f->location), nullptr};
}

DataFlowResult DataFlowGraphBuilder::visitExpr(AstExprFunction* f)
{
    DfgScope* signatureScope = makeChildScope(DfgScope::Function);
    PushScope ps{scopeStack, signatureScope};

    return visitFunction(f, NotNull{signatureScope});
}

DataFlowResult DataFlowGraphBuilder::visitExpr(AstExprTable* t)
{
    DefId tableCell = defArena->freshCell(Symbol{}, t->location);
    currentScope()->props[tableCell] = {};
    for (AstExprTable::Item item : t->items)
    {
        DataFlowResult result = visitExpr(item.value);
        if (item.key)
        {
            visitExpr(item.key);
            if (auto string = item.key->as<AstExprConstantString>())
            {
                currentScope()->props[tableCell][string->value.data] = result.def;
            }
        }
    }

    return {tableCell, nullptr};
}

DataFlowResult DataFlowGraphBuilder::visitExpr(AstExprUnary* u)
{
    visitExpr(u->expr);

    return {defArena->freshCell(Symbol{}, u->location), nullptr};
}

// Luwu Push and Pop Operators (rfcs/push-pop-operators.md)
DataFlowResult DataFlowGraphBuilder::visitExpr(AstExprPop* p)
{
    visitExpr(p->expr);

    return {defArena->freshCell(Symbol{}, p->location), nullptr};
}

DataFlowResult DataFlowGraphBuilder::visitExpr(AstExprBinary* b)
{
    auto left = visitExpr(b->left);

    std::optional<DataFlowResult> right;
    if (b->op == AstExprBinary::And || b->op == AstExprBinary::Or)
    {
        // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): the right side may not run, and a `do` in it can assign
        const size_t doCountBefore = doCount;
        DfgScope* rightScope = makeChildScope();
        {
            PushScope ps{scopeStack, rightScope};
            right = visitExpr(b->right);
        }

        // Without a `do`, this keeps upstream's defs: the right side's bindings (`table.freeze(t)`) always apply
        if (doCount == doCountBefore || rightScope->bindings.empty())
            currentScope()->inherit(rightScope);
        else
        {
            join(currentScope(), rightScope, makeChildScope());
            graph.assigningRightSides.insert(b->right);
        }
    }
    else
        right = visitExpr(b->right);

    // I think there's some subtlety here. There are probably cases where
    // X or Y / X and Y can _never_ "be subscripted."
    auto subscripted = (b->op == AstExprBinary::And || b->op == AstExprBinary::Or) &&
                       (containsSubscriptedDefinition(left.def) || containsSubscriptedDefinition(right->def));
    return {defArena->freshCell(Symbol{}, b->location, subscripted), nullptr};
}

DataFlowResult DataFlowGraphBuilder::visitExpr(AstExprCompareChain* c)
{
    for (AstExpr* operand : c->operands)
        visitExpr(operand);

    return {defArena->freshCell(Symbol{}, c->location), nullptr};
}

DataFlowResult DataFlowGraphBuilder::visitExpr(AstExprTypeAssertion* t)
{
    auto [def, key] = visitExpr(t->expr);
    visitType(t->annotation);

    return {def, key};
}

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): a branch can assign (`if c then do x = 1 give x else x`), so each branch
// gets its own scope and the code after the expression sees the join of both, as after an `if` statement. Upstream
// visits all three parts in one scope, which is only right while expressions can't assign.
DataFlowResult DataFlowGraphBuilder::visitExpr(AstExprIfElse* i)
{
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the condition was visited with its owner, and the reads
    // of a pattern's names assign nothing, so there is nothing to join
    if (i->repeatsCondition())
    {
        ConditionScopes owner = conditionOwnerScopes[i->conditionOwner];
        {
            PushScope ps{scopeStack, owner.thenScope};
            visitExpr(i->trueExpr);
        }
        {
            PushScope ps{scopeStack, owner.elseScope};
            visitExpr(i->falseExpr);
        }
        return {defArena->freshCell(Symbol{}, i->location), nullptr};
    }

    DfgScope* thenScope = makeChildScope();
    DfgScope* elseScope = makeChildScope();
    if (i->conditionOwner)
        conditionOwnerScopes[i] = {thenScope, elseScope};

    if (i->clauses.size == 0)
        visitExpr(i->condition);

    {
        PushScope ps{scopeStack, thenScope};
        // Luwu If Local (rfcs/control-flow/if-local.md): the chain's bindings are in scope only in the `then` branch
        visitIfClauses(i->clauses);
        visitExpr(i->trueExpr);
    }

    {
        PushScope ps{scopeStack, elseScope};
        visitExpr(i->falseExpr);
    }

    join(currentScope(), thenScope, elseScope);

    return {defArena->freshCell(Symbol{}, i->location), nullptr};
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the arms run like an if-else chain, in a scope that holds
// the subject
DataFlowResult DataFlowGraphBuilder::visitExpr(AstExprMatch* m)
{
    DfgScope* outer = currentScope();
    DfgScope* matchScope = makeChildScope();

    {
        PushScope ps{scopeStack, matchScope};
        visitMatchSubject(m->subject);
        visitMatchArmValues(m->subject, m->arms);
    }

    outer->inherit(matchScope);
    return {defArena->freshCell(Symbol{}, m->location), nullptr};
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): each arm and the arms after it run as an if-else expression
// whose `else` is the rest. A last arm that matches every value is the only way out of the rest. This loops over the arms
// because recursing once per arm overflows the stack on a long `match`.
void DataFlowGraphBuilder::visitMatchArmValues(const AstMatchSubject& subject, const AstArray<AstMatchArm>& arms)
{
    struct Branch
    {
        DfgScope* thenScope;
        DfgScope* restScope;
    };

    std::vector<Branch> branches;

    for (size_t index = 0; index < arms.size; ++index)
    {
        const AstMatchArm& arm = arms.data[index];
        if (!arm.condition)
        {
            visitExpr(arm.value);
            break;
        }

        DfgScope* thenScope = makeChildScope();
        if (arm.clauses.size == 0)
            visitExpr(arm.condition);

        {
            PushScope ps{scopeStack, thenScope};
            visitIfClauses(arm.clauses);
            visitExpr(arm.value);
        }

        // Luwu try expressions: nothing continues past the last arm because `try` raises the error again there
        if (index + 1 == arms.size && (arm.catchAll || subject.tried))
        {
            currentScope()->inherit(thenScope);
            break;
        }

        DfgScope* restScope = makeChildScope();
        branches.push_back({thenScope, restScope});
        // The arms after this one are visited inside `restScope`
        scopeStack.push_back(restScope);
    }

    OuterDefCache outerDefs;
    for (auto branch = branches.rbegin(); branch != branches.rend(); ++branch)
    {
        scopeStack.pop_back();
        join(currentScope(), branch->thenScope, branch->restScope, &outerDefs);
        branch->thenScope->props = DfgScope::Props{nullptr};
        branch->restScope->props = DfgScope::Props{nullptr};
    }
}

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): the block always ends in a `give`, `return`, `break` or `continue`, so
// nothing falls out of its end. Code after the expression runs only after a `give`, and sees the join of what each
// `give` saw.
DataFlowResult DataFlowGraphBuilder::visitExpr(AstExprDo* d)
{
    DfgScope* outer = currentScope();
    DfgScope* body = d->repeatedDeclaration() ? declarationOwnerScopes[d->declarationOwner] : makeChildScope();
    if (d->declarationOwner == d)
        declarationOwnerScopes[d] = body;

    // `x or give v` gives from the enclosing `do` expression
    if (d->shorthand)
    {
        PushScope ps{scopeStack, body};
        visitBlockWithoutChildScope(d->body);
        return {defArena->freshCell(Symbol{}, d->location), nullptr};
    }

    ++doCount;
    giveExits.push_back({outer, nullptr});
    {
        PushScope ps{scopeStack, body};
        visitBlockWithoutChildScope(d->body);
    }

    DfgScope* joined = giveExits.back().joined;
    giveExits.pop_back();

    if (joined)
        outer->inherit(joined);

    return {defArena->freshCell(Symbol{}, d->location), nullptr};
}

// Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): the loop is an ordinary loop statement, scoped to the
// expression
DataFlowResult DataFlowGraphBuilder::visitExpr(AstExprTableComprehension* c)
{
    DfgScope* inner = makeChildScope();
    {
        PushScope ps{scopeStack, inner};

        if (c->it)
        {
            DefId def = defArena->freshCell(c->it, c->it->location);
            graph.localDefs[c->it] = def;
            currentScope()->bindings[c->it] = def;
            currentScope()->locals.push_back(def);
            captures[c->it].allVersions.push_back(def);
        }

        visit(c->loop);
    }

    currentScope()->inherit(inner);

    return {defArena->freshCell(Symbol{}, c->location), nullptr};
}

ControlFlow DataFlowGraphBuilder::visit(AstStatComprehensionItem* i)
{
    if (i->key)
        visitExpr(i->key);

    visitExpr(i->value);
    return ControlFlow::None;
}

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): records what this path assigned since the `do` expression started, and
// joins it with the other `give`s. Inside the block, a `give` leaves like `return`.
ControlFlow DataFlowGraphBuilder::visit(AstStatGive* g)
{
    if (g->item)
        visit(g->item);
    else
        visitExpr(g->value);

    // The parser only accepts `give` inside a `do` expression
    if (giveExits.empty())
        return ControlFlow::None;

    DfgScope* outer = giveExits.back().outer;
    DfgScope* path = scopes.emplace_back(new DfgScope{outer, DfgScope::Linear}).get();

    // The innermost scope's def for a symbol wins
    for (DfgScope* scope = currentScope(); scope && scope != outer; scope = scope->parent)
    {
        for (const auto& [symbol, def] : scope->bindings)
        {
            if (!path->bindings.find(symbol))
                path->bindings[symbol] = def;
        }

        for (const auto& [parent, props] : scope->props)
        {
            auto& pathProps = path->props[parent];
            for (const auto& [key, def] : props)
                pathProps.try_emplace(key, def);
        }
    }

    DfgScope* joined = giveExits.back().joined;

    if (!joined)
    {
        giveExits.back().joined = path;
    }
    else
    {
        DfgScope* merged = scopes.emplace_back(new DfgScope{outer, DfgScope::Linear}).get();
        join(merged, joined, path);
        giveExits.back().joined = merged;
    }

    return ControlFlow::Returns;
}

DataFlowResult DataFlowGraphBuilder::visitExpr(AstExprTry* t)
{
    DfgScope* outer = currentScope();
    openTries.push_back(OpenTry{outer});
    visitExpr(t->expr);

    OpenTry closed = std::move(openTries.back());
    openTries.pop_back();

    for (const auto& [symbol, versions] : closed.versions)
        outer->bindings[symbol] = defArena->phi(versions);

    return {defArena->freshCell(Symbol{}, t->location), nullptr};
}

void DataFlowGraphBuilder::recordTryAssignment(Symbol symbol, DefId assigned)
{
    for (OpenTry& open : openTries)
    {
        std::optional<DefId> before = open.outer->lookup(symbol);
        if (!before)
            continue; // declared inside this `try`

        std::vector<DefId>& versions = open.versions[symbol];
        if (versions.empty())
            versions.push_back(*before);
        versions.push_back(assigned);
    }
}

// Luwu ok operators: nothing refines through a chain or a `?`
DataFlowResult DataFlowGraphBuilder::visitExpr(AstExprOkStep* o)
{
    visitExpr(o->expr);

    return {defArena->freshCell(Symbol{}, o->location), nullptr};
}

DataFlowResult DataFlowGraphBuilder::visitExpr(AstExprOkTest* o)
{
    visitExpr(o->expr);

    return {defArena->freshCell(Symbol{}, o->location), nullptr};
}

DataFlowResult DataFlowGraphBuilder::visitExpr(AstExprOkChain* o)
{
    visitExpr(o->expr);

    return {defArena->freshCell(Symbol{}, o->location), nullptr};
}

DataFlowResult DataFlowGraphBuilder::visitExpr(AstExprOkCoalesce* o)
{
    visitExpr(o->left);
    visitExpr(o->right);

    return {defArena->freshCell(Symbol{}, o->location), nullptr};
}

DataFlowResult DataFlowGraphBuilder::visitExpr(AstExprInterpString* i)
{
    for (AstExpr* e : i->expressions)
        visitExpr(e);

    return {defArena->freshCell(Symbol{}, i->location), nullptr};
}

DataFlowResult DataFlowGraphBuilder::visitExpr(AstExprInstantiate* i)
{
    for (const AstTypeOrPack& typeOrPack : i->typeArguments)
    {
        if (typeOrPack.type)
        {
            visitType(typeOrPack.type);
        }
        else
        {
            LUAU_ASSERT(typeOrPack.typePack);
            visitTypePack(typeOrPack.typePack);
        }
    }

    return visitExpr(i->expr);
}


DataFlowResult DataFlowGraphBuilder::visitExpr(AstExprError* error)
{
    DfgScope* unreachable = makeChildScope();
    PushScope ps{scopeStack, unreachable};

    for (AstExpr* e : error->expressions)
        visitExpr(e);

    return {defArena->freshCell(Symbol{}, error->location), nullptr};
}

void DataFlowGraphBuilder::visitLValue(AstExpr* e, DefId incomingDef)
{
    auto go = [&]()
    {
        if (auto l = e->as<AstExprLocal>())
            return visitLValue(l, incomingDef);
        else if (auto g = e->as<AstExprGlobal>())
            return visitLValue(g, incomingDef);
        else if (auto i = e->as<AstExprIndexName>())
            return visitLValue(i, incomingDef);
        else if (auto i = e->as<AstExprIndexExpr>())
            return visitLValue(i, incomingDef);
        else if (auto error = e->as<AstExprError>())
            return visitLValue(error, incomingDef);
        else
            handle->ice("Unknown AstExpr in DataFlowGraphBuilder::visitLValue");
    };

    if (!graph.astDefs.contains(e))
        graph.astDefs[e] = go();
}

DefId DataFlowGraphBuilder::visitLValue(AstExprLocal* l, DefId incomingDef)
{
    DfgScope* scope = currentScope();

    // In order to avoid alias tracking, we need to clip the reference to the parent def.
    if (!l->upvalue)
    {
        DefId updated = defArena->freshCell(l->local, l->location, containsSubscriptedDefinition(incomingDef));
        scope->bindings[l->local] = updated;
        captures[l->local].allVersions.push_back(updated);
        recordTryAssignment(l->local, updated);
        return updated;
    }
    else
        return visitExpr(static_cast<AstExpr*>(l)).def;
}

DefId DataFlowGraphBuilder::visitLValue(AstExprGlobal* g, DefId incomingDef)
{
    DfgScope* scope = currentScope();

    DefId updated = defArena->freshCell(g->name, g->location, containsSubscriptedDefinition(incomingDef));
    scope->bindings[g->name] = updated;
    captures[g->name].allVersions.push_back(updated);
    recordTryAssignment(g->name, updated);
    return updated;
}

DefId DataFlowGraphBuilder::visitLValue(AstExprIndexName* i, DefId incomingDef)
{
    // Luwu Traits (rfcs/classes/traits.md): `obj:Trait.name = value` writes the trait's scoped field, which nothing refines
    if (i->qualifiedTrait)
    {
        visitExpr(i->expr);
        visitExpr(i->qualifiedTrait);
        return defArena->freshCell(Symbol{}, i->location);
    }

    DefId parentDef = visitExpr(i->expr).def;

    DfgScope* scope = currentScope();
    DefId updated = defArena->freshCell(i->index, i->location, containsSubscriptedDefinition(incomingDef));
    forgetPositions(parentDef, i->location);
    scope->props[parentDef][i->index.value] = updated;
    return updated;
}

DefId DataFlowGraphBuilder::visitLValue(AstExprIndexExpr* i, DefId incomingDef)
{
    DefId parentDef = visitExpr(i->expr).def;
    visitExpr(i->index);

    DfgScope* scope = currentScope();
    if (auto string = i->index->as<AstExprConstantString>())
    {
        DefId updated = defArena->freshCell(Symbol{}, i->location, containsSubscriptedDefinition(incomingDef));
        forgetPositions(parentDef, i->location);
        scope->props[parentDef][string->value.data] = updated;
        return updated;
    }
    if (i->positional)
        forgetPositions(parentDef, i->location);
    return defArena->freshCell(Symbol{}, i->location, /*subscripted=*/true);
}

DefId DataFlowGraphBuilder::visitLValue(AstExprError* error, DefId incomingDef)
{
    return visitExpr(error).def;
}

void DataFlowGraphBuilder::visitType(AstType* t)
{
    if (auto r = t->as<AstTypeReference>())
        return visitType(r);
    else if (auto table = t->as<AstTypeTable>())
        return visitType(table);
    else if (auto f = t->as<AstTypeFunction>())
        return visitType(f);
    else if (auto tyof = t->as<AstTypeTypeof>())
        return visitType(tyof);
    else if (t->is<AstTypeOptional>())
        return;
    else if (auto u = t->as<AstTypeUnion>())
        return visitType(u);
    else if (auto i = t->as<AstTypeIntersection>())
        return visitType(i);
    else if (auto n = t->as<AstTypeNegation>())
        return visitType(n->inner);
    else if (auto e = t->as<AstTypeError>())
        return visitType(e);
    else if (t->is<AstTypeSingletonBool>())
        return; // ok
    else if (t->is<AstTypeSingletonString>())
        return; // ok
    else if (auto g = t->as<AstTypeGroup>())
        return visitType(g->type);
    else
        handle->ice("Unknown AstType in DataFlowGraphBuilder::visitType");
}

void DataFlowGraphBuilder::visitType(AstTypeReference* r)
{
    // Luwu Nested Declarations (rfcs/nested-declarations.md): the type arguments of `Response<T>.Success` too
    std::vector<AstTypeOrPack> qualifiedParameters;
    for (AstTypeOrPack param : r->allParameters(qualifiedParameters))
    {
        if (param.type)
            visitType(param.type);
        else
            visitTypePack(param.typePack);
    }
}

void DataFlowGraphBuilder::visitType(AstTypeTable* t)
{
    for (AstTableProp p : t->props)
        visitType(p.type);

    // Luwu Nested Declarations (rfcs/nested-declarations.md): `type Slot = T` entries
    for (AstStatTypeAlias* declaration : t->declarations)
        visit(declaration);

    if (t->indexer)
    {
        visitType(t->indexer->indexType);
        visitType(t->indexer->resultType);
    }
}

void DataFlowGraphBuilder::visitType(AstTypeFunction* f)
{
    visitGenerics(f->generics);
    visitGenericPacks(f->genericPacks);
    visitTypeList(f->argTypes);
    visitTypePack(f->returnTypes);
    visitErrorHint(f->errorHint);
}

// Luwu try expressions: the `! E` after a return type is resolved like the return type, and a `typeof(...)` in it needs
// a def like one there
void DataFlowGraphBuilder::visitErrorHint(AstType* errorHint)
{
    if (errorHint)
        visitType(errorHint);
}

void DataFlowGraphBuilder::visitType(AstTypeTypeof* t)
{
    visitExpr(t->expr);
}

void DataFlowGraphBuilder::visitType(AstTypeUnion* u)
{
    for (AstType* t : u->types)
        visitType(t);
}

void DataFlowGraphBuilder::visitType(AstTypeIntersection* i)
{
    for (AstType* t : i->types)
        visitType(t);
}

void DataFlowGraphBuilder::visitType(AstTypeError* error)
{
    for (AstType* t : error->types)
        visitType(t);
}

void DataFlowGraphBuilder::visitTypePack(AstTypePack* p)
{
    if (auto e = p->as<AstTypePackExplicit>())
        return visitTypePack(e);
    else if (auto v = p->as<AstTypePackVariadic>())
        return visitTypePack(v);
    else if (p->is<AstTypePackGeneric>())
        return; // ok
    else
        handle->ice("Unknown AstTypePack in DataFlowGraphBuilder::visitTypePack");
}

void DataFlowGraphBuilder::visitTypePack(AstTypePackExplicit* e)
{
    visitTypeList(e->typeList);
}

void DataFlowGraphBuilder::visitTypePack(AstTypePackVariadic* v)
{
    visitType(v->variadicType);
}

void DataFlowGraphBuilder::visitTypeList(AstTypeList l)
{
    for (AstType* t : l.types)
        visitType(t);

    if (l.tailType)
        visitTypePack(l.tailType);
}

void DataFlowGraphBuilder::visitGenerics(AstArray<AstGenericType*> g)
{
    for (AstGenericType* generic : g)
    {
        if (generic->defaultValue)
            visitType(generic->defaultValue);
    }
}

void DataFlowGraphBuilder::visitGenericPacks(AstArray<AstGenericTypePack*> g)
{
    for (AstGenericTypePack* generic : g)
    {
        if (generic->defaultValue)
            visitTypePack(generic->defaultValue);
    }
}

} // namespace Luau
