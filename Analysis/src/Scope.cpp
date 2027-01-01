// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details

#include "Luau/Scope.h"

#include "Luau/BuiltinDefinitions.h"

LUAU_FASTFLAG(LuauSolverV2);

namespace Luau
{

Scope::Scope(TypePackId returnType)
    : parent(nullptr)
    , returnType(returnType)
    , level(TypeLevel())
{
}

Scope::Scope(const ScopePtr& parent, int subLevel)
    : parent(parent)
    , returnType(parent->returnType)
    , level(parent->level.incr())
{
    level = level.incr();
    level.subLevel = subLevel;
}

// Luwu: frees the chain of parents in a loop. Upstream's implicit destructor recurses once per scope. A `match` nests a
// scope per arm, more scopes than the stack has room to recurse through.
Scope::~Scope()
{
    ScopePtr next = std::move(parent);

    // A scope that something else still holds stays alive along with the rest of its chain
    while (next && next.use_count() == 1)
    {
        ScopePtr above = std::move(next->parent);
        next = std::move(above);
    }
}

void Scope::addBuiltinTypeBinding(const Name& name, const TypeFun& tyFun)
{
    exportedTypeBindings[name] = tyFun;
    builtinTypeNames.insert(name);
}

std::optional<TypeId> Scope::lookup(Symbol sym) const
{
    auto r = const_cast<Scope*>(this)->lookupEx(sym);
    if (r)
        return r->first->typeId;
    else
        return std::nullopt;
}

std::optional<std::pair<TypeId, Scope*>> Scope::lookupEx(DefId def)
{
    Scope* s = this;

    while (true)
    {
        if (TypeId* it = s->lvalueTypes.find(def))
            return std::pair{*it, s};
        else if (TypeId* it = s->rvalueRefinements.find(def))
            return std::pair{*it, s};

        if (s->parent)
            s = s->parent.get();
        else
            return std::nullopt;
    }
}

std::optional<std::pair<Binding*, Scope*>> Scope::lookupEx(Symbol sym)
{
    Scope* s = this;

    while (true)
    {
        auto it = s->bindings.find(sym);
        if (it != s->bindings.end())
            return std::pair{&it->second, s};

        if (s->parent)
            s = s->parent.get();
        else
            return std::nullopt;
    }
}

std::optional<TypeId> Scope::lookupUnrefinedType(DefId def) const
{
    for (const Scope* current = this; current; current = current->parent.get())
    {
        if (auto ty = current->lvalueTypes.find(def))
            return *ty;
    }

    return std::nullopt;
}

std::optional<TypeId> Scope::lookupRValueRefinementType(DefId def) const
{
    for (const Scope* current = this; current; current = current->parent.get())
    {
        if (auto ty = current->rvalueRefinements.find(def))
            return *ty;
    }

    return std::nullopt;
}

std::shared_ptr<const Scope::PropertyTest> Scope::lookupPropertyTest(DefId def, const std::string& path) const
{
    for (const Scope* current = this; current; current = current->parent.get())
    {
        const PropertyTests* tests = current->propertyTests.find(def);
        if (!tests)
            continue;

        if (auto test = tests->find(path); test != tests->end())
            return test->second;
    }
    return nullptr;
}

std::optional<TypeId> Scope::lookupPropertyRefinementBase(DefId def) const
{
    for (const Scope* current = this; current; current = current->parent.get())
    {
        if (const TypeId* base = current->propertyRefinementBases.find(def))
            return *base;
    }
    return std::nullopt;
}

std::optional<TypeId> Scope::lookup(DefId def) const
{
    for (const Scope* current = this; current; current = current->parent.get())
    {
        if (auto ty = current->rvalueRefinements.find(def))
            return *ty;
        if (auto ty = current->lvalueTypes.find(def))
            return *ty;
    }

    return std::nullopt;
}

std::optional<TypeFun> Scope::lookupType(const Name& name) const
{
    const Scope* scope = this;
    while (true)
    {
        auto it = scope->exportedTypeBindings.find(name);
        if (it != scope->exportedTypeBindings.end())
            return it->second;

        it = scope->privateTypeBindings.find(name);
        if (it != scope->privateTypeBindings.end())
            return it->second;

        if (const NestedDeclaration* nested = scope->lookupNested(name))
            return nested->type;

        if (scope->parent)
            scope = scope->parent.get();
        else
            return std::nullopt;
    }
}

const Scope::NestedDeclaration* Scope::lookupNested(const Name& name) const
{
    for (const Scope* body = this; body; body = body->enclosingBody)
    {
        auto it = body->nestedDeclarations.find(name);
        if (it != body->nestedDeclarations.end())
            return &it->second;
    }

    return nullptr;
}

AstExpr* pathRoot(AstExpr* path)
{
    while (AstExprIndexName* index = path->as<AstExprIndexName>())
        path = index->expr;
    return path;
}

// The type of the field `path` reads, through the table types under `root`, the type of the path's first name
static std::optional<TypeId> fieldThroughTables(TypeId root, AstExpr* path)
{
    AstExprIndexName* index = path->as<AstExprIndexName>();
    if (!index)
        return root;

    std::optional<TypeId> container = fieldThroughTables(root, index->expr);
    const TableType* table = container ? get<TableType>(follow(*container)) : nullptr;
    if (!table)
        return std::nullopt;

    auto prop = table->props.find(index->index.value);
    if (prop == table->props.end())
        return std::nullopt;

    return prop->second.readTy;
}

std::optional<TypeFun> objectsThroughTables(TypeId root, AstExprIndexName* path)
{
    std::optional<TypeId> value = fieldThroughTables(root, path);
    const ExternType* valueType = value ? get<ExternType>(follow(*value)) : nullptr;
    const Obj* objects = valueType && valueType->relation ? get_if<Obj>(&*valueType->relation) : nullptr;
    if (!objects)
        return std::nullopt;

    return TypeFun{objects->ty};
}

std::optional<TypeFun> Scope::lookupTraitRef(const AstClassTraitRef& ref) const
{
    if (AstExprGlobal* global = ref.trait->as<AstExprGlobal>())
        return lookupType(global->name.value);

    // Luwu Declare Statements (rfcs/declare-statements.md): a declared trait has no value, so a class implementing one names
    // a local holding it, `local Greeter = ... :: trait<Greeter>` or `const G: trait<Greeter> = ...`. The annotation says
    // which trait; without one, the local is taken to be named after it, as a global is.
    if (AstExprLocal* local = ref.trait->as<AstExprLocal>())
    {
        AstTypeReference* traitValue = local->local->annotation ? local->local->annotation->as<AstTypeReference>() : nullptr;
        bool annotated = traitValue && !traitValue->prefix && traitValue->name == "trait" && traitValue->parameters.size == 1;
        AstType* argument = annotated ? traitValue->parameters.data[0].type : nullptr;
        AstTypeReference* named = argument ? argument->as<AstTypeReference>() : nullptr;
        if (!named)
            return lookupType(local->local->name.value);

        if (named->prefix)
            return lookupImportedType(named->prefix->value, named->name.value);

        return lookupType(named->name.value);
    }

    AstExprIndexName* index = ref.trait->as<AstExprIndexName>();
    if (!index)
        return std::nullopt;

    std::optional<std::string> prefix = traitRefPrefix(ref);
    if (std::optional<TypeFun> imported = prefix ? lookupImportedType(*prefix, index->index.value) : std::nullopt)
        return imported;

    AstExpr* root = pathRoot(index);
    std::optional<TypeId> rootValue;
    if (AstExprLocal* local = root->as<AstExprLocal>())
        rootValue = lookup(local->local);
    else if (AstExprGlobal* global = root->as<AstExprGlobal>())
        rootValue = lookup(global->name);

    return rootValue ? objectsThroughTables(*rootValue, index) : std::nullopt;
}

TypeId Scope::lookupTrait(const AstClassTraitRef& ref) const
{
    return traitObjectType(lookupTraitRef(ref));
}

TypeId traitObjectType(const std::optional<TypeFun>& found)
{
    TypeId ty = found ? follow(found->type) : nullptr;
    const ExternType* etv = ty ? get<ExternType>(ty) : nullptr;
    return etv && etv->traitInfo ? ty : nullptr;
}

std::optional<AstName> traitRefName(const AstClassTraitRef& ref)
{
    if (AstExprGlobal* global = ref.trait->as<AstExprGlobal>())
        return global->name;
    if (AstExprIndexName* index = ref.trait->as<AstExprIndexName>())
        return index->index;
    return std::nullopt;
}

std::optional<std::string> traitRefPrefix(const AstClassTraitRef& ref)
{
    AstExprIndexName* index = ref.trait->as<AstExprIndexName>();
    if (!index)
        return std::nullopt;

    std::string fields;
    AstExpr* prefix = index->expr;
    while (AstExprIndexName* path = prefix->as<AstExprIndexName>())
    {
        fields = std::string(".") + path->index.value + fields;
        prefix = path->expr;
    }

    if (AstExprLocal* local = prefix->as<AstExprLocal>())
        return local->local->name.value + fields;
    if (AstExprGlobal* global = prefix->as<AstExprGlobal>())
        return global->name.value + fields;
    return std::nullopt;
}

std::vector<std::optional<TypeId>> traitArgumentTypes(
    NotNull<BuiltinTypes> builtinTypes,
    TypeArena& arena,
    const TypeFun& traitFun,
    const AstClassTraitRef& ref
)
{
    std::vector<std::optional<TypeId>> types(ref.args.size);

    const ExternType* traitType = get<ExternType>(follow(traitFun.type));
    bool isGeneric = !traitFun.typeParams.empty() || !traitFun.typePackParams.empty();
    if (!traitType || !traitType->traitInfo || isGeneric)
        return types;

    const std::vector<ExternType::TraitInfo::Parameter>& params = traitType->traitInfo->parameters;
    for (size_t i = 0; i < ref.args.size && i < params.size(); ++i)
    {
        auto field = traitType->props().find(params[i].name);
        if (field == traitType->props().end())
            continue;

        types[i] = field->second.readTy;
        if (types[i] && params[i].hasDefault)
            types[i] = makeOption(builtinTypes, arena, *types[i]);
    }

    return types;
}

std::vector<const ExternType::TraitInfo::Parameter*> traitParametersGiven(
    const TypeFun& traitFun,
    const AstClassTraitRef& ref,
    const AstLocal* param
)
{
    std::vector<const ExternType::TraitInfo::Parameter*> given;

    const ExternType* traitType = get<ExternType>(follow(traitFun.type));
    if (!traitType || !traitType->traitInfo)
        return given;

    const std::vector<ExternType::TraitInfo::Parameter>& params = traitType->traitInfo->parameters;
    for (size_t i = 0; i < ref.args.size && i < params.size(); ++i)
    {
        AstExpr* arg = ref.args.data[i];
        while (AstExprGroup* group = arg->as<AstExprGroup>())
            arg = group->expr;

        AstExprLocal* local = arg->as<AstExprLocal>();
        if (local && local->local == param)
            given.push_back(&params[i]);
    }

    return given;
}

bool traitDefaultReplacesNil(const TypeFun& traitFun, const AstClassTraitRef& ref, const AstLocal* param)
{
    for (const ExternType::TraitInfo::Parameter* given : traitParametersGiven(traitFun, ref, param))
    {
        if (given->hasDefault && given->name == param->name.value)
            return true;
    }

    return false;
}

std::optional<TypeFun> Scope::lookupImportedType(const Name& moduleAlias, const Name& name) const
{
    const Scope* scope = this;
    while (scope)
    {
        auto it = scope->importedTypeBindings.find(moduleAlias);
        if (it == scope->importedTypeBindings.end())
        {
            scope = scope->parent.get();
            continue;
        }

        auto it2 = it->second.find(name);
        if (it2 == it->second.end())
        {
            scope = scope->parent.get();
            continue;
        }

        return it2->second;
    }

    return std::nullopt;
}

std::optional<TypePackId> Scope::lookupPack(const Name& name) const
{
    const Scope* scope = this;
    while (true)
    {
        auto it = scope->privateTypePackBindings.find(name);
        if (it != scope->privateTypePackBindings.end())
            return it->second;

        if (scope->parent)
            scope = scope->parent.get();
        else
            return std::nullopt;
    }
}

std::optional<Binding> Scope::linearSearchForBinding(const std::string& name, bool traverseScopeChain) const
{
    const Scope* scope = this;

    while (scope)
    {
        for (const auto& [n, binding] : scope->bindings)
        {
            if (n.local && n.local->name == name.c_str())
                return binding;
            else if (n.global.value && n.global == name.c_str())
                return binding;
        }

        scope = scope->parent.get();

        if (!traverseScopeChain)
            break;
    }

    return std::nullopt;
}

std::optional<std::pair<Symbol, Binding>> Scope::linearSearchForBindingPair(const std::string& name, bool traverseScopeChain) const
{
    const Scope* scope = this;

    while (scope)
    {
        for (auto& [n, binding] : scope->bindings)
        {
            if (n.local && n.local->name == name.c_str())
                return {{n, binding}};
            else if (n.global.value && n.global == name.c_str())
                return {{n, binding}};
        }

        scope = scope->parent.get();

        if (!traverseScopeChain)
            break;
    }

    return std::nullopt;
}

// Updates the `this` scope with the assignments from the `childScope` including ones that doesn't exist in `this`.
void Scope::inheritAssignments(const ScopePtr& childScope)
{
    for (const auto& [k, a] : childScope->lvalueTypes)
        lvalueTypes[k] = a;
}

// Updates the `this` scope with the refinements from the `childScope` excluding ones that doesn't exist in `this`.
void Scope::inheritRefinements(const ScopePtr& childScope)
{
    for (const auto& [k, a] : childScope->rvalueRefinements)
    {
        if (lookup(NotNull{k}))
            rvalueRefinements[k] = a;
    }

    for (const auto& [k, a] : childScope->refinements)
    {
        Symbol symbol = getBaseSymbol(k);
        if (lookup(symbol))
            refinements[k] = a;
    }

    // Luwu: refinements a guard leaves behind (`if not h.enc then return end`) keep what their property tests were
    for (const auto& [k, childTests] : childScope->propertyTests)
    {
        PropertyTests& tests = propertyTests[k];
        for (const auto& [path, test] : childTests)
            tests[path] = test;
    }
    for (const auto& [k, base] : childScope->propertyRefinementBases)
        propertyRefinementBases[k] = base;
}


bool Scope::shouldWarnGlobal(std::string name) const
{
    for (const Scope* current = this; current; current = current->parent.get())
    {
        if (current->globalsToWarn.contains(name))
            return true;
    }
    return false;
}

std::optional<Location> Scope::isInvalidTypeAlias(const std::string& name) const
{
    for (auto scope = this; scope; scope = scope->parent.get())
    {
        if (auto loc = scope->invalidTypeAliases.find(name))
            return {*loc};
    }

    return std::nullopt;
}

// Luwu: sibling scopes can enclose one another, so each step takes the narrowest child that encloses the location, not the
// first. A `for ... in` loop's scope spans its whole statement, header included, and is created before the header is
// checked, so a function written in the header (`for _, p in fs.listdir(dir, true, function(p) ... end) do`) has a
// scope that is the loop scope's later sibling. Upstream takes the loop scope, and the function's `return` is then
// checked against the enclosing function's return type. Of two children with the same location, the first wins.
NotNull<Scope> Scope::findNarrowestScopeContaining(Location location)
{
    Scope* bestScope = this;

    while (true)
    {
        Scope* narrowest = nullptr;
        for (NotNull<Scope> child : bestScope->children)
        {
            if (!child->location.encloses(location))
                continue;

            bool narrower = !narrowest || (narrowest->location.encloses(child->location) && narrowest->location != child->location);
            if (narrower)
                narrowest = child.get();
        }

        if (!narrowest)
            return NotNull{bestScope};

        bestScope = narrowest;
    }
}


bool subsumesStrict(Scope* left, Scope* right)
{
    if (!left || !right)
        return false;

    while (right)
    {
        if (right->parent.get() == left)
            return true;

        right = right->parent.get();
    }

    return false;
}

std::optional<TypeFun> importedGenericOfDestructuredAlias(const Scope& scope, const AstStatTypeAlias* alias)
{
    const AstTypeReference* reference = alias->destructuredReference();
    if (!reference || !reference->prefix)
        return std::nullopt;

    std::optional<TypeFun> imported = scope.lookupImportedType(reference->prefix->value, reference->name.value);
    if (!imported || (imported->typeParams.empty() && imported->typePackParams.empty()))
        return std::nullopt;

    return imported;
}

bool subsumes(Scope* left, Scope* right)
{
    if (!left || !right)
        return false;

    return left == right || subsumesStrict(left, right);
}

} // namespace Luau
