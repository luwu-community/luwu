// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Ast.h"
#include "Luau/DenseHash.h"

#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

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
// `enclosing` gets the innermost function around each class statement, or null at the top level.
std::unique_ptr<ErasedFact> makeClassLexicalOwnersFact(
    DenseHashMap<AstExprFunction*, AstStatClass*>& owners,
    DenseHashMap<AstStatClass*, AstExprFunction*>& enclosing
);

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

// Luwu Classes (rfcs/classes): records the declaration that each class, trait, enum, and tag statement binds to a local. Two
// declarations of one name in different scopes have different locals.
std::unique_ptr<ErasedFact> makeDeclarationsFact(DenseHashMap<AstLocal*, AstStatClass*>& declarations);

// Luwu Classes (rfcs/classes): collects every type name a scope can declare (type aliases, type functions and generic
// parameters) for classFromType, which has no scopes and must not resolve a name one of these may shadow.
std::unique_ptr<ErasedFact> makeShadowingTypeNamesFact(DenseHashSet<AstName>& typeNames);

// Luwu Tags (rfcs/tags.md): what the compiler has to know about the module's `tag Name(value: T)` declarations to compile
// their calls in place
struct ValueTags
{
    struct Declaration
    {
        AstStatClass* decl;
        // the function whose body has the statement, or nullptr outside functions
        AstExprFunction* enclosing;
    };

    struct Call
    {
        AstExprCall* call;
        AstLocal* local;
        AstName global;
        // the call is in some tag's default
        bool inDefault;
    };

    // Filled by the module walk
    std::vector<Declaration> declarations;
    std::vector<Call> calls;
    DenseHashSet<AstLocal*> localsRead{nullptr};
    DenseHashSet<AstName> globalsRead{AstName()};

    // The declaration a name reads: a local in a function or block, and a global at the top level of the module
    DenseHashMap<AstLocal*, AstStatClass*> byLocal{nullptr};
    DenseHashMap<AstName, AstStatClass*> byName{AstName()};
    // The calls that make a tag in place. Each has the default's expression compiled into it.
    DenseHashSet<AstExprCall*> direct{nullptr};
    // The calls of a known tag whose `with` body has a `__wrap`. The tag holds what `__wrap` returns.
    DenseHashMap<AstExprCall*, AstStatClass*> wrapped{nullptr};
    // The tags that keep their default as a function because some other call can reach the tag
    DenseHashSet<AstStatClass*> storesDefault{nullptr};

    // Computes the fields above from what the walk found
    void resolve();

    static AstExpr* defaultOf(const AstStatClass* decl)
    {
        const AstArray<AstExpr*>& defaults = decl->primaryConstructor->argsDefaults;
        return defaults.size > 0 ? defaults.data[0] : nullptr;
    }
};

std::unique_ptr<ErasedFact> makeValueTagsFact(ValueTags& tags);

} // namespace Compile
} // namespace Luau
