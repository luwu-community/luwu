// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/AstQuery.h"

#include "Luau/Frontend.h"
#include "Luau/Module.h"
#include "Luau/Scope.h"
#include "Luau/TypeInfer.h"
#include "Luau/Type.h"
#include "Luau/ToString.h"

#include "Luau/Common.h"

#include <algorithm>

LUAU_FASTFLAG(LuwuDefaultArguments)

namespace Luau
{

namespace
{

// Luwu Attributes (rfcs/attributes-for-types-variables-fields-classes.md): a function's attributes are written
// before the function, outside its own location, so a finder that only enters nodes containing the position
// has to check them separately.
AstAttr* findAttributeContaining(const AstArray<AstAttr*>& attributes, Position pos)
{
    for (AstAttr* attr : attributes)
    {
        if (attr->location.contains(pos))
            return attr;
    }

    return nullptr;
}

struct AutocompleteNodeFinder : public AstVisitor
{
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a position names code as written, not the clauses a
    // pattern makes
    bool visitsPatternClauses() const override
    {
        return false;
    }

    const Position pos;
    std::vector<AstNode*> ancestry;

    explicit AutocompleteNodeFinder(Position pos, AstNode* root)
        : pos(pos)
    {
    }

    bool visit(AstExpr* expr) override
    {
        // If the expression size is 0 (begin == end), we don't want to include it in the ancestry
        if (expr->location.begin <= pos && pos <= expr->location.end && expr->location.begin != expr->location.end)
        {
            ancestry.push_back(expr);
            return true;
        }
        return false;
    }

    // Luwu Traits (rfcs/classes/traits.md): `Self` is one name, though it holds the `class.of(self)` call it compiles to
    bool visit(AstExprSelfClass* expr) override
    {
        visit(static_cast<AstExpr*>(expr));
        return false;
    }

    bool visit(AstStat* stat) override
    {
        // Consider 'local myLocal = 4;|' and 'local myLocal = 4', where '|' is the cursor position. In both cases, the cursor position is equal
        // to `AstStatLocal.location.end`. However, in the first case (semicolon), we are starting a new statement, whilst in the second case
        // (no semicolon) we are still part of the AstStatLocal, hence the different comparison check.
        if (stat->location.begin < pos && (stat->hasSemicolon ? pos < stat->location.end : pos <= stat->location.end))
        {
            ancestry.push_back(stat);
            return true;
        }

        return false;
    }

    bool visit(AstType* type) override
    {
        if (type->location.begin < pos && pos <= type->location.end)
        {
            ancestry.push_back(type);
            return true;
        }
        return false;
    }

    bool visit(AstTypeError* type) override
    {
        // For a missing type, match the whole range including the start position
        if (type->isMissing && type->location.containsClosed(pos))
        {
            ancestry.push_back(type);
            return true;
        }
        return false;
    }

    bool visit(class AstTypePack* typePack) override
    {
        return true;
    }

    bool visit(AstStatBlock* block) override
    {
        // If ancestry is empty, we are inspecting the root of the AST.  Its extent is considered to be infinite.
        if (ancestry.empty())
        {
            ancestry.push_back(block);
            return true;
        }

        // AstExprIndexName nodes are nested outside-in, so we want the outermost node in the case of nested nodes.
        // ex foo.bar.baz is represented in the AST as IndexName{ IndexName {foo, bar}, baz}
        if (!ancestry.empty() && ancestry.back()->is<AstExprIndexName>())
            return false;

        // Type annotation error might intersect the block statement when the function header is being written,
        // annotation takes priority
        if (!ancestry.empty() && ancestry.back()->is<AstTypeError>())
            return false;

        // If the cursor is at the end of an expression or type and simultaneously at the beginning of a block,
        // the expression or type wins out.
        // The exception to this is if we are in a block under an AstExprFunction.  In this case, we consider the position to
        // be within the block.
        if (block->location.begin == pos && !ancestry.empty())
        {
            if (ancestry.back()->asExpr() && !ancestry.back()->is<AstExprFunction>())
                return false;

            if (ancestry.back()->asType())
                return false;
        }

        if (block->location.begin <= pos && pos <= block->location.end)
        {
            ancestry.push_back(block);
            return true;
        }
        return false;
    }
};

struct FindNode : public AstVisitor
{
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a position names code as written, not the clauses a
    // pattern makes
    bool visitsPatternClauses() const override
    {
        return false;
    }

    const Position pos;
    const Position documentEnd;
    AstNode* best = nullptr;

    explicit FindNode(Position pos, Position documentEnd)
        : pos(pos)
        , documentEnd(documentEnd)
    {
    }

    bool visit(AstNode* node) override
    {
        if (node->location.contains(pos))
        {
            best = node;
            return true;
        }

        // Edge case: If we ask for the node at the position that is the very end of the document
        // return the innermost AST element that ends at that position.

        if (node->location.end == documentEnd && pos >= documentEnd)
        {
            best = node;
            return true;
        }

        return false;
    }

    bool visit(AstStatFunction* node) override
    {
        visit(static_cast<AstNode*>(node));
        if (node->name->location.contains(pos))
            node->name->visit(this);
        else if (node->func->location.contains(pos) || findAttributeContaining(node->func->attributes, pos))
            node->func->visit(this);
        return false;
    }

    // Luwu Traits (rfcs/classes/traits.md): `Self` is one name, though it holds the `class.of(self)` call it compiles to
    bool visit(AstExprSelfClass* node) override
    {
        visit(static_cast<AstNode*>(node));
        return false;
    }

    bool visit(AstAttr* attr) override
    {
        return visit(static_cast<AstNode*>(attr));
    }

    bool visit(AstExprFunction* node) override
    {
        if (AstAttr* attr = findAttributeContaining(node->attributes, pos))
        {
            attr->visit(this);
            return false;
        }

        return visit(static_cast<AstNode*>(node));
    }

    bool visit(AstStatBlock* block) override
    {
        visit(static_cast<AstNode*>(block));

        for (AstStat* stat : block->body)
        {
            if (stat->location.end < pos)
                continue;
            if (stat->location.begin > pos)
                break;

            stat->visit(this);
        }

        return false;
    }
};

} // namespace

FindFullAncestry::FindFullAncestry(Position pos, Position documentEnd, bool includeTypes)
    : pos(pos)
    , documentEnd(documentEnd)
    , includeTypes(includeTypes)
{
}

bool FindFullAncestry::visit(AstType* type)
{
    if (includeTypes)
        return visit(static_cast<AstNode*>(type));
    else
        return false;
}

bool FindFullAncestry::visit(AstStatFunction* node)
{
    visit(static_cast<AstNode*>(node));
    if (node->name->location.contains(pos))
        node->name->visit(this);
    else if (node->func->location.contains(pos) || findAttributeContaining(node->func->attributes, pos))
        node->func->visit(this);
    return false;
}

bool FindFullAncestry::visit(AstAttr* attr)
{
    return visit(static_cast<AstNode*>(attr));
}

bool FindFullAncestry::visit(AstExprFunction* node)
{
    // The function itself stays in the ancestry, so a caller can tell what the attribute is on.
    if (AstAttr* attr = findAttributeContaining(node->attributes, pos))
    {
        nodes.push_back(node);
        attr->visit(this);
        return false;
    }

    return visit(static_cast<AstNode*>(node));
}

bool FindFullAncestry::visit(AstExprSelfClass* node)
{
    visit(static_cast<AstNode*>(node));
    return false;
}

bool FindFullAncestry::visit(AstNode* node)
{
    if (node->location.contains(pos))
    {
        nodes.push_back(node);
        return true;
    }

    // Edge case: If we ask for the node at the position that is the very end of the document
    // return the innermost AST element that ends at that position.

    if (node->location.end == documentEnd && pos >= documentEnd)
    {
        nodes.push_back(node);
        return true;
    }

    return false;
}

std::vector<AstNode*> findAncestryAtPositionForAutocomplete(const SourceModule& source, Position pos)
{
    return findAncestryAtPositionForAutocomplete(source.root, pos);
}

std::vector<AstNode*> findAncestryAtPositionForAutocomplete(AstStatBlock* root, Position pos)
{
    AutocompleteNodeFinder finder{pos, root};
    root->visit(&finder);
    return finder.ancestry;
}

std::vector<AstNode*> findAstAncestryOfPosition(const SourceModule& source, Position pos, bool includeTypes)
{
    return findAstAncestryOfPosition(source.root, pos, includeTypes);
}

std::vector<AstNode*> findAstAncestryOfPosition(AstStatBlock* root, Position pos, bool includeTypes)
{
    const Position end = root->location.end;
    if (pos > end)
        pos = end;

    FindFullAncestry finder(pos, end, includeTypes);
    root->visit(&finder);
    return finder.nodes;
}

AstNode* findNodeAtPosition(const SourceModule& source, Position pos)
{
    return findNodeAtPosition(source.root, pos);
}

AstNode* findNodeAtPosition(AstStatBlock* root, Position pos)
{
    const Position end = root->location.end;
    if (pos < root->location.begin)
        return root;

    if (pos > end)
        pos = end;

    FindNode findNode{pos, end};
    findNode.visit(root);
    return findNode.best;
}

AstExpr* findExprAtPosition(const SourceModule& source, Position pos)
{
    AstNode* node = findNodeAtPosition(source, pos);
    if (node)
        return node->asExpr();
    else
        return nullptr;
}

ScopePtr findScopeAtPosition(const Module& module, Position pos)
{
    if (module.scopes.empty())
        return nullptr;

    Location scopeLocation = module.scopes.front().first;
    ScopePtr scope = module.scopes.front().second;
    for (const auto& s : module.scopes)
    {
        if (s.first.contains(pos))
        {
            if (!scope || scopeLocation.encloses(s.first))
            {
                scopeLocation = s.first;
                scope = s.second;
            }
        }
    }
    return scope;
}

std::optional<TypeId> findTypeAtPosition(const Module& module, const SourceModule& sourceModule, Position pos)
{
    if (auto expr = findExprAtPosition(sourceModule, pos))
    {
        if (auto it = module.astTypes.find(expr))
            return *it;
    }

    return std::nullopt;
}

std::optional<TypeId> findExpectedTypeAtPosition(const Module& module, const SourceModule& sourceModule, Position pos)
{
    if (auto expr = findExprAtPosition(sourceModule, pos))
    {
        if (auto it = module.astExpectedTypes.find(expr))
            return *it;
    }

    return std::nullopt;
}

static std::optional<AstStatLocal*> findBindingLocalStatement(const SourceModule& source, const Binding& binding)
{
    // Bindings coming from global sources (e.g., definition files) have a zero position.
    // They cannot be defined from a local statement
    if (binding.location == Location{{0, 0}, {0, 0}})
        return std::nullopt;

    std::vector<AstNode*> nodes = findAstAncestryOfPosition(source, binding.location.begin);
    auto iter = std::find_if(
        nodes.rbegin(),
        nodes.rend(),
        [](AstNode* node)
        {
            return node->is<AstStatLocal>();
        }
    );
    return iter != nodes.rend() ? std::make_optional((*iter)->as<AstStatLocal>()) : std::nullopt;
}

std::optional<Binding> findBindingAtPosition(const Module& module, const SourceModule& source, Position pos)
{
    ExprOrLocal exprOrLocal = findExprOrLocalAtPosition(source, pos);

    Symbol name;
    if (auto expr = exprOrLocal.getExpr())
    {
        if (auto g = expr->as<AstExprGlobal>())
            name = g->name;
        else if (auto l = expr->as<AstExprLocal>())
            name = l->local;
        else
            return std::nullopt;
    }
    else if (auto local = exprOrLocal.getLocal())
        name = local;
    else
        return std::nullopt;

    ScopePtr currentScope = findScopeAtPosition(module, pos);

    while (currentScope)
    {
        auto iter = currentScope->bindings.find(name);
        if (iter != currentScope->bindings.end() && iter->second.location.begin <= pos)
        {
            // Ignore this binding if we're inside its definition. e.g. local abc = abc -- Will take the definition of abc from outer scope
            std::optional<AstStatLocal*> bindingStatement = findBindingLocalStatement(source, iter->second);
            if (!bindingStatement || !(*bindingStatement)->location.contains(pos))
                return iter->second;
        }
        currentScope = currentScope->parent;
    }

    return std::nullopt;
}

namespace
{
struct FindExprOrLocal : public AstVisitor
{
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a position names code as written, not the clauses a
    // pattern makes
    bool visitsPatternClauses() const override
    {
        return false;
    }

    const Position pos;
    ExprOrLocal result;

    explicit FindExprOrLocal(Position pos)
        : pos(pos)
    {
    }

    // We want to find the result with the smallest location range.
    bool isCloserMatch(Location newLocation)
    {
        auto current = result.getLocation();
        return newLocation.contains(pos) && (!current || current->encloses(newLocation));
    }

    bool visit(AstStatBlock* block) override
    {
        for (AstStat* stat : block->body)
        {
            if (stat->location.end <= pos)
                continue;
            if (stat->location.begin > pos)
                break;

            stat->visit(this);
        }

        return false;
    }

    bool visit(AstExpr* expr) override
    {
        // Luwu Destructuring (rfcs/destructuring.md): a pattern's hidden local is never written in the source. Its reads
        // sit at the location of the key they read, where the key or its binding is what's pointed at.
        AstExprLocal* local = expr->as<AstExprLocal>();
        if (local && local->local->name == kDestructuredLocalName)
            return false;

        if (isCloserMatch(expr->location))
        {
            result.setExpr(expr);
            return true;
        }
        return false;
    }

    // Luwu Traits (rfcs/classes/traits.md): `Self` is one name, though it holds the `class.of(self)` call it compiles to
    bool visit(AstExprSelfClass* expr) override
    {
        visit(static_cast<AstExpr*>(expr));
        return false;
    }

    bool visitLocal(AstLocal* local)
    {
        // Luwu Destructuring (rfcs/destructuring.md): a pattern's hidden local spans the pattern, so a cursor at the end of a
        // binding in it (`.{name|}`) would find the whole value
        if (local->name == kDestructuredLocalName)
            return false;

        if (isCloserMatch(local->location))
        {
            result.setLocal(local);
            return true;
        }
        return false;
    }

    bool visit(AstStatLocalFunction* function) override
    {
        visitLocal(function->name);
        return true;
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a `case name` arm declares its name where it's
    // written. The clause that binds it is one a pattern made, which this visitor skips.
    void visitArmBindings(const AstArray<AstMatchArm>& arms)
    {
        for (const AstMatchArm& arm : arms)
        {
            if (arm.binding)
                visitLocal(arm.binding);
        }
    }

    bool visit(AstStatMatch* match) override
    {
        visitArmBindings(match->arms);
        return true;
    }

    bool visit(AstExprMatch* match) override
    {
        visit(static_cast<AstExpr*>(match));
        visitArmBindings(match->arms);
        return true;
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the names a pattern binds are declared where they're
    // written in it
    bool visit(AstExprMatchPattern* pattern) override
    {
        visit(static_cast<AstExpr*>(pattern));
        for (const AstPatternAlternative& alternative : pattern->alternatives)
        {
            if (alternative.fields)
                visitPatternLocals(*alternative.fields);
            if (alternative.rest)
                visitLocal(alternative.rest);
        }
        return true;
    }

    void visitPatternLocals(const AstDestructurePattern& pattern)
    {
        for (const AstDestructureField& field : pattern.fields)
        {
            visitLocal(field.target.local);
            visitPatternLocals(field.target);
        }
    }

    bool visit(AstStatLocal* al) override
    {
        bool matchedVar = false;
        for (size_t i = 0; i < al->vars.size; ++i)
        {
            matchedVar |= visitLocal(al->vars.data[i]);
        }

        // Luwu Destructuring (rfcs/destructuring.md): a binding of a pattern is declared by a statement whose value reads
        // its key, at the same location as a shorthand binding (`.{name}`). The binding is what's pointed at there.
        bool declaresBinding = al->isDesugaredField() || al->destructure;
        if (declaresBinding && matchedVar)
            return false;

        return true;
    }

    bool visit(AstExprFunction* fn) override
    {
        for (size_t i = 0; i < fn->args.size; ++i)
        {
            visitLocal(fn->args.data[i]);
        }
        if (FFlag::LuwuDefaultArguments)
        {
            for (auto arg : fn->argsDefaults)
            {
                if (arg)
                    visit(arg);
            }
        }
        return visit((class AstExpr*)fn);
    }

    bool visit(AstStatFor* forStat) override
    {
        visitLocal(forStat->var);
        return true;
    }

    bool visit(AstStatForIn* forIn) override
    {
        for (AstLocal* var : forIn->vars)
        {
            visitLocal(var);
        }
        return true;
    }
};
}; // namespace

ExprOrLocal findExprOrLocalAtPosition(const SourceModule& source, Position pos)
{
    FindExprOrLocal findVisitor{pos};
    findVisitor.visit(source.root);
    return findVisitor.result;
}

static std::optional<DocumentationSymbol> checkOverloadedDocumentationSymbol(
    const Module& module,
    const TypeId ty,
    const AstExpr* parentExpr,
    std::optional<DocumentationSymbol> documentationSymbol
)
{
    if (!documentationSymbol)
        return std::nullopt;

    // This might be an overloaded function.
    if (get<IntersectionType>(follow(ty)))
    {
        TypeId matchingOverload = nullptr;
        if (parentExpr && parentExpr->is<AstExprCall>())
        {
            if (auto it = module.astOverloadResolvedTypes.find(parentExpr))
            {
                matchingOverload = *it;
            }
        }

        if (matchingOverload)
        {
            std::string overloadSymbol = *documentationSymbol + "/overload/";
            // Default toString options are fine for this purpose.
            overloadSymbol += toString(matchingOverload);
            return overloadSymbol;
        }
    }

    return documentationSymbol;
}

static std::optional<DocumentationSymbol> getMetatableDocumentation(
    const Module& module,
    AstExpr* parentExpr,
    const TableType* mtable,
    const AstName& index
)
{
    auto indexIt = mtable->props.find("__index");
    if (indexIt == mtable->props.end())
        return std::nullopt;

    TypeId followed;
    if (indexIt->second.readTy)
        followed = follow(*indexIt->second.readTy);
    else if (indexIt->second.writeTy)
        followed = follow(*indexIt->second.writeTy);
    else
        return std::nullopt;

    const TableType* ttv = get<TableType>(followed);
    if (!ttv)
        return std::nullopt;

    auto propIt = ttv->props.find(index.value);
    if (propIt == ttv->props.end())
        return std::nullopt;

    if (auto ty = propIt->second.readTy)
        return checkOverloadedDocumentationSymbol(module, *ty, parentExpr, propIt->second.documentationSymbol);

    return std::nullopt;
}

std::optional<DocumentationSymbol> getDocumentationSymbolAtPosition(const SourceModule& source, const Module& module, Position position)
{
    std::vector<AstNode*> ancestry = findAstAncestryOfPosition(source, position);

    AstExpr* targetExpr = ancestry.size() >= 1 ? ancestry[ancestry.size() - 1]->asExpr() : nullptr;
    AstExpr* parentExpr = ancestry.size() >= 2 ? ancestry[ancestry.size() - 2]->asExpr() : nullptr;

    if (targetExpr)
    {
        if (AstExprIndexName* indexName = targetExpr->as<AstExprIndexName>())
        {
            if (auto it = module.astTypes.find(indexName->expr))
            {
                TypeId parentTy = follow(*it);
                if (const TableType* ttv = get<TableType>(parentTy))
                {
                    if (auto propIt = ttv->props.find(indexName->index.value); propIt != ttv->props.end())
                    {
                        if (auto ty = propIt->second.readTy)
                            return checkOverloadedDocumentationSymbol(module, *ty, parentExpr, propIt->second.documentationSymbol);
                    }
                }
                else if (const ExternType* etv = get<ExternType>(parentTy))
                {
                    while (etv)
                    {
                        if (auto propIt = etv->props().find(indexName->index.value); propIt != etv->props().end())
                        {

                            if (auto ty = propIt->second.readTy)
                                return checkOverloadedDocumentationSymbol(module, *ty, parentExpr, propIt->second.documentationSymbol);
                        }
                        etv = etv->parent ? Luau::get<Luau::ExternType>(*etv->parent) : nullptr;
                    }
                }
                else if (const PrimitiveType* ptv = get<PrimitiveType>(parentTy); ptv && ptv->metatable)
                {
                    if (auto mtable = get<TableType>(*ptv->metatable))
                    {
                        if (std::optional<std::string> docSymbol = getMetatableDocumentation(module, parentExpr, mtable, indexName->index))
                            return docSymbol;
                    }
                }
            }
        }
        else if (AstExprFunction* fn = targetExpr->as<AstExprFunction>())
        {
            // Handle event connection-like structures where we have
            // something:Connect(function(a, b, c) end)
            // In this case, we want to ascribe a documentation symbol to 'a'
            // based on the documentation symbol of Connect.
            if (parentExpr && parentExpr->is<AstExprCall>())
            {
                AstExprCall* call = parentExpr->as<AstExprCall>();
                if (std::optional<DocumentationSymbol> parentSymbol = getDocumentationSymbolAtPosition(source, module, call->func->location.begin))
                {
                    for (size_t i = 0; i < call->args.size; ++i)
                    {
                        AstExpr* callArg = call->args.data[i];
                        if (callArg == targetExpr)
                        {
                            std::string fnSymbol = *parentSymbol + "/param/" + std::to_string(i);
                            for (size_t j = 0; j < fn->args.size; ++j)
                            {
                                AstLocal* fnArg = fn->args.data[j];

                                if (fnArg->location.contains(position))
                                {
                                    return fnSymbol + "/param/" + std::to_string(j);
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    if (std::optional<Binding> binding = findBindingAtPosition(module, source, position))
        return checkOverloadedDocumentationSymbol(module, binding->typeId, parentExpr, binding->documentationSymbol);

    if (std::optional<TypeId> ty = findTypeAtPosition(module, source, position))
    {
        if ((*ty)->documentationSymbol)
        {
            return (*ty)->documentationSymbol;
        }
    }

    return std::nullopt;
}

bool isErrorCall(const AstExprCall* call)
{
    const AstExprGlobal* callee = call->func->as<AstExprGlobal>();
    return callee && callee->name == "error";
}

// Whether `Error.<name>` is a variant whose errors start out as failures (kErrorVariants in lresultlib.cpp)
static bool isFailureVariant(const AstName& name)
{
    static const char* const kFailures[] = {
        "Overflow",
        "Underflow",
        "CannotBeParsed",
        "Unsupported",
        "NotFound",
        "AlreadyExists",
        "PermissionDenied",
        "TimedOut",
        "Disconnected",
        "Full",
        "Empty",
        "Unavailable",
    };
    for (const char* failure : kFailures)
    {
        if (name == failure)
            return true;
    }
    return false;
}

bool raisesFailure(const AstExprCall* call)
{
    const AstExprCall* raised = call->args.size > 0 ? call->args.data[0]->as<AstExprCall>() : nullptr;
    while (raised)
    {
        const AstExprIndexName* callee = raised->func->as<AstExprIndexName>();
        if (!callee)
            return true;

        if (!raised->self)
        {
            const AstExprGlobal* library = callee->expr->as<AstExprGlobal>();
            return !library || library->name != "Error" || isFailureVariant(callee->index);
        }

        if (callee->index == "failure")
            return true;
        if (callee->index == "misuse" || callee->index == "defect" || callee->index == "interrupt")
            return false;

        // `:message(...)` returns the same error
        raised = callee->index == "message" ? callee->expr->as<AstExprCall>() : nullptr;
    }
    return true;
}

} // namespace Luau
