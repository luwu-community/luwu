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

void findClassLexicalOwners(AstNode* root, DenseHashMap<AstExprFunction*, AstStatClass*>& owners)
{
    ClassLexicalOwners fact{owners};
    NodeIndex index;
    FactsWalk<ClassLexicalOwners> walk{index, fact};
    walk.run(root);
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

void findShadowingTypeNames(AstNode* root, DenseHashSet<AstName>& typeNames)
{
    ShadowingTypeNames fact{typeNames};
    NodeIndex index;
    FactsWalk<ShadowingTypeNames> walk{index, fact};
    walk.run(root);
}

} // namespace Compile
} // namespace Luau
