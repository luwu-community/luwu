// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Ast.h"
#include "Luau/Config.h"
#include "Luau/GlobDestructure.h"
#include "Luau/Helpifier.h"
#include "Luau/Location.h"
#include "Luau/NotNull.h"
#include "Luau/ParseOptions.h"
#include "Luau/ParseResult.h"
#include "Luau/TagIdentity.h"
#include "Luau/Type.h"
#include "Luau/TypeFunctionError.h"
#include "Luau/TypeIds.h"
#include "Luau/Variant.h"

#include <set>
#include <string>
#include <vector>

namespace Luau
{

struct FileResolver;
struct TypeArena;
struct TypeError;

// Luwu (helpful subtyping errors): path notation a mismatch explanation can use. Kept as bits on the error so
// whatever shows several errors together (an editor hover, the CLI's output) can print one legend for
// all of them.
enum MismatchNotation : uint8_t
{
    MismatchNotationUnionMember = 1 << 0,  // `Drop#2`
    MismatchNotationIndexer = 1 << 1,      // `[string]`, a value in a map
    MismatchNotationExpectedRoot = 1 << 2, // a path starting at `expected`
    MismatchNotationGotRoot = 1 << 3,      // a path starting at `given`
    MismatchNotationOverload = 1 << 4,     // `Lookup#2`, one overload of a function
    MismatchNotationArrayElement = 1 << 5, // `[i]`, an element of an array
};

// The legend for `notation`, a help; an empty string when it uses none of the notation or help is off.
std::string mismatchNotationLegend(uint8_t notation, const Helpifier& helpifier);

// Luwu builtin classes: the message for a builtin library or library member `name` that `flags` turn on
std::string disabledBuiltinMessage(const std::string& name, const std::vector<std::string>& flags, bool showHelp);

// Luwu (helpful subtyping errors): the `TypeMismatch::contextVerb` phrases for a mismatch in a function's
// parameters and in its return values. The renderer words the rest of the message by which one it is.
inline constexpr const char* mismatchContextFunctionTakes = "this function to take";
inline constexpr const char* mismatchContextFunctionReturns = "this function to return";

// Luwu (helpful subtyping errors): `type Animal = { ... }` under an expected/got message, for a type the
// message would otherwise print several times. The name is made up for the message (or is an alias in
// scope with the same structure), and the message prints it in every place the type appears.
struct NamedTypeDeclaration
{
    std::string name;
    std::string expansion;

    bool operator==(const NamedTypeDeclaration& rhs) const
    {
        return name == rhs.name && expansion == rhs.expansion;
    }
};

struct TypeMismatch
{
    enum Context
    {
        CovariantContext,
        InvariantContext
    };

    TypeMismatch() = default;
    TypeMismatch(TypeId wantedType, TypeId givenType);
    TypeMismatch(TypeId wantedType, TypeId givenType, std::string reason);
    TypeMismatch(TypeId wantedType, TypeId givenType, std::string reason, std::optional<TypeError> error);

    TypeMismatch(TypeId wantedType, TypeId givenType, Context context);
    TypeMismatch(TypeId wantedType, TypeId givenType, std::string reason, Context context);
    TypeMismatch(TypeId wantedType, TypeId givenType, std::string reason, std::optional<TypeError> error, Context context);

    TypeId wantedType = nullptr;
    TypeId givenType = nullptr;
    Context context = CovariantContext;

    std::string reason;
    std::shared_ptr<TypeError> error;

    // When set, overrides the generic "Expected this to be" preamble with a more specific
    // phrase (e.g. "this function to return"), so the message reads "Expected this function to
    // return 'X' but got 'Y'" instead of leaving the reader to infer context from the reason
    // text alone. Not part of any constructor; set directly on the constructed value.
    std::optional<std::string> contextVerb;

    // Luwu (helpful subtyping errors): when `contextVerb` is set, the preamble names a specific part of
    // the type, so printing the root `wantedType`/`givenType` after it would contradict what the preamble
    // just promised ("Expected this function to return '() -> Widget'"). These hold the stringified types
    // at the end of that shared context path, and are printed in their place when set.
    std::optional<std::string> contextWantedDisplay;
    std::optional<std::string> contextGivenDisplay;

    // Luwu (helpful subtyping errors): a bespoke explanation, printed verbatim in place of the whole
    // "Expected this to be 'X', but got 'Y'" rendering. Some mismatches are far better explained by a
    // sentence written for that one case, but they are still type mismatches: keeping them as one preserves
    // `wantedType` and `givenType` for everything downstream that reads them rather than the message.
    std::optional<std::string> overrideMessage;

    // Luwu (helpful subtyping errors): printed in place of a type that has a name the reader wrote.
    std::optional<std::string> wantedName;
    std::optional<std::string> givenName;
    // The name the given value has in the code: the variable it was read from, or where a literal is being put. The
    // message calls the value by it (`Expected 'settings' to be`), and the reason's paths start at it.
    std::optional<std::string> givenVariable;
    // Luwu (helpful subtyping errors): a short note printed after the given type, like `(read works, write doesn't)`.
    std::optional<std::string> givenNote;
    // Luwu (helpful subtyping errors): the `where` block under the two types. When it isn't empty,
    // `wantedName` and `givenName` hold the two types printed with these names.
    std::vector<NamedTypeDeclaration> whereDeclarations;

    // Luwu (helpful subtyping errors): what `explainMismatch` adds when it explains the mismatch.
    struct Explained
    {
        // An aliased union has no name of its own to print, so its `= ...` expansion goes on the line below the name.
        std::optional<std::string> wantedExpansion;
        std::optional<std::string> givenExpansion;
        // `MismatchNotation` bits used by `reason`.
        uint8_t notation = 0;

        // What the message says to put around the value, like `{ ` and ` }`, with one entry per choice it gives
        std::vector<std::pair<std::string, std::string>> wraps;

        bool operator==(const Explained& rhs) const;
    };

    // Set when `explainMismatch` explained the mismatch. The message then prints union members in the order they were
    // written, not sorted, because the reason numbers them (`Drop#2`) and the numbers have to match what is printed;
    // and it says "but was given", matching the `given` its paths are rooted at.
    std::optional<Explained> explained;

    bool operator==(const TypeMismatch& rhs) const;
};

struct UnknownSymbol
{
    enum Context
    {
        Binding,
        Type,
    };
    Name name;
    Context context;

    // Luwu: for a module-qualified type `x.A`, what `x` turned out to be, so the message can say which half is wrong.
    // Upstream reports every case as "Unknown type 'x.A'".
    enum class Qualifier
    {
        // Not qualified, or a require that didn't resolve (which has its own error already)
        Unknown,
        // `x` isn't bound to a require
        NotAModule,
        // `x` is a required module that exports no type `A`
        NotExported,
        // Luwu Nested Declarations (rfcs/nested-declarations.md): `x` is a type with no member type `A`
        NoMemberType,
        // Luwu Nested Declarations (rfcs/nested-declarations.md): `x.A` is a private member type of the class `x`
        PrivateMemberType,
        // Luwu Nested Declarations (rfcs/nested-declarations.md): `A` alone in a class's body, where its member type is
        // `Self.A`
        SelfMemberType,
    };
    Qualifier qualifier = Qualifier::Unknown;
    Name module;
    Name member;

    // Luwu: why a variable's name isn't bound where it's used. Upstream says "Unknown global 'x'; consider assigning
    // to it first" every time.
    enum class Unbound
    {
        // No local in the file has the name
        NotDefined,
        // `meant` is in scope and spelled almost the same
        Typo,
        // The local at `definition` is declared after this use
        BeforeDefinition,
        // The local at `definition` is in a block that doesn't contain this use
        InnerScope,
    };
    Unbound unbound = Unbound::NotDefined;
    Name meant;
    std::optional<Location> definition;

    // Luwu Traits (rfcs/classes/traits.md): the unknown name qualifies a trait-scoped access, `Json` in `cat:Json:encode()`
    struct TraitQualifier
    {
        // `cat` as written, or the class's name when the receiver isn't a name
        Name receiver;
        bool receiverIsClass = false;
        // What follows the qualifier: `:encode()` or `.species`
        Name access;
        // `mod.Json` when a local in scope holds the trait the receiver implements under that name
        Name path;

        bool operator==(const TraitQualifier& rhs) const
        {
            return receiver == rhs.receiver && receiverIsClass == rhs.receiverIsClass && access == rhs.access && path == rhs.path;
        }
    };
    std::optional<TraitQualifier> traitQualifier;
    // Luwu builtin classes: the fast flags still off for a builtin library this names (`collections`)
    std::vector<std::string> disabledFlags;
    // Luwu: whether the message carries help (see Helpifier)
    bool showHelp = true;

    // Luwu Final Bindings (rfcs/final-bindings.md): how the help tells the reader to declare the local at `definition`. A
    // final binding is visible in the functions above it.
    enum class FinalHint
    {
        // `final` wouldn't help here
        None,
        // `final function b`
        Function,
        // `final b`
        Value,
    };
    FinalHint finalHint = FinalHint::None;

    bool operator==(const UnknownSymbol& rhs) const;
};

// The error for a type reference that names no type in `scope`.
UnknownSymbol unknownTypeReference(const Scope& scope, const AstTypeReference& reference);
// The error for `module.member`, which names no type in `scope`. `module` may be a path, `Status.Markers`.
UnknownSymbol unknownMemberType(const Scope& scope, std::string module, std::string member);

struct UnknownProperty
{
    TypeId table;
    Name key;
    // Luwu: the language of the module the key is read in, for keys that exist in only one of the languages
    // (`class.classof` is upstream's). Set when the error is reported, from the module's config.
    Language language = Language::Luwu;
    // Luwu Classes (rfcs/classes): `table` is a class value and `key` is a field of its objects (`Paint.gloss`)
    bool fieldOfItsObjects = false;
    // Luwu Traits (rfcs/classes/traits.md): that member of its objects is a function only objects call (`inherit(objects)`)
    bool functionOfItsObjects = false;
    // Luwu Traits (rfcs/classes/traits.md): `key` names a trait the object's class implements (`cat.Animal`), so the help
    // suggests a trait-scoped read (`cat:Animal.species`)
    bool traitScoped = false;
    // Luwu builtin classes: the fast flags still off for a builtin library member this names (`collections.Text`), and
    // that library
    std::vector<std::string> disabledFlags;
    Name library;
    // Luwu: whether the message carries help (see Helpifier)
    bool showHelp = true;

    // Luwu: what the message says to write in place of a missing standard library member: `class.of` for `class.classof`,
    // `(debug :: any).profilebegin` for one only some environments have
    std::optional<std::string> suggestedExpression() const;

    bool operator==(const UnknownProperty& rhs) const;
};

struct NotATable
{
    TypeId ty;

    bool operator==(const NotATable& rhs) const;
};

struct CannotExtendTable
{
    enum Context
    {
        Property,
        Indexer,
        Metatable
    };
    TypeId tableType;
    Context context;
    Name prop;

    bool operator==(const CannotExtendTable& rhs) const;
};

struct CannotCompareUnrelatedTypes
{
    TypeId left;
    TypeId right;
    AstExprBinary::Op op;

    // Luwu Classes (rfcs/classes): how the source spells each operand (`o`, `a.pet`) when it is a name, for the help on
    // comparing a class with an object
    std::optional<std::string> leftName = std::nullopt;
    std::optional<std::string> rightName = std::nullopt;

    bool operator==(const CannotCompareUnrelatedTypes& rhs) const;
};

struct OnlyTablesCanHaveMethods
{
    TypeId tableType;

    bool operator==(const OnlyTablesCanHaveMethods& rhs) const;
};

struct DuplicateTypeDefinition
{
    Name name;
    std::optional<Location> previousLocation;

    bool operator==(const DuplicateTypeDefinition& rhs) const;
};

struct CountMismatch
{
    enum Context
    {
        Arg,
        FunctionResult,
        ExprListResult,
        Return,
    };
    size_t expected;
    std::optional<size_t> maximum;
    size_t actual;
    Context context = Arg;
    bool isVariadic = false;
    std::string function;

    bool operator==(const CountMismatch& rhs) const;
};

struct FunctionDoesNotTakeSelf
{
    bool operator==(const FunctionDoesNotTakeSelf& rhs) const;
};

struct FunctionRequiresSelf
{
    bool operator==(const FunctionRequiresSelf& rhs) const;
};

struct OccursCheckFailed
{
    bool operator==(const OccursCheckFailed& rhs) const;
};

struct UnknownRequire
{
    std::string modulePath;

    bool operator==(const UnknownRequire& rhs) const;
};

struct IncorrectGenericParameterCount
{
    Name name;
    TypeFun typeFun;
    size_t actualParameters;
    size_t actualPackParameters;

    bool operator==(const IncorrectGenericParameterCount& rhs) const;
};

struct SyntaxError
{
    std::string message;
    // Luwu: the edits the message's "Did you mean" suggests, for tools to offer as quick fixes
    std::vector<ParseError::Fix> fixes;

    bool operator==(const SyntaxError& rhs) const;
};

struct CodeTooComplex
{
    bool operator==(const CodeTooComplex&) const;
};

struct UnificationTooComplex
{
    bool operator==(const UnificationTooComplex&) const;
};

// Could easily be folded into UnknownProperty with an extra field, std::set<Name> candidates.
// But for telemetry purposes, we want to have this be a distinct variant.
struct UnknownPropButFoundLikeProp
{
    TypeId table;
    Name key;
    std::set<Name> candidates;

    bool operator==(const UnknownPropButFoundLikeProp& rhs) const;
};

struct GenericError
{
    std::string message;

    bool operator==(const GenericError& rhs) const;
};

struct InternalError
{
    std::string message;

    bool operator==(const InternalError& rhs) const;
};

struct ConstraintSolvingIncompleteError
{
    bool operator==(const ConstraintSolvingIncompleteError& rhs) const;
};

struct CannotCallNonFunction
{
    TypeId ty;

    bool operator==(const CannotCallNonFunction& rhs) const;
};

struct ExtraInformation
{
    std::string message;
    bool operator==(const ExtraInformation& rhs) const;
};

struct DeprecatedApiUsed
{
    std::string symbol;
    std::string useInstead;
    bool operator==(const DeprecatedApiUsed& rhs) const;
};

struct ModuleHasCyclicDependency
{
    std::vector<ModuleName> cycle;
    bool operator==(const ModuleHasCyclicDependency& rhs) const;
};

struct FunctionExitsWithoutReturning
{
    TypePackId expectedReturnType;

    // Luwu (helpful subtyping errors): see TypeMismatch::overrideMessage. A function with no return
    // statement at all is not a case of "not all code paths", and when the declared type is `nil` the
    // distinction it is failing on -- returning the value `nil` versus returning nothing -- is worth
    // spelling out.
    std::optional<std::string> overrideMessage;

    bool operator==(const FunctionExitsWithoutReturning& rhs) const;
};

struct IllegalRequire
{
    std::string moduleName;
    std::string reason;

    // Luwu: a module whose returns can't be required gets its own message and help, which `reason` isn't used for
    enum class Returns
    {
        Other,
        Nothing,
        TooMany,
    };
    Returns returns = Returns::Other;
    // with TooMany: how many values the module returns, a minimum when the last one is a call or `...`
    size_t returnCount = 0;
    bool returnCountIsMinimum = false;

    bool operator==(const IllegalRequire& rhs) const;
};

struct MissingProperties
{
    enum Context
    {
        Missing,
        Extra
    };
    TypeId superType;
    TypeId subType;
    std::vector<Name> properties;
    Context context = Missing;

    // Luwu (helpful subtyping errors): the properties are missing from a table literal. The message names the literal
    // by `givenName` (what it's being assigned to) when it has one, and lists each missing property with its type.
    bool fromTableLiteral = false;
    std::optional<std::string> givenName;
    // The name of the type the table is for, which can be a union the literal was narrowed to one member
    // of (`GameEvent`), so the message doesn't name a member the reader never wrote.
    std::optional<std::string> wantedName;

    bool operator==(const MissingProperties& rhs) const;
};

struct DuplicateGenericParameter
{
    std::string parameterName;

    bool operator==(const DuplicateGenericParameter& rhs) const;
};

struct CannotInferBinaryOperation
{
    enum OpKind
    {
        Operation,
        Comparison,
    };

    AstExprBinary::Op op;
    std::optional<std::string> suggestedToAnnotate;
    OpKind kind;

    bool operator==(const CannotInferBinaryOperation& rhs) const;
};

struct SwappedGenericTypeParameter
{
    enum Kind
    {
        Type,
        Pack,
    };

    std::string name;
    // What was `name` being used as?
    Kind kind;

    bool operator==(const SwappedGenericTypeParameter& rhs) const;
};

struct OptionalValueAccess
{
    TypeId optional;

    bool operator==(const OptionalValueAccess& rhs) const;
};

struct MissingUnionProperty
{
    TypeId type;
    std::vector<TypeId> missing;
    Name key;
    // Luwu: whether the message carries help (see Helpifier)
    bool showHelp = true;
    // Luwu: the name the value is read through (`name_result` in `name_result.out`); empty when it has none
    std::string receiver;
    // Luwu: whether every member lacking the key was declared in the module being checked, so the help can suggest
    // changing them. A library's types (seal's `process.RunResult`) aren't the reader's to edit.
    bool membersDeclaredHere = false;

    bool operator==(const MissingUnionProperty& rhs) const;
};

struct TypesAreUnrelated
{
    TypeId left;
    TypeId right;

    bool operator==(const TypesAreUnrelated& rhs) const;
};

struct NormalizationTooComplex
{
    bool operator==(const NormalizationTooComplex&) const
    {
        return true;
    }
};

struct TypePackMismatch
{
    TypePackId wantedTp;
    TypePackId givenTp;
    std::string reason;

    // Luwu (helpful subtyping errors): see TypeMismatch::overrideMessage.
    std::optional<std::string> overrideMessage;

    // Luwu (helpful subtyping errors): see TypeMismatch::whereDeclarations. When it isn't empty, these hold
    // the two packs printed with its names.
    std::optional<std::string> wantedName;
    std::optional<std::string> givenName;
    std::vector<NamedTypeDeclaration> whereDeclarations;

    bool operator==(const TypePackMismatch& rhs) const;
};

struct DynamicPropertyLookupOnExternTypesUnsafe
{
    TypeId ty;
    // Luwu Traits (rfcs/classes/traits.md): the key is a trait the object's class implements (`cat[Animal]`), so the help
    // suggests a trait-scoped read (`cat:Animal.species`)
    bool traitScoped = false;
    bool showHelp = true;

    bool operator==(const DynamicPropertyLookupOnExternTypesUnsafe& rhs) const;
};

struct UninhabitedTypeFunction
{
    TypeId ty;

    bool operator==(const UninhabitedTypeFunction& rhs) const;
};

struct ExplicitFunctionAnnotationRecommended
{
    std::vector<std::pair<std::string, TypeId>> recommendedArgs;
    TypeId recommendedReturn;
    bool operator==(const ExplicitFunctionAnnotationRecommended& rhs) const;
};

struct UninhabitedTypePackFunction
{
    TypePackId tp;

    bool operator==(const UninhabitedTypePackFunction& rhs) const;
};

struct WhereClauseNeeded
{
    TypeId ty;

    bool operator==(const WhereClauseNeeded& rhs) const;
};

struct PackWhereClauseNeeded
{
    TypePackId tp;

    bool operator==(const PackWhereClauseNeeded& rhs) const;
};

struct CheckedFunctionCallError
{
    TypeId expected;
    TypeId passed;
    std::string checkedFunctionName;
    // TODO: make this a vector<argumentIndices>
    size_t argumentIndex;
    bool operator==(const CheckedFunctionCallError& rhs) const;
};

struct NonStrictFunctionDefinitionError
{
    std::string functionName;
    std::string argument;
    TypeId argumentType;
    bool operator==(const NonStrictFunctionDefinitionError& rhs) const;
};

// Luwu Classes (rfcs/classes): accessing a `private` member of a class from outside of that class's
// own definition block.
struct PrivatePropertyAccess
{
    TypeId table;
    Name key;
    // the member is one of the class's functions rather than one of its fields
    bool isFunction = false;
    // the class that declares the member, which may be an ancestor of `table`'s class
    Name className;
    // Luwu Nested Declarations (rfcs/nested-declarations.md): "class" or "trait" for a nested class or trait, or nullptr
    const char* nestedKind = nullptr;

    bool operator==(const PrivatePropertyAccess& rhs) const;
};

// Luwu Classes (rfcs/classes): calling `ClassName(...)` directly from outside the class's own
// definition block, when the class's `__init` constructor is `private`.
struct PrivateConstructorAccess
{
    TypeId classTy;

    bool operator==(const PrivateConstructorAccess& rhs) const;
};

// Luwu Classes (rfcs/classes): a field of a class with a primary constructor that nothing can ever
// initialize: the class body gives it no default value, no parameter shares its name, and its type does
// not admit `nil`.
struct UninitializableClassField
{
    TypeId classTy;
    Name key;

    bool operator==(const UninitializableClassField& rhs) const;
};

// Luwu Classes (rfcs/classes): a class whose fields are all `private` and which has no functions: it
// can be constructed, but no code can ever read or write what it holds.
struct UnusableClass
{
    TypeId classTy;

    bool operator==(const UnusableClass& rhs) const;
};

// A class whose constructor is private (a `private` primary constructor or `private function __init`) and that
// never calls it from its own body: nothing can ever create an instance (rfcs/classes).
struct UninstantiableClass
{
    TypeId classTy;

    bool operator==(const UninstantiableClass& rhs) const;
};

// Luwu Classes (rfcs/classes): reading `__init` by name from a class or one of its objects
// (`Class.__init`, `obj:__init()`): construction is the only way to run a constructor, and the read raises
// at runtime.
struct ConstructorReadByName
{
    TypeId table;
    Name className;

    bool operator==(const ConstructorReadByName& rhs) const;
};

// Luwu (helpful subtyping errors): something written where a similar thing was almost certainly meant, when that is the
// whole problem: a property of a table literal named like one the expected table has and the literal leaves out (table
// types aren't exact, so an optional one is otherwise never reported, and the value is never read), a string one typo
// from an expected one (`"LeftCtrl"` for `"LeftControl"`), or a table whose one problem is a misspelled property. Also
// a key or string literal a function returns that its other returns spell differently (`tpye` for `type`).
struct Typo
{
    Name written;
    Name meant;

    bool operator==(const Typo& rhs) const;
};

// Luwu: what a value was used for, where its type says it can't exist (`never`) or couldn't be worked out
// (`*error-type*`).
enum class ImproperUse
{
    Call,
    Index,
};

// Luwu: calling or indexing a value whose type is `never`. Either the code can't run, or a type checker bug made the
// value `never` and nothing it's used for is checked; the second has crashed real code. Upstream says nothing, and for a
// `never` it didn't simplify (`number & ~number`) reports that it can't be called.
struct UnreachableCodeUse
{
    enum class Reason
    {
        // The checks before the use rule out every member of the local's declared type on their own (provesUnreachable)
        NarrowedAway,
        // The local holds the result of a call that never returns (`error(...)`)
        NeverReturningCall,
        // The local is annotated `never`
        DeclaredNever,
        // The local is annotated with a type no value has (`{ x: number } & { x: string }`)
        DeclaredUninhabited,
        // The local holds a `never` cast to it (`x :: never`)
        CastToNever,
        // Nothing the reader wrote proves it: inference or the solver's refinements made the value `never`, which a
        // refinement bug can do while the code runs
        PossibleTypeBug,
    };

    ImproperUse use = ImproperUse::Call;
    // The local, or the name the value is read through (`self.dave`); empty when it has none
    std::string name;
    Reason reason = Reason::NarrowedAway;
    bool showHelp = true;

    bool operator==(const UnreachableCodeUse& rhs) const;
};

// Luwu: the first call or index of a local whose type couldn't be worked out (`*error-type*`), usually because of an
// error in its declaration. Every other use of the local gets a note (`Module::notes`) pointing at that error.
// Upstream says nothing: an error type stands for an error already reported.
// Luwu Integers (rfcs/integers.md): a Luau or Luwu module reading one of Lua 5.3's integer functions (`math.tointeger`,
// `math.type`, ...), which neither Luau nor Luwu has. A Lua module gets the LuaIntegerUse lint instead.
struct LuaIntegerUse
{
    std::string name;
    Language language = Language::Luwu;

    bool operator==(const LuaIntegerUse& rhs) const;
};

struct NoTypeUse
{
    ImproperUse use = ImproperUse::Call;
    std::string name;
    // The error that left the local without a type, when one was reported
    std::optional<Location> origin;
    // The first line of that error's message, quoted in the help
    std::string originMessage;
    bool showHelp = true;

    bool operator==(const NoTypeUse& rhs) const;
};

// Luwu: a for-in loop whose variables don't fit what it iterates over: more variables than the iteratee produces, or
// one variable over an array or map named like its elements. Upstream reports the first as "next() does not return
// enough values" and says nothing about the second.
struct LoopVariableMistake
{
    // The edit the message suggests, for tools to offer as a quick fix
    using Fix = ParseError::Fix;

    std::string message;
    // Unset when no single edit fits: removing every variable, or rewriting one with an annotation
    std::optional<Fix> fix;

    bool operator==(const LoopVariableMistake& rhs) const;
};

// Luwu Enums (rfcs/nested-declarations.md): an `implements` or `needs` entry naming an enum from outside
// its variants. Only the variants declared in its body implement it.
struct EnumImplemented
{
    // the class or trait whose list has the entry, and whether it's a trait
    Name user;
    bool userIsTrait = false;
    Name enumName;

    bool operator==(const EnumImplemented& rhs) const;
};

// Luwu Tags (rfcs/tags.md): a comparison that can't match. The tag is new each time its function or loop body runs and the
// other value was made by another run. The compiler refuses it too.
struct UnsharedTagComparison
{
    TagIdentityProblem problem;

    bool operator==(const UnsharedTagComparison& rhs) const;
};

// Luwu Classes (rfcs/classes): a class's or trait's value annotated as `typeof(Cat)` instead of `class<Cat>` or `trait<Cat>`
struct ClassTypeofSpelling
{
    std::string className;
    bool isTrait = false;
    // the `typeof` as written
    std::string written;
    // whether `className` names the type here: an imported class or a shadowed name has no bare spelling
    bool nameable = false;

    bool operator==(const ClassTypeofSpelling& rhs) const;
};

// Luwu Push and Pop Operators (rfcs/push-pop-operators.md): a metamethod written without `self`, whose first parameter's
// type can't hold the table it gets. Reported at that parameter.
struct MetamethodMissingSelf
{
    std::string metamethod;
    std::string parameter;

    bool operator==(const MetamethodMissingSelf& rhs) const;
};

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `x is C` where no value of x's type can be a C.
struct ImpossiblePattern
{
    // the value and the class as the message calls them, quoted when they have a name
    std::string value;
    std::string className;
    TypeId valueType = nullptr;
    // `Ok` or `Err` tested on a value that isn't a result: the call it comes from is probably missing its `try`
    bool missingTry = false;

    bool operator==(const ImpossiblePattern& rhs) const;
};

// Luwu Traits (rfcs/classes/traits.md): a scoped field given a value in a class or trait with the wrong modifier.
struct ScopedFieldPlacement
{
    std::string traitName;
    std::string field;
    std::string className;
    // where the trait puts it: `objects`, `static` or `shared` (Placement::ofScopedField)
    Placement placement;

    bool operator==(const ScopedFieldPlacement& rhs) const;
};

// Luwu class reflection (rfcs/classes): `member:is(...)` asked for two words that no member can have together
struct ContradictoryMemberWords
{
    std::string first;
    std::string second;

    bool operator==(const ContradictoryMemberWords& rhs) const;
};

// Luwu Traits (rfcs/classes/traits.md): an `implements`/`needs` entry whose type arguments grow without end
// (`trait T<X> needs U<T<{X}>>`).
struct ExpandingTraitEntry
{
    // the class or trait that has the entry
    std::string name;
    bool isTrait = false;
    // the text of the entry, minus its trait arguments
    std::string entry;
    // the type parameter that is wrapped deeper each time around
    std::string param;

    bool operator==(const ExpandingTraitEntry& rhs) const;
};

// Luwu Traits (rfcs/classes/traits.md): a class that leaves out a trait with parameters that one of its traits needs.
// Only the class can pass the arguments.
struct UnlistedNeededTrait
{
    std::string className;
    // the trait that has parameters
    std::string traitName;
    // the trait that needs it
    std::string neededBy;

    bool operator==(const UnlistedNeededTrait& rhs) const;
};

// Luwu: a remark on code that an error elsewhere explains. It isn't an error (it changes no error count), so it is kept
// in `Module::notes`; editors show it less prominently.
struct DiagnosticNote
{
    Location location;
    std::string message;
    // The error it's about
    std::optional<Location> origin;
};

// What the error and the note on a use of the local `name` say when it has no type. `origin` is the error behind it.
std::string noTypeNote(const std::string& name, std::optional<Location> origin);

// Luwu: in a function whose return type is inferred, the one `return` whose values differ from what all its other
// returns agree on. It is most likely a mistake rather than a value the function means to return.
struct InconsistentReturn
{
    size_t otherReturns;
    TypePackId othersReturn;
    TypePackId returned;

    bool operator==(const InconsistentReturn& rhs) const;
};

// Luwu doc references: code in a doc comment that doesn't parse, or isn't allowed there (`[f = function() end]`). Its own
// kind rather than a SyntaxError: the module itself parsed and runs, and nothing should mistake this for a broken file.
struct DocSyntaxError
{
    std::string message;

    bool operator==(const DocSyntaxError& rhs) const;
};

// Luwu Destructuring (rfcs/destructuring.md): a positional pattern `.(a, b)` on an object of a class without a primary
// constructor, or past the constructor's last parameter. Both raise at runtime.
struct PositionalDestructuring
{
    // The class read from, or the printed type of a value that isn't an object (`notObject`)
    Name className;
    // The position read, 0 for the first
    size_t position = 0;
    // The fields objects of the class read by position, position 1 first, "" for a position they skip. Unset when the
    // class has no positions.
    std::optional<std::vector<Name>> positions;
    // Only objects have positions: `className` is the type of something else, a table say
    bool notObject = false;
    // An element of a positional pattern rather than `x.1`
    bool inPattern = false;
    // Luwu bundles: the number of values of the bundle read past its end, whose type `className` is
    std::optional<size_t> bundleSize;
    // `className` is `unknown` or one option of a union with positions: the value needs narrowing, not indexing
    bool needsNarrowing = false;
    // The value read from as written (`v.type`), empty when it isn't a read path
    std::string valueName;
    // Luwu Tags (rfcs/tags.md): `x.0` on an object, whose positions start at `.1`
    bool zeroOnObject = false;
    // Luwu Tags (rfcs/tags.md): `x.1` or a later position on a tag, whose one field is `.0`
    bool positionOnTag = false;

    bool operator==(const PositionalDestructuring& rhs) const;
};

// Luwu Destructuring (rfcs/destructuring.md): a `.{ * }` pattern always raises. Reported at the `.{ * }`.
struct GlobDestructure
{
    enum Shape
    {
        // `pattern` has the names
        Names,
        // An array, whose length its type doesn't say
        Array,
        // Nothing to read: `detail` is what the value is, like `nil`
        Nothing,
        // `detail` is why its names aren't known
        Unlistable,
    };

    Shape shape = Unlistable;
    GlobSource source;
    GlobPattern pattern;
    std::string detail;

    // The pattern to write in place of the whole pattern, or of only the `*` when `pattern.inPlaceOfStar`. Empty when there
    // is none. toString(GlobPattern) writes one with fewer bindings.
    std::string replacement() const;

    bool operator==(const GlobDestructure& rhs) const;
};

struct PropertyAccessViolation
{
    TypeId table;
    Name key;

    enum
    {
        CannotRead,
        CannotWrite
    } context;

    bool operator==(const PropertyAccessViolation& rhs) const;
};

// Luwu Classes (rfcs/classes): assigning to a `const` member of a class from outside of that class's
// own `__init` constructor.
struct ConstPropertyAssignment
{
    TypeId table;
    Name key;
    // the class that declares the field, which may be an ancestor of `table`'s class
    Name className;

    bool operator==(const ConstPropertyAssignment& rhs) const;
};

struct CheckedFunctionIncorrectArgs
{
    std::string functionName;
    size_t expected;
    size_t actual;
    bool operator==(const CheckedFunctionIncorrectArgs& rhs) const;
};

struct CannotAssignToNever
{
    // type of the rvalue being assigned
    TypeId rhsType;

    // Originating type.
    std::vector<TypeId> cause;

    enum class Reason
    {
        // when assigning to a property in a union of tables, the properties type
        // is narrowed to the intersection of its type in each variant.
        PropertyNarrowed,
    };

    Reason reason;

    bool operator==(const CannotAssignToNever& rhs) const;
};

struct UnexpectedTypeInSubtyping
{
    TypeId ty;

    bool operator==(const UnexpectedTypeInSubtyping& rhs) const;
};

struct UnexpectedTypePackInSubtyping
{
    TypePackId tp;

    bool operator==(const UnexpectedTypePackInSubtyping& rhs) const;
};

struct UserDefinedTypeFunctionError
{
    std::string message;

    bool operator==(const UserDefinedTypeFunctionError& rhs) const;
};

struct BuiltInTypeFunctionError
{
    TypeFunctionError error;

    bool operator==(const BuiltInTypeFunctionError& rhs) const;
};

struct ReservedIdentifier
{
    std::string name;

    bool operator==(const ReservedIdentifier& rhs) const;
};

struct UnexpectedArrayLikeTableItem
{
    bool operator==(const UnexpectedArrayLikeTableItem&) const
    {
        return true;
    }
};

struct CannotCheckDynamicStringFormatCalls
{
    bool operator==(const CannotCheckDynamicStringFormatCalls&) const
    {
        return true;
    }
};

// Error during subtyping when the number of generic types between compared types does not match
struct GenericTypeCountMismatch
{
    size_t subTyGenericCount;
    size_t superTyGenericCount;

    bool operator==(const GenericTypeCountMismatch& rhs) const;
};

// Error during subtyping when the number of generic type packs between compared types does not match
struct GenericTypePackCountMismatch
{
    size_t subTyGenericPackCount;
    size_t superTyGenericPackCount;

    bool operator==(const GenericTypePackCountMismatch& rhs) const;
};

// Error during subtyping when the number of generic type packs between compared types does not match
struct MultipleNonviableOverloads
{
    size_t attemptedArgCount;

    // Luwu (helpful subtyping errors): the function called, as the code names it (empty when it has no name), and every
    // overload's signature, listed by number in the one error. Upstream reports the list as a second error,
    // "Available overloads: ...", all on one line.
    std::string callee;
    std::vector<std::string> overloads;
    // The arguments as a parameter list, `("chat", (message: number) -> ())`. Empty when they weren't recorded.
    std::string arguments;

    bool operator==(const MultipleNonviableOverloads& rhs) const;
};

// Luwu (helpful subtyping errors): overloads one per line, numbered as an explanation numbers them: `  • #2 '(sig)'`.
std::string numberedOverloads(const std::vector<std::string>& signatures);

// Error where a type alias violates the recursive restraint, ie when a type alias T<A> has T with different arguments on the RHS.
struct RecursiveRestraintViolation
{
    bool operator==(const RecursiveRestraintViolation& rhs) const
    {
        return true;
    }
};

// Error during subtyping when the inferred bounds of a generic type are incompatible
struct GenericBoundsMismatch
{
    std::string genericName;
    std::vector<TypeId> lowerBounds;
    std::vector<TypeId> upperBounds;

    GenericBoundsMismatch(std::string genericName, TypeIds lowerBoundSet, TypeIds upperBoundSet);

    bool operator==(const GenericBoundsMismatch& rhs) const;
};

// Used `f<<T>>` where f is not a function
struct InstantiateGenericsOnNonFunction
{
    enum class InterestingEdgeCase
    {
        None,
        MetatableCall,
        Intersection,
    };

    InterestingEdgeCase interestingEdgeCase;

    bool operator==(const InstantiateGenericsOnNonFunction&) const;
};

// Provided too many generics inside `f<<T>>`
struct TypeInstantiationCountMismatch
{
    std::optional<std::string> functionName;
    TypeId functionType;

    size_t providedTypes = 0;
    size_t maximumTypes = 0;

    size_t providedTypePacks = 0;
    size_t maximumTypePacks = 0;

    bool operator==(const TypeInstantiationCountMismatch&) const;
};

// Error when referencing a type function without providing explicit generics.
//
//  type function create_table_with_key()
//      local tbl = types.newtable()
//      tbl:setproperty(types.singleton "key", types.unionof(types.string, types.singleton(nil)))
//      return tbl
//  end
//  local a: create_table_with_key = {}
//           ^^^^^^^^^^^^^^^^^^^^^ This should have `<>` at the end.
//
struct UnappliedTypeFunction
{
    bool operator==(const UnappliedTypeFunction& rhs) const;
};

// Luwu Negation Types: a generic was negated outside of a type alias's parameters.
//
//  local function f<T>(x: ~T) end
//                         ^^ `T` could be a table or a function
//
struct CannotNegateGeneric
{
    TypeId generic;

    bool operator==(const CannotNegateGeneric& rhs) const;
};

// Error when we have an ambiguous overload and cannot determine the correct
// function call.
//
//  local f: ((number | string) -> "one") & ((number | boolean) -> "two")
//  local g = f(42)
//            ^^^^^ We cannot determine the correct call here
struct AmbiguousFunctionCall
{
    TypeId function;
    TypePackId arguments;

    bool operator==(const AmbiguousFunctionCall& rhs) const;
};

using TypeErrorData = Variant<
    TypeMismatch,
    UnknownSymbol,
    UnknownProperty,
    NotATable,
    CannotExtendTable,
    CannotCompareUnrelatedTypes,
    OnlyTablesCanHaveMethods,
    DuplicateTypeDefinition,
    CountMismatch,
    FunctionDoesNotTakeSelf,
    FunctionRequiresSelf,
    OccursCheckFailed,
    UnknownRequire,
    IncorrectGenericParameterCount,
    SyntaxError,
    CodeTooComplex,
    UnificationTooComplex,
    UnknownPropButFoundLikeProp,
    GenericError,
    InternalError,
    ConstraintSolvingIncompleteError,
    CannotCallNonFunction,
    ExtraInformation,
    DeprecatedApiUsed,
    ModuleHasCyclicDependency,
    IllegalRequire,
    FunctionExitsWithoutReturning,
    DuplicateGenericParameter,
    CannotAssignToNever,
    CannotInferBinaryOperation,
    MissingProperties,
    SwappedGenericTypeParameter,
    OptionalValueAccess,
    MissingUnionProperty,
    PrivatePropertyAccess,
    ConstPropertyAssignment,
    PrivateConstructorAccess,
    UninitializableClassField,
    UnusableClass,
    TypesAreUnrelated,
    NormalizationTooComplex,
    TypePackMismatch,
    DynamicPropertyLookupOnExternTypesUnsafe,
    UninhabitedTypeFunction,
    UninhabitedTypePackFunction,
    WhereClauseNeeded,
    PackWhereClauseNeeded,
    CheckedFunctionCallError,
    NonStrictFunctionDefinitionError,
    PropertyAccessViolation,
    CheckedFunctionIncorrectArgs,
    UnexpectedTypeInSubtyping,
    UnexpectedTypePackInSubtyping,
    ExplicitFunctionAnnotationRecommended,
    UserDefinedTypeFunctionError,
    BuiltInTypeFunctionError,
    ReservedIdentifier,
    UnexpectedArrayLikeTableItem,
    CannotCheckDynamicStringFormatCalls,
    GenericTypeCountMismatch,
    GenericTypePackCountMismatch,
    MultipleNonviableOverloads,
    RecursiveRestraintViolation,
    GenericBoundsMismatch,
    UnappliedTypeFunction,
    CannotNegateGeneric,
    InstantiateGenericsOnNonFunction,
    TypeInstantiationCountMismatch,
    AmbiguousFunctionCall,
    UninstantiableClass,
    ConstructorReadByName,
    Typo,
    UnreachableCodeUse,
    NoTypeUse,
    DocSyntaxError,
    InconsistentReturn,
    PositionalDestructuring,
    LuaIntegerUse,
    GlobDestructure,
    LoopVariableMistake,
    EnumImplemented,
    UnsharedTagComparison,
    ClassTypeofSpelling,
    ScopedFieldPlacement,
    MetamethodMissingSelf,
    ImpossiblePattern,
    ContradictoryMemberWords,
    ExpandingTraitEntry,
    UnlistedNeededTrait>;

struct TypeErrorSummary
{
    Location location;
    ModuleName moduleName;
    int code;

    TypeErrorSummary(const Location& location, const ModuleName& moduleName, int code)
        : location(location)
        , moduleName(moduleName)
        , code(code)
    {
    }
};

struct TypeError
{
    Location location;
    ModuleName moduleName;
    TypeErrorData data;
    // Luwu doc references: reported on code in a doc comment (`[fs.file.raed]`), which the module doesn't run. Tools
    // label these apart from errors in the code (`DocTypeError`, `DocSyntaxError`).
    bool inDocComment = false;

    static int minCode();
    int code() const;

    TypeError() = default;

    TypeError(const Location& location, const ModuleName& moduleName, const TypeErrorData& data)
        : location(location)
        , moduleName(moduleName)
        , data(data)
    {
    }

    TypeError(const Location& location, const TypeErrorData& data)
        : TypeError(location, {}, data)
    {
    }

    bool operator==(const TypeError& rhs) const;

    TypeErrorSummary summary() const;
};

template<typename T>
const T* get(const TypeError& e)
{
    return get_if<T>(&e.data);
}

template<typename T>
T* get(TypeError& e)
{
    return get_if<T>(&e.data);
}

using ErrorVec = std::vector<TypeError>;

struct TypeErrorToStringOptions
{
    FileResolver* fileResolver = nullptr;
};

std::string toString(const TypeError& error);
std::string toString(const TypeError& error, TypeErrorToStringOptions options);

// Luwu (helpful subtyping errors): whether `error` reports a misspelling, so tools can label it "Typo" rather than
// "TypeError". A misspelled name is an `UnknownSymbol` (its quick fixes need that), and every other typo a `Typo`.
bool isTypo(const TypeError& error);

// Luwu (helpful subtyping errors): what every typo says, whichever error carries it
std::string typoMessage(const std::string& written, const std::string& meant);

bool containsParseErrorName(const TypeError& error);

// Copy any types named in the error into destArena.
void copyErrors(ErrorVec& errors, struct TypeArena& destArena, NotNull<BuiltinTypes> builtinTypes);

// Internal Compiler Error
struct InternalErrorReporter
{
    std::function<void(const char*)> onInternalError;
    std::string moduleName;

    [[noreturn]] void ice(const std::string& message, const Location& location) const;
    [[noreturn]] void ice(const std::string& message) const;
};

class InternalCompilerError : public std::exception
{
public:
    explicit InternalCompilerError(const std::string& message)
        : message(message)
    {
    }
    explicit InternalCompilerError(const std::string& message, const std::string& moduleName)
        : message(message)
        , moduleName(moduleName)
    {
    }
    explicit InternalCompilerError(const std::string& message, const std::string& moduleName, const Location& location)
        : message(message)
        , moduleName(moduleName)
        , location(location)
    {
    }
    const char* what() const throw() override;

    const std::string message;
    const std::optional<std::string> moduleName;
    const std::optional<Location> location;
};

} // namespace Luau
