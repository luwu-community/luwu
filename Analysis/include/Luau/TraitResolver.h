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

    // the type an `implements`/`needs` entry names. It need not be a trait.
    virtual std::optional<TypeFun> lookupTraitRef(const ScopePtr& scope, const AstClassTraitRef& ref) = 0;
    // the trait an `implements`/`needs` entry names, as its object type, or nullptr
    virtual TypeId resolveTraitRef(const ScopePtr& scope, const AstClassTraitRef& ref) = 0;
    // the instantiation of a generic trait that an entry with type arguments names (`implements Listable<string>`).
    // `traitFun` is the type the entry names.
    virtual std::optional<TraitInstantiation> instantiateTraitRef(
        const ScopePtr& scope,
        const AstClassTraitRef& ref,
        const std::optional<TypeFun>& traitFun
    ) = 0;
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
// The types a class's traits give its fields, by field name. They type a field written without an annotation.
struct TraitFieldTypes
{
    // Fields objects read, `shared` ones included
    std::map<Name, TypeId> onObjects;
    // Fields only the class's value reads, such as `static` ones
    std::map<Name, TypeId> onClassValue;
};

class TraitResolver
{
public:
    TraitResolver(
        NotNull<TypeArena> arena,
        NotNull<BuiltinTypes> builtinTypes,
        const DenseHashMap<AstLocal*, std::unique_ptr<ClassDeclRecord>>& classDeclRecords,
        NotNull<TraitConstraints> constraints
    );

    // After the traits of a block are prototyped, record the traits each one needs
    void linkTraitNeeds(const ScopePtr& scope, const std::vector<AstStatClass*>& traits);

    // Luwu Enums (rfcs/nested-declarations.md): the object types of an enum's variants, for TraitInfo::variants
    std::vector<TypeId> variantsOf(const AstStatClass& enumDecl, const ExternType& enumType) const;
    // Record the traits a class implements and give it the members they provide. `implemented` is the type each
    // `implements` entry names. Returns the types the traits give the class's fields.
    TraitFieldTypes implementTraits(
        const ScopePtr& scope,
        AstStatClass* cls,
        ClassDeclRecord* record,
        const std::vector<std::optional<TypeFun>>& implemented
    );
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
    // `listed` is the trait each entry of the list names, or nullptr.
    void checkScopedExpectations(const ScopePtr& scope, AstStatClass* cls, const std::vector<TypeId>& listed);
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
// Luwu Traits (rfcs/classes/traits.md): the error for a class's or trait's member `name` that overrides a final one of `trait`
GenericError finalMemberError(const std::string& name, const ExternType* trait);
// Luwu Traits (rfcs/classes/traits.md): a qualifier (`Json` in `function Json.name`) as the entry `implements Json` would be
AstClassTraitRef qualifierTraitRef(AstExpr* qualifier);

// Luwu Traits (rfcs/classes/traits.md): whether a field, not a function, meets a trait's `expected` member in the class that `cls`
// declares. The class body or another implemented trait may provide the member. The result is nullopt when neither does.
std::optional<bool> isProvidedAsField(const AstStatClass& cls, const ExternType& classType, const ExternType::Member& expected);

} // namespace Luau
