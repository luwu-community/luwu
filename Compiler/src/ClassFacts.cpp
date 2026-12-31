// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "ClassFacts.h"

#include "Facts.h"

namespace Luau
{
namespace Compile
{

// Every node kind but classes, functions, type aliases, type functions and function types
using ClassFactIgnores = NodeKinds<
    AstAttr,
    AstGenericType,
    AstGenericTypePack,
    AstExprGroup,
    AstExprConstantNil,
    AstExprConstantBool,
    AstExprConstantNumber,
    AstExprConstantInteger,
    AstExprConstantString,
    AstExprLocal,
    AstExprGlobal,
    AstExprVarargs,
    AstExprCall,
    AstExprIndexName,
    AstExprIndexExpr,
    AstExprTable,
    AstExprUnary,
    AstExprBinary,
    AstExprCompareChain,
    AstExprTypeAssertion,
    AstExprIfElse,
    AstExprInterpString,
    AstExprInstantiate,
    AstExprSelfClass,
    AstExprDo,
    AstExprMatchPattern,
    AstExprMatch,
    AstExprTableComprehension,
    AstExprTry,
    AstExprPop,
    AstStatPush,
    AstExprOkStep,
    AstExprOkTest,
    AstExprOkChain,
    AstExprOkCoalesce,
    AstStatOkAssign,
    AstExprGlobDestructure,
    AstExprError,
    AstStatBlock,
    AstStatIf,
    AstStatWhile,
    AstStatRepeat,
    AstStatBreak,
    AstStatContinue,
    AstStatReturn,
    AstStatExpr,
    AstStatLocal,
    AstStatFor,
    AstStatForIn,
    AstStatAssign,
    AstStatCompoundAssign,
    AstStatFunction,
    AstStatLocalFunction,
    AstStatDeclareGlobal,
    AstStatDeclareFunction,
    AstStatDeclareExternType,
    AstStatDeclareClass,
    AstStatGive,
    AstStatComprehensionItem,
    AstStatMatch,
    AstStatError>;

// The innermost class each function is lexically inside
struct ClassLexicalOwners
{
    static constexpr const char* kName = "ClassLexicalOwners";

    using Handles = NodeKinds<AstStatClass, AstExprFunction>;
    using Ignores = Concat<NodeKinds<AstStatTypeAlias, AstStatTypeFunction>, ClassFactIgnores>;

    DenseHashMap<AstExprFunction*, AstStatClass*>& owners;
    DenseHashMap<AstStatClass*, AstExprFunction*>& enclosing;
    std::vector<AstStatClass*> classes;
    std::vector<AstExprFunction*> functions;

    ClassLexicalOwners(DenseHashMap<AstExprFunction*, AstStatClass*>& owners, DenseHashMap<AstStatClass*, AstExprFunction*>& enclosing)
        : owners(owners)
        , enclosing(enclosing)
    {
    }

    void enter(AstStatClass* node, WalkContext& context)
    {
        enclosing[node] = functions.empty() ? nullptr : functions.back();
        classes.push_back(node);
    }

    void exit(AstStatClass* node, WalkContext& context)
    {
        LUAU_ASSERT(!classes.empty() && classes.back() == node);
        classes.pop_back();
    }

    void enter(AstExprFunction* node, WalkContext& context)
    {
        if (!classes.empty())
            owners[node] = classes.back();
        functions.push_back(node);
    }

    void exit(AstExprFunction* node, WalkContext& context)
    {
        LUAU_ASSERT(!functions.empty() && functions.back() == node);
        functions.pop_back();
    }

    // Functions in an unknown node still belong to the class around it
    void fallback(AstNode* node, WalkContext& context, bool entering) {}
};

LUWU_REGISTER_FACT(ClassLexicalOwners);

// Finds the `tag Name(value: T)` declarations, the calls on names, and the names read any other way
struct ValueTagsFact
{
    static constexpr const char* kName = "ValueTags";

    using Handles = NodeKinds<AstStatClass, AstExprFunction, AstExprCall, AstExprLocal, AstExprGlobal>;
    using Ignores = Concat<
        NodeKinds<AstStatTypeAlias, AstStatTypeFunction>,
        Without<Without<Without<ClassFactIgnores, AstExprCall>, AstExprLocal>, AstExprGlobal>>;

    ValueTags& tags;
    std::vector<AstExprFunction*> functions;
    DenseHashSet<AstExpr*> callees{nullptr};
    // How many `tag Name(value: T)` statements the walk is inside, whose only expression is the default
    size_t defaults = 0;

    explicit ValueTagsFact(ValueTags& tags)
        : tags(tags)
    {
    }

    void enter(AstStatClass* node, WalkContext& context)
    {
        if (node->tagKind != AstTagKind::OneValue)
            return;

        defaults++;
        tags.declarations.push_back({node, functions.empty() ? nullptr : functions.back()});
    }

    void exit(AstStatClass* node, WalkContext& context)
    {
        if (node->tagKind == AstTagKind::OneValue)
            defaults--;
    }

    void enter(AstExprFunction* node, WalkContext& context)
    {
        functions.push_back(node);
    }

    void exit(AstExprFunction* node, WalkContext& context)
    {
        functions.pop_back();
    }

    void enter(AstExprCall* node, WalkContext& context)
    {
        AstExpr* callee = node->func;
        while (AstExprGroup* group = callee->as<AstExprGroup>())
            callee = group->expr;

        AstExprLocal* local = callee->as<AstExprLocal>();
        AstExprGlobal* global = callee->as<AstExprGlobal>();
        if (node->self || (!local && !global))
            return;

        callees.insert(callee);
        tags.calls.push_back({node, local ? local->local : nullptr, global ? global->name : AstName(), defaults > 0});
    }

    void enter(AstExprLocal* node, WalkContext& context)
    {
        if (!callees.contains(node))
            tags.localsRead.insert(node->local);
    }

    void enter(AstExprGlobal* node, WalkContext& context)
    {
        if (!callees.contains(node))
            tags.globalsRead.insert(node->name);
    }

    // Names and calls in an unknown node are recorded like any other
    void fallback(AstNode* node, WalkContext& context, bool entering) {}
};

LUWU_REGISTER_FACT(ValueTagsFact);

void ValueTags::resolve()
{
    for (const Declaration& declaration : declarations)
    {
        AstStatClass* decl = declaration.decl;
        // a nested tag is read by its path (`Outer.Some`), and code that isn't in this module can reach an exported one. A
        // trait's functions reach the tag through `Self`.
        bool reachedElsewhere = decl->exported || decl->outerClass || decl->implements.size > 0;
        bool read = false;

        if (decl->bindsLocal())
        {
            byLocal[decl->name] = decl;
            read = localsRead.contains(decl->name);
        }
        else if (!decl->outerClass)
        {
            byName[decl->name->name] = decl;
            read = globalsRead.contains(decl->name->name);
        }

        if (defaultOf(decl) && (reachedElsewhere || read))
            storesDefault.insert(decl);
    }

    for (const Call& call : calls)
    {
        AstStatClass** found = call.local ? byLocal.find(call.local) : byName.find(call.global);
        if (!found)
            continue;

        // Code above a declaration can run before it, when the tag is still nil. A default compiled into itself
        // wouldn't end, and tags whose defaults use each other would grow with every level.
        AstStatClass* decl = *found;
        bool above = call.call->location.begin < decl->location.begin;
        bool expands = call.inDefault && defaultOf(decl);

        // the constructor checks who may call it
        bool checksCaller = decl->hasPrivateTagConstructor();
        bool wraps = decl->tagWrap() != nullptr;

        if (!above && !expands && !checksCaller && !wraps)
        {
            direct.insert(call.call);
            continue;
        }

        if (!above && !expands && !checksCaller)
            wrapped[call.call] = decl;
        if (defaultOf(decl))
            storesDefault.insert(decl);
    }
}

std::unique_ptr<ErasedFact> makeValueTagsFact(ValueTags& tags)
{
    return std::make_unique<ErasedFactOf<ValueTagsFact>>(tags);
}

struct PrivateNestedReads
{
    static constexpr const char* kName = "PrivateNestedReads";

    using Handles = NodeKinds<AstStatClass, AstExprIndexName>;
    using Ignores = Concat<NodeKinds<AstStatTypeAlias, AstStatTypeFunction, AstExprFunction>, Without<ClassFactIgnores, AstExprIndexName>>;

    const std::unordered_map<std::string, PrivateNestedClass>& privateClasses;
    DenseHashMap<AstExprIndexName*, AstLocal*>& reads;
    std::vector<AstStatClass*> classes;

    PrivateNestedReads(
        const std::unordered_map<std::string, PrivateNestedClass>& privateClasses,
        DenseHashMap<AstExprIndexName*, AstLocal*>& reads
    )
        : privateClasses(privateClasses)
        , reads(reads)
    {
    }

    void enter(AstStatClass* node, WalkContext& context)
    {
        classes.push_back(node);
    }

    void exit(AstStatClass* node, WalkContext& context)
    {
        LUAU_ASSERT(!classes.empty() && classes.back() == node);
        classes.pop_back();
    }

    void enter(AstExprIndexName* node, WalkContext& context)
    {
        if (classes.empty() || node->qualifiedTrait)
            return;

        std::optional<std::string> path = dottedGlobalName(node);
        auto it = path ? privateClasses.find(*path) : privateClasses.end();
        if (it == privateClasses.end())
            return;

        // nested classes are compiled at the top level, so the classes around this one come from `outerClass`
        for (const AstStatClass* cls = classes.back(); cls; cls = cls->outerClass)
        {
            if (cls->name == it->second.outer->name)
            {
                reads[node] = it->second.local;
                return;
            }
        }
    }

    // A read in an unknown node isn't recorded, so it's checked at runtime
    void fallback(AstNode* node, WalkContext& context, bool entering) {}
};

LUWU_REGISTER_FACT(PrivateNestedReads);

struct Declarations
{
    static constexpr const char* kName = "Declarations";

    using Handles = NodeKinds<AstStatClass>;
    using Ignores = Concat<NodeKinds<AstStatTypeAlias, AstStatTypeFunction, AstExprFunction>, ClassFactIgnores>;

    DenseHashMap<AstLocal*, AstStatClass*>& declarations;

    explicit Declarations(DenseHashMap<AstLocal*, AstStatClass*>& declarations)
        : declarations(declarations)
    {
    }

    void enter(AstStatClass* node, WalkContext& context)
    {
        declarations[node->name] = node;
    }

    // Every declaration is an AstStatClass
    void fallback(AstNode* node, WalkContext& context, bool entering) {}
};

LUWU_REGISTER_FACT(Declarations);

std::unique_ptr<ErasedFact> makeDeclarationsFact(DenseHashMap<AstLocal*, AstStatClass*>& declarations)
{
    return std::make_unique<ErasedFactOf<Declarations>>(declarations);
}

// Every name a type alias, type function or generic parameter declares. Generic parameters of function types count
// wherever the function type is written.
struct ShadowingTypeNames
{
    static constexpr const char* kName = "ShadowingTypeNames";
    static constexpr bool kSeesTypes = true;

    using Handles = NodeKinds<AstStatTypeAlias, AstStatTypeFunction, AstStatClass, AstExprFunction, AstTypeFunction>;
    using Ignores = Concat<
        NodeKinds<
            AstTypeReference,
            AstTypeTable,
            AstTypeTypeof,
            AstTypeOptional,
            AstTypeUnion,
            AstTypeIntersection,
            AstTypeNegation,
            AstTypeSingletonBool,
            AstTypeSingletonString,
            AstTypeGroup,
            AstTypeError,
            AstTypePackExplicit,
            AstTypePackVariadic,
            AstTypePackGeneric>,
        ClassFactIgnores>;

    DenseHashSet<AstName>& typeNames;

    explicit ShadowingTypeNames(DenseHashSet<AstName>& typeNames)
        : typeNames(typeNames)
    {
    }

    void addGenerics(const AstArray<AstGenericType*>& generics)
    {
        for (AstGenericType* generic : generics)
            typeNames.insert(generic->name);
    }

    void enter(AstStatTypeAlias* node, WalkContext& context)
    {
        typeNames.insert(node->name);
        addGenerics(node->generics);
    }

    void enter(AstStatTypeFunction* node, WalkContext& context)
    {
        typeNames.insert(node->name);
    }

    void enter(AstStatClass* node, WalkContext& context)
    {
        // Luwu Tags (rfcs/tags.md): a tag declared in a function or block can share its name with a top-level class
        if (node->tagStatement.isLocal)
            typeNames.insert(node->name->name);
        addGenerics(node->generics);
    }

    void enter(AstExprFunction* node, WalkContext& context)
    {
        addGenerics(node->generics);
    }

    void enter(AstTypeFunction* node, WalkContext& context)
    {
        addGenerics(node->generics);
    }

    // An unknown node declares no type names this fact could find
    void fallback(AstNode* node, WalkContext& context, bool entering) {}
};

LUWU_REGISTER_FACT(ShadowingTypeNames);

std::optional<std::string> dottedGlobalName(AstExpr* expr)
{
    if (AstExprGlobal* global = expr->as<AstExprGlobal>())
        return std::string(global->name.value);

    AstExprIndexName* index = expr->as<AstExprIndexName>();
    std::optional<std::string> prefix = index && index->op == '.' ? dottedGlobalName(index->expr) : std::nullopt;
    if (!prefix)
        return std::nullopt;

    return *prefix + "." + index->index.value;
}

std::unique_ptr<ErasedFact> makePrivateNestedReadsFact(
    const std::unordered_map<std::string, PrivateNestedClass>& privateClasses,
    DenseHashMap<AstExprIndexName*, AstLocal*>& reads
)
{
    return std::make_unique<ErasedFactOf<PrivateNestedReads>>(privateClasses, reads);
}

std::unique_ptr<ErasedFact> makeClassLexicalOwnersFact(
    DenseHashMap<AstExprFunction*, AstStatClass*>& owners,
    DenseHashMap<AstStatClass*, AstExprFunction*>& enclosing
)
{
    return std::make_unique<ErasedFactOf<ClassLexicalOwners>>(owners, enclosing);
}

std::unique_ptr<ErasedFact> makeShadowingTypeNamesFact(DenseHashSet<AstName>& typeNames)
{
    return std::make_unique<ErasedFactOf<ShadowingTypeNames>>(typeNames);
}

} // namespace Compile
} // namespace Luau
