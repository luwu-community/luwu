// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "AstShapes.h"

#include "AstNodes.gen.h"

#include "Luau/StringUtils.h"

#include "lualib.h"

#include "ldo.h"
#include "lgc.h"
#include "lstate.h"
#include "lstring.h"
#include "ltable.h"

#include <string.h>

// Luwu ast library: node methods that read the tree around a node: what a binding was declared with, where it's used
// and assigned, a table's field and the constant an expression gives. They read the C++ tree of the node's document, so
// they see the source as it was parsed.

namespace Luau
{
namespace AstLib
{

// How many bindings `Expr:constant` follows before it gives up: `const a = b` chains, never a cycle
static const int kConstantDepth = 32;

// Whether `self` is an Identifier. A helper builds some Identifiers (`module` in `module.Type`) with no C++ expression
// of their own, so Identifier methods read its fields, never its origin.
static bool isidentifier(Builder& b, LuauObject* self)
{
    return self->lclass == b.classof(kClass_Identifier);
}

// The root of the parse a Builder reads
static AstStatBlock* rootof(Builder& b)
{
    return b.state->root;
}

// Pushes a table of the objects for `nodes`
template<typename T>
static void pushnodes(Builder& b, const std::vector<T*>& nodes)
{
    lua_createtable(b.L, int(nodes.size()), 0);
    for (size_t i = 0; i < nodes.size(); ++i)
    {
        pushValue(b, static_cast<AstNode*>(nodes[i]));
        lua_rawseti(b.L, -2, int(i + 1));
    }
}

/*
** Declarations, uses and assignments
*/

// Records the statement declaring each local, and the index of the local in it
struct InitializerIndexer : AstVisitor
{
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md):
    // the library works on the code as written, not the clauses a pattern makes
    bool visitsPatternClauses() const override
    {
        return false;
    }

    ArenaMap<const AstLocal*, DocumentState::Declaration>* declarations = nullptr;

    bool visit(AstStatLocal* node) override
    {
        for (size_t i = 0; i < node->vars.size; ++i)
            declarations->emplace(node->vars.data[i], DocumentState::Declaration{node, i});
        return true;
    }

    bool visit(AstStatLocalFunction* node) override
    {
        declarations->emplace(node->name, DocumentState::Declaration{node, 0});
        return true;
    }
};

// The value the declaration gives its local at `index`, or NULL when there's none or it comes from a call or `...` that
// gives several values
static AstExpr* valueat(AstStatLocal* declaration, size_t index)
{
    if (index >= declaration->values.size)
        return nullptr;

    AstExpr* value = declaration->values.data[index];
    bool last = index == declaration->values.size - 1;
    bool multiple = last && declaration->vars.size > declaration->values.size && (value->is<AstExprCall>() || value->is<AstExprVarargs>());
    return multiple ? nullptr : value;
}

// The expression a local was declared with, or NULL when there's none, it comes from a call or `...` that gives
// several values, or a destructuring pattern declared it
static AstExpr* initializerof(DocumentState& state, const AstLocal* local)
{
    if (!state.root || !local)
        return nullptr;

    // the first lookup indexes every declaration in the parse, so a query over many locals walks the tree once
    if (!state.declarationsindexed)
    {
        InitializerIndexer indexer;
        indexer.declarations = &state.declarations;
        state.root->visit(&indexer);
        state.declarationsindexed = true;
    }

    auto found = state.declarations.find(local);
    if (found == state.declarations.end())
        return nullptr;

    if (AstStatLocalFunction* function = found->second.statement->as<AstStatLocalFunction>())
        return function->func;

    AstStatLocal* declaration = found->second.statement->as<AstStatLocal>();
    if (declaration->destructure || declaration->destructuredFrom)
        return nullptr;
    return valueat(declaration, found->second.index);
}

// Collects the reads of a local, or of the global `name` when `local` is NULL: expressions, and the `module` of
// `module.Type` in type annotations
struct UseFinder : AstVisitor
{
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md):
    // the library works on the code as written, not the clauses a pattern makes
    bool visitsPatternClauses() const override
    {
        return false;
    }

    const AstLocal* local;
    const char* name;
    std::vector<AstExpr*> uses;
    std::vector<AstTypeReference*> typeuses;

    bool visit(AstType*) override
    {
        return true;
    }

    bool visit(AstTypeReference* node) override
    {
        if (local && node->prefixLocal == local)
            typeuses.push_back(node);
        return true;
    }

    bool visit(AstExprLocal* node) override
    {
        if (local && node->local == local)
            uses.push_back(node);
        return true;
    }

    bool visit(AstExprGlobal* node) override
    {
        if (!local && name && node->name.value && strcmp(node->name.value, name) == 0)
            uses.push_back(node);
        return true;
    }
};

// Whether `target` names the local `local`, or the global `name` when `local` is NULL
static bool names(AstExpr* target, const AstLocal* local, const char* name)
{
    if (AstExprLocal* read = target->as<AstExprLocal>())
        return local && read->local == local;
    if (AstExprGlobal* global = target->as<AstExprGlobal>())
        return !local && name && global->name.value && strcmp(global->name.value, name) == 0;
    return false;
}

// Collects the places that assign to a local or a global: assignment targets, compound and ok assignments, and
// function statements
struct AssignmentFinder : AstVisitor
{
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md):
    // the library works on the code as written, not the clauses a pattern makes
    bool visitsPatternClauses() const override
    {
        return false;
    }

    const AstLocal* local;
    const char* name;
    std::vector<AstExpr*> targets;
    // when set, collects every local assigned to instead of `local`'s or `name`'s targets
    std::unordered_set<const AstLocal*>* everylocal = nullptr;

    void check(AstExpr* target)
    {
        AstExprLocal* read = everylocal ? target->as<AstExprLocal>() : nullptr;
        if (read)
            everylocal->insert(read->local);
        else if (!everylocal && names(target, local, name))
            targets.push_back(target);
    }

    bool visit(AstStatAssign* node) override
    {
        for (AstExpr* target : node->vars)
            check(target);
        return true;
    }

    bool visit(AstStatCompoundAssign* node) override
    {
        check(node->var);
        return true;
    }

    bool visit(AstStatOkAssign* node) override
    {
        check(node->var);
        return true;
    }

    bool visit(AstStatFunction* node) override
    {
        check(node->name);
        return true;
    }
};

static std::vector<AstExpr*> assignmentsof(AstStatBlock* root, const AstLocal* local, const char* name)
{
    AssignmentFinder finder;
    finder.local = local;
    finder.name = name;
    if (root)
        root->visit(&finder);
    return finder.targets;
}

int binding_initializer(lua_State* L)
{
    const void* origin = trustedorigin(L, kClass_Binding, "Binding:initializer");
    if (!origin)
    {
        lua_pushnil(L);
        return 1;
    }

    Builder b(L, -1);
    pushValue(b, static_cast<AstNode*>(initializerof(*b.state, static_cast<const AstLocal*>(origin))));
    return 1;
}

int binding_uses(lua_State* L)
{
    const void* origin = trustedorigin(L, kClass_Binding, "Binding:uses");
    if (!origin)
    {
        lua_newtable(L);
        return pushquery(L);
    }

    Builder b(L, -1);
    UseFinder finder;
    finder.local = static_cast<const AstLocal*>(origin);
    finder.name = nullptr;
    if (rootof(b))
        rootof(b)->visit(&finder);
    pushnodes(b, finder.uses);
    for (AstTypeReference* reference : finder.typeuses)
    {
        moduleidentifier(b, reference, reference->prefix, reference->prefixLocal, reference->prefixLocation);
        lua_rawseti(L, -2, int(lua_objlen(L, -2) + 1));
    }
    return pushquery(L);
}

// `Binding:assignments()` and `Identifier:assignments()`: a Binding's origin is its AstLocal, an Identifier's the
// local or global it reads
int node_assignments(lua_State* L)
{
    const void* origin = trustedorigin(L, kTrait_Node, "assignments");
    if (!origin)
    {
        lua_newtable(L);
        return pushquery(L);
    }

    Builder b(L, -1);
    LuauObject* self = objectvalue(L->base);
    const AstLocal* local = nullptr;
    const char* name = nullptr;
    if (self->lclass == b.classof(kClass_Binding))
    {
        local = static_cast<const AstLocal*>(origin);
    }
    else if (isidentifier(b, self))
    {
        local = trustedlocal(L, &luaR_members(self)[kSlot_Identifier_binding]);
        const TValue* written = &luaR_members(self)[kSlot_Identifier_name];
        name = !local && ttisstring(written) ? svalue(written) : nullptr;
    }
    pushnodes(b, assignmentsof(rootof(b), local, name));
    return pushquery(L);
}

/*
** Tables and constants
*/



// Pushes the value `expr` gives when it's known without running anything, and returns whether it's known
static bool pushconstant(lua_State* L, DocumentState& state, const AstExpr* expr, int depth)
{
    if (!expr || depth > kConstantDepth)
        return false;

    if (const AstExprConstantString* text = expr->as<AstExprConstantString>())
    {
        lua_pushlstring(L, text->value.data, text->value.size);
        return true;
    }
    if (const AstExprConstantNumber* number = expr->as<AstExprConstantNumber>())
    {
        lua_pushnumber(L, number->value);
        return true;
    }
    if (const AstExprConstantInteger* integer = expr->as<AstExprConstantInteger>())
    {
        lua_pushnumber(L, double(integer->value));
        return true;
    }
    if (const AstExprConstantBool* boolean = expr->as<AstExprConstantBool>())
    {
        lua_pushboolean(L, boolean->value);
        return true;
    }
    if (const AstExprGroup* group = expr->as<AstExprGroup>())
        return pushconstant(L, state, group->expr, depth + 1);

    const AstExprUnary* negation = expr->as<AstExprUnary>();
    if (negation && negation->op == AstExprUnary::Op::Minus && pushconstant(L, state, negation->expr, depth + 1))
    {
        if (lua_isnumber(L, -1))
        {
            lua_pushnumber(L, -lua_tonumber(L, -1));
            lua_remove(L, -2);
            return true;
        }
        lua_pop(L, 1);
        return false;
    }

    // a `const` local gives what it was declared with
    const AstExprLocal* read = expr->as<AstExprLocal>();
    if (read && read->local->isConst)
        return pushconstant(L, state, initializerof(state, read->local), depth + 1);
    return false;
}

const AstExprTable::Item* lastproperty(lua_State* L, DocumentState& state, AstExprTable* table, const char* name)
{
    const AstExprTable::Item* found = nullptr;
    size_t wanted = strlen(name);
    for (const AstExprTable::Item& item : table->items)
    {
        if (item.kind == AstExprTable::Item::Kind::List || !pushconstant(L, state, item.key, 0))
            continue;

        size_t length = 0;
        const char* key = lua_type(L, -1) == LUA_TSTRING ? lua_tolstring(L, -1, &length) : nullptr;
        if (key && length == wanted && memcmp(key, name, length) == 0)
            found = &item;
        lua_pop(L, 1);
    }
    return found;
}

int table_property(lua_State* L)
{
    const char* name = luaL_checkstring(L, 2);
    const void* origin = trustedorigin(L, kClass_Table, "Table:property");
    if (!origin)
    {
        lua_pushnil(L);
        return 1;
    }

    Builder b(L, -1);
    AstNode* node = trustednode(b.state, origin);
    AstExprTable* table = node ? node->as<AstExprTable>() : nullptr;
    const AstExprTable::Item* found = table ? lastproperty(L, *b.state, table, name) : nullptr;
    if (found)
        pushValue(b, found);
    else
        lua_pushnil(L);
    return 1;
}

int expr_constant(lua_State* L)
{
    const void* origin = trustedorigin(L, kTrait_Expr, "Expr:constant");
    if (!origin)
    {
        lua_pushnil(L);
        return 1;
    }

    Builder b(L, -1);
    LuauObject* self = objectvalue(L->base);
    bool known = false;
    if (isidentifier(b, self))
    {
        const AstLocal* local = trustedlocal(L, &luaR_members(self)[kSlot_Identifier_binding]);
        known = local && local->isConst && pushconstant(L, *b.state, initializerof(*b.state, local), 1);
    }
    else
    {
        AstNode* node = trustednode(b.state, origin);
        known = node && pushconstant(L, *b.state, node->asExpr(), 0);
    }
    if (!known)
        lua_pushnil(L);
    return 1;
}

// The path `expr` requires when it's `require("path")` with a constant path, or NULL
static const AstExprConstantString* requiredpath(const AstExpr* expr)
{
    const AstExprCall* call = expr ? expr->as<AstExprCall>() : nullptr;
    const AstExprGlobal* callee = call && !call->self ? call->func->as<AstExprGlobal>() : nullptr;
    bool isrequire = callee && callee->name.value && strcmp(callee->name.value, "require") == 0 && call->args.size == 1;
    return isrequire ? call->args.data[0]->as<AstExprConstantString>() : nullptr;
}

// The path of the `require` `local` was declared with, following `const` locals, or NULL
static const AstExprConstantString* modulepath(DocumentState& state, const AstLocal* local, int depth)
{
    if (!local || depth > kConstantDepth)
        return nullptr;

    const AstExpr* initializer = initializerof(state, local);
    if (const AstExprConstantString* path = requiredpath(initializer))
        return path;

    const AstExprLocal* alias = initializer ? initializer->as<AstExprLocal>() : nullptr;
    return alias && alias->local->isConst ? modulepath(state, alias->local, depth + 1) : nullptr;
}

int expr_module(lua_State* L)
{
    const void* origin = trustedorigin(L, kTrait_Expr, "Expr:module");
    if (!origin)
    {
        lua_pushnil(L);
        return 1;
    }

    Builder b(L, -1);
    LuauObject* self = objectvalue(L->base);
    const AstExprConstantString* path = nullptr;
    if (isidentifier(b, self))
        path = modulepath(*b.state, trustedlocal(L, &luaR_members(self)[kSlot_Identifier_binding]), 0);
    if (path)
        lua_pushlstring(L, path->value.data, path->value.size);
    else
        lua_pushnil(L);
    return 1;
}

static bool alternativesdeclare(const AstArray<AstPatternAlternative>& alternatives, const AstLocal* local);

// Whether `pattern`, or a pattern nested in it, binds `local`
static bool patterndeclares(const AstDestructurePattern* pattern, const AstLocal* local)
{
    if (!pattern)
        return false;
    if (pattern->local == local)
        return true;
    if (pattern->test && alternativesdeclare(pattern->test->alternatives, local))
        return true;

    for (const AstDestructureField& field : pattern->fields)
    {
        if (patterndeclares(&field.target, local))
            return true;
    }
    return false;
}

// Whether an `is` pattern's alternatives bind `local`: in their parts, or as `.. as rest`
static bool alternativesdeclare(const AstArray<AstPatternAlternative>& alternatives, const AstLocal* local)
{
    for (const AstPatternAlternative& alternative : alternatives)
    {
        if (alternative.rest == local || patterndeclares(alternative.fields, local))
            return true;
    }
    return false;
}

// Whether a `match`'s arms bind `local`: as `case name`, or in an arm's pattern
static bool armsdeclare(const AstArray<AstMatchArm>& arms, const AstLocal* local)
{
    for (const AstMatchArm& arm : arms)
    {
        if (arm.binding == local)
            return true;

        // Luwu try expressions: `try const x = v` binds in the clauses of its `then`
        for (size_t i = 0; arm.kind == AstMatchArm::TryThen && i < arm.headClauses; ++i)
        {
            if (arm.clauses.data[i].local == local)
                return true;
        }

        const AstExprMatchPattern* test = arm.pattern() ? arm.pattern()->as<AstExprMatchPattern>() : nullptr;
        if (test && alternativesdeclare(test->alternatives, local))
            return true;
    }
    return false;
}

static bool contains(const AstArray<AstLocal*>& locals, const AstLocal* local)
{
    for (AstLocal* candidate : locals)
    {
        if (candidate == local)
            return true;
    }
    return false;
}

// Finds the node that declares a local: its statement, or its function for a parameter or `self`. A destructuring
// statement is visited before the statements it expands into, so its pattern claims the names first.
struct OwnerFinder : AstVisitor
{
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md):
    // the library works on the code as written, not the clauses a pattern makes
    bool visitsPatternClauses() const override
    {
        return false;
    }

    const AstLocal* local;
    AstNode* found = nullptr;

    // Records `node` when it declares the local, and says whether to keep looking under it
    bool claim(AstNode* node, bool declares)
    {
        if (declares && !found)
            found = node;
        return !found;
    }

    bool visit(AstNode* node) override
    {
        return !found;
    }

    bool visit(AstStatLocal* node) override
    {
        return claim(node, patterndeclares(node->destructure, local) || contains(node->vars, local));
    }

    bool visit(AstStatLocalFunction* node) override
    {
        return claim(node, node->name == local);
    }

    bool visit(AstExprFunction* node) override
    {
        return claim(node, node->self == local || contains(node->args, local));
    }

    bool visit(AstStatFor* node) override
    {
        return claim(node, node->var == local);
    }

    bool visit(AstStatForIn* node) override
    {
        bool declares = contains(node->vars, local);
        for (const AstDestructurePattern* pattern : node->destructure)
            declares = declares || patterndeclares(pattern, local);
        return claim(node, declares);
    }

    bool visit(AstStatClass* node) override
    {
        // a class's parameters and a tag's value are declared by the class statement too
        bool isparam = node->primaryConstructor && contains(node->primaryConstructor->args, local);
        return claim(node, node->name == local || isparam);
    }

    // A pattern's names belong to the `Pattern` under these, which binding_declaration finds
    bool visit(AstExprMatch* node) override
    {
        return claim(node, armsdeclare(node->arms, local));
    }

    bool visit(AstStatMatch* node) override
    {
        return claim(node, armsdeclare(node->arms, local));
    }

    bool visit(AstExprMatchPattern* node) override
    {
        return claim(node, alternativesdeclare(node->alternatives, local));
    }
};

// Replaces the node on top of the stack with the Pattern under it whose `binding` or `restbinding` is the Binding at
// stack index 1, or with nil when none is
static void findbindingpattern(Builder& b)
{
    lua_State* L = b.L;
    lua_getfield(L, -1, "query");
    lua_insert(L, -2);
    setclassvalue(L, L->top, b.classof(kClass_Pattern));
    incr_top(L);
    lua_call(L, 2, 1);
    lua_getfield(L, -1, "all");
    lua_insert(L, -2);
    lua_call(L, 1, 1);

    int patterns = lua_gettop(L);
    int count = int(lua_objlen(L, patterns));
    for (int i = 1; i <= count; ++i)
    {
        lua_rawgeti(L, patterns, i);
        lua_getfield(L, -1, "binding");
        bool binds = lua_rawequal(L, -1, 1);
        lua_pop(L, 1);
        lua_getfield(L, -1, "restbinding");
        binds = binds || lua_rawequal(L, -1, 1);
        lua_pop(L, 1);
        if (binds)
        {
            lua_replace(L, patterns);
            return;
        }
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
    lua_pushnil(L);
}

int binding_declaration(lua_State* L)
{
    const void* origin = trustedorigin(L, kClass_Binding, "Binding:declaration");
    if (!origin)
    {
        lua_pushnil(L);
        return 1;
    }

    Builder b(L, -1);
    OwnerFinder finder;
    finder.local = static_cast<const AstLocal*>(origin);
    if (rootof(b))
        rootof(b)->visit(&finder);
    AstNode* found = finder.found;
    // Luwu Tags (rfcs/tags.md): the Tag of `tag A, B` declares every name in the list
    if (AstStatClass* tag = found ? found->as<AstStatClass>() : nullptr; islatertag(*b.state, tag))
        found = taglist(*b.state, tag).data[0];
    pushValue(b, found);

    bool inpattern = found && (found->is<AstExprMatch>() || found->is<AstStatMatch>() || found->is<AstExprMatchPattern>());
    if (inpattern)
        findbindingpattern(b);
    return 1;
}

/*
** Paths: what an expression refers to
*/

// How many locals and reads a path follows before giving up, so a long chain of aliases can't run away
static const int kPathDepth = 64;

// Records each local's declaration, the statements a destructuring desugars to included
struct DeclarationIndexer : AstVisitor
{
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md):
    // the library works on the code as written, not the clauses a pattern makes
    bool visitsPatternClauses() const override
    {
        return false;
    }

    PathIndex* index;

    bool visit(AstStatLocal* node) override
    {
        for (size_t i = 0; i < node->vars.size; ++i)
            index->declarations[node->vars.data[i]] = {node, i};
        return true;
    }

    // A `match`'s subject holds the value after `match`, and `case name` holds the subject
    void match(const AstMatchSubject& subject, const AstArray<AstMatchArm>& arms)
    {
        if (subject.local && subject.declaration)
            index->values[subject.local] = subject.value;

        for (const AstMatchArm& arm : arms)
        {
            // a `catch` names the subject's error, not the subject
            if (arm.binding && subject.local && arm.kind != AstMatchArm::Catch)
                index->aliases[arm.binding] = subject.local;
        }
    }

    bool visit(AstStatMatch* node) override
    {
        match(node->subject, node->arms);
        return true;
    }

    bool visit(AstExprMatch* node) override
    {
        match(node->subject, node->arms);
        return true;
    }
};

static void buildindex(PathIndex& index)
{
    if (index.built || !index.root)
        return;

    index.built = true;
    DeclarationIndexer declarations;
    declarations.index = &index;
    index.root->visit(&declarations);

    AssignmentFinder assignments;
    assignments.local = nullptr;
    assignments.name = nullptr;
    assignments.everylocal = &index.reassigned;
    index.root->visit(&assignments);
}

static bool localpathat(PathIndex& index, const AstLocal* local, PathValue& path, int depth);

static bool exprpathat(PathIndex& index, const AstExpr* expr, PathValue& path, int depth)
{
    if (!expr || depth > kPathDepth)
        return false;

    if (const AstExprGroup* group = expr->as<AstExprGroup>())
        return exprpathat(index, group->expr, path, depth + 1);

    // a cast changes the type the checker sees, not what the value is
    if (const AstExprTypeAssertion* cast = expr->as<AstExprTypeAssertion>())
        return exprpathat(index, cast->expr, path, depth + 1);

    // an `if` expression refers to what both of its values refer to, when they agree
    if (const AstExprIfElse* choice = expr->as<AstExprIfElse>())
    {
        PathValue otherwise;
        bool agreed = choice->hasElse && exprpathat(index, choice->trueExpr, path, depth + 1) &&
                      exprpathat(index, choice->falseExpr, otherwise, depth + 1);
        return agreed && otherwise == path;
    }

    // a `do` expression refers to what every one of its `give`s refers to, when they agree
    if (const AstExprDo* block = expr->as<AstExprDo>())
    {
        std::vector<AstStatGive*> gives = block->gives();
        bool agreed = !gives.empty();
        for (size_t i = 0; i < gives.size() && agreed; ++i)
        {
            PathValue given;
            agreed = exprpathat(index, gives[i]->value, given, depth + 1) && (i == 0 || given == path);
            if (agreed && i == 0)
                path = given;
        }
        return agreed;
    }

    if (const AstExprLocal* read = expr->as<AstExprLocal>())
        return localpathat(index, read->local, path, depth + 1);

    if (const AstExprGlobal* global = expr->as<AstExprGlobal>())
    {
        // Luwu Nested Declarations (rfcs/nested-declarations.md): a nested declaration's name is its path. `Node`
        // in `List`'s body refers to what `List.Node` does outside it.
        std::vector<std::string_view> parts = split(global->name.value, '.');
        path = PathValue{};
        path.kind = PathValue::Global;
        path.name = parts[0];
        path.steps.assign(parts.begin() + 1, parts.end());
        return true;
    }

    if (const AstExprConstantString* module = requiredpath(expr))
    {
        path = PathValue{};
        path.kind = PathValue::Module;
        path.name.assign(module->value.data, module->value.size);
        return true;
    }

    if (const AstExprIndexName* read = expr->as<AstExprIndexName>())
    {
        if (!exprpathat(index, read->expr, path, depth + 1))
            return false;
        path.steps.push_back(read->index.value);
        return true;
    }

    const AstExprIndexExpr* indexed = expr->as<AstExprIndexExpr>();
    const AstExprConstantString* key = indexed ? indexed->index->as<AstExprConstantString>() : nullptr;
    if (!key || !exprpathat(index, indexed->expr, path, depth + 1))
        return false;
    path.steps.emplace_back(key->value.data, key->value.size);
    return true;
}

// A local that's never reassigned refers to what it was declared with. Otherwise, or when its value isn't a path, the
// local is the path's root. A destructuring's hidden local holds a value code can't name, so it has no path of its own.
static bool resolvelocal(PathIndex& index, const AstLocal* local, PathValue& path, int depth)
{
    auto alias = index.aliases.find(local);
    if (alias != index.aliases.end() && !index.reassigned.count(local) && localpathat(index, alias->second, path, depth + 1))
        return true;

    auto declared = index.declarations.find(local);
    AstStatLocal* declaration = declared == index.declarations.end() ? nullptr : declared->second.first;
    bool fromloop = declaration && declaration->destructuredFromLoop;
    AstExpr* value = declaration && !fromloop ? valueat(declaration, declared->second.second) : nullptr;
    auto held = index.values.find(local);
    if (!value && held != index.values.end())
        value = held->second;
    if (!index.reassigned.count(local) && exprpathat(index, value, path, depth + 1))
        return true;

    bool hidden = local->name.value && local->name.value[0] == '(';
    if (hidden)
        return false;

    path = PathValue{};
    path.kind = PathValue::Local;
    path.local = local;
    return true;
}

static bool localpathat(PathIndex& index, const AstLocal* local, PathValue& path, int depth)
{
    if (!local || depth > kPathDepth)
        return false;

    buildindex(index);
    const std::pair<const AstLocal*, int> key{local, depth};
    auto resolved = index.localpaths.find(key);
    if (resolved == index.localpaths.end())
    {
        PathIndex::LocalPath result;
        result.known = resolvelocal(index, local, result.path, depth);
        resolved = index.localpaths.emplace(key, std::move(result)).first;
    }

    if (resolved->second.known)
        path = resolved->second.path;
    return resolved->second.known;
}

bool exprpath(PathIndex& index, const AstExpr* expr, PathValue& path)
{
    return exprpathat(index, expr, path, 0);
}

bool localpath(PathIndex& index, const AstLocal* local, PathValue& path)
{
    return localpathat(index, local, path, 0);
}

int expr_path(lua_State* L)
{
    const void* origin = trustedorigin(L, kTrait_Expr, "Expr:path");
    if (!origin)
    {
        lua_pushnil(L);
        return 1;
    }

    Builder b(L, -1);
    LuauObject* self = objectvalue(L->base);
    PathIndex index;
    index.root = rootof(b);
    PathValue path;
    bool known = false;
    if (isidentifier(b, self))
    {
        const AstLocal* local = trustedlocal(L, &luaR_members(self)[kSlot_Identifier_binding]);
        AstNode* node = trustednode(b.state, origin);
        known = local ? localpath(index, local, path) : node && exprpath(index, node->asExpr(), path);
    }
    else
    {
        AstNode* node = trustednode(b.state, origin);
        known = node && exprpath(index, node->asExpr(), path);
    }

    if (known)
        pushpath(b, path);
    else
        lua_pushnil(L);
    return 1;
}

int binding_path(lua_State* L)
{
    const void* origin = trustedorigin(L, kClass_Binding, "Binding:path");
    if (!origin)
    {
        lua_pushnil(L);
        return 1;
    }

    Builder b(L, -1);
    PathIndex index;
    index.root = rootof(b);
    PathValue path;
    if (localpath(index, static_cast<const AstLocal*>(origin), path))
        pushpath(b, path);
    else
        lua_pushnil(L);
    return 1;
}

} // namespace AstLib
} // namespace Luau
