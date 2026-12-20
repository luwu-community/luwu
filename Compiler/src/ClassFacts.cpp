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
    std::vector<AstStatClass*> classes;

    explicit ClassLexicalOwners(DenseHashMap<AstExprFunction*, AstStatClass*>& owners)
        : owners(owners)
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

    void enter(AstExprFunction* node, WalkContext& context)
    {
        if (!classes.empty())
            owners[node] = classes.back();
    }

    // Functions in an unknown node still belong to the class around it
    void fallback(AstNode* node, WalkContext& context, bool entering) {}
};

LUWU_REGISTER_FACT(ClassLexicalOwners);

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

std::unique_ptr<ErasedFact> makeClassLexicalOwnersFact(DenseHashMap<AstExprFunction*, AstStatClass*>& owners)
{
    return std::make_unique<ErasedFactOf<ClassLexicalOwners>>(owners);
}

std::unique_ptr<ErasedFact> makeShadowingTypeNamesFact(DenseHashSet<AstName>& typeNames)
{
    return std::make_unique<ErasedFactOf<ShadowingTypeNames>>(typeNames);
}

} // namespace Compile
} // namespace Luau
