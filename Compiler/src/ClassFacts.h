// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Ast.h"
#include "Luau/DenseHash.h"

#include <memory>

namespace Luau
{
namespace Compile
{

class ErasedFact;

// Luwu Classes (rfcs/classes): records, for every function expression lexically inside a class, that class. This is
// exactly what luaR_stampownerclass stamps at runtime (a method's proto and all its child protos), as long as inlining
// never moves a child proto into a different class's tree; see tryCompileInlinedCall.
std::unique_ptr<ErasedFact> makeClassLexicalOwnersFact(DenseHashMap<AstExprFunction*, AstStatClass*>& owners);

// Luwu Classes (rfcs/classes): collects every type name a scope can declare (type aliases, type functions and generic
// parameters) for classFromType, which has no scopes and must not resolve a name one of these may shadow.
std::unique_ptr<ErasedFact> makeShadowingTypeNamesFact(DenseHashSet<AstName>& typeNames);

} // namespace Compile
} // namespace Luau
