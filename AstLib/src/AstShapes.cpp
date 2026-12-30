// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "AstShapes.h"

#include "AstNodes.gen.h"
#include "AstWrites.h"

#include "lualib.h"

#include "lapi.h"
#include "ldo.h"
#include "lgc.h"
#include "lstate.h"

#include <algorithm>
#include <string.h>

// Luwu ast library: the builders of reshaped nodes (AstShapes.h). A node built here has no C++ node of its own, so it's
// keyed by an address inside the C++ node it comes from (sidekey): a different address for each node built from the
// same C++ node, so each still gets one object per document.

namespace Luau
{
namespace AstLib
{

// A key for the `n`th node built from `node` besides its own, from 1. `n` must be smaller than the C++ object.
static const void* sidekey(const void* node, size_t n)
{
    return static_cast<const char*>(node) + n;
}

// Pushes the value `pushValue` gives `value` and sets it as field `slot` of the object under it
template<typename T>
static void setfield(Builder& b, int slot, const T& value)
{
    pushValue(b, value);
    b.set(slot);
}

static void pushtvalue(lua_State* L, const TValue* value)
{
    luaD_checkstack(L, 1);
    setobj2s(L, L->top, value);
    incr_top(L);
}

static void setbool(Builder& b, int slot, bool value)
{
    lua_pushboolean(b.L, value);
    b.set(slot);
}

static void setstring(Builder& b, int slot, const char* value)
{
    if (value)
        lua_pushstring(b.L, value);
    else
        lua_pushnil(b.L);
    b.set(slot);
}

// Keeps `value` for as long as the parse, for a lazy list that needs more than one pointer
template<typename T>
static const T* keep(Builder& b, const T& value)
{
    return b.state->allocator.alloc<T>(value);
}

// The CST node of `node`, or NULL
template<typename T>
static const T* cstof(Builder& b, AstNode* node)
{
    CstNode* found = b.state->cst.find(node);
    return found ? found->as<T>() : nullptr;
}

bool ishiddenlocal(const AstLocal* local)
{
    return local && local->name.value && local->name.value[0] == '(';
}

// Pushes the binding of `local`, or nil for none or a hidden one
static void pushbinding(Builder& b, AstLocal* local)
{
    if (!local || ishiddenlocal(local))
        lua_pushnil(b.L);
    else
        pushValue(b, static_cast<const AstLocal*>(local));
}

void pushValue(Builder& b, const AstTypeOrPack& typeOrPack)
{
    if (typeOrPack.type)
        pushValue(b, static_cast<AstNode*>(typeOrPack.type));
    else
        pushValue(b, static_cast<AstNode*>(typeOrPack.typePack));
}

void pushValue(Builder& b, int value)
{
    lua_pushnumber(b.L, value);
}

/*
** Blocks and names
*/

// Finds the `tag A, B` lists among the statements of blocks and the declarations nested in bodies
struct TagListIndexer : AstVisitor
{
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md):
    // the library works on the code as written, not the clauses a pattern makes
    bool visitsPatternClauses() const override
    {
        return false;
    }

    DocumentState& state;
    // the tags of the list being read
    std::vector<AstStatClass*> tags;

    explicit TagListIndexer(DocumentState& state)
        : state(state)
    {
    }

    // Reads the next declaration of a block or body, or NULL for anything else
    void read(AstStatClass* node)
    {
        bool istag = node && node->tagKind == AstTagKind::Bodyless;
        bool continues = istag && node->tagStatement.continuesList && !tags.empty();
        if (!continues)
            finish();
        if (istag)
            tags.push_back(node);
    }

    // Records the list read so far
    void finish()
    {
        if (tags.empty())
            return;

        AstStatClass** kept = static_cast<AstStatClass**>(state.allocator.allocate(sizeof(AstStatClass*) * tags.size()));
        std::copy(tags.begin(), tags.end(), kept);
        for (AstStatClass* tag : tags)
            state.taglists[tag] = AstArray<AstStatClass*>{kept, tags.size()};
        tags.clear();
    }

    bool visit(AstStatBlock* block) override
    {
        for (AstStat* stat : block->body)
            read(stat->as<AstStatClass>());
        finish();
        return true;
    }

    bool visit(AstStatClass* node) override
    {
        for (const AstClassNestedDeclaration& nested : node->nestedDeclarations)
            read(nested.classDecl);
        finish();
        return true;
    }
};

AstArray<AstStatClass*> taglist(DocumentState& state, AstStatClass* tag)
{
    if (!state.taglistsindexed && state.tree)
    {
        TagListIndexer indexer(state);
        state.tree->visit(&indexer);
        state.taglistsindexed = true;
    }

    auto found = state.taglists.find(tag);
    if (found != state.taglists.end())
        return found->second;

    // a tag inside a statement that didn't parse isn't in a block's or a body's list
    AstArray<AstStatClass*> alone{state.allocator.alloc<AstStatClass*>(tag), 1};
    state.taglists[tag] = alone;
    return alone;
}

bool islatertag(DocumentState& state, AstStatClass* node)
{
    return node && node->tagKind == AstTagKind::Bodyless && taglist(state, node).data[0] != node;
}

AstStatClass* tagbody(DocumentState& state, AstStatClass* tag)
{
    AstArray<AstStatClass*> tags = taglist(state, tag);
    return tags.data[tags.size - 1]->tagStatement.body;
}

bool isintag(DocumentState& state, AstStatClass* node)
{
    return node && (node->tagStatement.isBody || islatertag(state, node));
}

Location classlocation(DocumentState& state, AstStatClass* node)
{
    Location location = node->location;
    if (node->outerClass)
        location.begin = node->keywordLocation.begin;
    if (node->isTag())
    {
        AstArray<AstStatClass*> tags = taglist(state, node);
        AstStatClass* body = tagbody(state, node);
        location.end = body ? body->location.end : tags.data[tags.size - 1]->location.end;
    }
    return location;
}

const void* statementkey(DocumentState& state, const AstArray<AstStat*>& body, size_t index)
{
    AstStat* stat = body.data[index];
    if (isintag(state, stat->as<AstStatClass>()))
        return nullptr;
    if (AstStatLocal* local = stat->as<AstStatLocal>(); local && (local->destructuredFrom || local->destructuredFromLoop))
        return nullptr;
    if (AstStatTypeAlias* alias = stat->as<AstStatTypeAlias>(); alias && alias->destructuredFrom)
        return nullptr;
    // the parser adds a statement after `declare class Name` for the global that holds the class
    if (stat->is<AstStatDeclareGlobal>() && index > 0)
    {
        AstStatDeclareClass* declared = body.data[index - 1]->as<AstStatDeclareClass>();
        if (declared && declared->shape->location == stat->location)
            return nullptr;
    }
    if (stat->is<AstStatBlock>())
        return &body.data[index];
    return stat;
}

// The DoStat for the `do ... end` in slot `index` of `body`
static void pushdostat(Builder& b, const AstArray<AstStat*>& body, size_t index)
{
    const void* key = &body.data[index];
    if (b.reuse(key))
        return;

    AstStat* block = body.data[index];
    b.begin(kClass_DoStat, key, block->location);
    setfield(b, kSlot_DoStat_body, static_cast<AstNode*>(block));
    b.remember(key);
}

static void fillstatements(Builder& b, const void* data, size_t)
{
    const AstArray<AstStat*>& body = *static_cast<const AstArray<AstStat*>*>(data);
    for (size_t i = 0; i < body.size; ++i)
    {
        const void* key = statementkey(*b.state, body, i);
        if (!key)
            continue;

        if (key == &body.data[i])
            pushdostat(b, body, i);
        else
            pushValue(b, static_cast<AstNode*>(body.data[i]));
        b.append();
    }
}

void statements(Builder& b, const AstArray<AstStat*>& body)
{
    b.lazy(&body, body.size, fillstatements, kTrait_Stat, false);
}

void globalname(Builder& b, AstName name, bool writtenAsSelf)
{
    lua_pushstring(b.L, writtenAsSelf ? "Self" : name.value);
}

void selfname(Builder& b, AstExprSelfClass*)
{
    lua_pushliteral(b.L, "Self");
}

// Adds the binding of every name `pattern` declares to the list on top, the pattern's own name first
static void appendpatternbindings(Builder& b, const AstDestructurePattern* pattern)
{
    bool named = pattern->local && !ishiddenlocal(pattern->local) && !pattern->placeholder;
    if (named)
    {
        pushValue(b, static_cast<const AstLocal*>(pattern->local));
        b.append();
    }
    for (const AstDestructureField& field : pattern->fields)
        appendpatternbindings(b, &field.target);
}

static void filldestructurebindings(Builder& b, const void* data, size_t)
{
    appendpatternbindings(b, static_cast<const AstDestructurePattern*>(data));
}

void localbindings(Builder& b, AstStatLocal*, const AstArray<AstLocal*>& vars, AstDestructurePattern* pattern)
{
    if (pattern)
        b.lazy(pattern, pattern->fields.size + 1, filldestructurebindings, kClass_Binding, false);
    else
        b.list(vars, kClass_Binding, false);
}

struct GenericLists
{
    const AstArray<AstGenericType*>* types;
    const AstArray<AstGenericTypePack*>* packs;
};

static void fillgenerics(Builder& b, const void* data, size_t)
{
    const GenericLists* lists = static_cast<const GenericLists*>(data);
    for (AstGenericType* type : *lists->types)
    {
        pushValue(b, static_cast<AstNode*>(type));
        b.append();
    }
    for (AstGenericTypePack* pack : *lists->packs)
    {
        pushValue(b, static_cast<AstNode*>(pack));
        b.append();
    }
}

void generics(Builder& b, const AstArray<AstGenericType*>& types, const AstArray<AstGenericTypePack*>& packs)
{
    const GenericLists* lists = keep(b, GenericLists{&types, &packs});
    b.lazy(lists, types.size + packs.size, fillgenerics, kClass_Generic, true);
}

static void filltypealiases(Builder& b, const void* data, size_t count)
{
    const AstTypeDestructureField* fields = static_cast<const AstTypeDestructureField*>(data);
    for (size_t i = 0; i < count; ++i)
    {
        AstStatTypeAlias* alias = fields[i].alias;
        // The first alias also holds the destructuring as written, and it's the TypeDestructure in its block, so its
        // TypeAlias is keyed apart from it
        if (!alias->destructure)
            pushValue(b, static_cast<AstNode*>(alias));
        else if (!b.reuse(sidekey(alias, 1)))
            build_TypeAlias_AstStatTypeAlias(b, alias, sidekey(alias, 1));
        b.append();
    }
}

void typealiases(Builder& b, const AstArray<AstTypeDestructureField>& fields)
{
    b.lazy(fields.data, fields.size, filltypealiases, kClass_TypeAlias, false);
}

/*
** Functions
*/

// Whether the first of `args` is the receiver of a method (`self`) or a self method (`Self`)
static bool takesreceiver(const AstArray<AstLocal*>& args)
{
    if (args.size == 0 || !args.data[0]->name.value)
        return false;

    const char* name = args.data[0]->name.value;
    return strcmp(name, "self") == 0 || strcmp(name, "Self") == 0;
}

void receiver(Builder& b, AstLocal* self, const AstArray<AstLocal*>& args)
{
    if (self)
        pushbinding(b, self);
    else if (takesreceiver(args))
        pushbinding(b, args.data[0]);
    else
        lua_pushnil(b.L);
}

// The access a member or parameter has: what's written, or `default`
static const char* accessname(AstClassMemberVisibility visibility, bool written)
{
    if (!written)
        return "default";
    return visibility == AstClassMemberVisibility::Public ? "public" : "private";
}

// Builds the Param for parameter `index` of `args`
static void pushparam(
    Builder& b,
    const AstArray<AstLocal*>& args,
    const AstArray<AstExpr*>& defaults,
    size_t index,
    const AstClassPrimaryConstructorParamQualifiers* qualifiers
)
{
    AstLocal* arg = args.data[index];
    AstExpr* defaultValue = index < defaults.size ? defaults.data[index] : nullptr;
    if (b.reuse(&args.data[index]))
        return;

    // from its access specifier or `const` to its annotation or default
    Location location = arg->annotation ? Location(arg->location, arg->annotation->location) : arg->location;
    if (defaultValue)
        location = Location(arg->location, defaultValue->location);
    if (qualifiers && qualifiers->constLocation)
        location.begin = qualifiers->constLocation->begin;
    if (qualifiers && qualifiers->qualifierLocation)
        location.begin = qualifiers->qualifierLocation->begin;
    if (qualifiers)
        b.begin(kClass_Param, &args.data[index], location, keep(b, ClassParam{arg, qualifiers}), kSource_Param_ClassParam);
    else
        b.begin(kClass_Param, &args.data[index], location);
    setfield(b, kSlot_Param_binding, static_cast<const AstLocal*>(arg));
    setfield(b, kSlot_Param_default, static_cast<AstNode*>(defaultValue));
    if (qualifiers)
    {
        setstring(b, kSlot_Param_access, accessname(qualifiers->visibility, qualifiers->qualifierLocation.has_value()));
        setbool(b, kSlot_Param_isconst, qualifiers->isConst);
    }
    else
    {
        setbool(b, kSlot_Param_isconst, false);
    }
    b.remember(&args.data[index]);
}

static void fillparams(Builder& b, const void* data, size_t)
{
    const AstExprFunction* node = static_cast<const AstExprFunction*>(data);
    size_t first = !node->self && takesreceiver(node->args) ? 1 : 0;
    for (size_t i = first; i < node->args.size; ++i)
    {
        pushparam(b, node->args, node->argsDefaults, i, nullptr);
        b.append();
    }
}

void params(Builder& b, AstExprFunction* node, const AstArray<AstLocal*>& args, const AstArray<AstExpr*>&)
{
    b.lazy(node, args.size, fillparams, kClass_Param, false);
}

void vararg(Builder& b, AstExprFunction* node, bool vararg, AstTypePack* annotation)
{
    if (!vararg)
    {
        lua_pushnil(b.L);
        return;
    }
    if (b.reuse(sidekey(node, 1)))
        return;

    b.begin(kClass_Vararg, sidekey(node, 1), node->varargLocation);
    setfield(b, kSlot_Vararg_annotation, static_cast<AstNode*>(annotation));
    b.remember(sidekey(node, 1));
}

void returns(Builder& b, AstTypePack* pack)
{
    if (!pack)
    {
        lua_pushnil(b.L);
        return;
    }
    if (b.reuse(sidekey(pack, 1)))
        return;

    b.begin(kClass_Returns, sidekey(pack, 1), pack->location);
    if (AstTypePackExplicit* explicitPack = pack->as<AstTypePackExplicit>())
    {
        b.list(explicitPack->typeList.types, kTrait_Type, false);
        b.set(kSlot_Returns_types);
        setfield(b, kSlot_Returns_tail, static_cast<AstNode*>(explicitPack->typeList.tailType));
        b.remember(sidekey(pack, 1));
        return;
    }

    // `: ...number` and `: T...` are only the tail
    b.list(AstArray<AstType*>{nullptr, 0}, kTrait_Type, false);
    b.set(kSlot_Returns_types);
    setfield(b, kSlot_Returns_tail, static_cast<AstNode*>(pack));
    b.remember(sidekey(pack, 1));
}

/*
** Conditions and branches
*/

// Builds a Condition keyed by `key`: `test` is the expression or the declaration of an `if const` link
static void pushcondition(Builder& b, const void* key, AstNode* test, const std::optional<Location>& when, bool iswhen)
{
    if (b.reuse(key))
        return;

    Location location = when ? Location(*when, test->location) : test->location;
    b.begin(kClass_Condition, key, location);
    setfield(b, kSlot_Condition_test, test);
    setbool(b, kSlot_Condition_iswhen, iswhen);
    b.remember(key);
}

// The links of a condition chain: one condition when `clauses` is empty, the written clauses otherwise
struct ConditionChain
{
    const void* owner;
    AstExpr* condition;
    const AstArray<AstIfClause>* clauses;
    // a `when` arm's first link, which comes after its `when` too
    bool firstiswhen;
    // how many clauses a `case` arm starts with that `pattern` holds instead
    size_t skipped;
};

// The test a clause holds: its declaration for `if const`, its expression otherwise
static AstNode* clausetest(const AstIfClause& clause)
{
    return clause.declaration ? static_cast<AstNode*>(clause.declaration) : static_cast<AstNode*>(clause.expr);
}

static void fillconditions(Builder& b, const void* data, size_t)
{
    const ConditionChain* chain = static_cast<const ConditionChain*>(data);
    if (chain->clauses->size == 0)
    {
        pushcondition(b, sidekey(chain->owner, 1), chain->condition, std::nullopt, chain->firstiswhen);
        b.append();
        return;
    }

    for (size_t i = chain->skipped; i < chain->clauses->size; ++i)
    {
        const AstIfClause& clause = chain->clauses->data[i];
        if (clause.fromPattern)
            continue;

        bool iswhen = clause.whenLocation.has_value() || (i == 0 && chain->firstiswhen);
        pushcondition(b, &clause, clausetest(clause), clause.whenLocation, iswhen);
        b.append();
    }
}

void conditions(Builder& b, const void* owner, AstExpr* condition, const AstArray<AstIfClause>& clauses)
{
    const ConditionChain* chain = keep(b, ConditionChain{owner, condition, &clauses, false, 0});
    b.lazy(chain, clauses.size == 0 ? 1 : clauses.size, fillconditions, kClass_Condition, false);
}

// The `if` an `elseif` continues `node` with, or NULL. `else if` (an `if` inside an else block) isn't one.
static AstStatIf* nextelseif(AstStatIf* node)
{
    return node->elsebody ? node->elsebody->as<AstStatIf>() : nullptr;
}

static void pushelseif(Builder& b, AstStatIf* node)
{
    if (b.reuse(node))
        return;

    b.begin(kClass_ElseIfStat, node, Location(node->location, node->thenbody->location));
    conditions(b, node, node->condition, node->clauses);
    b.set(kSlot_ElseIfStat_conditions);
    setfield(b, kSlot_ElseIfStat_body, static_cast<AstNode*>(node->thenbody));
    b.remember(node);
}

static void fillelseifs(Builder& b, const void* data, size_t)
{
    for (AstStatIf* elseif = nextelseif(static_cast<AstStatIf*>(const_cast<void*>(data))); elseif; elseif = nextelseif(elseif))
    {
        pushelseif(b, elseif);
        b.append();
    }
}

void elseifs(Builder& b, AstStatIf* node)
{
    size_t count = 0;
    for (AstStatIf* elseif = nextelseif(node); elseif; elseif = nextelseif(elseif))
        count++;
    b.lazy(node, count, fillelseifs, kClass_ElseIfStat, true);
}

void elsebody(Builder& b, AstStatIf* node, AstStat*)
{
    AstStatIf* last = node;
    while (AstStatIf* elseif = nextelseif(last))
        last = elseif;
    pushValue(b, static_cast<AstNode*>(last->elsebody));
}

// The `if` an `elseif` continues `node` with in an expression, or NULL. The CST of `node` tells `elseif` from
// `else if`.
static AstExprIfElse* nextexprelseif(Builder& b, AstExprIfElse* node)
{
    AstExprIfElse* next = node->falseExpr ? node->falseExpr->as<AstExprIfElse>() : nullptr;
    const CstExprIfElse* cst = next ? cstof<CstExprIfElse>(b, node) : nullptr;
    return cst && cst->isElseIf ? next : nullptr;
}

static void pushexprelseif(Builder& b, AstExprIfElse* node)
{
    if (b.reuse(node))
        return;

    b.begin(kClass_ElseIfExpr, node, Location(node->location, node->trueExpr->location));
    conditions(b, node, node->condition, node->clauses);
    b.set(kSlot_ElseIfExpr_conditions);
    setfield(b, kSlot_ElseIfExpr_value, static_cast<AstNode*>(node->trueExpr));
    b.remember(node);
}

static void fillexprelseifs(Builder& b, const void* data, size_t)
{
    AstExprIfElse* node = static_cast<AstExprIfElse*>(const_cast<void*>(data));
    for (AstExprIfElse* elseif = nextexprelseif(b, node); elseif; elseif = nextexprelseif(b, elseif))
    {
        pushexprelseif(b, elseif);
        b.append();
    }
}

void exprelseifs(Builder& b, AstExprIfElse* node)
{
    size_t count = 0;
    for (AstExprIfElse* elseif = nextexprelseif(b, node); elseif; elseif = nextexprelseif(b, elseif))
        count++;
    b.lazy(node, count, fillexprelseifs, kClass_ElseIfExpr, true);
}

void elsevalue(Builder& b, AstExprIfElse* node, AstExpr*)
{
    AstExprIfElse* last = node;
    while (AstExprIfElse* elseif = nextexprelseif(b, last))
        last = elseif;
    pushValue(b, static_cast<AstNode*>(last->falseExpr));
}

/*
** Loops
*/

void forrange(Builder& b, AstStat* loop, AstLocal* var, AstExpr* from, AstExpr* to, AstExpr* step)
{
    if (b.reuse(sidekey(loop, 1)))
        return;

    b.begin(kClass_ForRange, sidekey(loop, 1), Location(var->location, (step ? step : to)->location));
    setfield(b, kSlot_ForRange_binding, static_cast<const AstLocal*>(var));
    setfield(b, kSlot_ForRange_from, static_cast<AstNode*>(from));
    setfield(b, kSlot_ForRange_to, static_cast<AstNode*>(to));
    setfield(b, kSlot_ForRange_step, static_cast<AstNode*>(step));
    b.remember(sidekey(loop, 1));
}

struct LoopVariables
{
    const AstArray<AstLocal*>* vars;
    const AstArray<AstDestructurePattern*>* patterns;
};

// The pattern loop variable `index` is written as, or NULL
static const AstDestructurePattern* loopvariablepattern(const LoopVariables& variables, size_t index)
{
    return index < variables.patterns->size ? variables.patterns->data[index] : nullptr;
}

static void fillloopbindings(Builder& b, const void* data, size_t)
{
    const LoopVariables* variables = static_cast<const LoopVariables*>(data);
    for (size_t i = 0; i < variables->vars->size; ++i)
    {
        if (const AstDestructurePattern* pattern = loopvariablepattern(*variables, i))
        {
            appendpatternbindings(b, pattern);
            continue;
        }
        pushValue(b, static_cast<const AstLocal*>(variables->vars->data[i]));
        b.append();
    }
}

static void fillloopatterns(Builder& b, const void* data, size_t)
{
    const LoopVariables* variables = static_cast<const LoopVariables*>(data);
    for (size_t i = 0; i < variables->vars->size; ++i)
    {
        const AstDestructurePattern* pattern = loopvariablepattern(*variables, i);
        if (!pattern)
            continue;

        pushValue(b, pattern);
        b.append();
    }
}

void forin(
    Builder& b,
    AstStat* loop,
    const AstArray<AstLocal*>& vars,
    const AstArray<AstDestructurePattern*>& patterns,
    const AstArray<AstExpr*>& values
)
{
    if (b.reuse(sidekey(loop, 1)))
        return;

    Location location = vars.size > 0 && values.size > 0 ? Location(vars.data[0]->location, values.data[values.size - 1]->location)
                                                         : loop->location;
    b.begin(kClass_ForIn, sidekey(loop, 1), location);

    const LoopVariables* variables = keep(b, LoopVariables{&vars, &patterns});
    b.lazy(variables, vars.size, fillloopbindings, kClass_Binding, false);
    b.set(kSlot_ForIn_bindings);

    size_t written = 0;
    for (AstDestructurePattern* pattern : patterns)
        written += pattern ? 1 : 0;
    b.lazy(variables, written, fillloopatterns, kClass_Destructure, true);
    b.set(kSlot_ForIn_patterns);

    b.list(values, kTrait_Expr, false);
    b.set(kSlot_ForIn_values);
    b.remember(sidekey(loop, 1));
}

void loopconditions(Builder& b, AstStatIf* whenGuard)
{
    if (whenGuard)
        conditions(b, whenGuard, whenGuard->condition, whenGuard->clauses);
    else
        lua_pushnil(b.L);
}

void loopbody(Builder& b, AstStatBlock* body, AstStatIf* whenGuard)
{
    pushValue(b, static_cast<AstNode*>(whenGuard ? whenGuard->thenbody : body));
}

/*
** Literals and errors
*/

void quotestyle(Builder& b, AstExprConstantString* node, AstExprConstantString::QuoteStyle style)
{
    const char* name = "double";
    if (const CstExprConstantString* cst = cstof<CstExprConstantString>(b, node))
    {
        switch (cst->quoteStyle)
        {
        case CstExprConstantString::QuoteStyle::QuotedSingle:
            name = "single";
            break;
        case CstExprConstantString::QuoteStyle::QuotedRaw:
            name = "long";
            break;
        case CstExprConstantString::QuoteStyle::QuotedInterp:
            name = "backtick";
            break;
        default:
            break;
        }
    }
    else if (style == AstExprConstantString::QuoteStyle::Unquoted)
    {
        name = "none";
    }
    else if (style == AstExprConstantString::QuoteStyle::QuotedRaw)
    {
        name = "long";
    }
    lua_pushstring(b.L, name);
}

void integertext(Builder& b, AstExprConstantInteger* node, const char* text)
{
    if (const CstExprConstantInteger* cst = cstof<CstExprConstantInteger>(b, node))
        lua_pushlstring(b.L, cst->value.data, cst->value.size);
    else if (text)
        lua_pushstring(b.L, text);
    else
        lua_pushstring(b.L, std::to_string(node->value).c_str());
}

// The suffix of an integer literal as written: `i` in upstream's `7i`, `int`, `u8`, `i64`. Every suffix starts with `i`
// or `u`, which no digit of any base is, so it's the text from the first of those on, underscores left out (`7_u8`).
void integersuffix(Builder& b, AstExprConstantInteger* node, const char* text)
{
    std::string written;
    if (const CstExprConstantInteger* cst = cstof<CstExprConstantInteger>(b, node))
        written.assign(cst->value.data, cst->value.size);
    else if (text)
        written = text;

    written.erase(std::remove(written.begin(), written.end(), '_'), written.end());
    size_t start = written.find_first_of("iu");
    std::string suffix = start == std::string::npos ? std::string() : written.substr(start);
    lua_pushlstring(b.L, suffix.data(), suffix.size());
}

void integervalue(Builder& b, int64_t value)
{
    lua_pushnumber(b.L, double(value));
}

void integermode(Builder& b, uint8_t mode)
{
    static const char* const kNames[] = {"int", "i8", "u8", "i16", "u16", "i32", "u32", "i64", "u64"};
    lua_pushstring(b.L, mode < sizeof(kNames) / sizeof(kNames[0]) ? kNames[mode] : "int");
}

static void fillerrorparts(Builder& b, const void* data, size_t)
{
    const AstStatError* node = static_cast<const AstStatError*>(data);
    for (AstExpr* expr : node->expressions)
    {
        pushValue(b, static_cast<AstNode*>(expr));
        b.append();
    }
    for (AstStat* stat : node->statements)
    {
        pushValue(b, static_cast<AstNode*>(stat));
        b.append();
    }
}

void errorparts(Builder& b, AstStatError* node, const AstArray<AstExpr*>& expressions, const AstArray<AstStat*>& statements)
{
    b.lazy(node, expressions.size + statements.size, fillerrorparts, kTrait_Node, false);
}

/*
** Types
*/

// Builds the TypeParam for type `index` of `types`, named `name`
static void pushtypeparam(Builder& b, const AstArray<AstType*>& types, size_t index, const AstArgumentName* name)
{
    const void* key = &types.data[index];
    if (b.reuse(key))
        return;

    Location location = types.data[index]->location;
    if (name)
        b.begin(kClass_TypeParam, key, Location(name->second, location), name, kSource_TypeParam_AstArgumentName);
    else
        b.begin(kClass_TypeParam, key, location);
    if (name)
        setfield(b, kSlot_TypeParam_name, name->first);
    setfield(b, kSlot_TypeParam_annotation, static_cast<AstNode*>(types.data[index]));
    b.remember(key);
}

static void filltypeparams(Builder& b, const void* data, size_t)
{
    const AstTypeFunction* node = static_cast<const AstTypeFunction*>(data);
    for (size_t i = 0; i < node->argTypes.types.size; ++i)
    {
        bool named = i < node->argNames.size && node->argNames.data[i].has_value();
        pushtypeparam(b, node->argTypes.types, i, named ? &*node->argNames.data[i] : nullptr);
        b.append();
    }
}

void typeparams(Builder& b, AstTypeFunction* node, const AstTypeList& types, const AstArray<std::optional<AstArgumentName>>&)
{
    b.lazy(node, types.types.size, filltypeparams, kClass_TypeParam, false);
}

static void filldeclaredparams(Builder& b, const void* data, size_t)
{
    const AstStatDeclareFunction* node = static_cast<const AstStatDeclareFunction*>(data);
    for (size_t i = 0; i < node->params.types.size; ++i)
    {
        bool named = i < node->paramNames.size;
        pushtypeparam(b, node->params.types, i, named ? &node->paramNames.data[i] : nullptr);
        b.append();
    }
}

void declaredsignature(
    Builder& b,
    AstStatDeclareFunction* node,
    const AstArray<AstAttr*>& attributes,
    const AstArray<AstGenericType*>& genericTypes,
    const AstArray<AstGenericTypePack*>& genericPacks,
    const AstTypeList& params,
    const AstArray<AstArgumentName>&,
    bool,
    AstTypePack* returnTypes,
    AstType* errorHint
)
{
    if (b.reuse(sidekey(node, 1)))
        return;

    b.begin(kClass_FunctionType, sidekey(node, 1), node->location);
    generics(b, genericTypes, genericPacks);
    b.set(kSlot_FunctionType_generics);
    b.lazy(node, params.types.size, filldeclaredparams, kClass_TypeParam, false);
    b.set(kSlot_FunctionType_params);
    setfield(b, kSlot_FunctionType_vararg, static_cast<AstNode*>(params.tailType));
    returns(b, returnTypes);
    b.set(kSlot_FunctionType_returns);
    setfield(b, kSlot_FunctionType_raises, static_cast<AstNode*>(errorHint));
    b.list(attributes, kClass_Attribute, true);
    b.set(kSlot_FunctionType_attributes);
    b.remember(sidekey(node, 1));
}

void isarraytype(Builder& b, AstTypeTable* node)
{
    const CstTypeTable* cst = cstof<CstTypeTable>(b, node);
    lua_pushboolean(b.L, cst && cst->isArray);
}

bool hasoptional(const AstArray<AstType*>& types)
{
    for (AstType* type : types)
    {
        if (type->is<AstTypeOptional>())
            return true;
    }
    return false;
}

bool isoptionaltype(AstTypeUnion* node)
{
    return node->types.size == 2 && !node->types.data[0]->is<AstTypeOptional>() && node->types.data[1]->is<AstTypeOptional>();
}

static void fillunion(Builder& b, const void* data, size_t)
{
    const AstArray<AstType*>& types = *static_cast<const AstArray<AstType*>*>(data);
    for (AstType* type : types)
    {
        if (type->is<AstTypeOptional>())
            continue;

        pushValue(b, static_cast<AstNode*>(type));
        b.append();
    }
}

void uniontypes(Builder& b, AstTypeUnion*, const AstArray<AstType*>& types)
{
    b.lazy(&types, types.size, fillunion, kTrait_Type, false);
}

void moduleidentifier(Builder& b, AstTypeReference* node, const std::optional<AstName>& prefix, AstLocal* local, const std::optional<Location>& location)
{
    if (!prefix)
    {
        lua_pushnil(b.L);
        return;
    }
    if (b.reuse(sidekey(node, 1)))
        return;

    b.begin(kClass_Identifier, sidekey(node, 1), location.value_or(node->location), node, kSource_Identifier_AstTypeReference);
    setfield(b, kSlot_Identifier_name, *prefix);
    pushbinding(b, local);
    b.set(kSlot_Identifier_binding);
    setbool(b, kSlot_Identifier_builtin, false);
    b.remember(sidekey(node, 1));
}

/*
** Destructuring
*/

void patternbinding(Builder& b, AstLocal* local, const std::optional<Location>& placeholder)
{
    if (placeholder)
        lua_pushnil(b.L);
    else
        pushbinding(b, local);
}

void destructurekind(Builder& b, bool positional, bool array)
{
    lua_pushstring(b.L, positional ? "positions" : array ? "elements" : "keys");
}

void tablepropertysyntax(Builder& b, const AstExprTable::Item* item)
{
    bool restructured = item->kind == AstExprTable::Item::Kind::Record && item->key->location == item->value->location;
    lua_pushstring(b.L, restructured ? "restructured" : item->kind == AstExprTable::Item::Kind::Record ? "name" : "brackets");
}

void destructuretarget(Builder& b, const AstDestructurePattern* target)
{
    if (target->location)
        pushValue(b, target);
    else
        pushbinding(b, target->local);
}

/*
** `do`, `match` and patterns
*/

void giveop(Builder& b, AstStatComprehensionItem* item)
{
    if (item && item->accumulate)
        pushValue(b, *item->accumulate);
    else
        lua_pushnil(b.L);
}

void matchsubject(Builder& b, const AstMatchSubject& subject)
{
    // a value that isn't a local is read once into a hidden local, which isn't written in the source
    bool declared = subject.declaration && !ishiddenlocal(subject.local);
    if (declared)
        pushValue(b, static_cast<AstNode*>(subject.declaration));
    else
        pushValue(b, static_cast<AstNode*>(subject.value));
}

static void pushpatternfromtarget(Builder& b, const AstDestructurePattern* target);
static void setalternatives(Builder& b, const void* key, const AstArray<AstPatternAlternative>& alternatives, bool implements);

static void fillpositionpatterns(Builder& b, const void* data, size_t)
{
    const AstDestructurePattern* fields = static_cast<const AstDestructurePattern*>(data);
    for (const AstDestructureField& field : fields->fields)
    {
        pushpatternfromtarget(b, &field.target);
        b.append();
    }
}

static void pushfieldpattern(Builder& b, const AstDestructureField& field)
{
    const void* key = sidekey(&field, 1);
    if (b.reuse(key))
        return;

    b.begin(kClass_DestructuringPattern, key, field.keyLocation, &field, kSource_DestructuringPattern_AstDestructureField);
    setfield(b, kSlot_DestructuringPattern_name, field.key);
    setfield(b, kSlot_DestructuringPattern_key, static_cast<AstNode*>(field.keyExpr));
    pushpatternfromtarget(b, &field.target);
    b.set(kSlot_DestructuringPattern_pattern);
    b.remember(key);
}

static void fillfieldpatterns(Builder& b, const void* data, size_t)
{
    const AstDestructurePattern* fields = static_cast<const AstDestructurePattern*>(data);
    for (const AstDestructureField& field : fields->fields)
    {
        pushfieldpattern(b, field);
        b.append();
    }
}

// Sets the parts a destructuring pattern reads on the Pattern on top: by position or by name
static void setparts(Builder& b, const AstDestructurePattern* fields)
{
    if (!fields)
        return;

    if (fields->positional || fields->array)
    {
        b.lazy(fields, fields->fields.size, fillpositionpatterns, kClass_Pattern, false);
        b.set(kSlot_Pattern_positions);
    }
    else
    {
        b.lazy(fields, fields->fields.size, fillfieldpatterns, kClass_DestructuringPattern, false);
        b.set(kSlot_Pattern_keyed);
    }
}

// Sets what one alternative tests on the Pattern on top
static void setalternative(Builder& b, const AstPatternAlternative& alternative)
{
    switch (alternative.kind)
    {
    case AstPatternAlternative::Value:
        setfield(b, kSlot_Pattern_equals, static_cast<AstNode*>(alternative.operand));
        break;
    case AstPatternAlternative::Tag:
        setfield(b, kSlot_Pattern_tag, alternative.tag);
        break;
    case AstPatternAlternative::Class:
    case AstPatternAlternative::Trait:
        setfield(b, kSlot_Pattern_of, static_cast<AstNode*>(alternative.operand));
        setparts(b, alternative.fields);
        break;
    case AstPatternAlternative::Bundle:
        setparts(b, alternative.fields);
        setbool(b, kSlot_Pattern_rest, alternative.openEnded);
        pushbinding(b, alternative.rest);
        b.set(kSlot_Pattern_restbinding);
        break;
    case AstPatternAlternative::Table:
        setparts(b, alternative.fields);
        break;
    }
}

static void pushalternativepattern(Builder& b, const AstPatternAlternative& alternative)
{
    if (b.reuse(&alternative))
        return;

    b.begin(kClass_Pattern, &alternative, alternative.location, &alternative, kSource_Pattern_AstPatternAlternative);
    setbool(b, kSlot_Pattern_rest, false);
    setalternative(b, alternative);
    b.remember(&alternative);
}

static void fillalternatives(Builder& b, const void* data, size_t count)
{
    const AstPatternAlternative* alternatives = static_cast<const AstPatternAlternative*>(data);
    for (size_t i = 0; i < count; ++i)
    {
        pushalternativepattern(b, alternatives[i]);
        b.append();
    }
}

static void filloperands(Builder& b, const void* data, size_t count)
{
    const AstPatternAlternative* alternatives = static_cast<const AstPatternAlternative*>(data);
    for (size_t i = 0; i < count; ++i)
    {
        pushValue(b, static_cast<AstNode*>(alternatives[i].operand));
        b.append();
    }
}

// Sets what `alternatives` test on the Pattern on top: one alternative's parts, `either` for several, `traits` for
// `implements`
static void setalternatives(Builder& b, const void* key, const AstArray<AstPatternAlternative>& alternatives, bool implements)
{
    // printing writes the tag of a pattern of one alternative from that alternative
    if (alternatives.size == 1 && !implements)
    {
        DocumentState::Origin& origin = b.state->origins[key];
        origin.subject = &alternatives.data[0];
        origin.source = kSource_Pattern_AstPatternAlternative;
    }

    if (implements)
    {
        b.lazy(alternatives.data, alternatives.size, filloperands, kTrait_Expr, false);
        b.set(kSlot_Pattern_traits);
    }
    else if (alternatives.size == 1)
    {
        setalternative(b, alternatives.data[0]);
    }
    else
    {
        b.lazy(alternatives.data, alternatives.size, fillalternatives, kClass_Pattern, false);
        b.set(kSlot_Pattern_either);
    }
}

// The Pattern for a name, test or nested destructuring inside another pattern: `name`, `_ is NotFound`, `left.{ value }`
static void pushpatternfromtarget(Builder& b, const AstDestructurePattern* target)
{
    const void* key = sidekey(target, 1);
    if (b.reuse(key))
        return;

    Location location = target->location.value_or(target->local ? target->local->location : Location());
    // a table pattern's key without a test has one that isn't in the source (AstExprMatchPattern::implicit)
    bool isTested = target->test && !target->test->implicit;
    if (isTested)
        location = Location(location, target->test->location);
    b.begin(kClass_Pattern, key, location);
    setbool(b, kSlot_Pattern_rest, false);
    patternbinding(b, target->local, target->placeholder);
    b.set(kSlot_Pattern_binding);

    if (isTested)
        setalternatives(b, key, target->test->alternatives, target->test->implements);
    else if (target->location)
        setparts(b, target);
    b.remember(key);
}

void ispattern(Builder& b, AstExprMatchPattern* node, AstLocal*, const AstArray<AstPatternAlternative>& alternatives)
{
    const void* key = sidekey(node, 1);
    if (b.reuse(key))
        return;

    Location location = alternatives.size > 0 ? Location(alternatives.data[0].location, alternatives.data[alternatives.size - 1].location)
                                              : node->location;
    b.begin(kClass_Pattern, key, location);
    setbool(b, kSlot_Pattern_rest, false);
    setalternatives(b, key, alternatives, node->implements);
    b.remember(key);
}

void implementedtraits(Builder& b, AstExprMatchPattern*, const AstArray<AstPatternAlternative>& alternatives)
{
    b.lazy(alternatives.data, alternatives.size, filloperands, kTrait_Expr, false);
}

// Luwu try expressions: the name that `try const x = v` binds, or the fields of its destructuring pattern
static void triedpattern(Builder& b, AstMatchArm* arm)
{
    const void* key = sidekey(arm, 1);
    if (b.reuse(key))
        return;

    // The clause before it tests for an `Ok`
    AstStatLocal* declaration = arm->clauses.data[1].declaration;
    AstLocal* local = declaration->vars.data[0];
    const AstDestructurePattern* fields = declaration->destructure;
    b.begin(kClass_Pattern, key, fields && fields->location ? *fields->location : local->location);
    setbool(b, kSlot_Pattern_rest, false);
    pushbinding(b, local);
    b.set(kSlot_Pattern_binding);
    setparts(b, fields);
    b.remember(key);
}

void armpattern(Builder& b, AstMatchArm* arm, AstLocal* binding)
{
    if (arm->kind == AstMatchArm::TryThen)
    {
        triedpattern(b, arm);
        return;
    }

    AstExprMatchPattern* test = arm->pattern() ? arm->pattern()->as<AstExprMatchPattern>() : nullptr;
    bool named = binding && !ishiddenlocal(binding);
    if (!test && !named)
    {
        lua_pushnil(b.L);
        return;
    }

    const void* key = sidekey(arm, 1);
    if (b.reuse(key))
        return;

    Location location = test ? test->location : binding->location;
    if (named && test)
        location = Location(binding->location, test->location);
    b.begin(kClass_Pattern, key, location);
    setbool(b, kSlot_Pattern_rest, false);
    pushbinding(b, binding);
    b.set(kSlot_Pattern_binding);
    if (test)
        setalternatives(b, key, test->alternatives, test->implements);
    b.remember(key);
}

void armconditions(Builder& b, AstMatchArm* arm, AstExpr* condition, const AstArray<AstIfClause>& clauses)
{
    // A `when` arm's chain is all `when` links. A `case` arm's chain starts with its pattern test, which `pattern`
    // holds. The clauses of its conditions are the `when` links after it. The arms of a `try` count the clauses that hold their head.
    bool iswhenarm = arm->kind == AstMatchArm::When;
    size_t links = 0;
    for (const AstIfClause& clause : clauses)
        links += !clause.fromPattern && (iswhenarm || clause.whenLocation) ? 1 : 0;

    bool hasconditions = iswhenarm ? condition != nullptr : links > 0;
    if (!hasconditions)
    {
        lua_pushnil(b.L);
        return;
    }

    size_t skipped = 0;
    if (!iswhenarm && clauses.size > 0 && !clauses.data[0].whenLocation)
        skipped = arm->headClauses > 0 ? arm->headClauses : 1;
    const ConditionChain* chain = keep(b, ConditionChain{arm, condition, &clauses, iswhenarm, skipped});
    b.lazy(chain, clauses.size == 0 ? 1 : clauses.size, fillconditions, kClass_Condition, false);
}

// The loop of the comprehension clause after `loop`: the last statement of its body, or of its `when` block
static AstStat* nextclause(AstStat* loop)
{
    AstStatIf* whenGuard = nullptr;
    AstStatBlock* body = nullptr;
    if (AstStatFor* range = loop->as<AstStatFor>())
    {
        whenGuard = range->whenGuard;
        body = range->body;
    }
    else if (AstStatForIn* in = loop->as<AstStatForIn>())
    {
        whenGuard = in->whenGuard;
        body = in->body;
    }
    AstStatBlock* written = whenGuard ? whenGuard->thenbody : body;
    if (!written || written->body.size == 0)
        return nullptr;
    return written->body.data[written->body.size - 1];
}

static void pushforclause(Builder& b, AstStat* loop)
{
    if (b.reuse(loop))
        return;

    b.begin(kClass_ForClause, loop, loop->location);
    if (AstStatFor* range = loop->as<AstStatFor>())
    {
        forrange(b, range, range->var, range->from, range->to, range->step);
        b.set(kSlot_ForClause_header);
        loopconditions(b, range->whenGuard);
    }
    else
    {
        AstStatForIn* in = loop->as<AstStatForIn>();
        forin(b, in, in->vars, in->destructure, in->values);
        b.set(kSlot_ForClause_header);
        loopconditions(b, in->whenGuard);
    }
    b.set(kSlot_ForClause_conditions);
    b.remember(loop);
}

static void fillclauses(Builder& b, const void* data, size_t count)
{
    AstStat* loop = static_cast<AstStat*>(const_cast<void*>(data));
    for (size_t i = 0; i < count && loop; ++i, loop = nextclause(loop))
    {
        pushforclause(b, loop);
        b.append();
    }
}

void clauses(Builder& b, AstExprTableComprehension*, AstStat* loop, unsigned int count)
{
    b.lazy(loop, count, fillclauses, kClass_ForClause, false);
}

// Collects the exits that end a `do` expression: not those of a nested `do` expression or function, and not a
// `break` or `continue` of a loop inside it
struct ExitCollector : AstVisitor
{
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md):
    // the library works on the code as written, not the clauses a pattern makes
    bool visitsPatternClauses() const override
    {
        return false;
    }

    std::vector<AstStat*> exits;
    int loops = 0;

    bool visit(AstExprFunction*) override
    {
        return false;
    }

    bool visit(AstExprDo* node) override
    {
        // the shorthand `x or return v` leaves the enclosing `do` too
        return node->shorthand;
    }

    bool visit(AstStatGive* node) override
    {
        exits.push_back(node);
        return true;
    }

    bool visit(AstStatReturn* node) override
    {
        exits.push_back(node);
        return true;
    }

    bool visit(AstStatBreak* node) override
    {
        if (loops == 0)
            exits.push_back(node);
        return false;
    }

    bool visit(AstStatContinue* node) override
    {
        if (loops == 0)
            exits.push_back(node);
        return false;
    }

    template<typename Loop>
    bool visitloop(Loop* node)
    {
        loops++;
        node->body->visit(this);
        loops--;
        return false;
    }

    bool visit(AstStatWhile* node) override
    {
        if (node->condition)
            node->condition->visit(this);
        return visitloop(node);
    }

    bool visit(AstStatRepeat* node) override
    {
        return visitloop(node);
    }

    bool visit(AstStatFor* node) override
    {
        return visitloop(node);
    }

    bool visit(AstStatForIn* node) override
    {
        return visitloop(node);
    }
};

int doexpr_exits(lua_State* L)
{
    const void* origin = trustedorigin(L, kClass_DoExpr, "DoExpr:exits");
    lua_newtable(L);
    if (!origin)
        return 1;

    Builder b(L, -2);
    ExitCollector collector;
    AstNode* node = trustednode(b.state, origin);
    AstExprDo* expr = node ? node->as<AstExprDo>() : nullptr;
    if (expr)
        expr->body->visit(&collector);
    for (size_t i = 0; i < collector.exits.size(); ++i)
    {
        pushValue(b, static_cast<AstNode*>(collector.exits[i]));
        lua_rawseti(L, -2, int(i + 1));
    }
    return 1;
}

int placement_has(lua_State* L)
{
    Object* self = checknodeself(L, kClass_Placement, "Placement:has");
    const char* word = luaL_checkstring(L, 2);
    const TValue* words = &luaR_members(self)[kSlot_Placement_words];
    bool found = false;
    if (ttistable(words))
    {
        pushtvalue(L, words);
        int count = lua_objlen(L, -1);
        for (int i = 1; i <= count && !found; ++i)
        {
            lua_rawgeti(L, -1, i);
            found = lua_isstring(L, -1) && strcmp(lua_tostring(L, -1), word) == 0;
            lua_pop(L, 1);
        }
    }
    lua_pushboolean(L, found);
    return 1;
}

Location typequalifierlocation(const AstTypeReferenceQualifier& qualifier)
{
    const Position& close = qualifier.closeParametersPosition;
    if (!qualifier.hasParameterList || close == Position::missing())
        return qualifier.location;
    return Location(qualifier.location.begin, Position(close.line, close.column + 1));
}

/*
** Classes, traits, enums and tags
*/

// Pushes the Binding of a class, trait, enum or tag. The C++ local of one declared in a body is named by its path
// (`List.Node`), and the Binding by the name written after its keyword.
void classbinding(Builder& b, AstStatClass* node, AstLocal* local)
{
    if (b.reuse(local))
        return;

    pushbinding(b, local);
    if (node->outerClass)
        setstring(b, kSlot_Binding_name, node->declaredName());
}

static void filltagbindings(Builder& b, const void* data, size_t count)
{
    AstStatClass* const* tags = static_cast<AstStatClass* const*>(data);
    for (size_t i = 0; i < count; ++i)
    {
        classbinding(b, tags[i], tags[i]->name);
        b.append();
    }
}

void tagbindings(Builder& b, AstStatClass* node)
{
    AstArray<AstStatClass*> tags = taglist(*b.state, node);
    b.lazy(tags.data, tags.size, filltagbindings, kClass_Binding, false);
}

// The traits written after a list's last name. Every tag of the list has a copy, and the last tag's has the locations.
void tagtraits(Builder& b, AstStatClass* node)
{
    AstArray<AstStatClass*> tags = taglist(*b.state, node);
    traitrefs(b, tags.data[tags.size - 1]->implements);
}

static void fillclassparams(Builder& b, const void* data, size_t)
{
    const AstClassPrimaryConstructor* constructor = static_cast<const AstClassPrimaryConstructor*>(data);
    for (size_t i = 0; i < constructor->args.size; ++i)
    {
        const AstClassPrimaryConstructorParamQualifiers* qualifiers =
            i < constructor->argsQualifiers.size ? &constructor->argsQualifiers.data[i] : nullptr;
        pushparam(b, constructor->args, constructor->argsDefaults, i, qualifiers);
        b.append();
    }
}

void classparams(Builder& b, AstClassPrimaryConstructor* constructor)
{
    if (constructor)
        b.lazy(constructor, constructor->args.size, fillclassparams, kClass_Param, false);
    else
        lua_pushnil(b.L);
}

// Luwu Tags (rfcs/tags.md): a tag holds at most one value, so only the first parameter is read
void tagvalue(Builder& b, AstStatClass* node)
{
    const AstClassPrimaryConstructor* constructor = node->primaryConstructor;
    if (!constructor || constructor->args.size == 0)
    {
        lua_pushnil(b.L);
        return;
    }

    const AstClassPrimaryConstructorParamQualifiers* qualifiers =
        constructor->argsQualifiers.size > 0 ? &constructor->argsQualifiers.data[0] : nullptr;
    pushparam(b, constructor->args, constructor->argsDefaults, 0, qualifiers);
}

void constructoraccess(Builder& b, AstClassPrimaryConstructor* constructor)
{
    if (!constructor)
        lua_pushnil(b.L);
    else
        lua_pushstring(b.L, accessname(constructor->visibility, constructor->qualifierLocation.has_value()));
}

void traitrefs(Builder& b, const AstArray<AstClassTraitRef>& refs)
{
    // Luwu Enums (rfcs/nested-declarations.md): the parser adds a variant's trait as an unwritten first entry
    size_t first = refs.size > 0 && refs.data[0].isVariantOf ? 1 : 0;
    // Luwu Tags (rfcs/tags.md): a tag with a `with` body has an unwritten last entry for that body's trait
    size_t last = refs.size > 0 && refs.data[refs.size - 1].isTagBody ? refs.size - 1 : refs.size;
    b.list(AstArray<AstClassTraitRef>{refs.data + first, last - first}, kClass_TraitRef, true);
}

void traitargs(Builder& b, const AstArray<AstExpr*>& args, bool hasArgs)
{
    if (hasArgs)
        b.list(args, kTrait_Expr, false);
    else
        lua_pushnil(b.L);
}

// What a member and its placement share, for the builders below
struct MemberParts
{
    AstClassMemberVisibility visibility;
    const std::optional<Location>& qualifierLocation;
    AstExpr* qualifiedTrait;
    Placement placement;
    PlacementKeyword placementKeyword;
    const AstClassInheritPattern* inheritPattern;
    const std::optional<Location>& placementLocation;
    const std::optional<Location>& scopedLocation;
    Location nameLocation;
};

static const char* placementspelling(const MemberParts& parts)
{
    return parts.inheritPattern ? "inherit" : toString(parts.placementKeyword);
}

// Pushes the words of a placement. `inherit(...)` gives the words written in it. A keyword or the default gives the words it stands for.
static void pushplacementwords(Builder& b, const MemberParts& parts)
{
    lua_newtable(b.L);
    int count = 0;
    if (parts.inheritPattern)
    {
        for (const AstClassInheritWordAt& word : parts.inheritPattern->words)
        {
            lua_pushstring(b.L, toString(word.word));
            lua_rawseti(b.L, -2, ++count);
        }
        return;
    }

    for (PlacementWord word : kPlacementWords)
    {
        if (!parts.placement.isPlacedOn(word))
            continue;

        lua_pushstring(b.L, toString(word));
        lua_rawseti(b.L, -2, ++count);
    }
}

static void pushplacement(Builder& b, const void* member, const MemberParts& parts)
{
    const void* key = sidekey(member, 1);
    if (b.reuse(key))
        return;

    // A member that writes no placement has the default, which has no source: an empty location at the member's name
    Location location(parts.nameLocation.begin, parts.nameLocation.begin);
    if (parts.inheritPattern)
        location = parts.inheritPattern->location;
    else if (parts.placementLocation)
        location = *parts.placementLocation;

    b.begin(kClass_Placement, key, location);
    setstring(b, kSlot_Placement_spelling, placementspelling(parts));
    pushplacementwords(b, parts);
    b.set(kSlot_Placement_words);
    b.remember(key);
}

// Sets the fields every member has, at the slots of `Class`'s fields that share their names
template<int Name, int Access, int Qualifier, int Placement, int Scoped>
static void setmemberparts(Builder& b, const void* member, AstName name, const MemberParts& parts)
{
    setfield(b, Name, name);
    setstring(b, Access, accessname(parts.visibility, parts.qualifierLocation.has_value()));
    setfield(b, Qualifier, static_cast<AstNode*>(parts.qualifiedTrait));
    pushplacement(b, member, parts);
    b.set(Placement);
    setbool(b, Scoped, parts.scopedLocation.has_value());
}

static const char* implementer(AstClassExpectTarget target)
{
    switch (target)
    {
    case AstClassExpectTarget::Class:
        return "class";
    case AstClassExpectTarget::Trait:
        return "trait";
    case AstClassExpectTarget::Any:
        break;
    }
    return nullptr;
}

static void pushproperty(Builder& b, const AstClassMember* member, const AstClassProperty& property)
{
    MemberParts parts{
        property.visibility,
        property.qualifierLocation,
        property.qualifiedTrait,
        property.placement,
        property.placementKeyword,
        property.inheritPattern,
        property.placementLocation,
        property.scopedLocation,
        property.nameLocation,
    };

    if (property.expectLocation)
    {
        b.begin(kClass_ExpectedField, member, memberlocation(*member), &property, kSource_ExpectedField_AstClassProperty);
        setmemberparts<
            kSlot_ExpectedField_name,
            kSlot_ExpectedField_access,
            kSlot_ExpectedField_qualifier,
            kSlot_ExpectedField_placement,
            kSlot_ExpectedField_isscoped>(b, member, property.name, parts);
        setstring(b, kSlot_ExpectedField_implementer, implementer(property.expectTarget));
        setfield(b, kSlot_ExpectedField_annotation, static_cast<AstNode*>(property.ty));
        setbool(b, kSlot_ExpectedField_isconst, property.isConst);
        b.remember(member);
        return;
    }

    b.begin(kClass_Field, member, memberlocation(*member), &property, kSource_Field_AstClassProperty);
    setmemberparts<kSlot_Field_name, kSlot_Field_access, kSlot_Field_qualifier, kSlot_Field_placement, kSlot_Field_isscoped>(
        b, member, property.name, parts
    );
    setfield(b, kSlot_Field_annotation, static_cast<AstNode*>(property.ty));
    setfield(b, kSlot_Field_default, static_cast<AstNode*>(property.defaultValue));
    setbool(b, kSlot_Field_isconst, property.isConst);
    setbool(b, kSlot_Field_isfinal, property.finalLocation.has_value());
    b.list(property.attributes, kClass_Attribute, true);
    b.set(kSlot_Field_attributes);
    b.remember(member);
}

// The receiver a member function takes: none, `self` or `Self`
enum class Receiver
{
    None,
    Self,
    Class,
};

static Receiver receiverof(const AstExprFunction* function)
{
    if (function->args.size == 0 || !function->args.data[0]->name.value)
        return Receiver::None;

    const char* name = function->args.data[0]->name.value;
    if (strcmp(name, "self") == 0)
        return Receiver::Self;
    if (strcmp(name, "Self") == 0)
        return Receiver::Class;
    return Receiver::None;
}

// Sets an expected function's signature fields, at the slots `Slots` names
template<int Implementer, int Optional, int Generics, int Params, int Vararg, int Returns, int Attributes>
static void setsignature(Builder& b, const AstClassMethod& method)
{
    AstExprFunction* function = method.function;
    setstring(b, Implementer, implementer(method.expectTarget));
    setbool(b, Optional, method.isOptional);
    generics(b, function->generics, function->genericPacks);
    b.set(Generics);
    params(b, function, function->args, function->argsDefaults);
    b.set(Params);
    vararg(b, function, function->vararg, function->varargAnnotation);
    b.set(Vararg);
    returns(b, function->returnAnnotation);
    b.set(Returns);
    b.list(function->attributes, kClass_Attribute, true);
    b.set(Attributes);
}

#define LUWU_SIGNATURE_SLOTS(Class) \
    kSlot_##Class##_implementer, kSlot_##Class##_isoptional, kSlot_##Class##_generics, kSlot_##Class##_params, kSlot_##Class##_vararg, \
        kSlot_##Class##_returns, kSlot_##Class##_attributes
#define LUWU_MEMBER_SLOTS(Class) \
    kSlot_##Class##_name, kSlot_##Class##_access, kSlot_##Class##_qualifier, kSlot_##Class##_placement, kSlot_##Class##_isscoped

static void pushexpectedmethod(Builder& b, const AstClassMember* member, const AstClassMethod& method, const MemberParts& parts)
{
    Location location = memberlocation(*member);
    switch (receiverof(method.function))
    {
    case Receiver::None:
        b.begin(kClass_ExpectedClassFunction, member, location, &method, kSource_ExpectedClassFunction_AstClassMethod);
        setmemberparts<LUWU_MEMBER_SLOTS(ExpectedClassFunction)>(b, member, method.functionName, parts);
        setsignature<LUWU_SIGNATURE_SLOTS(ExpectedClassFunction)>(b, method);
        break;
    case Receiver::Self:
        b.begin(kClass_ExpectedMethod, member, location, &method, kSource_ExpectedMethod_AstClassMethod);
        setmemberparts<LUWU_MEMBER_SLOTS(ExpectedMethod)>(b, member, method.functionName, parts);
        setsignature<LUWU_SIGNATURE_SLOTS(ExpectedMethod)>(b, method);
        setfield(b, kSlot_ExpectedMethod_self, static_cast<const AstLocal*>(method.function->args.data[0]));
        break;
    case Receiver::Class:
        b.begin(kClass_ExpectedSelfMethod, member, location, &method, kSource_ExpectedSelfMethod_AstClassMethod);
        setmemberparts<LUWU_MEMBER_SLOTS(ExpectedSelfMethod)>(b, member, method.functionName, parts);
        setsignature<LUWU_SIGNATURE_SLOTS(ExpectedSelfMethod)>(b, method);
        setfield(b, kSlot_ExpectedSelfMethod_self, static_cast<const AstLocal*>(method.function->args.data[0]));
        break;
    }
    b.remember(member);
}

static void pushmethod(Builder& b, const AstClassMember* member, const AstClassMethod& method)
{
    MemberParts parts{
        method.visibility,
        method.qualifierLocation,
        method.qualifiedTrait,
        method.placement,
        method.placementKeyword,
        method.inheritPattern,
        method.placementLocation,
        method.scopedLocation,
        method.nameLocation,
    };
    if (method.expectLocation)
    {
        pushexpectedmethod(b, member, method, parts);
        return;
    }

    Location location = memberlocation(*member);
    switch (receiverof(method.function))
    {
    case Receiver::None:
        b.begin(kClass_ClassFunction, member, location, &method, kSource_ClassFunction_AstClassMethod);
        setmemberparts<LUWU_MEMBER_SLOTS(ClassFunction)>(b, member, method.functionName, parts);
        setfield(b, kSlot_ClassFunction_func, static_cast<AstNode*>(method.function));
        setbool(b, kSlot_ClassFunction_isfinal, method.finalLocation.has_value());
        break;
    case Receiver::Self:
        b.begin(kClass_Method, member, location, &method, kSource_Method_AstClassMethod);
        setmemberparts<LUWU_MEMBER_SLOTS(Method)>(b, member, method.functionName, parts);
        setfield(b, kSlot_Method_func, static_cast<AstNode*>(method.function));
        setbool(b, kSlot_Method_isfinal, method.finalLocation.has_value());
        break;
    case Receiver::Class:
        b.begin(kClass_SelfMethod, member, location, &method, kSource_SelfMethod_AstClassMethod);
        setmemberparts<LUWU_MEMBER_SLOTS(SelfMethod)>(b, member, method.functionName, parts);
        setfield(b, kSlot_SelfMethod_func, static_cast<AstNode*>(method.function));
        setbool(b, kSlot_SelfMethod_isfinal, method.finalLocation.has_value());
        break;
    }
    b.remember(member);
}

#undef LUWU_SIGNATURE_SLOTS
#undef LUWU_MEMBER_SLOTS

Location memberlocation(const AstClassMember& member)
{
    if (const AstClassProperty* property = member.get_if<AstClassProperty>())
    {
        Position begin = property->nameLocation.begin;
        for (const std::optional<Location>& written :
             {property->expectLocation, property->qualifierLocation, property->finalLocation, property->placementLocation,
              property->scopedLocation, property->constLocation})
        {
            if (written && written->begin < begin)
                begin = written->begin;
        }
        if (property->inheritPattern && property->inheritPattern->location.begin < begin)
            begin = property->inheritPattern->location.begin;

        Location end = property->defaultValue ? property->defaultValue->location : property->ty ? property->ty->location : property->nameLocation;
        return Location(begin, end.end);
    }

    const AstClassMethod* method = member.get_if<AstClassMethod>();
    Position begin = method->keywordLocation.begin;
    for (const std::optional<Location>& written :
         {method->expectLocation, method->qualifierLocation, method->finalLocation, method->placementLocation, method->scopedLocation})
    {
        if (written && written->begin < begin)
            begin = written->begin;
    }
    if (method->inheritPattern && method->inheritPattern->location.begin < begin)
        begin = method->inheritPattern->location.begin;
    return Location(begin, method->function->location.end);
}

Location memberlocation(DocumentState& state, const AstClassNestedDeclaration& nested)
{
    Location location = nested.typeAlias ? nested.typeAlias->location : classlocation(state, nested.classDecl);
    std::optional<Location> membername = nested.classDecl ? nested.classDecl->memberNameLocation : std::nullopt;
    std::optional<Location> pattern = nested.inheritPattern ? std::optional<Location>(nested.inheritPattern->location) : std::nullopt;
    for (const std::optional<Location>& written :
         {nested.qualifierLocation, nested.variantLocation, nested.associatedLocation, nested.placementLocation, pattern,
          nested.constLocation, membername})
    {
        if (written && written->begin < location.begin)
            location.begin = written->begin;
    }
    return location;
}

static void pushmember(Builder& b, const AstClassMember* member)
{
    if (b.reuse(member))
        return;

    if (const AstClassProperty* property = member->get_if<AstClassProperty>())
        pushproperty(b, member, *property);
    else
        pushmethod(b, member, *member->get_if<AstClassMethod>());
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): the member for a class, trait, enum, tag or type in a body
static void pushnested(Builder& b, const AstClassNestedDeclaration* nested)
{
    if (b.reuse(nested))
        return;

    static const std::optional<Location> kNotScoped;
    AstStatClass* declaration = nested->classDecl;
    Location namelocation = nested->typeAlias ? nested->typeAlias->nameLocation : declaration->memberNameLocation.value_or(declaration->name->location);
    MemberParts parts{
        nested->visibility,
        nested->qualifierLocation,
        /* qualifiedTrait= */ nullptr,
        nested->placement,
        nested->placementKeyword,
        nested->inheritPattern,
        nested->placementLocation,
        kNotScoped,
        namelocation,
    };

    b.begin(
        kClass_NestedDeclaration, nested, memberlocation(*b.state, *nested), nested, kSource_NestedDeclaration_AstClassNestedDeclaration
    );
    setmemberparts<
        kSlot_NestedDeclaration_name,
        kSlot_NestedDeclaration_access,
        kSlot_NestedDeclaration_qualifier,
        kSlot_NestedDeclaration_placement,
        kSlot_NestedDeclaration_isscoped>(b, nested, nested->typeAlias ? nested->typeAlias->name : AstName(declaration->memberName()), parts);
    setbool(b, kSlot_NestedDeclaration_isconst, nested->isConst);
    setbool(b, kSlot_NestedDeclaration_isvariant, declaration && declaration->variantOf);

    const char* marker = nested->variantLocation ? "variant" : nested->associatedLocation ? "associated" : nullptr;
    setstring(b, kSlot_NestedDeclaration_marker, marker);
    AstNode* node = nested->typeAlias ? static_cast<AstNode*>(nested->typeAlias) : declaration;
    setfield(b, kSlot_NestedDeclaration_declaration, node);
    b.remember(nested);
}

// The C++ class keeps the declarations in its body apart from its fields and functions, each in source order
static void fillmembers(Builder& b, const void* data, size_t)
{
    const AstStatClass* node = static_cast<const AstStatClass*>(data);
    const AstClassMember* member = node->members.begin();
    for (const AstClassNestedDeclaration& nested : node->nestedDeclarations)
    {
        if (isintag(*b.state, nested.classDecl))
            continue;

        Position start = memberlocation(*b.state, nested).begin;
        for (; member != node->members.end() && memberlocation(*member).begin < start; ++member)
        {
            pushmember(b, member);
            b.append();
        }
        pushnested(b, &nested);
        b.append();
    }

    for (; member != node->members.end(); ++member)
    {
        pushmember(b, member);
        b.append();
    }
}

void members(
    Builder& b,
    AstStatClass* node,
    const AstArray<AstClassMember>& members,
    const AstArray<AstClassNestedDeclaration>& nestedDeclarations
)
{
    b.lazy(node, members.size + nestedDeclarations.size, fillmembers, kTrait_MemberNode, false);
}

void tagmembers(Builder& b, AstStatClass* node)
{
    if (AstStatClass* body = tagbody(*b.state, node))
        members(b, body, body->members, body->nestedDeclarations);
    else
        lua_pushnil(b.L);
}

} // namespace AstLib
} // namespace Luau
