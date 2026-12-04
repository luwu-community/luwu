// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "AstShapes.h"

#include "AstNodes.gen.h"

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

static void pushtvalue(lua_State* L, const TValue* value)
{
    luaD_checkstack(L, 1);
    setobj2s(L, L->top, value);
    incr_top(L);
}

// The C++ node `self`, a node of class or trait `id`, was built from and its Document, which this pushes, or NULL for a
// node Luwu code made, which pushes nothing
static const void* selforigin(lua_State* L, ClassId id, const char* method)
{
    LuauObject* self = checknodeself(L, id, method);
    const TValue* origin = &luaR_members(self)[kOriginSlot];
    const TValue* document = &luaR_members(self)[kDocumentSlot];
    if (!ttislightuserdata(origin) || !ttisobject(document))
        return nullptr;

    pushtvalue(L, document);
    return pvalue(origin);
}

// The AstLocal of a Binding object, from its origin, or NULL for a Binding Luwu code made
static const AstLocal* bindinglocal(const TValue* binding)
{
    if (!ttisobject(binding))
        return nullptr;

    const TValue* origin = &luaR_members(objectvalue(binding))[kOriginSlot];
    return ttislightuserdata(origin) ? static_cast<const AstLocal*>(pvalue(origin)) : nullptr;
}

// Whether `self` is an Identifier. A helper builds some Identifiers (`module` in `module.Type`) with no C++ expression
// of their own, so Identifier methods read its fields, never its origin.
static bool isidentifier(Builder& b, LuauObject* self)
{
    return self->lclass == b.classof(kClass_Identifier);
}

// The root of the parse a Builder reads
static AstStatBlock* rootof(Builder& b)
{
    return b.state->result.root;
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

// Finds the statement declaring a local, and the index of the local in it
struct DeclarationFinder : AstVisitor
{
    const AstLocal* local;
    AstStat* found = nullptr;
    size_t index = 0;

    bool visit(AstStatLocal* node) override
    {
        for (size_t i = 0; i < node->vars.size && !found; ++i)
        {
            if (node->vars.data[i] != local)
                continue;
            found = node;
            index = i;
        }
        return !found;
    }

    bool visit(AstStatLocalFunction* node) override
    {
        if (node->name == local)
            found = node;
        return !found;
    }
};

// The expression a local was declared with, or NULL when there's none, it comes from a call or `...` that gives
// several values, or a destructuring pattern declared it
static AstExpr* initializerof(AstStatBlock* root, const AstLocal* local)
{
    if (!root || !local)
        return nullptr;

    DeclarationFinder finder;
    finder.local = local;
    root->visit(&finder);
    if (!finder.found)
        return nullptr;

    if (AstStatLocalFunction* function = finder.found->as<AstStatLocalFunction>())
        return function->func;

    AstStatLocal* declaration = finder.found->as<AstStatLocal>();
    if (declaration->destructure || declaration->destructuredFrom || finder.index >= declaration->values.size)
        return nullptr;

    AstExpr* value = declaration->values.data[finder.index];
    bool last = finder.index == declaration->values.size - 1;
    bool multiple = last && declaration->vars.size > declaration->values.size && (value->is<AstExprCall>() || value->is<AstExprVarargs>());
    return multiple ? nullptr : value;
}

// Collects the reads of a local, or of the global `name` when `local` is NULL: expressions, and the `module` of
// `module.Type` in type annotations
struct UseFinder : AstVisitor
{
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
    const AstLocal* local;
    const char* name;
    std::vector<AstExpr*> targets;

    void check(AstExpr* target)
    {
        if (names(target, local, name))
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
    const void* origin = selforigin(L, kClass_Binding, "Binding:initializer");
    if (!origin)
    {
        lua_pushnil(L);
        return 1;
    }

    Builder b(L, -1);
    pushValue(b, static_cast<AstNode*>(initializerof(rootof(b), static_cast<const AstLocal*>(origin))));
    return 1;
}

int binding_uses(lua_State* L)
{
    const void* origin = selforigin(L, kClass_Binding, "Binding:uses");
    if (!origin)
    {
        lua_newtable(L);
        return 1;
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
    return 1;
}

// `Binding:assignments()` and `Identifier:assignments()`: a Binding's origin is its AstLocal, an Identifier's the
// local or global it reads
int node_assignments(lua_State* L)
{
    const void* origin = selforigin(L, kTrait_Node, "assignments");
    if (!origin)
    {
        lua_newtable(L);
        return 1;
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
        local = bindinglocal(&luaR_members(self)[kSlot_Identifier_binding]);
        const TValue* written = &luaR_members(self)[kSlot_Identifier_name];
        name = !local && ttisstring(written) ? svalue(written) : nullptr;
    }
    pushnodes(b, assignmentsof(rootof(b), local, name));
    return 1;
}

/*
** Tables and constants
*/

// Whether `key` is a string constant equal to `name`
static bool iskey(const AstExpr* key, const char* name)
{
    const AstExprConstantString* text = key ? key->as<AstExprConstantString>() : nullptr;
    return text && text->value.size == strlen(name) && memcmp(text->value.data, name, text->value.size) == 0;
}

int table_field(lua_State* L)
{
    const char* name = luaL_checkstring(L, 2);
    const void* origin = selforigin(L, kClass_Table, "Table:field");
    if (!origin)
    {
        lua_pushnil(L);
        return 1;
    }

    Builder b(L, -1);
    const AstExprTable* table = static_cast<const AstExprTable*>(origin);
    for (const AstExprTable::Item& item : table->items)
    {
        if (item.kind == AstExprTable::Item::Kind::List || !iskey(item.key, name))
            continue;

        pushValue(b, static_cast<AstNode*>(item.value));
        return 1;
    }
    lua_pushnil(L);
    return 1;
}

// Pushes the value `expr` gives when it's known without running anything, and returns whether it's known
static bool pushconstant(lua_State* L, AstStatBlock* root, const AstExpr* expr, int depth)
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
        return pushconstant(L, root, group->expr, depth + 1);

    const AstExprUnary* negation = expr->as<AstExprUnary>();
    if (negation && negation->op == AstExprUnary::Op::Minus && pushconstant(L, root, negation->expr, depth + 1))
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
        return pushconstant(L, root, initializerof(root, read->local), depth + 1);
    return false;
}

int expr_constant(lua_State* L)
{
    const void* origin = selforigin(L, kTrait_Expr, "Expr:constant");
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
        const AstLocal* local = bindinglocal(&luaR_members(self)[kSlot_Identifier_binding]);
        known = local && local->isConst && pushconstant(L, rootof(b), initializerof(rootof(b), local), 1);
    }
    else
    {
        known = pushconstant(L, rootof(b), static_cast<const AstExpr*>(origin), 0);
    }
    if (!known)
        lua_pushnil(L);
    return 1;
}

// The path of the `require` `local` was declared with, following `const` locals, or NULL
static const AstExprConstantString* modulepath(AstStatBlock* root, const AstLocal* local, int depth)
{
    if (!local || depth > kConstantDepth)
        return nullptr;

    const AstExpr* initializer = initializerof(root, local);
    const AstExprCall* call = initializer ? initializer->as<AstExprCall>() : nullptr;
    const AstExprGlobal* callee = call && !call->self ? call->func->as<AstExprGlobal>() : nullptr;
    bool isrequire = callee && callee->name.value && strcmp(callee->name.value, "require") == 0 && call->args.size == 1;
    if (isrequire)
        return call->args.data[0]->as<AstExprConstantString>();

    const AstExprLocal* alias = initializer ? initializer->as<AstExprLocal>() : nullptr;
    return alias && alias->local->isConst ? modulepath(root, alias->local, depth + 1) : nullptr;
}

int expr_module(lua_State* L)
{
    const void* origin = selforigin(L, kTrait_Expr, "Expr:module");
    if (!origin)
    {
        lua_pushnil(L);
        return 1;
    }

    Builder b(L, -1);
    LuauObject* self = objectvalue(L->base);
    const AstExprConstantString* path = nullptr;
    if (isidentifier(b, self))
        path = modulepath(rootof(b), bindinglocal(&luaR_members(self)[kSlot_Identifier_binding]), 0);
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

        bool hastest = arm.kind == AstMatchArm::Case && arm.pattern();
        const AstExprMatchPattern* test = hastest ? arm.pattern()->as<AstExprMatchPattern>() : nullptr;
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
        return claim(node, node->name == local);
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
    const void* origin = selforigin(L, kClass_Binding, "Binding:declaration");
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
    pushValue(b, finder.found);

    AstNode* found = finder.found;
    bool inpattern = found && (found->is<AstExprMatch>() || found->is<AstStatMatch>() || found->is<AstExprMatchPattern>());
    if (inpattern)
        findbindingpattern(b);
    return 1;
}

/*
** Requires
*/

// Whether `expr` is `require(path)` with `require` the builtin global
static bool isrequireof(const AstExpr* expr, const char* path)
{
    const AstExprCall* call = expr ? expr->as<AstExprCall>() : nullptr;
    if (!call || call->self || call->args.size != 1)
        return false;

    const AstExprGlobal* callee = call->func->as<AstExprGlobal>();
    bool isrequire = callee && callee->name.value && strcmp(callee->name.value, "require") == 0;
    return isrequire && iskey(call->args.data[0], path);
}

// Collects the locals declared as `require(path)`
struct RequireFinder : AstVisitor
{
    const char* path;
    std::vector<AstLocal*> locals;

    bool visit(AstStatLocal* node) override
    {
        for (size_t i = 0; i < node->vars.size && i < node->values.size; ++i)
        {
            if (isrequireof(node->values.data[i], path))
                locals.push_back(node->vars.data[i]);
        }
        return true;
    }
};

void pushrequires(Builder& b, const char* path)
{
    RequireFinder finder;
    finder.path = path;
    AstStatBlock* root = rootof(b);
    if (root)
        root->visit(&finder);

    lua_newtable(b.L);
    int count = 0;
    for (AstLocal* local : finder.locals)
    {
        if (!assignmentsof(root, local, nullptr).empty())
            continue;

        pushValue(b, static_cast<const AstLocal*>(local));
        lua_rawseti(b.L, -2, ++count);
    }
}

} // namespace AstLib
} // namespace Luau
