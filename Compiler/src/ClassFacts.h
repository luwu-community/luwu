// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Ast.h"
#include "Luau/DenseHash.h"

#include <memory>
#include <optional>
#include <string>
#include <unordered_map>

namespace Luau
{
namespace Compile
{

class ErasedFact;

// Luwu Nested Declarations (rfcs/nested-declarations.md): the text of a dotted path starting at a global, like
// `Outer.Inner`, or nullopt for any other expression
std::optional<std::string> dottedGlobalName(AstExpr* expr);

// Luwu Classes (rfcs/classes): records, for every function expression lexically inside a class, that class. This is
// exactly what luaR_stampownerclass stamps at runtime (a method's proto and all its child protos), as long as inlining
// never moves a child proto into a different class's tree; see tryCompileInlinedCall.
std::unique_ptr<ErasedFact> makeClassLexicalOwnersFact(DenseHashMap<AstExprFunction*, AstStatClass*>& owners);

// Luwu Nested Declarations (rfcs/nested-declarations.md): a private class or trait, declared in the body of `outer`
struct PrivateNestedClass
{
    AstLocal* local = nullptr;
    const AstStatClass* outer = nullptr;
};

// Luwu Nested Declarations (rfcs/nested-declarations.md): records every `Outer.Inner` in the body of `Outer` that names one
// of `privateClasses`, which are listed by path. All code in that body may use the private class, at any depth.
std::unique_ptr<ErasedFact> makePrivateNestedReadsFact(
    const std::unordered_map<std::string, PrivateNestedClass>& privateClasses,
    DenseHashMap<AstExprIndexName*, AstLocal*>& reads
);

// Luwu Classes (rfcs/classes): collects every type name a scope can declare (type aliases, type functions and generic
// parameters) for classFromType, which has no scopes and must not resolve a name one of these may shadow.
std::unique_ptr<ErasedFact> makeShadowingTypeNamesFact(DenseHashSet<AstName>& typeNames);

} // namespace Compile
} // namespace Luau
