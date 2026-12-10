// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Ast.h"
#include "Luau/DenseHash.h"
#include "Luau/Error.h"
#include "Luau/NotNull.h"
#include "Luau/Scope.h"
#include "Luau/Type.h"

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace Luau
{

struct BuiltinTypes;
struct ClassDeclRecord;
struct TypeArena;

// Luwu Traits (rfcs/classes/traits.md): a generic trait instantiated by an `implements` entry's type arguments
struct TraitInstantiation
{
    // the instantiated trait, expanded by the solver
    TypeId instantiated;
    // the trait's generics, and the type each one stands for here
    std::vector<TypeId> params;
    std::vector<TypeId> args;
};

// Luwu Traits (rfcs/classes/traits.md): what TraitResolver asks of constraint generation. Instantiating a generic trait
// adds constraints, because its type arguments may not be solved yet. Finding the trait an entry names reads the module's
// locals, which only constraint generation tracks.
struct TraitConstraints
{
    virtual ~TraitConstraints() = default;

    // the trait an `implements`/`needs` entry names, as its object type, or nullptr
    virtual TypeId resolveTraitRef(const ScopePtr& scope, const AstClassTraitRef& ref) = 0;
    virtual std::optional<TraitInstantiation> instantiateTraitRef(const ScopePtr& scope, const AstClassTraitRef& ref) = 0;
    // `trait` instantiated with `args`, for a trait implied through `needs`. `copiedReferences` are alias references
    // substituting the arguments copied, which this expands with the rest.
    virtual TraitInstantiation instantiateImpliedTrait(
        const ScopePtr& scope,
        Location location,
        TypeId trait,
        std::vector<TypeId> args,
        std::vector<TypeId> copiedReferences
    ) = 0;
    // `ty`, a type from `trait`'s declaration, as `instantiation` of it sees it
    virtual TypeId instantiateTraitMember(
        const ScopePtr& scope,
        Location location,
        TypeId trait,
        const TraitInstantiation& instantiation,
        TypeId ty
    ) = 0;
    // record the type arguments `trait`'s `needs` entry `ref` gives the trait it names (`needs Base<T>`), on `traitType`
    virtual void recordNeededTypeArguments(AstStatClass* trait, const AstClassTraitRef& ref, TypeId needed, ExternType* traitType) = 0;
    virtual void reportError(Location location, TypeErrorData err) = 0;
};

// Luwu Traits (rfcs/classes/traits.md): links the traits each trait needs and gives a class the members of the traits it
// implements, reporting what breaks the rules of either. Constraint generation calls it while it prototypes a block's
// traits and while it checks a class.
class TraitResolver
{
public:
    TraitResolver(
        NotNull<TypeArena> arena,
        NotNull<BuiltinTypes> builtinTypes,
        const DenseHashMap<AstLocal*, std::unique_ptr<ClassDeclRecord>>& classDeclRecords,
        NotNull<TraitConstraints> constraints
    );

    // After the traits of a block are prototyped, record the traits each one needs. The file's block links the
    // `declare trait`s of the blocks inside it, so a nested block passes `fileBlockLinksDeclarations` to skip them.
    void linkTraitNeeds(const ScopePtr& scope, const AstArray<AstStat*>& statements, bool fileBlockLinksDeclarations);
    // Record the traits a class implements and give it the members they provide. Returns the types of the fields the
    // traits expect, by name.
    std::map<Name, TypeId> implementTraits(const ScopePtr& scope, AstStatClass* cls, ClassDeclRecord* record);
    // The trait a class's qualified member `name` names, or nullptr after reporting that it names no trait the class
    // implements. `what` says what the member does to the trait, for the message.
    TypeId qualifiedMemberTrait(
        const ScopePtr& scope,
        AstStatClass* cls,
        ClassDeclRecord* record,
        AstExpr* qualifiedTrait,
        const char* name,
        const char* what
    );
    // The scoped functions the class's listed traits expect, which it implements as `function Trait.name`, and the ones
    // its needed traits expect, which a trait declares as `scoped function name`
    void checkScopedExpectations(const ScopePtr& scope, AstStatClass* cls);
    // Type calling `class<Trait>` from the trait's expected `__init` signature
    void bindTraitImplementorConstructor(ClassDeclRecord* traitRecord, TypeId initSignature);

private:
    Property instantiateTraitProperty(
        const ScopePtr& scope,
        Location location,
        TypeId trait,
        const TraitInstantiation& instantiation,
        const Property& prop
    );

    NotNull<TypeArena> arena;
    NotNull<BuiltinTypes> builtinTypes;
    const DenseHashMap<AstLocal*, std::unique_ptr<ClassDeclRecord>>& classDeclRecords;
    NotNull<TraitConstraints> constraints;
};

// Luwu Traits (rfcs/classes/traits.md): a trait's members that implementing classes don't get by their name: its expected
// constructor, its factory and its `__implemented` hook (ClassMemberName::traitAlone)
bool belongsToTraitAlone(const std::string& name);
// Luwu Traits (rfcs/classes/traits.md): a trait's members that implementing classes don't get, with its `own` ones
bool belongsToTraitAlone(const ExternType::TraitInfo& info, const std::string& name);
// The class or trait value of the object type `objectType`, or nullptr
ExternType* classValueTypeOf(const ExternType* objectType);
// Luwu Traits (rfcs/classes/traits.md): a qualifier (`Json` in `function Json.name`) as the entry `implements Json` would be
AstClassTraitRef qualifierTraitRef(AstExpr* qualifier);

} // namespace Luau
