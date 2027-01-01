// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
// The part of the parser that reads declarations: classes, traits, their members, and `declare` statements
#include "ParserInternal.h"

#include "Luau/ClassMemberNames.h"
#include "Luau/Common.h"
#include "Luau/Helpifier.h"
#include "Luau/StringUtils.h"

#include <algorithm>
#include <unordered_set>

#include <string.h>

LUAU_FASTFLAG(DebugLuwuNamelessFields)
LUAU_FASTFLAG(DebugLuwuClassesInFunctions)
LUAU_FASTFLAG(DebugLuwuNestedDeclarations)
LUAU_FASTFLAG(DebugLuwuTags)
LUAU_FASTFLAG(LuauAllowGlobalDeclarationToBeCalledClass)
LUAU_FASTFLAG(LuauCstAttr)
LUAU_FASTFLAG(LuwuAttributesEverywhere)
LUAU_FASTFLAG(LuwuClasses)
LUAU_FASTFLAG(LuwuDeclareStatements)
LUAU_FASTFLAG(LuwuExternTypeGenericMethods)
LUAU_FASTFLAG(LuwuGenericNominals)
LUAU_FASTFLAG(LuwuTraits)
LUAU_FASTINT(LuauRecursionLimit)

namespace Luau
{

namespace
{

// Luwu Enums (rfcs/nested-declarations.md): `enum Name`, a trait that only the variants declared in its body implement
const LuwuFeature kEnumsFeature{"enums", /* plural= */ true, "DebugLuwuNestedDeclarations"};

const LuwuFeature kTagsFeature{"tags", /* plural= */ true, "DebugLuwuTags"};

// Luwu Classes (rfcs/classes): a class, trait, enum, or `with` body below the top level of the file
const LuwuFeature kBlockClassesFeature{"classes in blocks and functions", /* plural= */ true, "DebugLuwuClassesInFunctions"};

const LuwuFeature kTraitsFeature{"traits", /* plural= */ true, "LuwuTraits"};

// Luwu Declare Statements (rfcs/declare-statements.md): outside definition files, `declare` is only allowed where it
// visibly applies to the whole file.
const char* const kDeclarationPlacementError =
    "'declare' applies to the whole file, so it must be at the top level of the file or in a 'do' block there";

// Luwu Declare Statements (rfcs/declare-statements.md): a declared value belongs to its file; values shared by
// several files come from a definitions file. Only extern types are exported, like `export type`.
const char* const kDeclareExportValueError =
    "'export declare' exports extern types only; to declare a global for several files, use a definitions file";

// Luwu Declare Statements (rfcs/declare-statements.md): `declare class Foo` declares the global `Foo`, and globals
// can't be exported. The class's type can be.
const char* const kDeclareExportClassError = "Globals can't be exported; to export the type, write 'export %s type %s'";

// Luwu: upstream's legacy `declare class` declares an extern type; in Luwu it is a class or nothing.
const char* const kLegacyDeclareClassError = "In Luwu, 'declare class' does not declare an extern type; write 'declare extern type' instead";

const char* const kDeclareClassTypeError =
    "Write 'class type %s' for the type alone, or 'declare class %s' for the class and its type: 'declare' declares a value";

const char* const kDeclareTraitTypeError =
    "Write '%s type %s' for the type alone, or 'declare %s %s' for the %s and its type: 'declare' declares a value";

// `export class type Name` is how an exported type alone is written, so only `declare` is in the way
const char* const kExportDeclareClassTypeError = "Remove 'declare' to export the type alone: write 'export class type %s'";

const char* const kExportDeclareTraitTypeError = "Remove 'declare' to export the type alone: write 'export %s type %s'";

const char* const kDeclareExportOrderError = "'export' goes before 'declare': write 'export declare'";

const char* const kOpenClassError = "Remove 'open' here: 'open class' is an upstream Luau feature for inheritance, not a Luwu feature";

// Luwu Classes (rfcs/classes): class members may not be named after the keywords that appear in the
// class header or in front of a member. This keeps those positions unambiguous, and leaves room to give
// these words meaning there later without breaking existing code.
const std::unordered_set<std::string> DISALLOWED_CLASS_MEMBER_NAMES{
    "class",
    "public",
    "private",
    "const",
    "extends",
    "implements",
};

// Luwu Traits (rfcs/classes/traits.md): the word of an `inherit(...)` pattern that `text` spells, or nullptr
const PlacementWord* findEnabledPlacementWord(const char* text)
{
    const PlacementWord* word = findPlacementWord(text);
    return word && isPlacementWordEnabled(*word) ? word : nullptr;
}

// Luwu Traits (rfcs/classes/traits.md): whether a name written where `inherit(` would be is likely `inherit` misspelled:
// `inherits(own)`, `inheirt(own)`
bool isInheritMisspelling(const char* name)
{
    size_t length = strlen(name);
    bool closeInLength = length >= 5 && length <= 9;
    return closeInLength && strncmp(name, "inh", 3) == 0 && strcmp(name, "inherit") != 0;
}

// Luwu Traits (rfcs/classes/traits.md): whether `name` is the start of an `inherit(...)` word, which is still being typed
bool isClassInheritWordPrefix(const char* name)
{
    for (PlacementWord word : kPlacementWords)
        if (isPlacementWordEnabled(word) && strncmp(toString(word), name, strlen(name)) == 0)
            return true;

    return false;
}

const char* classExpectTargetText(AstClassExpectTarget target)
{
    return target == AstClassExpectTarget::Trait ? "trait to implement" : "class to implement";
}

const char* const kConstFunctionError = "Functions in a %s are always const; remove 'const' here";

const char* const kLocalMemberError = "Remove 'local' here: a %s's members aren't local variables";

const char* const kClassModifierOrder =
    "expect, 'class to implement' or 'trait to implement', public or private, variant or associated, scoped, shared, static or own, final, "
    "const, position(n)";

// Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): LOP_GETPOSITIONAL's operand
// holds position - 1 in 8 bits, and its last value is `.0` (LBC_POSITION_ZERO)
constexpr unsigned kMaxClassPosition = 254;

// Only ask this from a position that is unambiguously a field or a function, so the caller's message
// can say which one it is.
bool isDisallowedClassMemberName(const AstName& name)
{
    return name.value != nullptr && DISALLOWED_CLASS_MEMBER_NAMES.count(name.value) > 0;
}

} // namespace

void Parser::reportModifierOnParameter(const Location& location, const char* parameter, const std::string& modifier)
{
    report(location, "'%s' is a parameter, so it's a field of each object and can't be '%s'", parameter, modifier.c_str());
}

// Luwu Classes (rfcs/classes): parse the parameter list of a class's primary constructor, e.g. the
// `(name: string, age = 0)` of `class Cat(name: string, age = 0)`. Each parameter also declares a field
// of the same name, public and mutable unless qualified. The list is compiled into a synthesized `__init`.
LUAU_NOINLINE void Parser::skipRestOfClassParameter()
{
    unsigned int line = lexer.previousLocation().end.line;
    int brackets = 0;
    int angles = 0;

    while (lexer.current().location.begin.line == line)
    {
        Lexeme::Type type = lexer.current().type;
        if (type == Lexeme::Eof || type == Lexeme::ReservedEnd || (type == ')' && brackets == 0))
            return;
        // a comma in `Option<A, B>` separates type arguments
        if (type == ',' && brackets == 0 && angles == 0)
            return;

        if (type == '(' || type == '{' || type == '[')
            brackets++;
        else if ((type == ')' || type == '}' || type == ']') && brackets > 0)
            brackets--;
        else if (type == '<')
            angles++;
        else if (type == '>' && angles > 0)
            angles--;

        nextLexeme();
    }
}

// The access specifier written on a member or a constructor parameter, and an empty string without one
static const char* specifierText(const std::optional<Location>& specifierLocation, AstClassMemberVisibility visibility)
{
    if (!specifierLocation)
        return "";
    return visibility == AstClassMemberVisibility::Private ? "private" : "public";
}

LUAU_NOINLINE AstClassPrimaryConstructor* Parser::parseClassPrimaryConstructor(
    const std::optional<Location>& qualifierLocation,
    AstClassMemberVisibility visibility,
    bool declared,
    bool isTrait,
    const char* kind
)
{
    LUAU_ASSERT(FFlag::LuwuClasses);
    misplacedTypes.atParameters.clear();
    // Luwu Traits (rfcs/classes/traits.md): a trait's parameter list is parsed by this function too
    const char* listName = isTrait ? "A trait's parameter list" : "A class's primary constructor";

    Lexeme matchParen = lexer.current();
    Location start = lexer.current().location;
    expectAndConsume('(', "class primary constructor");

    TempVector<Binding> args(scratchBinding);
    TempVector<AstClassPrimaryConstructorParamQualifiers> argQualifiers(scratchClassParamQualifiers);
    DenseHashSet<AstName> argNames{{}};

    // The parameters and their default values are compiled into the class's synthesized `__init`,
    // which is one function scope deeper than the class declaration. Parse them at that depth, so
    // references to outer locals are marked as upvalues. Field default values do the same
    // dummyFunction push.
    static Function dummyFunction;
    functionStack.emplace_back(dummyFunction);
    functionStack.back().defaultValue = true;

    bool reportedUnclosed = false;

    while (lexer.current().type != ')')
    {
        size_t errorsBefore = parseErrors.size();

        if (lexer.current().type == Lexeme::Dot3)
        {
            report(lexer.current().location, "%s cannot be variadic", listName);
            nextLexeme();
        }
        else
        {
            // Luwu Classes (rfcs/classes): a parameter may carry the access specifier and `const`
            // modifier of the field it declares, Kotlin-style:
            // `class SshKey private (public const public_key: string, private const private_key: string)`.
            //
            // `public`, `private` and `const` only count as qualifiers when another name follows them.
            // A parameter named just `public` is read as a parameter name, and then rejected below
            // because fields can't be named after those keywords.
            AstClassPrimaryConstructorParamQualifiers qualifiers;

            // A parameter's attributes may be written on either side of its access specifier, the
            // same rule class members follow, so `@deprecated public x` and `public @deprecated x`
            // both read naturally. parseBinding picks up the ones written after it.
            AstArray<AstAttr*> attributesBeforeQualifier{nullptr, 0};
            if (FFlag::LuwuAttributesEverywhere && attributesFollow())
                attributesBeforeQualifier = parseAttributes(AstAttr::Context::Parameter);

            // A qualifier is only a qualifier when a parameter follows it, and an attribute can only
            // introduce one.
            // Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): a numerical
            // field's name is a number, `public 1: Node`
            auto qualifierIntroducesParam = [&]()
            {
                Lexeme::Type next = lexer.lookahead().type;
                return next == Lexeme::Name || numericalFieldNameFollows(lexer.lookahead()) ||
                       (FFlag::LuwuAttributesEverywhere && (next == Lexeme::Attribute || next == Lexeme::AttributeOpen));
            };

            // `const public x` is the wrong order; the modifier follows the access specifier.
            if (lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == "const" && lexer.lookahead().type == Lexeme::Name &&
                (AstName(lexer.lookahead().name) == "public" || AstName(lexer.lookahead().name) == "private"))
            {
                Location misplacedConst = lexer.current().location;
                const Lexeme& specifier = lexer.lookahead();
                report(misplacedConst, "The 'const' modifier must come after the access specifier, e.g. '%s const'", specifier.name);
                addEditToReported(misplacedConst, Location(misplacedConst, specifier.location), format("%s const", specifier.name));
                nextLexeme(); // skip the misplaced 'const' and let the access specifier parse normally
            }

            const bool isAccessSpecifier = lexer.current().type == Lexeme::Name && qualifierIntroducesParam() &&
                                           (AstName(lexer.current().name) == "public" || AstName(lexer.current().name) == "private");
            if (isAccessSpecifier)
            {
                qualifiers.qualifierLocation = lexer.current().location;

                if (AstName(lexer.current().name) == "private")
                    qualifiers.visibility = AstClassMemberVisibility::Private;

                nextLexeme();

                // `public @deprecated const x` -- between the access specifier and the `const`
                // modifier is still the specifier's side, which is where a class field accepts it too.
                if (FFlag::LuwuAttributesEverywhere && attributesFollow())
                {
                    AstArray<AstAttr*> afterQualifier = parseAttributes(AstAttr::Context::Parameter);
                    attributesBeforeQualifier = concatAttributes(attributesBeforeQualifier, afterQualifier);
                }
            }

            const bool isConstModifier =
                lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == "const" && qualifierIntroducesParam();
            if (isConstModifier)
            {
                qualifiers.constLocation = lexer.current().location;
                qualifiers.isConst = true;
                nextLexeme();
            }

            // Luwu Traits (rfcs/classes/traits.md): a placement written on a parameter, `static name` or `inherit(own) name`.
            // A parameter is a field of each object, so the placement is reported and dropped.
            if (traitsEnabled() && lexer.current().type == Lexeme::Name)
            {
                AstName word(lexer.current().name);
                const Lexeme& after = lexer.lookahead();
                bool afterOnLine = after.location.begin.line == lexer.current().location.begin.line;
                bool inheritFollows = word == "inherit" && after.type == '(' && afterOnLine;
                bool placementFollows = (findPlacementKeyword(word.value) != PlacementKeyword::None || word == "scoped") && after.type == Lexeme::Name;

                if (inheritFollows || placementFollows)
                {
                    Location modifierLocation = lexer.current().location;
                    std::string text = word.value;

                    if (inheritFollows)
                    {
                        AstClassInheritPattern* pattern = parseClassInheritPattern(isTrait);
                        modifierLocation = pattern->location;
                        text = classInheritPatternText(*pattern);
                    }
                    else
                    {
                        nextLexeme();
                    }

                    const char* paramName = lexer.current().type == Lexeme::Name ? lexer.current().name : "this";
                    reportModifierOnParameter(modifierLocation, paramName, text);
                }
            }

            // Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): `position(n) name`
            bool abandonedParam = false;
            if (classPositionFollows())
            {
                size_t errorsBefore = parseErrors.size();
                qualifiers.positionModifier = parseClassPositionModifier();

                // its classes have their own constructors and positions
                if (isTrait)
                {
                    Location written = qualifiers.positionModifier->location;
                    report(written, "Remove 'position(n)': a trait's parameters have no positions");
                    addEditToReported(written, written, "");
                    qualifiers.positionModifier = std::nullopt;
                }

                // the parameter may not be typed yet
                bool paramFollows = lexer.current().type == Lexeme::Name || numericalFieldNameFollows(lexer.current());
                if (!paramFollows && parseErrors.size() == errorsBefore)
                    report(lexer.current().location, "Expected a parameter after 'position(n)', got %s", lexer.current().toString().c_str());
                abandonedParam = !paramFollows;
            }

            if (!abandonedParam)
            {
                // a primary constructor's parameters are function parameters that happen to belong to a
                // class, so their defaults ride on the same flag function parameter defaults do
                TypeDeclarationSite parameterSite;
                parameterSite.kind = TypeDeclarationSite::Kind::ConstructorParameter;
                parameterSite.bodyKind = kind;
                parameterSite.specifier = specifierText(qualifiers.qualifierLocation, qualifiers.visibility);
                TypeDeclarationSiteGuard site(*this, parameterSite);
                std::optional<Binding> parsed;

                // Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): a numerical field
                // (`public 1: Node`) needs its access specifier, so the list reads as parameters
                if (!declared && numericalFieldNameFollows(lexer.current()))
                {
                    Name name = parseClassNumericalFieldName(qualifiers.positionModifier);
                    qualifiers.positionModifier = std::nullopt;

                    if (name.name != nameError && !qualifiers.qualifierLocation)
                        report(
                            name.location,
                            "Give the numerical field '%s' an access specifier, 'public %s' or 'private %s', to make it a parameter",
                            name.name.value,
                            name.name.value,
                            name.name.value
                        );

                    parsed = parseBindingAfterName(name, /* isConst= */ false, /* allowDefault= */ true, {});
                }
                else if (declared)
                    parsed = parseDeclaredClassBinding(qualifiers.declaredDefaultLocation);
                else
                    parsed = parseBinding(/* isConst= */ false, /* allowDefault= */ true, /* allowAttributes= */ true);

                Binding binding = *parsed;

                if (attributesBeforeQualifier.size > 0)
                {
                    if (binding.attributes.size > 0)
                    {
                        // Same rule, and same recovery, as a class member's: report it but keep both, so
                        // the parameter behaves as written.
                        report(
                            binding.attributes.data[0]->location,
                            "Attributes on a class member must all be written on the same side of the access specifier"
                        );
                    }

                    binding.attributes = concatAttributes(attributesBeforeQualifier, binding.attributes);
                }

                // Every parameter declares a field, so the keywords banned from field names are banned here
                // too (rfcs/classes).
                if (isDisallowedClassMemberName(binding.name.name))
                    report(binding.name.location, "Fields are not allowed to be named '%s'", binding.name.name.value);

                if (argNames.contains(binding.name.name))
                    report(binding.name.location, "Duplicate primary constructor parameter '%s'", binding.name.name.value);
                else
                    argNames.insert(binding.name.name);

                args.push_back(binding);
                argQualifiers.push_back(qualifiers);
            }
        }

        // A parameter with a mistake in it, like `x number`, is one error: the ones after it and the body still parse
        bool endsParameter = lexer.current().type == ',' || lexer.current().type == ')';
        bool alreadyReported = parseErrors.size() > errorsBefore;
        if (!endsParameter && (alreadyReported || continuesOnSameLine()))
        {
            if (!alreadyReported)
                expectMatchAndConsumeFail(static_cast<Lexeme::Type>(')'), matchParen);
            reportedUnclosed = true;
            skipRestOfClassParameter();
        }

        if (lexer.current().type != ',')
            break;

        reportedUnclosed = false;

        Location commaLocation = lexer.current().location;
        nextLexeme();

        // Parameters follow the same rules as function parameters, which do not allow a trailing
        // comma either -- but say so, rather than reporting a missing parameter name.
        if (lexer.current().type == ')')
        {
            report(commaLocation, "%s cannot have a trailing comma", listName);
            break;
        }
    }

    // The locals are created inside the dummy scope, so the synthesized `__init` sees them as its own
    // parameters. Then they go straight back out of scope. Only field initializer expressions can see
    // them, and those push them again (see pushClassPrimaryConstructorParams).
    unsigned int localsBegin = saveLocals();

    TempVector<AstLocal*> vars(scratchLocal);
    TempVector<AstExpr*> varsDefaults(scratchExpr);

    for (const Binding& binding : args)
    {
        vars.push_back(pushLocal(binding));
        varsDefaults.push_back(binding.defaultValue);
    }

    restoreLocals(localsBegin);
    functionStack.pop_back();

    Location end = lexer.current().location;
    if (lexer.current().type == ')' || !reportedUnclosed)
        expectMatchAndConsume(')', matchParen);

    AstClassPrimaryConstructor* primaryConstructor = allocator.alloc<AstClassPrimaryConstructor>();
    primaryConstructor->qualifierLocation = qualifierLocation;
    primaryConstructor->visibility = visibility;
    primaryConstructor->args = copy(vars);
    primaryConstructor->argsDefaults = copy(varsDefaults);
    primaryConstructor->argsQualifiers = copy(argQualifiers);

    // Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): positions in a parameter
    // list are all written or all implicit, so no reader has to work out what a parameter after `position(none)` gets
    if (classParametersWritePositions(*primaryConstructor))
    {
        for (size_t i = 0; i < primaryConstructor->args.size; ++i)
        {
            AstLocal* param = primaryConstructor->args.data[i];
            bool written = primaryConstructor->argsQualifiers.data[i].positionModifier || classNumericalFieldPosition(param->name);
            if (!written)
                report(
                    param->location,
                    "Add 'position(n)' or 'position(none)' to '%s': when one parameter has a position modifier, every parameter needs one",
                    param->name.value
                );
        }
    }
    primaryConstructor->argLocation = Location(start, end);

    return primaryConstructor;
}

bool Parser::traitsEnabled() const
{
    return FFlag::LuwuTraits && FFlag::LuwuClasses;
}

// Luwu Classes (rfcs/classes): does the current token in a class body start a statement rather than
// a member? A member is `name`, `name: T`, `name = expr` or a `function`. A statement keyword, a name
// followed by a call, index or comma, or a declaration (`class Name`, `trait Name`, `export ...`,
// `type Name`) means the class was never closed and we are now eating the code that follows it.
bool Parser::nestedClassDeclarationFollows()
{
    const Lexeme& current = lexer.current();
    const Lexeme& next = lexer.lookahead();
    if (current.type != Lexeme::Name || next.type != Lexeme::Name || next.location.begin.line != current.location.begin.line)
        return false;

    AstName word(current.name);
    bool tag = word == "tag" && FFlag::DebugLuwuTags;
    return word == "type" || word == "class" || ((word == "trait" || word == "enum") && traitsEnabled()) || tag;
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): `= class Name` or `= trait Name` in a class body, at the `=`
bool Parser::nestedClassKeywordFollowsEquals()
{
    const Lexeme& next = lexer.lookahead();
    if (lexer.current().type != '=' || next.type != Lexeme::Name)
        return false;

    AstName word(next.name);
    return word == "class" || ((word == "trait" || word == "enum") && traitsEnabled());
}

void Parser::markVariants(AstStatClass* cls)
{
    if (!cls->isTrait)
        return;

    // the first of `variant` and `associated` written in the body
    const char* wordWritten = nullptr;
    for (const AstClassNestedDeclaration& nested : cls->nestedDeclarations)
    {
        if (!wordWritten && (nested.variantLocation || nested.associatedLocation))
            wordWritten = nested.variantLocation ? "variant" : "associated";
    }

    // the entry names the outer trait by its path: `Outer.Inner`
    std::string path = cls->name->name.value;

    for (const AstClassNestedDeclaration& nested : cls->nestedDeclarations)
    {
        AstStatClass* variant = nested.classDecl;
        if (!variant)
            continue;

        bool saysWhich = nested.variantLocation || nested.associatedLocation;
        // one word goes before a whole `tag A, B` list
        if (wordWritten && !saysWhich && !variant->tagStatement.continuesList && !variant->tagStatement.isBody)
        {
            report(
                variant->keywordLocation,
                "Write 'variant' or 'associated' before %s '%s': %s '%s' writes '%s' on a declaration, so every class, trait, enum "
                "and tag in it says which it is",
                variant->kindName(),
                variant->declaredName(),
                cls->kindName(),
                cls->declaredName(),
                wordWritten
            );

            Position before = variant->keywordLocation.begin;
            for (const std::optional<Location>& modifier : {nested.placementLocation, nested.constLocation, variant->memberNameLocation})
            {
                if (modifier && modifier->begin < before)
                    before = modifier->begin;
            }
            addEditToReported(variant->keywordLocation, Location(before, before), "variant ");
            addEditToReported(variant->keywordLocation, Location(before, before), "associated ");
        }

        bool isVariant = nested.variantLocation || (cls->isEnum && !nested.associatedLocation);
        if (!isVariant)
            continue;

        Location location = nested.variantLocation ? *nested.variantLocation : variant->keywordLocation;
        AstArray<AstClassTraitRef>& refs = variant->isTrait ? variant->needs : variant->implements;

        // in a block, the enum or trait is read through its local
        AstExpr* trait = cls->isBlockScoped() ? allocator.alloc<AstExprLocal>(location, cls->name, /* upvalue= */ false) : nullptr;
        size_t partStart = 0;
        while (!cls->isBlockScoped() && partStart <= path.size())
        {
            size_t dot = path.find('.', partStart);
            size_t partEnd = dot == std::string::npos ? path.size() : dot;
            AstName part = names.getOrAdd(path.substr(partStart, partEnd - partStart).c_str());

            if (!trait)
                trait = allocator.alloc<AstExprGlobal>(location, part);
            else
                trait = allocator.alloc<AstExprIndexName>(location, trait, part, location, location.begin, '.');

            partStart = partEnd + 1;
        }

        AstClassTraitRef ref;
        ref.trait = trait;
        ref.location = location;
        ref.isVariantOf = true;

        AstClassTraitRef* entries = static_cast<AstClassTraitRef*>(allocator.allocate(sizeof(AstClassTraitRef) * (refs.size + 1)));
        new (entries) AstClassTraitRef(ref);
        std::uninitialized_copy(refs.begin(), refs.end(), entries + 1);
        refs = AstArray<AstClassTraitRef>{entries, refs.size + 1};
        variant->variantOf = cls;
    }
}

void Parser::reportEnumRefs(AstStatClass* root)
{
    std::vector<AstStatClass*> declarations{root};
    for (size_t i = 0; i < declarations.size(); ++i)
    {
        for (const AstClassNestedDeclaration& nested : declarations[i]->nestedDeclarations)
        {
            if (nested.classDecl)
                declarations.push_back(nested.classDecl);
        }
    }

    for (AstStatClass* decl : declarations)
    {
        const AstArray<AstClassTraitRef>& refs = decl->isTrait ? decl->needs : decl->implements;
        const char* verb = decl->isTrait ? "need" : "implement";

        const std::optional<Location>& list = decl->isTrait ? decl->needsLocation : decl->implementsLocation;

        for (size_t i = 0; i < refs.size; ++i)
        {
            const AstClassTraitRef& ref = refs.data[i];
            std::optional<std::string> named = ref.isVariantOf ? std::nullopt : spellMemberChain(ref.trait);
            if (const AstStatClass* outer = decl->variantOf; outer && named == outer->name->name.value)
            {
                report(
                    ref.trait->location,
                    "Remove '%s' from this list: a variant of %s '%s' %s it already",
                    outer->declaredName(),
                    outer->kindName(),
                    outer->declaredName(),
                    decl->isTrait ? "needs" : "implements"
                );

                // the entry with one of its commas, or the whole list when nothing else is in it
                bool isFirst = i == 0 || refs.data[i - 1].isVariantOf;
                Location entry = ref.location;
                if (i + 1 < refs.size)
                    entry.end = refs.data[i + 1].location.begin;
                else if (!isFirst)
                    entry.begin = refs.data[i - 1].location.end;
                else if (list)
                    entry.begin = list->begin;
                bool parenthesized = list && entry.begin == list->begin && sourceAt(Location(list->end, ref.location.begin)).find('(') != std::string::npos;
                if (!parenthesized)
                    addEditToReported(ref.trait->location, entry, "");
                continue;
            }

            auto sealed = std::find_if(
                declarations.begin(),
                declarations.end(),
                [&](AstStatClass* candidate)
                {
                    return named == candidate->name->name.value && candidate->isEnum;
                }
            );
            if (sealed == declarations.end())
                continue;

            const char* kind = (*sealed)->kindName();
            if (decl->outerClass == *sealed)
                report(
                    ref.trait->location,
                    "Make '%s' a variant instead: only the variants declared in %s '%s' can %s it",
                    decl->declaredName(),
                    kind,
                    (*sealed)->declaredName(),
                    verb
                );
            else
                report(
                    ref.trait->location,
                    "'%s' can't %s %s '%s': only the variants declared in its body can",
                    decl->declaredName(),
                    verb,
                    kind,
                    (*sealed)->declaredName()
                );
        }
    }
}

bool Parser::classBodyLooksLikeStatement(const Location& classStart)
{
    if (lexer.current().type == '(')
        return true;

    switch (lexer.current().type)
    {
    case Lexeme::ReservedLocal:
    case Lexeme::ReservedReturn:
    case Lexeme::ReservedIf:
    case Lexeme::ReservedFor:
    case Lexeme::ReservedWhile:
    case Lexeme::ReservedRepeat:
    case Lexeme::ReservedDo:
        return true;
    case Lexeme::Name:
        break;
    default:
        return false;
    }

    // `print(...)`, `t.field = x` and `a, b = 1, 2` can't be class members. `name:` is not in this
    // list on purpose: it starts a member's type annotation.
    Lexeme::Type next = lexer.lookahead().type;

    // Luwu Traits (rfcs/classes/traits.md): `inherit(own & classes)` is a member's placement, and so is a misspelling of it
    bool inheritWritten = AstName(lexer.current().name) == "inherit" || isInheritMisspelling(lexer.current().name);
    bool inheritPatternFollows = traitsEnabled() && inheritWritten && next == '(' &&
                                 lexer.lookahead().location.begin.line == lexer.current().location.begin.line;
    if (inheritPatternFollows)
        return false;

    // Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): `position(n)` too
    if (classPositionFollows())
        return false;

    if (next == '(' || next == '.' || next == ',' || next == '[')
        return true;

    // Two names on one line are never a member: a field named `trait` followed by another member would be on the
    // next line.
    bool nameFollowsOnSameLine = next == Lexeme::Name && lexer.lookahead().location.begin.line == lexer.current().location.begin.line;
    if (!nameFollowsOnSameLine)
        return false;

    AstName ident(lexer.current().name);

    // Luwu Nested Declarations (rfcs/nested-declarations.md): `type Name`, `class Name` and `trait Name` indented past the
    // class's declaration declare a member; one that isn't is the statement after a class missing its `end`
    bool indented = lexer.current().location.begin.column > classStart.begin.column;
    if (indented && nestedClassDeclarationFollows())
        return false;

    // Luwu Traits (rfcs/classes/traits.md): `class to implement` and `trait to implement` are a member's modifiers
    bool implementTargetFollows = (ident == "class" || ident == "trait") && AstName(lexer.lookahead().name) == "to";
    if (implementTargetFollows)
        return false;

    return ident == "class" || ident == "export" || ident == "type" || ((ident == "trait" || ident == "enum") && traitsEnabled());
}

// Luwu Traits (rfcs/classes/traits.md): the fix for `inherit(Animal)` or `inherit Animal` (`name`, after the `inherit` at
// `start`) written first in a body whose header lists no traits: the trait moves into the header as `implements Animal`
// (or `needs Animal`). There's no fix when code sits between the header and the pattern: one edit would delete it.
void Parser::addListTraitFix(const Lexeme& name, const Location& start, bool parenthesized, const char* listKeyword)
{
    if (!classBody || classBody->listsTraits || classBody->isTagBody)
        return;

    const Lexeme& after = lexer.lookahead();
    bool aloneInParens = !parenthesized || after.type == ')';
    if (!aloneInParens)
        return;

    size_t headerEnd = lexer.offsetOf(classBody->headerEnd);
    std::string_view between = lexer.source(headerEnd, lexer.offsetOf(start.begin));
    bool onlySpace = between.find_first_not_of(" \t\r\n") == std::string_view::npos;
    if (!onlySpace)
        return;

    Position patternEnd = parenthesized ? after.location.end : name.location.end;
    std::string written = std::string(listKeyword) + " " + name.name;
    addFixToReported(name.location, {"Write '" + written + "' after the name", Location(classBody->headerEnd, patternEnd), " " + written});
}

AstClassInheritPattern* Parser::parseClassInheritPattern(bool isTrait)
{
    Location start = lexer.current().location;
    nextLexeme(); // `inherit`, or a misspelling of it

    std::optional<MatchLexeme> open;
    std::optional<Location> openParenLocation;
    if (lexer.current().type == '(')
    {
        open = lexer.current();
        openParenLocation = lexer.current().location;
        nextLexeme();
    }

    std::vector<AstClassInheritWordAt> words;
    Placement placement;
    // `inherit Animal` or `inherit(Animal)`, which is reported instead of anything else about the pattern
    bool namedType = false;
    std::optional<Location> ampersand;
    Location end = openParenLocation ? *openParenLocation : start;

    // After an error inside the parentheses, the rest of them is skipped so the `)` still closes the pattern
    auto skipToCloseParen = [&]()
    {
        int depth = 0;
        while (lexer.current().type != Lexeme::Eof && lexer.current().location.begin.line == end.end.line)
        {
            if (lexer.current().type == ')' && depth == 0)
                break;
            if (lexer.current().type == '(')
                depth++;
            if (lexer.current().type == ')')
                depth--;

            end = lexer.current().location;
            nextLexeme();
        }
    };

    while (true)
    {
        const Lexeme& current = lexer.current();
        const PlacementWord* word = current.type == Lexeme::Name ? findEnabledPlacementWord(current.name) : nullptr;

        if (!word)
        {
            // Anything on a later line is code after a pattern still being typed: only the missing `)` is reported
            bool sameLine = current.location.begin.line == end.end.line;
            bool isName = current.type == Lexeme::Name;
            bool atLineEnd = lexer.lookahead().location.begin.line != current.location.begin.line;
            bool beingTyped = isName && isClassInheritWordPrefix(current.name) && atLineEnd;

            // `inherit(Animal)`: a trait to take members from, which `implements` (or a trait's `needs`) lists
            bool namesType = isName && isupper(static_cast<unsigned char>(current.name[0]));
            // `inherit(name: string)`, a parameter list
            Lexeme::Type next = lexer.lookahead().type;
            bool looksLikeParam = current.type == Lexeme::Dot3 || (isName && (next == ':' || next == ',' || next == '='));

            if (!sameLine || (!open && !namesType))
                break;

            // Luwu Tags (rfcs/tags.md): `tags` is a word only with tags on
            const char* wordList = FFlag::DebugLuwuTags ? "'own', 'classes', 'objects', 'traits' or 'tags'" : "'own', 'classes', 'objects' or 'traits'";

            if (current.type == ')' && words.empty())
                report(Location(start, current.location), "Write at least one of %s in 'inherit()'", wordList);
            else if (current.type == ')' && ampersand)
                report(current.location, "Expected %s after '&', got ')'", wordList);
            else if (current.type == ')')
                break;
            else if (namesType)
            {
                namedType = true;
                bool isTagBody = classBody && classBody->isTagBody;
                bool listsNeeds = isTrait && !isTagBody;
                const char* listKeyword = listsNeeds ? "needs" : "implements";
                const char* declarationName = classBody ? classBody->name.value : (isTrait ? "Trait" : "Class");
                // prose: user's wording
                // prose: quick fix added
                std::string message = format(
                    "Did you mean '%s %s %s'? The 'inherit' modifier %s one or more placement words %s separated by '&'",
                    declarationName,
                    listKeyword,
                    current.name,
                    listsNeeds ? "only accepts" : "is mostly for traits and enums and accepts",
                    wordList
                );
                Helpifier{options.analysisErrors}.appendTo(
                    message,
                    "Placement words",
                    {"Join placement words with '&' to say who reads a member, as in 'inherit(own & classes)'",
                     FFlag::DebugLuwuTags ? "'own' is the declaring class or trait, 'classes' are the classes implementing it, 'objects' are their "
                                            "objects, 'traits' are the traits that need it, and 'tags' are the tags implementing it"
                                          : "'own' is the declaring class or trait, 'classes' are the classes implementing it, 'objects' are their "
                                            "objects, and 'traits' are the traits that need it",
                     isTagBody    ? "A tag names the traits it implements after 'implements' in its header"
                     : listsNeeds ? "A trait names the traits it needs after 'needs' in its header"
                             : "A class names the traits it implements after 'implements' in its header"}
                );
                report(current.location, "%s", message.c_str());
                addListTraitFix(current, start, open.has_value(), listKeyword);
            }
            else if (looksLikeParam)
                report(current.location, "'inherit(...)' takes placement patterns, not parameters: write %s", wordList);
            else if (!beingTyped)
                report(current.location, "Expected %s in 'inherit(...)', got %s", wordList, current.toString().c_str());

            if (open)
            {
                skipToCloseParen();
            }
            else
            {
                // `inherit Animal`
                end = current.location;
                nextLexeme();
            }
            break;
        }

        if (placement.isPlacedOn(*word))
        {
            report(current.location, "Remove the second '%s'", toString(*word));
            addEditToReported(current.location, Location(words.back().location.end, current.location.end), "");
        }

        placement = placement | *word;
        words.push_back({*word, current.location, ampersand});
        end = current.location;
        ampersand = std::nullopt;
        nextLexeme();

        const Lexeme& separator = lexer.current();
        bool onLine = separator.location.begin.line == end.end.line;

        if (separator.type == '&')
        {
            ampersand = separator.location;
            end = separator.location;
            nextLexeme();
            continue;
        }

        // `inherit(own, classes)` or `inherit(own | classes)`, joined by something other than `&`
        bool wrongJoiner = separator.type == ',' || separator.type == '|' || separator.type == Lexeme::ReservedAnd ||
                           separator.type == Lexeme::ReservedOr || separator.type == '+';
        bool wordAfter = lexer.lookahead().type == Lexeme::Name && findEnabledPlacementWord(lexer.lookahead().name);
        if (onLine && wrongJoiner && wordAfter)
        {
            report(separator.location, "Write '&' instead of %s between the words of 'inherit(...)'", separator.toString().c_str());
            addEditToReported(separator.location, Location(end.end, separator.location.end), " &");
            ampersand = separator.location;
            end = separator.location;
            nextLexeme();
            continue;
        }

        // `inherit(own classes)`. A repeated word only gets the error for repeating it.
        const PlacementWord* next = separator.type == Lexeme::Name && onLine ? findEnabledPlacementWord(separator.name) : nullptr;
        if (next)
        {
            if (!placement.isPlacedOn(*next))
            {
                Location both(end, separator.location);
                report(both, "Write '&' between the words: '%s & %s'", toString(*word), toString(*next));
                addEditToReported(both, Location(end.end, end.end), " &");
            }
            continue;
        }

        break;
    }

    // `inherit function f()` or `inherit own & classes x`
    if (!open && !namedType)
    {
        std::string suggestion;
        if (!words.empty())
        {
            AstClassInheritPattern written;
            written.words = copy(words.data(), words.size());
            suggestion = classInheritPatternText(written);
        }
        else if (isTrait)
        {
            suggestion = "inherit(traits)";
        }

        if (suggestion.empty())
            report(Location(start, end), "This 'inherit' modifier is missing its placement patterns");
        else
        {
            Location written(start, end);
            // prose: quick fix added
            report(written, "This 'inherit' modifier is missing its placement patterns; did you mean '%s'", suggestion.c_str());
            addEditToReported(written, written, suggestion);
        }
    }

    std::optional<Location> closeParenLocation;
    if (open)
    {
        if (lexer.current().type == ')')
        {
            closeParenLocation = lexer.current().location;
            end = lexer.current().location;
        }
        expectMatchAndConsume(')', *open);
    }

    AstClassInheritPattern* pattern = allocator.alloc<AstClassInheritPattern>();
    pattern->location = Location(start, end);
    pattern->openParenLocation = openParenLocation;
    pattern->closeParenLocation = closeParenLocation;
    pattern->words = copy(words.data(), words.size());
    // Luwu Tags (rfcs/tags.md): without the word `tags`, `inherit(own & classes & objects)` is `shared`
    bool isShared = !FFlag::DebugLuwuTags && (placement | PlacementWord::Tags) == kSharedPlacement;
    pattern->placement = isShared ? kSharedPlacement : placement;
    return pattern;
}

void Parser::reportClassModifierOrder(const std::vector<WrittenClassModifier>& written)
{
    // The same modifier twice, or two that can't go together: `public private`, `shared static`
    for (size_t i = 0; i < written.size(); ++i)
    {
        for (size_t j = 0; j < i; ++j)
        {
            if (written[j].rank != written[i].rank)
                continue;

            if (strcmp(written[j].text, written[i].text) == 0)
                report(written[i].location, "Remove the second '%s'", written[i].text);
            else
                report(written[i].location, "Remove '%s': this member is already '%s'", written[i].text, written[j].text);
            addEditToReported(written[i].location, written[i].location, "");
            break;
        }
    }

    auto byRank = [](const WrittenClassModifier& a, const WrittenClassModifier& b)
    {
        return a.rank < b.rank;
    };

    if (std::is_sorted(written.begin(), written.end(), byRank))
        return;

    std::vector<WrittenClassModifier> ordered = written;
    std::stable_sort(ordered.begin(), ordered.end(), byRank);

    std::string text;
    std::string replacement;
    for (const WrittenClassModifier& modifier : ordered)
    {
        if (!text.empty())
        {
            text += " ";
            replacement += " ";
        }
        text += modifier.text;
        // `inherit(own)` and `position(2)`, whose `text` leaves out what's in the parentheses
        replacement += sourceAt(modifier.location);
    }

    Location location(written.front().location, written.back().location);
    report(location, "Write '%s' instead: modifiers go in the order %s", text.c_str(), kClassModifierOrder);
    addEditToReported(location, location, std::move(replacement));
}

// Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): whether the current token,
// a number, is a numerical field's name (`1: string`). Without the feature it's the error it always was.
bool Parser::numericalFieldNameFollows(const Lexeme& lexeme)
{
    return FFlag::DebugLuwuNamelessFields && destructuringAvailable() && lexeme.type == Lexeme::Number;
}

// Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): `position(` starts the
// modifier wherever a field's modifiers go. Anywhere else `position` names a member.
bool Parser::classPositionFollows()
{
    const Lexeme& current = lexer.current();
    bool onLine = lexer.lookahead().location.begin == current.location.end;
    return destructuringAvailable() && current.type == Lexeme::Name && AstName(current.name) == "position" && lexer.lookahead().type == '(' &&
           onLine;
}

// position(n) or position(none)
AstClassPositionModifier Parser::parseClassPositionModifier()
{
    LUAU_ASSERT(classPositionFollows());
    Location start = lexer.current().location;
    nextLexeme(); // `position`

    MatchLexeme matchParen = lexer.current();
    nextLexeme(); // `(`

    std::optional<unsigned> position;
    const Lexeme& current = lexer.current();

    if (current.type == Lexeme::Name && AstName(current.name) == "none")
    {
        nextLexeme();
    }
    else if (current.type == Lexeme::Number)
    {
        std::string text(current.data, current.getLength());
        std::optional<unsigned> written = classNumericalFieldPosition(AstName(text.c_str()));

        if (text == "0")
            report(current.location, "Position 0 is a symbol's field; positions in a class or trait start at 1");
        else if (!written)
            report(current.location, "Expected a whole number from 1 or 'none' in 'position(...)', got '%s'", text.c_str());
        else if (*written > kMaxClassPosition)
            report(current.location, "Positions stop at %u; '%s' is too large", kMaxClassPosition, text.c_str());
        else
            position = written;

        nextLexeme();
    }
    else
    {
        report(current.location, "Expected a whole number from 1 or 'none' in 'position(...)', got %s", current.toString().c_str());
    }

    Location end = lexer.current().location;
    expectMatchAndConsume(')', matchParen);

    return AstClassPositionModifier{Location(start, end), position};
}

// A numerical field's name (`1: string`): its position, as digits
Parser::Name Parser::parseClassNumericalFieldName(const std::optional<AstClassPositionModifier>& modifier)
{
    LUAU_ASSERT(lexer.current().type == Lexeme::Number);
    Location location = lexer.current().location;
    std::string text(lexer.current().data, lexer.current().getLength());
    nextLexeme();

    // the field still parses with an error name, so its type and default don't report more errors
    std::optional<unsigned> position = classNumericalFieldPosition(AstName(text.c_str()));
    if (!position)
    {
        report(location, "Expected identifier or valid numerical position when parsing class field name, got '%s'", text.c_str());
        return Name(nameError, location);
    }

    if (*position > kMaxClassPosition)
        report(location, "Positions stop at %u; '%s' is too large", kMaxClassPosition, text.c_str());

    if (modifier && modifier->position == position)
    {
        report(
            modifier->location, "Remove this 'position' modifier, the name of a positional-only field is just its position '%s'", text.c_str()
        );
        addEditToReported(modifier->location, modifier->location, "");
    }
    else if (modifier)
        report(modifier->location, "A numerical field's name is its position and may not be overridden by the 'position' modifier");

    return Name(names.getOrAdd(text.c_str()), location);
}

// The positions a class or trait skips, and two members that claim one position
void Parser::reportClassPositions(const AstStatClass& cls)
{
    AstClassPositions positions(cls);
    const char* kind = cls.isTrait ? "trait" : "class";

    for (const AstClassPositions::Overlap& overlap : positions.overlaps)
        report(
            overlap.second.location,
            "Field '%s' can't have position %u: field '%s' already has it",
            overlap.second.name.value,
            overlap.position,
            overlap.first.name.value
        );

    // A trait's object positions may skip: the classes that implement it fill them in
    auto reportSkips = [&](const std::vector<AstClassPosition>& list, bool own)
    {
        for (size_t i = 0; i < list.size(); ++i)
        {
            if (list[i].name.value)
                continue;

            size_t first = i;
            while (i < list.size() && !list[i].name.value)
                ++i;

            LUAU_ASSERT(i < list.size());
            const AstClassPosition& after = list[i];

            std::string skipped =
                i - first == 1 ? format("position %d", int(first + 1)) : format("positions %d to %d", int(first + 1), int(i));
            const char* ownText = own ? "its own " : "";
            report(cls.name->location, "This %s skips %s%s", kind, ownText, skipped.c_str());

            if (after.fromModifier)
                report(after.location, "This field '%s' with 'position(%d)' skips %s", after.name.value, int(i + 1), skipped.c_str());
            else
                report(after.location, "This field '%s' skips %s", after.name.value, skipped.c_str());
        }
    };

    // The traits a class implements may fill its gaps; the VM checks the class once it has their members
    // (luaR_implementtraits)
    if (cls.implements.size > 0)
        return;

    if (!cls.isTrait)
        reportSkips(positions.objects, /* own= */ false);
    reportSkips(positions.values, /* own= */ cls.isTrait);
}

// Luwu Classes (rfcs/classes): the grammar is also in the RFC's "Class definition syntax" section.
// classStatement ::= [`export'] `class' Name [`<' GenericTypeListWithDefaults `>'] [primaryCtor] [`implements' traitRefList]
//                    {classMember} `end'
// primaryCtor ::= [access] `(' [ctorParam {`,' ctorParam}] `)'
// ctorParam ::= [access] [`const'] Name [`:' Type] [`=' exp]
// classMember ::= [access] [`const'] Name [`:' Type] [`=' exp] [`;']
//              | {attribute} [access] {attribute} `function' Name funcbody [`;']
// access ::= `public' | `private'
// Luwu Traits (rfcs/classes/traits.md): a trait is parsed by the same function.
// traitStatement ::= [`export'] `trait' Name [`<' GenericTypeListWithDefaults `>'] [`(' [ctorParam {`,' ctorParam}] `)']
//                    [`needs' traitRefList] {traitMember} `end'
// traitMember ::= classMember | [access] [`scoped'] [placement] `final' `function' Name funcbody [`;']
//              | `expect' [target] [access] [`scoped'] [placement] [`const'] Name [`:' Type] [`;']
//              | `expect' [target] [access] [`scoped'] [placement] `function' Name [`?'] funcsignature [`;']
// placement ::= `shared' | `static' | `own' | `inherit' `(' word {`&' word} `)'
// target ::= `class' `to' `implement' | `trait' `to' `implement'
// A class member may be `shared' or `static' too, after its access specifier.
// Luwu Tags (rfcs/tags.md):
// tagstat ::= `tag' Name {`,' Name} [`implements' traitRefList] [tagbody]
//           | `tag' Name [genericTypeList] [`public' | `private'] `(' parameter `)' [`implements' traitRefList] [tagbody]
// tagbody ::= `with' classbody `end'
AstStat* Parser::parseTagStat(const Location& start, bool exported, const Location& tagLocation, const AstArray<AstAttr*>& attributes)
{
    checkLuwuFeature(tagLocation, kTagsFeature, FFlag::DebugLuwuTags);

    auto markExported = [&](AstStat* stat)
    {
        AstStatClass* cls = stat->as<AstStatClass>();
        if (!exported || !cls)
            return;

        if (declaredExportBindings.find(cls->name->name))
            report(cls->name->location, "Duplicate exported tag '%s'", cls->name->name.value);
        else
            declaredExportBindings[cls->name->name] = cls->name->location;

        cls->name->isExported = true;
    };

    size_t errorsBefore = parseErrors.size();
    std::optional<Location> classWord;
    AstStat* first = parseClassStat(start, exported, tagLocation, attributes, false, false, parseTagKind(classWord));
    markExported(first);

    std::vector<AstStatClass*> tags;
    if (AstStatClass* cls = first->as<AstStatClass>())
        tags.push_back(cls);

    // `tag Cats, Dogs` declares each name. parseBlockNoScope appends the later ones after the first. They only go in
    // pendingStatements once the `with` body is parsed. A function in the body would take the later tags otherwise.
    std::vector<AstStat*> later;
    while (lexer.current().type == ',')
    {
        // each later declaration starts at its comma, where a printer writes it
        Location comma = lexer.current().location;
        nextLexeme();
        AstStat* next = parseClassStat(comma, exported, tagLocation, {nullptr, 0}, false, false, parseTagKind(classWord));
        if (AstStatClass* cls = next->as<AstStatClass>())
        {
            cls->tagStatement.continuesList = true;
            tags.push_back(cls);
        }
        markExported(next);
        later.push_back(next);
    }
    reportFieldInTagList(tags);
    shareTagListTraits(tags);

    // the tags implement the trait of their body, and a trait is declared before what implements it
    if (AstStatClass* body = parseTagEnding(start, tags, classWord, errorsBefore, /* declared= */ false, /* outerClassLocal= */ nullptr))
    {
        later.insert(later.begin(), first);
        first = body;
    }

    pendingStatements.insert(pendingStatements.end(), later.begin(), later.end());
    return first;
}

bool Parser::tagBodyFollows()
{
    const Lexeme& current = lexer.current();
    if (current.type != Lexeme::Name || AstName(current.name) != "with")
        return false;

    Lexeme::Type next = lexer.lookahead().type;
    return next == Lexeme::Name || next == Lexeme::ReservedFunction || next == Lexeme::ReservedEnd || next == Lexeme::Attribute ||
           next == Lexeme::AttributeOpen;
}

void Parser::reportTagBodyFields(const AstStatClass* body, const AstStatClass* tag)
{
    const AstArray<AstLocal*> parameters = tag->primaryConstructor ? tag->primaryConstructor->args : AstArray<AstLocal*>{nullptr, 0};
    const AstLocal* field = parameters.size > 0 ? parameters.data[0] : nullptr;

    for (const AstClassMember& member : body->members)
    {
        const AstClassProperty* prop = member.get_if<AstClassProperty>();
        const AstClassMethod* method = member.get_if<AstClassMethod>();
        AstName memberName = prop ? prop->name : method->functionName;
        Location location = prop ? prop->nameLocation : method->nameLocation;

        if (field && memberName == field->name)
            report(location, "Duplicate tag member '%s': '%s' already holds a field with that name", memberName.value, tag->declaredName());
        else if (prop && !prop->placementLocation && !prop->expectLocation)
            report(
                location,
                "Tags hold their field in parentheses after the name: write 'tag %s(%s: T) with', or 'static %s' for a field on the tag itself",
                tag->declaredName(),
                memberName.value,
                memberName.value
            );
    }
}

AstStatClass* Parser::parseTagBody(
    const std::vector<AstStatClass*>& tags,
    bool missingWith,
    bool declared,
    AstLocal* outerClassLocal
)
{
    Position headerEnd = lexer.previousLocation().end;
    Location withLocation = missingWith ? Location(headerEnd, headerEnd) : lexer.current().location;
    if (!missingWith)
        nextLexeme(); // `with`

    // a body is a trait. It's still parsed with traits off to report a single error.
    checkLuwuFeature(withLocation, kTraitsFeature, FFlag::LuwuTraits);

    TagBodyHeader header{Name(nameError, withLocation), nameError};
    header.missingWith = missingWith;
    if (!tags.empty())
    {
        const AstStatClass* tag = tags.front();

        std::string written;
        for (const AstStatClass* listed : tags)
            written += (written.empty() ? "" : ", ") + std::string(listed->declaredName());

        header.name = Name(names.getOrAdd(written.c_str()), tag->name->location);
        header.localName = names.getOrAdd((std::string(tag->name->name.value) + " with").c_str());
        // the body's `needs` list is read in its `__needs` function, one function deeper (parseClassTraitRefs)
        functionStack.emplace_back();
        header.needs = copyTraitRefs(tag->implements);
        functionStack.pop_back();
        // new parameters named like the tag's
        TempVector<AstGenericType*> generics(scratchGenericTypes);
        for (const AstGenericType* generic : tag->generics)
            generics.push_back(allocator.alloc<AstGenericType>(generic->location, generic->name));
        header.generics = copy(generics);
        TempVector<AstGenericTypePack*> genericPacks(scratchGenericTypePacks);
        for (const AstGenericTypePack* generic : tag->genericPacks)
            genericPacks.push_back(allocator.alloc<AstGenericTypePack>(generic->location, generic->name));
        header.genericPacks = copy(genericPacks);
        header.holdsValue = tag->tagKind == AstTagKind::OneValue;
        if (tags.size() == 1)
        {
            header.selfTag = tag->name->name;
            header.selfLocal = tag->bindsLocal() ? tag->name : nullptr;
        }
    }

    size_t firstUse = nameUses.uses.size();
    // the tags and their body are one statement, and the trait starts where the first tag does
    AstStat* stat = parseClassStat(
        tags.empty() ? withLocation : tags.front()->location,
        /* exported= */ false,
        withLocation,
        {nullptr, 0},
        declared,
        /* isTrait= */ true,
        AstTagKind::None,
        outerClassLocal,
        std::nullopt,
        /* isEnum= */ false,
        &header
    );

    AstStatClass* body = stat->as<AstStatClass>();
    if (!body || tags.empty())
        return nullptr;

    // after a missing `with`, a field in the body is likely the tag's from a `tag class`
    if (!missingWith)
    {
        reportTagBodyFields(body, tags.front());
        reportTagReadsInBody(tags, firstUse);
    }

    for (AstStatClass* tag : tags)
    {
        AstClassTraitRef ref;
        if (body->isBlockScoped())
            ref.trait = allocator.alloc<AstExprLocal>(withLocation, body->name, /* upvalue= */ false);
        else
            ref.trait = allocator.alloc<AstExprGlobal>(withLocation, header.localName);
        ref.location = withLocation;
        ref.isTagBody = true;

        ref.typeArguments = genericsAsArguments(*tag);

        std::vector<AstClassTraitRef> refs(tag->implements.begin(), tag->implements.end());
        refs.push_back(ref);
        tag->implements = copy(refs.data(), refs.size());
    }

    if (header.selfTag.value)
    {
        AstArray<AstTypeOrPack> arguments = genericsAsArguments(*tags.front());
        body->tagStatement.bodyOf = tags.front();
        body->tagStatement.selfType = allocator.alloc<AstTypeReference>(
            withLocation, std::nullopt, header.selfTag, std::nullopt, withLocation, /* hasParameterList= */ arguments.size > 0, arguments
        );
    }

    tags.back()->tagStatement.body = body;
    return body;
}

AstArray<AstTypeOrPack> Parser::genericsAsArguments(const AstStatClass& tag)
{
    TempVector<AstTypeOrPack> arguments(scratchTypeOrPack);
    for (const AstGenericType* generic : tag.generics)
        arguments.push_back({allocator.alloc<AstTypeReference>(generic->location, std::nullopt, generic->name, std::nullopt, generic->location), nullptr});
    for (const AstGenericTypePack* generic : tag.genericPacks)
        arguments.push_back({nullptr, allocator.alloc<AstTypePackGeneric>(generic->location, generic->name)});
    return copy(arguments);
}

void Parser::reportFieldInTagList(const std::vector<AstStatClass*>& tags)
{
    if (tags.size() < 2)
        return;

    for (const AstStatClass* tag : tags)
    {
        if (tag->tagKind == AstTagKind::Bodyless)
            continue;

        report(
            tag->primaryConstructor ? tag->primaryConstructor->argLocation : tag->name->location,
            "Declare 'tag %s(...)' on a separate line: a comma list only declares tags without a field",
            tag->declaredName()
        );
        return;
    }
}

// A copy of the path of an `implements` entry (parseClassTraitRefs)
AstExpr* Parser::copyTraitPath(AstExpr* path)
{
    // the copy is a name in the enclosing body too, which resolveBodyNames matches when the body ends
    if (AstExprGlobal* global = path->as<AstExprGlobal>())
        return nameExpr(Name(global->name, global->location));

    if (AstExprLocal* local = path->as<AstExprLocal>())
        return nameExpr(Name(local->local->name, local->location));

    if (AstExprIndexName* index = path->as<AstExprIndexName>())
        return allocator.alloc<AstExprIndexName>(
            index->location, copyTraitPath(index->expr), index->index, index->indexLocation, index->opPosition, index->op
        );

    // a path that didn't parse
    return path;
}

// `tag A, B implements C`: the list after the last name is every tag's. Only the last one has an `implementsLocation`,
// where a printer writes the list.
void Parser::shareTagListTraits(const std::vector<AstStatClass*>& tags)
{
    if (tags.empty() || !tags.back()->implementsLocation)
        return;

    const AstArray<AstClassTraitRef>& written = tags.back()->implements;
    for (size_t i = 0; i + 1 < tags.size(); i++)
        tags[i]->implements = copyTraitRefs(written);
}

AstArray<AstClassTraitRef> Parser::copyTraitRefs(const AstArray<AstClassTraitRef>& written)
{
    std::vector<AstClassTraitRef> refs(written.begin(), written.end());
    for (AstClassTraitRef& ref : refs)
    {
        ref.trait = copyTraitPath(ref.trait);
        ref.isCopy = true;
    }
    return copy(refs.data(), refs.size());
}

// Skips the `class` of `tag class Name` for parseTagEnding to report. Parentheses, generics, or a constructor's access
// specifier after the name make it a tag that holds a value. The access specifier has to be on the name's line. On the next
// line `public` starts another member of the enclosing class.
AstTagKind Parser::parseTagKind(std::optional<Location>& classWord)
{
    if (lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == "class")
    {
        if (lexer.lookahead().type == Lexeme::Name)
        {
            classWord = lexer.current().location;
            nextLexeme(); // `class`
        }
        else
            report(lexer.current().location, "Expected a name after 'tag', got 'class'");
    }

    const Lexeme& name = lexer.current();
    Lexeme next = lexer.lookahead();
    bool sameLine = next.location.begin.line == name.location.end.line;
    bool accessSpecifier = next.type == Lexeme::Name && (AstName(next.name) == "public" || AstName(next.name) == "private");
    bool parameters = next.type == '(' || next.type == '<' || (accessSpecifier && sameLine);
    return parameters ? AstTagKind::OneValue : AstTagKind::Bodyless;
}

bool Parser::enclosingBodyContinuesAfter(const Location& end, const Lexeme& next) const
{
    if (!enclosingBodyStart)
        return true;

    if (next.type == Lexeme::Eof || next.location.begin.line == end.end.line)
        return false;

    unsigned int column = next.location.begin.column;
    return column > enclosingBodyStart->column || (column == enclosingBodyStart->column && blockFollow(next));
}

// Whether a line starting with `first` and `next` can declare a member of a tag's body
static bool startsTagBodyMember(const Lexeme& first, const Lexeme& next)
{
    if (first.type == Lexeme::ReservedFunction)
        return true;

    if (first.type != Lexeme::Name || next.location.begin.line != first.location.end.line)
        return false;

    AstName word(first.name);
    bool modifier = word == "public" || word == "private" || word == "shared" || word == "static" || word == "own";
    return modifier && (next.type == Lexeme::Name || next.type == Lexeme::ReservedFunction);
}

// Code after `tag Name(value: T)` always parses as the enclosing body's. This only finds code laid out like a body that is
// missing `with` and has one `end` too many.
Parser::OneValueTagTail Parser::oneValueTagTail(const Location& start)
{
    unsigned int tagColumn = start.begin.column;
    bool indentedInEnclosing =
        !enclosingBodyStart || (enclosingBodyStart->line < start.begin.line && enclosingBodyStart->column < tagColumn);
    if (!indentedInEnclosing)
        return OneValueTagTail::Enclosing;

    const Lexeme& first = lexer.current();
    unsigned int headerLine = lexer.previousLocation().end.line;
    Lexeme second = lexer.lookahead();

    if (first.type == Lexeme::ReservedEnd)
    {
        bool closesTag = !enclosingBodyStart || first.location.begin.line == headerLine || first.location.begin.column == tagColumn;
        return closesTag && enclosingBodyContinuesAfter(first.location, second) ? OneValueTagTail::ExtraEnd : OneValueTagTail::Enclosing;
    }

    unsigned int memberColumn = first.location.begin.column;
    bool memberFollows = first.location.begin.line > headerLine && memberColumn > tagColumn && startsTagBodyMember(first, second);
    if (!memberFollows)
        return OneValueTagTail::Enclosing;

    // Skips the lines indented past the tag. After a closed member, an `end` in the tag's column has nothing else to close.
    Lexer probe = lexer;
    Lexeme token = first;
    unsigned int line = headerLine;
    bool onMemberLine = false;
    bool memberOpen = false;
    while (token.type != Lexeme::Eof)
    {
        if (token.location.begin.line > line)
        {
            if (token.location.begin.column <= tagColumn)
                break;

            onMemberLine = token.location.begin.column == memberColumn;
        }

        if (onMemberLine && token.type == Lexeme::ReservedFunction)
            memberOpen = true;
        else if (onMemberLine && token.type == Lexeme::ReservedEnd)
            memberOpen = false;

        line = token.location.end.line;
        token = probe.next();
    }

    bool endInTagColumn = token.type == Lexeme::ReservedEnd && token.location.begin.column == tagColumn;
    if (!endInTagColumn || memberOpen || !enclosingBodyContinuesAfter(token.location, probe.next()))
        return OneValueTagTail::Enclosing;

    return OneValueTagTail::Body;
}

bool Parser::reportTagBodyFunction(const Name& name, const TagBodyHeader& tagBody)
{
    if (name.name == "__init")
        report(name.location, "Define '__wrap' to return the value the tag holds: tags can't define '__init'");
    else if (name.name == "__create")
        report(name.location, "Tags can't define '__create': calling a tag makes a value of the tag");
    else if (name.name == "__eq")
        report(name.location, "Remove '__eq': tags from the same declaration are equal when their values are equal");
    else if (name.name == "__wrap" && !tagBody.holdsValue && !tagBody.missingWith)
        report(
            name.location,
            "Add a field in parentheses after '%s' to use '__wrap': this tag holds no value",
            tagBody.name.name.value
        );
    else
        return false;

    return true;
}

bool Parser::checkOneValueTag(const Location& start, const AstStatClass* tag, bool hasBody, bool headerReported)
{
    OneValueTagTail tail = hasBody ? OneValueTagTail::Enclosing : oneValueTagTail(start);
    const AstClassPrimaryConstructor* primaryConstructor = tag->primaryConstructor;
    const Location& nameLocation = tag->name->location;
    const char* name = tag->declaredName();
    // a body needs an `end`
    bool endWritten = tail == OneValueTagTail::Body || tail == OneValueTagTail::ExtraEnd;
    Location afterHeader(tag->location.end, tag->location.end);

    if (headerReported)
    {
        // the header is still being written, or its error comes first
    }
    else if (!primaryConstructor || primaryConstructor->args.size == 0)
    {
        report(nameLocation, "Write 'tag %s' without parentheses: a tag that holds no field is a single value", name);
        if (primaryConstructor)
            addEditToReported(nameLocation, primaryConstructor->argLocation, "");
    }
    // Luwu Tags (rfcs/tags.md): only code in the body can use what's private
    else if (primaryConstructor->qualifierLocation && !hasBody)
    {
        report(
            nameLocation,
            "Write 'tag %s %s (...) with ... end' to give the tag a body: a tag without a body can't have '%s' before its parameters",
            name,
            toString(primaryConstructor->visibility).c_str(),
            toString(primaryConstructor->visibility).c_str()
        );
        if (endWritten)
            addEditToReported(nameLocation, afterHeader, " with");
    }
    else if (tag->hasPrivateTagField() && !hasBody)
    {
        report(
            nameLocation,
            "Write 'tag %s(...) with ... end' to give the tag a body: only code in the body can read a private field",
            name
        );
        if (endWritten)
            addEditToReported(nameLocation, afterHeader, " with");
    }
    else if (tail == OneValueTagTail::Body)
    {
        report(afterHeader, "Write 'with' here to give the tag a body: 'tag %s(...)' ends at its ')'", name);
        addEditToReported(afterHeader, afterHeader, " with");
    }
    else if (tail == OneValueTagTail::ExtraEnd)
    {
        report(lexer.current().location, "Remove this 'end': 'tag %s(...)' has no body and ends at its ')'", name);
        addEditToReported(lexer.current().location, lexer.current().location, "");
    }

    if (tail == OneValueTagTail::ExtraEnd)
        nextLexeme(); // `end`

    return tail == OneValueTagTail::Body;
}

AstStatClass* Parser::parseTagEnding(
    const Location& start,
    const std::vector<AstStatClass*>& tags,
    const std::optional<Location>& classWord,
    size_t errorsBefore,
    bool declared,
    AstLocal* outerClassLocal
)
{
    bool hasBody = tagBodyFollows();
    bool missingWith = false;

    if (classWord)
    {
        const Lexeme& next = lexer.current();
        Position headerEnd = lexer.previousLocation().end;
        bool sameLine = next.location.begin.line == headerEnd.line;
        bool isEnd = next.type == Lexeme::ReservedEnd;
        unsigned int bodyColumn = start.begin.column + (isEnd ? 0 : 1);
        bool inTag = next.type != Lexeme::Eof && (sameLine || next.location.begin.column >= bodyColumn);
        missingWith = !hasBody && inTag && !isEnd;

        if (!tags.empty())
        {
            const AstStatClass* tag = tags.front();
            const char* field = tag->tagKind == AstTagKind::OneValue ? "(...)" : "";
            report(
                *classWord,
                "Remove 'class': write 'tag %s%s with ... end' for a tag with functions, or 'tag %s%s' for a tag without functions",
                tag->declaredName(),
                field,
                tag->declaredName(),
                field
            );

            if (hasBody)
                addEditToReported(*classWord, *classWord, "");
            else if (inTag)
            {
                std::string header = sourceAt(Location(classWord->end, headerEnd));
                header.erase(0, header.find_first_not_of(" \t\r\n"));
                Location written(classWord->begin, isEnd ? next.location.end : headerEnd);
                addEditToReported(*classWord, written, isEnd ? header : header + " with");
            }
        }

        if (inTag && isEnd)
            nextLexeme(); // `end`
    }
    else if (tags.size() == 1 && tags[0]->tagKind == AstTagKind::OneValue)
        missingWith = checkOneValueTag(start, tags[0], hasBody, /* headerReported= */ parseErrors.size() > errorsBefore);

    return hasBody || missingWith ? parseTagBody(tags, missingWith, declared, outerClassLocal) : nullptr;
}

LUAU_NOINLINE AstStat* Parser::parseClassStat(
    const Location& start,
    bool exported,
    const Location& classKeywordLocation,
    const AstArray<AstAttr*>& classAttributes,
    bool declared,
    bool isTrait,
    AstTagKind tagKind,
    AstLocal* outerClassLocal,
    const std::optional<Name>& memberName,
    bool isEnum,
    const TagBodyHeader* tagBody
)
{
    LUAU_ASSERT(FFlag::LuwuClasses);
    LUAU_ASSERT(!tagBody || (isTrait && !isEnum));
    LUAU_ASSERT(!isTrait || FFlag::LuwuTraits || tagBody);
    LUAU_ASSERT(!isEnum || isTrait);
    size_t errorsBeforeClass = parseErrors.size();
    // what the declaration is called in messages
    const char* kind = isEnum ? "enum" : tagBody ? "tag" : isTrait ? "trait" : tagKind == AstTagKind::None ? "class" : "tag";
    bool bodyless = tagKind == AstTagKind::Bodyless;

    // Upstream Luau has classes too, so with class compat they aren't a Luwu-only feature in a Luau module
    if (!isTrait && !luauClassModule())
        checkLuwuFeature(classKeywordLocation, kClassesFeature, /* enabled= */ true);
    else if (isEnum)
        checkLuwuFeature(classKeywordLocation, kEnumsFeature, FFlag::DebugLuwuNestedDeclarations);

    std::optional<Name> name = tagBody ? std::optional<Name>(tagBody->name) : parseNameOpt("type name");

    // Use error name if the name is missing
    if (!name)
        name = Name(nameError, lexer.current().location);
    else if (!tagBody)
        checkTypeName(*name, declared);

    if (tagBody)
    {
        // the tags' names are checked already
    }
    else if (isTrait && CLASS_AND_TRAIT_KEYWORDS.count(name->name.value) > 0)
        report(name->location, "A trait can't be named '%s': it's a keyword in classes and traits", name->name.value);
    else if (FFlag::LuwuTraits && name->name == nameSelfClass)
        report(name->location, "A %s can't be named 'Self': 'Self' names the class or trait whose body it's in", kind);

    // Luwu Nested Declarations (rfcs/nested-declarations.md): a nested class's local has its qualified name, `List.Node`,
    // which ends in the member name when the declaration gives one (`own const Argument = class InvalidArgument`)
    AstName localName = name->name;
    if (outerClassLocal)
    {
        const Name& member = memberName ? *memberName : *name;
        localName = names.getOrAdd((std::string(outerClassLocal->name.value) + "." + member.name.value).c_str());
    }
    if (tagBody)
        localName = tagBody->localName;

    // Luwu Traits (rfcs/classes/traits.md): `Self` refers to this class or trait until its declaration ends. Classes and
    // traits are only declared at the top level, but a misplaced one is still parsed.
    std::optional<SelfClassContext> enclosingSelfClass = selfClass;

    // Luwu Classes (rfcs/classes): in a block, the class's name is a local. At the top level it isn't pushed as one: this
    // is what makes hoisted classes work. A tag in a block has a local too (tagLocal), and no code can name a `with` body.
    bool inBlock = outerClassLocal ? blockClasses.inBody : tagKind == AstTagKind::None && recursionCounter > 1;
    bool blockScoped = inBlock && !declared;
    AstLocal* nameLocal =
        blockScoped && !outerClassLocal && !tagBody
            ? pushLocal(Binding(Name(localName, name->location), nullptr, {0, 0}, /* isConst= */ true), /* isFinal= */ true, kind)
            : allocator.alloc<AstLocal>(localName, name->location, nullptr, functionStack.size() - 1, functionStack.back().loopDepth, nullptr, true);
    struct RestoreBlockScoped
    {
        bool& slot;
        bool saved;
        ~RestoreBlockScoped()
        {
            slot = saved;
        }
    } restoreBlockScoped{blockClasses.inBody, blockClasses.inBody};
    blockClasses.inBody = blockScoped;

    if (FFlag::LuwuTraits && !declared)
        selfClass = SelfClassContext{localName, blockScoped ? nameLocal : nullptr, isTrait, functionStack.size() - 1};
    // Luwu Tags (rfcs/tags.md): `Self` in the body of a single tag is that tag
    if (selfClass && tagBody && tagBody->selfTag.value)
        selfClass = SelfClassContext{tagBody->selfTag, tagBody->selfLocal, /* isTrait= */ false, functionStack.size() - 1};

    struct RestoreSelfClass
    {
        std::optional<SelfClassContext>& current;
        std::optional<SelfClassContext> enclosing;
        ~RestoreSelfClass()
        {
            current = enclosing;
        }
    } restoreSelfClass{selfClass, enclosingSelfClass};

    AstArray<AstGenericType*> generics{};
    AstArray<AstGenericTypePack*> genericPacks{};
    if (tagBody)
    {
        generics = tagBody->generics;
        genericPacks = tagBody->genericPacks;
    }
    else if (FFlag::LuwuGenericNominals)
    {
        // Luwu Classes (rfcs/classes): a class's generic parameter list may carry defaults, like
        // a type alias's -- `class Box<T = string>`.
        std::tie(generics, genericPacks) = parseGenericTypeList(/* withDefaultValues= */ true);
    }

    // Luwu Nested Declarations (rfcs/nested-declarations.md): the parameters can name the body's declarations too
    size_t bodyNamesBegin = bodyNames.size();
    bodyLocals.push_back(localStack.size());

    // Luwu Classes (rfcs/classes): an optional primary constructor, which may carry an access
    // specifier of its own: `class Cat(name: string)`, `class Account private (holder: User)`.
    // The `(` lookahead is what keeps `public`/`private` here from being confused with the access
    // specifier of the class's first member.
    std::optional<Location> ctorQualifierLocation;
    AstClassMemberVisibility ctorVisibility = AstClassMemberVisibility::Public;

    if (lexer.current().type == Lexeme::Name && lexer.lookahead().type == '(' &&
        (AstName(lexer.current().name) == "public" || AstName(lexer.current().name) == "private"))
    {
        ctorQualifierLocation = lexer.current().location;

        if (AstName(lexer.current().name) == "private")
            ctorVisibility = AstClassMemberVisibility::Private;

        nextLexeme();
    }

    // Luwu Classes (rfcs/classes): no classical inheritance. Upstream Luau spells it `class A extends B`, where B is a name
    // followed by any `.name` and `[key]` lookups. Here that would parse as bare fields, so it's reported as one error and
    // the base is kept in the AST. Checked both before and after a primary constructor.
    std::optional<Location> extendsLocation;
    AstExpr* extendsBase = nullptr;
    auto rejectExtends = [&]()
    {
        if (extendsLocation || lexer.current().type != Lexeme::Name || AstName(lexer.current().name) != "extends")
            return;

        // Upstream also takes a base that isn't a name, like `extends "Animal"`, and reports it
        Lexeme base = lexer.lookahead();
        bool literalBase = base.type == Lexeme::QuotedString || base.type == Lexeme::RawString || base.type == Lexeme::Number;
        bool baseFollows = base.type == Lexeme::Name || (literalBase && base.location.begin.line == lexer.current().location.end.line);
        if (!baseFollows)
            return;

        extendsLocation = lexer.current().location;
        nextLexeme();

        if (base.type == Lexeme::Name)
            extendsBase = parseClassRefExpr();
        else
            extendsBase = parseSimpleExpr();

        Location location(*extendsLocation, extendsBase->location);
        std::optional<std::string> baseName = spellMemberChain(extendsBase);
        if (isTrait)
        {
            report(location, "Traits can't extend traits; did you mean 'needs'?");
            addEditToReported(location, *extendsLocation, "needs");
        }
        else if (baseName)
            report(
                location,
                "Luwu classes can't extend '%s': give '%s' a field holding a '%s', or put what they share in a trait and write 'implements' "
                "instead of 'extends'",
                baseName->c_str(),
                name->name.value,
                baseName->c_str()
            );
        else
            report(
                location,
                "Luwu classes can't extend other classes: give '%s' a field holding the base, or put what they share in a trait and write "
                "'implements' instead of 'extends'",
                name->name.value
            );
    };

    // Luwu Classes (rfcs/classes): `implements` is reserved in the class header for traits. Like
    // `extends`, it would otherwise parse as a list of bare fields. The whole interface list is consumed
    // so it produces only one error.
    auto rejectImplements = [&]()
    {
        if (FFlag::LuwuTraits)
            return;

        if (lexer.current().type != Lexeme::Name || AstName(lexer.current().name) != "implements" ||
            lexer.lookahead().type != Lexeme::Name)
            return;

        Location implementsLocation = lexer.current().location;
        nextLexeme();
        Location lastLocation = lexer.current().location;
        nextLexeme();

        while (lexer.current().type == ',' && lexer.lookahead().type == Lexeme::Name)
        {
            nextLexeme();
            lastLocation = lexer.current().location;
            nextLexeme();
        }

        report(Location(implementsLocation, lastLocation), "'implements' lists traits, which are disabled; enable the 'LuwuTraits' FFlag to use them");
    };

    rejectExtends();
    rejectImplements();

    AstClassPrimaryConstructor* primaryConstructor = nullptr;

    // Luwu Tags (rfcs/tags.md): in a function or block, a tag's name is a local. It's in scope in the tag's default, as a
    // local function's name is in its body.
    AstLocal* tagLocal = nullptr;
    if (tagKind == AstTagKind::OneValue && recursionCounter > 1 && !declared && !outerClassLocal)
        tagLocal = pushLocal(Binding(Name(localName, name->location), nullptr, {0, 0}, /* isConst= */ true), /* isFinal= */ true, kind);

    if (lexer.current().type == '(')
    {
        SelfClassContext::NoClass enclosingNoClass = setNoClass(SelfClassContext::NoClass::TraitParameters);
        primaryConstructor = parseClassPrimaryConstructor(ctorQualifierLocation, ctorVisibility, declared, isTrait, kind);
        setNoClass(enclosingNoClass);
    }

    if (primaryConstructor)
    {
        rejectExtends();
        rejectImplements();
    }

    // Luwu Tags (rfcs/tags.md): a tag holds at most one value, in the TValue itself
    if (tagKind != AstTagKind::None && primaryConstructor)
    {
        if (primaryConstructor->args.size > 1)
        {
            AstLocal* second = primaryConstructor->args.data[1];
            report(
                Location(second->location, primaryConstructor->args.data[primaryConstructor->args.size - 1]->location),
                "A tag holds at most one field; make '%s' a bundle of the values, like '%s: .(number, number)'",
                primaryConstructor->args.data[0]->name.value,
                primaryConstructor->args.data[0]->name.value
            );
        }
    }

    // Luwu Traits (rfcs/classes/traits.md): a trait is never constructed, so its parameter list takes no access specifier.
    if (isTrait && ctorQualifierLocation)
        report(*ctorQualifierLocation, "A trait's parameter list can't be public or private");

    // Luwu Traits (rfcs/classes/traits.md): `class C(...) implements A, B("arg")` and `trait T(...) needs A, B`. Both are
    // contextual keywords, recognized only where a name follows.
    AstArray<AstClassTraitRef> implements{nullptr, 0};
    AstArray<AstClassTraitRef> needs = tagBody ? tagBody->needs : AstArray<AstClassTraitRef>{nullptr, 0};
    std::optional<Location> implementsKeywordLocation;
    std::optional<Location> needsKeywordLocation;

    auto contextualKeywordListFollows = [&](const char* keyword)
    {
        // the list may be parenthesized (`implements (A, B)`), which no class member starts with
        return FFlag::LuwuTraits && lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == keyword &&
               (lexer.lookahead().type == Lexeme::Name || lexer.lookahead().type == '(');
    };

    if (contextualKeywordListFollows("implements"))
    {
        Location implementsLocation = lexer.current().location;
        nextLexeme();

        if (isTrait)
        {
            report(implementsLocation, "Traits can't implement traits; did you mean 'needs'?");
            addEditToReported(implementsLocation, implementsLocation, "needs");
            needsKeywordLocation = implementsLocation;
            needs = parseClassTraitRefs(/* allowArgs= */ false, primaryConstructor);
        }
        else
        {
            implementsKeywordLocation = implementsLocation;
            implements = parseClassTraitRefs(/* allowArgs= */ true, primaryConstructor);
        }
    }
    else if (contextualKeywordListFollows("needs"))
    {
        Location needsLocation = lexer.current().location;
        nextLexeme();

        if (!isTrait)
        {
            report(needsLocation, "Classes can't need traits; did you mean 'implements'?");
            addEditToReported(needsLocation, needsLocation, "implements");
            implementsKeywordLocation = needsLocation;
            implements = parseClassTraitRefs(/* allowArgs= */ true, primaryConstructor);
        }
        else
        {
            needsKeywordLocation = needsLocation;
            needs = parseClassTraitRefs(/* allowArgs= */ false, primaryConstructor);
        }
    }

    // Luwu Tags (rfcs/tags.md): trait arguments are stored in each value, and a tag holds one field
    for (size_t i = 0; tagKind != AstTagKind::None && i < implements.size; i++)
    {
        if (!implements.data[i].hasArgs)
            continue;

        report(implements.data[i].location, "Tags can't pass trait arguments: a tag holds at most one field and has no room to store the arguments");
    }

    // Every parameter declares a field of the same name, so a *method* with that name collides with it.
    // A *field* with that name doesn't: restating a parameter's field in the class body is how the RFC
    // gives it an access specifier or modifier. So parameters are kept out of claimedMemberNames, and a
    // restated field is added to it like any other member.
    DenseHashSet<AstName> primaryConstructorParams{{}};

    if (primaryConstructor)
    {
        for (AstLocal* arg : primaryConstructor->args)
            primaryConstructorParams.insert(arg->name);
    }

    // Luwu Classes (rfcs/classes): a parameter may carry its field's access specifier and `const`
    // modifier directly (`class SshKey(public const public_key: string)`). Restating such a field in
    // the class body is allowed, but the restatement has to agree with the parameter, and once
    // *anything* in the class carries an access specifier, everything must.
    bool sawQualifiedParam = false;
    bool sawPrivateMember = false;

    if (primaryConstructor)
    {
        for (const AstClassPrimaryConstructorParamQualifiers& qualifiers : primaryConstructor->argsQualifiers)
        {
            if (qualifiers.qualifierLocation)
                sawQualifiedParam = true;

            if (qualifiers.visibility == AstClassMemberVisibility::Private)
                sawPrivateMember = true;
        }
    }

    // Index of the primary constructor parameter a class body member restates, or -1.
    auto findPrimaryConstructorParam = [&](const AstName& memberName) -> int
    {
        if (!primaryConstructor)
            return -1;

        for (size_t i = 0; i < primaryConstructor->args.size; ++i)
            if (primaryConstructor->args.data[i]->name == memberName)
                return int(i);

        return -1;
    };

    // Luwu Traits (rfcs/classes/traits.md): Parser::classBody for this body. A class body can declare more classes, and the
    // guard puts back the outer body's context when the inner body ends.
    struct RestoreClassBody
    {
        std::optional<ClassBody>& slot;
        std::optional<ClassBody> saved;
        ~RestoreClassBody()
        {
            slot = saved;
        }
    } restoreClassBody{classBody, classBody};
    classBody = ClassBody{name->name, lexer.previousLocation().end, implements.size > 0 || needs.size > 0, tagBody != nullptr};
    addMisplacedParameterTypeFixes();

    // Luwu Nested Declarations (rfcs/nested-declarations.md): the types, classes and traits declared in the body
    TempVector<AstClassNestedDeclaration> nestedDeclarations(scratchNestedDeclarations);
    std::vector<Location> variantWordLocations;
    // Member types don't share names with runtime members, except a nested class or trait, which is both.
    DenseHashSet<AstName> memberTypeNames{{}};

    TempVector<AstClassMember> declarations(scratchClassDeclarations);
    // Luwu Traits (rfcs/classes/traits.md): AstStatClass::inheritPatterns
    std::vector<AstClassInheritPattern*> inheritPatternsWritten;

    // Builds the declaration once it's parsed, and checks where it is and that its name is new
    auto finishClass = [&](const Location& location, bool hasEnd, const AstArray<AstClassMember>& members) -> AstStat*
    {
        // Luwu Declare Statements (rfcs/declare-statements.md): a declared class follows the rules for declarations instead.
        // Luwu Tags (rfcs/tags.md): a tag without a class can be declared anywhere. In a function or block its name is a
        // local, and each run of the statement declares a new tag.
        bool localTag = (bodyless || tagKind == AstTagKind::OneValue) && recursionCounter > 1 && !declared && !outerClassLocal;
        // the outer class's error covers the classes nested in it
        if (blockScoped && !outerClassLocal)
            checkLuwuFeature(classKeywordLocation, kBlockClassesFeature, FFlag::DebugLuwuClassesInFunctions);

        if (localTag && !tagLocal)
            tagLocal = pushLocal(Binding(Name(nameLocal->name, nameLocal->location), nullptr, {0, 0}, /* isConst= */ true), /* isFinal= */ true, kind);

        AstLocal* boundName = localTag ? tagLocal : nameLocal;
        AstStatClass* cls = allocator.alloc<AstStatClass>(
            location, boundName, members, exported, classKeywordLocation, generics, genericPacks, primaryConstructor
        );
        cls->tagStatement.isLocal = localTag;
        bool runsAgain = functionStack.size() > 1 || functionStack.back().loopDepth > 0;
        if (blockScoped)
            cls->scope = runsAgain ? AstStatClass::Scope::EachRun : AstStatClass::Scope::Block;
        cls->hasEnd = hasEnd;
        cls->inheritPatterns = copy(inheritPatternsWritten.data(), inheritPatternsWritten.size());
        cls->attributes = classAttributes;
        cls->isTrait = isTrait;
        cls->initSelf = selfClass ? selfClass->initSelf : nullptr;
        cls->implements = implements;
        cls->needs = needs;
        cls->implementsLocation = implementsKeywordLocation;
        cls->needsLocation = needsKeywordLocation;
        cls->extendsLocation = extendsLocation;
        cls->extendsBase = extendsBase;
        cls->tagKind = tagKind;
        cls->nestedDeclarations = copy(nestedDeclarations);
        cls->variantWordLocations = copy(variantWordLocations.data(), variantWordLocations.size());
        resolveBodyNames(cls->nestedDeclarations, localName, bodyNamesBegin);
        bodyLocals.pop_back();
        cls->writtenName = name->name;
        if (memberName && outerClassLocal)
            cls->memberNameLocation = memberName->location;
        cls->isEnum = isEnum;
        cls->tagStatement.isBody = tagBody != nullptr;
        for (const AstClassNestedDeclaration& nested : cls->nestedDeclarations)
        {
            if (nested.classDecl)
                nested.classDecl->outerClass = cls;
        }
        markVariants(cls);
        if (!outerClassLocal && !declared)
            reportEnumRefs(cls);

        reportClassPositions(*cls);

        // Luwu Tags (rfcs/tags.md): a tag's field is const. Set once the body is parsed, so a body line restating
        // the parameter doesn't have to say `const`.
        for (size_t i = 0; tagKind != AstTagKind::None && primaryConstructor && i < primaryConstructor->argsQualifiers.size; i++)
            primaryConstructor->argsQualifiers.data[i].isConst = true;

        // A declared class has no value and can't be assigned to or looked up as a class. The type checker reports a clash
        // with a class's type name.
        if (declared)
            return cls;

        // Luwu Final Bindings (rfcs/final-bindings.md): in a block the name is a local. No code can name a `with` body.
        // resolveBodyNames finds the names of nested classes.
        if (localTag || blockScoped)
        {
            boundName->classStat = cls;
            boundName->isFinal = true;
            if (!outerClassLocal && !tagBody)
                hoistFinalLocal(boundName, cls->location.begin);
            return cls;
        }

        AstStatClass** previous = classesWithinModule.find(nameLocal->name);
        // the duplicate name of the tag is reported already
        if (previous && tagBody)
            return cls;

        if (previous)
        {
            // We do not allow shadowing classes with the same name. Luwu Traits (rfcs/classes/traits.md): traits share the name
            // space, since both are hoisted values. Luwu Tags (rfcs/tags.md): so do tags.
            bool tagInvolved = tagKind != AstTagKind::None || (*previous)->tagKind != AstTagKind::None;
            const char* kinds = tagInvolved                         ? "class, trait or tag"
                                : isTrait || (*previous)->isTrait ? "class or trait"
                                                                  : "class";
            return reportStatError(
                nameLocal->location,
                {},
                copy({static_cast<AstStat*>(cls)}),
                "A %s named '%s' has already been declared in this module",
                kinds,
                nameLocal->name.value
            );
        }
        classesWithinModule[nameLocal->name] = cls;
        if (!outerClassLocal && !tagBody)
            reportClassConflicts(cls);
        return cls;
    };

    // Luwu Tags (rfcs/tags.md): the last part of a tag's header is the name, the parameter list, or the traits.
    // parseTagEnding parses the body.
    if (tagKind != AstTagKind::None)
        return finishClass(Location(start, lexer.previousLocation()), /* hasEnd= */ true, copy(declarations));

    // TODO: This does not seem particularly performant, but we need to
    // establish the invariant that properties and methods share a
    // namespace, so writing something like:
    //
    //  class Foo
    //      public x
    //      function x(self) end
    //  end
    //
    // ... must fail. This gets the job done but maybe we can do something
    // slightly more performant here (e.g.: a "scratch" set).
    //
    // Luwu Traits (rfcs/classes/traits.md): two members may share a name when no reader reads both: one only the class or
    // trait value reads (`static`, `function f(Self)`) and one only objects read (an object field,
    // `inherit(objects) function f(self)`).
    struct ClaimedMember
    {
        Placement placement;
        bool isObjectField = false;
        // a method (`self`) written without a placement, which is shared
        bool isImplicitMethod = false;
        bool isWrittenShared = false;
    };

    // the members of one name: the one the class or trait value reads, and the one objects read. A shared member is both.
    // Luwu Tags (rfcs/tags.md): a trait can have another member of that name for tags. In a class,
    // `onObjects` is for either one.
    struct ClaimedName
    {
        std::optional<ClaimedMember> onValue;
        std::optional<ClaimedMember> onObjects;
        std::optional<ClaimedMember> onTags;
        // The metamethod that operators on the declaring class or trait value call. One that takes `Self` isn't read by name.
        std::optional<ClaimedMember> ownMetamethod;
    };

    DenseHashMap<AstName, ClaimedName> claimedMemberNames{{}};

    // Whether a class or trait value reads the member. A trait that needs this one reads a `traits` member by the same name.
    auto readByValue = [](Placement placement)
    {
        return placement.isOnValue() || placement.isPlacedOn(PlacementWord::Traits);
    };

    auto readByBoth = [&](Placement placement)
    {
        return readByValue(placement) && placement.isOnInstances();
    };

    // Reports a member whose name `other` has already. `sameValue` is whether the class or trait value has both.
    auto reportDuplicate = [&](const Name& name, const ClaimedMember& member, const ClaimedMember& other, bool sameValue)
    {
        // the shared one of the two, when the other has a single reader: the fix is to take a reader away from it
        const ClaimedMember* shared = nullptr;
        if (readByBoth(member.placement) && !readByBoth(other.placement))
            shared = &member;
        else if (readByBoth(other.placement) && !readByBoth(member.placement))
            shared = &other;

        bool fieldAndShared = shared && !sameValue && (member.isObjectField || other.isObjectField);

        if (fieldAndShared)
            report(name.location, "Duplicate %s member '%s': only a 'static' member can share a name with an object field", kind, name.name.value);
        else if (shared && shared->isImplicitMethod)
            report(
                name.location,
                "Duplicate %s member '%s': '%s.%s' would read both members. A method is shared with the %s value unless it's written "
                "'inherit(objects) function %s(self)'",
                kind,
                name.name.value,
                nameLocal->name.value,
                name.name.value,
                kind,
                name.name.value
            );
        else if (shared && shared->isWrittenShared && sameValue)
            report(
                name.location,
                "Duplicate %s member '%s': '%s.%s' would read both members. Write 'inherit(objects)' in place of 'shared' to put the "
                "shared one on objects only",
                kind,
                name.name.value,
                nameLocal->name.value,
                name.name.value
            );
        else
            report(name.location, "Duplicate %s member '%s'", kind, name.name.value);
    };

    // Reserves a member's name, or reports it when a member some reader also reads has it already
    auto claimMemberName = [&](const Name& name, const ClaimedMember& member)
    {
        ClaimedName& claimed = claimedMemberNames[name.name];

        // An `inherit()` without words was reported and names no reader. It clashes with every member of the same name, and
        // the second of the two is left out without another error.
        bool namesNoReader = member.placement.empty();
        bool clashesWithNoReader = claimed.onValue && claimed.onValue->placement.empty();
        if (clashesWithNoReader || (namesNoReader && (claimed.onValue || claimed.onObjects || claimed.onTags)))
            return false;

        bool onValue = readByValue(member.placement) || namesNoReader;
        bool onObjects = (isTrait ? member.placement.isPlacedOn(PlacementWord::Objects) : member.placement.isOnInstances()) || namesNoReader;
        bool onTags = isTrait && member.placement.isPlacedOn(PlacementWord::Tags);

        const ClaimedMember* other = nullptr;
        if (onValue && claimed.onValue)
            other = &*claimed.onValue;
        else if (onObjects && claimed.onObjects)
            other = &*claimed.onObjects;
        else if (onTags && claimed.onTags)
            other = &*claimed.onTags;

        if (!other)
        {
            if (onValue)
                claimed.onValue = member;
            if (onObjects)
                claimed.onObjects = member;
            if (onTags)
                claimed.onTags = member;

            return true;
        }

        reportDuplicate(name, member, *other, onValue && claimed.onValue);
        return false;
    };

    // Luwu Traits (rfcs/classes/traits.md): a trait's scoped members are only read qualified (`obj:Json:encode()`), so they
    // only clash with each other. An unscoped member may have the same name.
    DenseHashSet<AstName> scopedMemberNamespace{{}};

    auto claimScopedName = [&](const Name& name)
    {
        if (!scopedMemberNamespace.contains(name.name))
        {
            scopedMemberNamespace.insert(name.name);
            return true;
        }

        report(name.location, "Duplicate %s member '%s'", kind, name.name.value);
        return false;
    };

    // Luwu Traits (rfcs/classes/traits.md): the traits a member can be qualified with: a class's `implements` list, or the
    // traits a trait needs, whose scoped members it provides for the classes implementing it
    auto qualifierTraits = [&]() -> const AstArray<AstClassTraitRef>&
    {
        return isTrait ? needs : implements;
    };

    // Luwu Traits (rfcs/classes/traits.md): a member written `Json.name` is the class's version of trait Json's member
    // `name`, for Json alone, or a trait's version for the classes implementing it. Given the name's first part, parses the
    // rest and returns the trait it's qualified with, leaving `name` as the member's name; nullptr when no `.` follows.
    auto parseMemberQualifier = [&](Name& name, const char* context) -> AstExpr*
    {
        if (!FFlag::LuwuTraits || lexer.current().type != '.' || lexer.lookahead().type != Lexeme::Name)
            return nullptr;

        Location qualifierStart = name.location;
        AstExpr* qualifier = nameExpr(name);

        unsigned int oldRecursionCount = recursionCounter;
        while (lexer.current().type == '.' && lexer.lookahead().type == Lexeme::Name)
        {
            Position opPosition = lexer.current().location.begin;
            nextLexeme();
            Name next = parseName(context);
            // each name nests the qualifier one level deeper in the AST, as in parsePrimaryExpr
            incrementRecursionCounter("expression");

            if (lexer.current().type == '.' && lexer.lookahead().type == Lexeme::Name)
                qualifier =
                    allocator.alloc<AstExprIndexName>(Location(qualifierStart, next.location), qualifier, next.name, next.location, opPosition, '.');

            if (lexer.current().type != '.')
                name = next;
        }
        recursionCounter = oldRecursionCount;

        if (qualifierTraits().size == 0)
            report(
                qualifierStart,
                isTrait ? "Trait '%s' needs no traits, so it can't implement '%s.%s'" : "Class '%s' implements no traits, so it can't implement '%s.%s'",
                nameLocal->name.value,
                printedQualifier(qualifier).c_str(),
                name.name.value
            );

        return qualifier;
    };

    // The first `Name.field =` at or left of the `class` line whose `Name` isn't a listed trait. It's where a missing `end` is
    // reported if the class turns out to have none.
    std::optional<Lexeme> dedentedField;

    // Luwu Traits (rfcs/classes/traits.md): whether the class body continues with `Animal.species = value`. A class or trait that
    // lists any trait takes `Name.field =` as a member, because the trait may come through a listed trait's `needs` and the parser
    // can't look that up in another module. Anywhere else, the line reads as an assignment statement after a missing `end`.
    auto startsQualifiedField = [&]()
    {
        if (lexer.current().type != Lexeme::Name || lexer.lookahead().type != '.')
            return false;

        AstName first(lexer.current().name);
        for (const AstClassTraitRef& ref : qualifierTraits())
        {
            AstExpr* root = ref.trait;
            while (AstExprIndexName* index = root->as<AstExprIndexName>())
                root = index->expr;

            AstExprGlobal* global = root->as<AstExprGlobal>();
            AstExprLocal* local = root->as<AstExprLocal>();
            AstName rootName = global ? global->name : local ? local->local->name : AstName();
            if (rootName == first)
                return true;
        }

        if (qualifierTraits().size == 0 || first == "self" || !assignsDottedName())
            return false;

        if (!dedentedField && lexer.current().location.begin.column <= start.begin.column)
            dedentedField = lexer.current();

        return true;
    };

    // Luwu Traits (rfcs/classes/traits.md): the qualified implementations, `Json.encode`, which don't share the class's names
    std::unordered_set<std::string> qualifiedMemberNamespace;

    auto claimQualifiedName = [&](const std::string& qualifiedName, const Location& location)
    {
        if (qualifiedMemberNamespace.insert(qualifiedName).second)
            return true;

        report(location, "Duplicate %s member '%s'", kind, qualifiedName.c_str());
        return false;
    };

    // Luwu Classes (rfcs/classes): a name the language gives a meaning may only have the access specifier its registry entry
    // allows (ClassMemberName::access). `placementText` is the placement modifier of a member on the class value, or empty for
    // one each object has. `body` is the function's, or null for a field.
    auto checkSpecialNameAccess = [&](const ClassMemberName& special,
                                      const AstName& name,
                                      const Location& nameLocation,
                                      AstClassMemberVisibility visibility,
                                      const std::optional<Location>& qualifierLocation,
                                      const std::string& placementText,
                                      AstExprFunction* body)
    {
        bool isPrivate = visibility == AstClassMemberVisibility::Private;

        if (special.access == ClassMemberNameAccess::Public && isPrivate && qualifierLocation)
        {
            // the method to write instead, with the operator's parameters
            std::string params;
            for (size_t i = 0; body && i < body->args.size; ++i)
                params += std::string(i > 0 ? ", " : "") + body->args.data[i]->name.value;
            if (body && body->vararg)
                params += body->args.size > 0 ? ", ..." : "...";

            report(
                *qualifierLocation,
                "Operator overload '%s' may not be 'private'; use 'public' explicitly or by omitting an access specifier. If you need "
                "to enforce private access, write a 'private function %s(%s)' instead",
                name.value,
                name.value + 2,
                params.c_str()
            );
            addEditToReported(*qualifierLocation, *qualifierLocation, "public");
        }
        else if (special.access == ClassMemberNameAccess::Private && !isPrivate)
        {
            // a field on the class value is the class's okness, and a field of each object the object's
            bool onClassValue = !placementText.empty();
            const char* space = onClassValue ? " " : "";
            const char* changes = onClassValue ? "your class changes" : "objects of your class change";

            Location where = qualifierLocation ? *qualifierLocation : nameLocation;
            report(
                where,
                "The '%s' field or function must be 'private'; consider 'private %s%sconst %s = false' unless %s ok-status over time",
                name.value,
                placementText.c_str(),
                space,
                name.value,
                changes
            );
            if (qualifierLocation)
                addEditToReported(where, where, "private");
        }
    };

    // Members without an access specifier, collected while parsing the body. Whether they are errors
    // depends on whether any other member has a specifier, which is only known once the whole class is
    // parsed (see the all-or-nothing check after the body, rfcs/classes).
    // (location, what the message calls the member: "function", "field", or a nested declaration's keyword)
    std::vector<std::pair<Location, const char*>> unqualifiedMemberLocations;
    std::vector<Location> explicitPublicQualifierLocations;
    // Primary constructor parameters whose field the class body restates with an explicit access
    // specifier: that is the other place a parameter's field may be qualified.
    DenseHashSet<AstName> paramsQualifiedInBody{{}};

    // Set once we conclude the class was never closed, so the trailing `end` isn't reported missing a
    // second time.
    bool unterminated = false;

    // `local x = 1` indented deeper than the `class` line is a member with a stray `local`. At the same indentation as the
    // `class` line, it's the statement after a missing `end`.
    auto isLocalMember = [&]()
    {
        if (lexer.current().type != Lexeme::ReservedLocal || lexer.current().location.begin.column <= start.begin.column)
            return false;

        Lexeme::Type next = lexer.lookahead().type;
        return next == Lexeme::Name || next == Lexeme::ReservedFunction;
    };

    auto reportMissingEnd = [&](const Lexeme& at)
    {
        report(at.location, "Expected 'end' (to close '%s' at line %d), got %s", kind, classKeywordLocation.begin.line + 1, at.toString().c_str());
    };

    while (!classBodyEnds())
    {
        // A class body and a statement list overlap: `const x = f()` is valid as either. So a class
        // missing its `end` swallows the statements after it, and the error shows up at whichever token
        // finally isn't a member, often many lines away. When the current token reads as a statement,
        // report the missing `end` here and hand the rest of the file back to the enclosing block.
        if (!isLocalMember() && !startsQualifiedField() && classBodyLooksLikeStatement(start))
        {
            if (!reportDedentedClassEnd(start, kind, classKeywordLocation))
                reportMissingEnd(dedentedField ? *dedentedField : lexer.current());
            unterminated = true;
            break;
        }

        const Position memberStart = lexer.current().location.begin;
        std::optional<Location> qualifierLocation;
        AstClassMemberVisibility visibility = AstClassMemberVisibility::Public;

        // Luwu Classes (rfcs/classes): a class method may carry attributes, like a free function:
        // `@native function update(self) end`. They can go on either side of the access specifier.
        // `@native private function` reads well when the attribute has its own line, and
        // `private @native function` when it doesn't. They can't go on both sides at once, so a reader
        // only has to look in one place.
        AstArray<AstAttr*> attributes{nullptr, 0};
        TempVector<CstAttrList*> cstAttrLists(scratchCstAttrList);

        auto parseMemberAttributes = [&]()
        {
            attributes = parseAttributes(AstAttr::Context::ClassMember, FFlag::LuauCstAttr ? &cstAttrLists : nullptr);
        };

        if (attributesFollow())
            parseMemberAttributes();

        // Luwu Traits (rfcs/classes/traits.md): a member's modifiers, in this order:
        //   expect, `class to implement` or `trait to implement`, public or private, scoped, shared, static, own or inherit(...),
        //   final, const
        // Each word is a modifier only where a member follows it, so `expect: number` is a field named `expect`. The
        // words are collected first and their order checked after, so a misordered member still parses as written.
        std::optional<Location> expectLocation;
        AstClassExpectTarget expectTarget = AstClassExpectTarget::Any;
        std::optional<Location> expectTargetLocation;
        // The placement modifier: `shared`, `static`, `own`, or an `inherit(...)` pattern. `placement` holds the readers it names and is
        // empty when the member has no modifier.
        Placement placement;
        PlacementKeyword placementKeyword = PlacementKeyword::None;
        AstClassInheritPattern* inheritPattern = nullptr;
        std::optional<Location> placementLocation;
        std::optional<Location> scopedLocation;
        std::optional<Location> finalLocation;
        std::optional<Location> constLocation;
        std::optional<AstClassPositionModifier> positionModifier;
        // Luwu Enums (rfcs/nested-declarations.md): AstClassNestedDeclaration::variantLocation and associatedLocation
        std::optional<Location> variantLocation;
        std::optional<Location> associatedLocation;

        // how messages name the member's placement modifier
        auto placementText = [&]() -> std::string
        {
            return inheritPattern ? classInheritPatternText(*inheritPattern) : toString(placementKeyword);
        };

        // The modifiers of the member, once its kind says which readers it has without a placement modifier
        auto memberModifiers = [&](Placement readers, AstExpr* qualifiedTrait)
        {
            return AstClassMemberModifiers{
                qualifierLocation,
                visibility,
                expectLocation,
                expectTarget,
                expectTargetLocation,
                scopedLocation,
                readers,
                placementKeyword,
                inheritPattern,
                placementLocation,
                finalLocation,
                qualifiedTrait,
            };
        };

        // `private local x`
        auto localFollows = [&]()
        {
            const Lexeme& next = lexer.lookahead();
            return next.type == Lexeme::ReservedLocal && next.location.begin.line == lexer.current().location.begin.line;
        };

        // An access specifier, like any modifier, only counts as one when a member follows it. `public: number` is a
        // member *named* `public`. The RFC disallows that name, and reporting it is clearer than reporting a missing
        // field name (rfcs/classes). An attribute can only introduce a method, so it counts as a member following the
        // specifier: `private @native function ...`.
        // Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): a numerical field's
        // name is a number, `public const 1: Node`
        auto memberNameFollows = [&]()
        {
            Lexeme::Type next = lexer.lookahead().type;
            return next == Lexeme::Name || numericalFieldNameFollows(lexer.lookahead());
        };

        auto modifierIntroducesMember = [&]()
        {
            Lexeme::Type next = lexer.lookahead().type;
            return memberNameFollows() || next == Lexeme::ReservedFunction || next == Lexeme::Attribute || next == Lexeme::AttributeOpen ||
                   localFollows();
        };

        std::vector<WrittenClassModifier> written;
        // set when a modifier is still being typed, which ends the member there
        bool abandonedMember = false;

        while (lexer.current().type == Lexeme::Name || isLocalMember())
        {
            if (lexer.current().type == Lexeme::ReservedLocal)
            {
                const Location stray = lexer.current().location;
                report(stray, kLocalMemberError, kind);
                addEditToReported(stray, stray, "");
                nextLexeme();
                continue;
            }

            AstName word(lexer.current().name);
            Location location = lexer.current().location;
            bool memberFollows = modifierIntroducesMember();

            // Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): `position(n)` goes right
            // in front of the field's name
            if (classPositionFollows())
            {
                size_t errorsBefore = parseErrors.size();
                AstClassPositionModifier modifier = parseClassPositionModifier();
                written.push_back({WrittenClassModifier::Position, "position(n)", modifier.location});
                if (!positionModifier)
                    positionModifier = modifier;

                // The field may not be typed yet, and the class's `end` mustn't be read as its name. `position(1): T`
                // left the name out, which the field reports.
                Lexeme::Type next = lexer.current().type;
                bool fieldFollows = next == Lexeme::Name || numericalFieldNameFollows(lexer.current()) || next == ':' || next == '=' ||
                                    next == Lexeme::ReservedFunction;
                if (!fieldFollows)
                {
                    if (parseErrors.size() == errorsBefore)
                        report(lexer.current().location, "Expected a field after 'position(n)', got %s", lexer.current().toString().c_str());
                    abandonedMember = true;
                    break;
                }
                continue;
            }

            // Luwu Classes (rfcs/classes): functions in a class are always const, so `const function` is rejected
            // rather than being read as a field -- it's valid outside a class, and easy to paste into one. The `const`
            // is dropped so the function itself still parses.
            if (word == "const" && lexer.lookahead().type == Lexeme::ReservedFunction)
            {
                report(location, kConstFunctionError, kind);
                addEditToReported(location, location, "");
                nextLexeme();
                continue;
            }

            PlacementKeyword keyword = FFlag::LuwuTraits ? findPlacementKeyword(word.value) : PlacementKeyword::None;

            // Luwu Traits (rfcs/classes/traits.md): `own` is spelled `own`
            bool writtenTraitOnly = FFlag::LuwuTraits && word == "traitonly" && memberFollows;
            if (writtenTraitOnly)
            {
                report(location, "Write 'own' here: 'traitonly' isn't a modifier");
                addEditToReported(location, location, "own");
                keyword = PlacementKeyword::Own;
            }
            // `class to implement` or `trait to implement`. Right after `expect`, `class` or `trait` followed by another
            // name on its line is the phrase too, half typed, since neither can name a field there.
            bool nameFollowsOnLine =
                lexer.lookahead().type == Lexeme::Name && lexer.lookahead().location.begin.line == location.begin.line;
            bool afterExpect = !written.empty() && written.back().rank == WrittenClassModifier::Expect;
            bool targetFollows = FFlag::LuwuTraits && (word == "class" || word == "trait") && nameFollowsOnLine &&
                                 (AstName(lexer.lookahead().name) == "to" || afterExpect);

            if (targetFollows)
            {
                AstClassExpectTarget target = word == "class" ? AstClassExpectTarget::Class : AstClassExpectTarget::Trait;
                nextLexeme(); // `class` or `trait`

                // Reports a missing word of the phrase. A prefix of it is the word being typed, which is consumed so the
                // member reports nothing else.
                bool halfTyped = false;
                auto phraseWord = [&](const char* expected, const char* message)
                {
                    const Lexeme& current = lexer.current();
                    if (current.type == Lexeme::Name && AstName(current.name) == expected)
                    {
                        nextLexeme();
                        return true;
                    }

                    report(current.location, message, word.value, current.toString().c_str());

                    bool prefix = current.type == Lexeme::Name && current.location.begin.line == location.begin.line &&
                                  strncmp(expected, current.name, strlen(current.name)) == 0;
                    if (prefix)
                    {
                        halfTyped = true;
                        nextLexeme();
                    }
                    return false;
                };

                Location end = lexer.current().location;
                bool complete = phraseWord("to", "Expected 'to implement' after '%s', got %s");
                if (complete)
                {
                    end = lexer.current().location;
                    // Luwu Traits (rfcs/classes/traits.md): a class `implements` a trait, so the phrase says `implement`
                    if (lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == "override")
                    {
                        report(lexer.current().location, "Write 'implement' here: '%s to implement'", word.value);
                        addEditToReported(lexer.current().location, lexer.current().location, "implement");
                        nextLexeme();
                    }
                    else
                    {
                        phraseWord("implement", "Expected 'implement' after '%s to', got %s");
                    }
                }

                if (halfTyped)
                {
                    abandonedMember = true;
                    break;
                }

                Location phrase(location, end);
                written.push_back({WrittenClassModifier::Target, classExpectTargetText(target), phrase});

                if (!expectTargetLocation)
                {
                    expectTarget = target;
                    expectTargetLocation = phrase;
                }
                continue;
            }

            // Luwu Traits (rfcs/classes/traits.md): `inherit(own & classes)`, a misspelling of it (`inherits(own)`), or
            // `inherit` with its parentheses left out (`inherit function f()`, `inherit own x = 1`, `inherit Animal`). Anywhere
            // else, `inherit` names a member.
            const Lexeme& after = lexer.lookahead();
            bool afterOnLine = after.location.begin.line == location.begin.line;
            bool misspelled = after.type == '(' && isInheritMisspelling(word.value);
            bool parenFollows = after.type == '(' && (word == "inherit" || misspelled);
            bool nameAfter = after.type == Lexeme::Name &&
                             (findEnabledPlacementWord(after.name) || isupper(static_cast<unsigned char>(after.name[0])));
            bool parensLeftOut = word == "inherit" && (after.type == Lexeme::ReservedFunction || nameAfter);
            bool patternFollows = FFlag::LuwuTraits && afterOnLine && (parenFollows || parensLeftOut);
            if (patternFollows)
            {
                size_t errorsBefore = parseErrors.size();

                if (misspelled)
                {
                    report(location, "Write 'inherit' here: '%s' isn't a modifier", word.value);
                    addEditToReported(location, location, "inherit");
                }

                AstClassInheritPattern* pattern = parseClassInheritPattern(isTrait);
                written.push_back({WrittenClassModifier::Placement, "inherit", pattern->location});
                inheritPatternsWritten.push_back(pattern);

                // The member the pattern places may not be typed yet. A pattern that was already reported needs nothing
                // more, and the class's `end` mustn't be read as the field's name.
                Lexeme::Type next = lexer.current().type;
                bool placedMemberFollows = next == Lexeme::Name || next == Lexeme::ReservedFunction || next == Lexeme::Attribute ||
                                           next == Lexeme::AttributeOpen;
                if (!placedMemberFollows)
                {
                    if (parseErrors.size() == errorsBefore)
                        report(
                            lexer.current().location,
                            "Expected a field or function after '%s', got %s",
                            classInheritPatternText(*pattern).c_str(),
                            lexer.current().toString().c_str()
                        );
                    abandonedMember = true;
                    break;
                }

                if (placementLocation)
                    continue;

                inheritPattern = pattern;
                placement = pattern->placement.in(isTrait);
                placementLocation = pattern->location;
                continue;
            }

            if (FFlag::DebugLuwuNestedDeclarations && (word == "variant" || word == "associated"))
                variantWordLocations.push_back(location);

            if (!memberFollows)
                break;

            if (word == "public" || word == "private")
            {
                written.push_back({WrittenClassModifier::Access, word.value, location});

                if (!qualifierLocation)
                {
                    qualifierLocation = location;
                    if (word == "private")
                    {
                        visibility = AstClassMemberVisibility::Private;
                        sawPrivateMember = true;
                    }
                    else
                        explicitPublicQualifierLocations.push_back(location);
                }

                nextLexeme();

                // `public @native function` -- the attributes may equally well follow the access specifier.
                if (attributesFollow())
                {
                    if (attributes.size > 0)
                    {
                        report(lexer.current().location, "Attributes on a %s member must all be written on the same side of the access specifier", kind);

                        // Report and keep going: both lists are still kept on the function, so the member
                        // behaves as written and the CST has an entry for every attribute it prints.
                        AstArray<AstAttr*> after = parseAttributes(AstAttr::Context::ClassMember, FFlag::LuauCstAttr ? &cstAttrLists : nullptr);
                        attributes = concatAttributes(attributes, after);
                    }
                    else
                        parseMemberAttributes();
                }
                continue;
            }

            // The attributes are kept, and the field behaves as if they were written before `const`.
            const Lexeme::Type afterWord = lexer.lookahead().type;
            if (word == "const" && FFlag::LuwuAttributesEverywhere && (afterWord == Lexeme::Attribute || afterWord == Lexeme::AttributeOpen))
            {
                written.push_back({WrittenClassModifier::Const, "const", location});
                if (!constLocation)
                    constLocation = location;

                nextLexeme();
                report(lexer.current().location, "Attributes on a %s field must be written before 'const'", kind);
                AstArray<AstAttr*> after = parseAttributes(AstAttr::Context::ClassMember, FFlag::LuauCstAttr ? &cstAttrLists : nullptr);
                attributes = concatAttributes(attributes, after);
                continue;
            }

            // The remaining modifiers can't be followed by an attribute
            bool nameOrFunctionFollows = memberNameFollows() || lexer.lookahead().type == Lexeme::ReservedFunction || localFollows();
            if (!nameOrFunctionFollows)
                break;

            if (FFlag::LuwuTraits && word == "expect")
            {
                written.push_back({WrittenClassModifier::Expect, "expect", location});
                if (!expectLocation)
                    expectLocation = location;
            }
            else if (FFlag::LuwuTraits && word == "scoped")
            {
                written.push_back({WrittenClassModifier::Scoped, "scoped", location});
                if (!scopedLocation)
                    scopedLocation = location;
            }
            else if (keyword != PlacementKeyword::None)
            {
                written.push_back({WrittenClassModifier::Placement, word.value, location});
                if (!placementLocation)
                {
                    placementKeyword = keyword;
                    placement = placementOf(keyword);
                    placementLocation = location;
                }
            }
            else if (FFlag::LuwuTraits && word == "final")
            {
                written.push_back({WrittenClassModifier::Final, "final", location});
                if (!finalLocation)
                    finalLocation = location;
            }
            // Luwu Enums (rfcs/nested-declarations.md): `variant` and `associated` before a declaration. Either word
            // followed by a member is a modifier. A field with either name is written with a type or another modifier
            // (`variant: Kind`).
            else if (FFlag::DebugLuwuNestedDeclarations && (word == "variant" || word == "associated"))
            {
                written.push_back({WrittenClassModifier::Variant, word.value, location});
                std::optional<Location>& slot = word == "variant" ? variantLocation : associatedLocation;
                if (!variantLocation && !associatedLocation)
                    slot = location;
            }
            else if (word == "const" && memberNameFollows())
            {
                written.push_back({WrittenClassModifier::Const, "const", location});
                if (!constLocation)
                    constLocation = location;
            }
            else
                break;

            nextLexeme();
        }

        if (abandonedMember)
            continue;

        reportClassModifierOrder(written);

        // Luwu Traits (rfcs/classes/traits.md): only traits are needed by other traits
        if (inheritPattern && !isTrait && placement.isPlacedOn(PlacementWord::Traits))
        {
            report(inheritPattern->location, "Remove 'traits': a class has no traits that need it, only a trait does");
            if (placement != PlacementWord::Traits)
                addEditToReported(inheritPattern->location, inheritPattern->location, classInheritPatternText(*inheritPattern, PlacementWord::Traits));
        }

        // Luwu Nested Declarations (rfcs/nested-declarations.md): `type X = T`, `class Node ... end` and `trait Shape ... end`
        // declare a member type, class or trait. `own const Argument = class InvalidArgument ... end` declares a class under
        // another member name, given with the `=` after it.
        auto parseNestedDeclaration = [&](const std::optional<Name>& renamedMember, std::optional<Location> equalsLocation)
        {
            AstName word(lexer.current().name);
            Location keywordLocation = lexer.current().location;
            bool declaresType = word == "type";
            bool declaresTag = word == "tag";
            checkLuwuFeature(keywordLocation, kNestedDeclarationsFeature, FFlag::DebugLuwuNestedDeclarations);

            // what a nested declaration takes is an access specifier and a placement
            std::optional<Location> unsupported = expectLocation ? expectLocation : scopedLocation ? scopedLocation : finalLocation;
            if (unsupported)
                report(*unsupported, "Remove this modifier: a %s declared in a %s takes only 'public', 'private' and a placement", word.value, kind);
            else if (attributes.size > 0)
                report(attributes.data[0]->location, "Remove the attributes: a %s declared in a %s can't take them", word.value, kind);

            if (constLocation && declaresType)
            {
                report(*constLocation, "Remove 'const': types are always immutable");
                addEditToReported(*constLocation, *constLocation, "");
            }

            if (positionModifier)
            {
                report(positionModifier->location, "Remove 'position(n)': a %s declared in a %s has no position", word.value, kind);
                addEditToReported(positionModifier->location, positionModifier->location, "");
            }

            // Luwu Enums (rfcs/nested-declarations.md): a class, trait or enum declared in an enum is a variant unless it's
            // written `associated`, and one declared in a trait only when it's written `variant`
            std::optional<Location> variantWord = variantLocation ? variantLocation : associatedLocation;
            const char* variantText = variantLocation ? "variant" : "associated";
            bool takesVariantWord = isTrait && !declaresType;
            if (variantWord && declaresType)
                report(*variantWord, "Remove '%s': a type is never a variant", variantText);
            else if (variantWord && !isTrait)
                report(*variantWord, "Remove '%s': only traits and enums have variants", variantText);

            if (variantWord && !takesVariantWord)
                addEditToReported(*variantWord, *variantWord, "");

            AstClassNestedDeclaration nested;
            nested.variantLocation = takesVariantWord ? variantLocation : std::nullopt;
            nested.associatedLocation = takesVariantWord ? associatedLocation : std::nullopt;
            nested.qualifierLocation = qualifierLocation;
            nested.visibility = visibility;
            // a written placement replaces the default `own const`, so only a written `const` keeps the class const
            bool placementWritten = placementLocation.has_value();
            nested.placement = placementWritten ? placement : kOwnPlacement.in(isTrait);
            nested.placementKeyword = placementKeyword;
            nested.placementLocation = placementLocation;
            nested.inheritPattern = inheritPattern;
            // `Argument = class ...` without a placement reads like a field in each object
            if (renamedMember && !placementWritten)
            {
                report(
                    renamedMember->location,
                    "Write 'own const %s' here: without a placement, '%s = %s' reads like a field of each object",
                    renamedMember->name.value,
                    renamedMember->name.value,
                    word.value
                );
                Position before = constLocation ? constLocation->begin : renamedMember->location.begin;
                addEditToReported(renamedMember->location, Location(before, before), constLocation ? "own " : "own const ");
            }
            nested.isConst = declaresType || !placementWritten || constLocation.has_value();
            nested.constLocation = declaresType ? std::nullopt : constLocation;

            // Records a nested declaration once its name is known; false when the name can't be used
            auto addNested = [&](const AstClassNestedDeclaration& added, const Location& nameLocation, AstName declaredName) -> bool
            {
                if (declaredName == nameError)
                    return false;

                if (memberTypeNames.contains(declaredName))
                {
                    report(nameLocation, "Duplicate member type '%s' in %s '%s'", declaredName.value, kind, name->name.value);
                    return false;
                }
                memberTypeNames.insert(declaredName);

                // a nested class or trait is a member too and shares the member names. Without a placement it's `own`.
                ClaimedMember claim{
                    added.placement,
                    /* isObjectField= */ false,
                    /* isImplicitMethod= */ false,
                    added.placementKeyword == PlacementKeyword::Shared,
                };
                if (added.classDecl && !claimMemberName(Name(declaredName, nameLocation), claim))
                    return false;

                if (!qualifierLocation)
                    unqualifiedMemberLocations.push_back({nameLocation, declaresType ? "type" : word.value});

                nestedDeclarations.push_back(added);
                return true;
            };

            // A nested declaration's depth is counted here instead of in recursionCounter: parseClassStat reads recursionCounter to
            // tell a top-level class from one in a block
            auto enterNestedDeclaration = [&]()
            {
                nestedDeclarationDepth++;
                if (nestedDeclarationDepth > unsigned(FInt::LuauRecursionLimit))
                    ParseError::raise(
                        keywordLocation, "Exceeded allowed recursion depth; simplify your nested declarations to make the code compile"
                    );
            };

            // Luwu Tags (rfcs/tags.md): `tag Continue`, `tag A, B`, or `tag Wins(count: number) with ... end`
            if (declaresTag)
            {
                nextLexeme(); // `tag`
                Location declarationStart = written.empty() ? keywordLocation : written.front().location;

                enterNestedDeclaration();

                std::optional<Position> outerEnclosingBodyStart = enclosingBodyStart;
                enclosingBodyStart = start.begin;

                size_t errorsBefore = parseErrors.size();
                std::optional<Location> classWord;
                std::vector<AstStatClass*> tags;
                for (bool first = true; first || lexer.current().type == ','; first = false)
                {
                    Location start = declarationStart;
                    if (!first)
                    {
                        start = lexer.current().location;
                        nextLexeme(); // `,`
                    }

                    AstStat* stat =
                        parseClassStat(start, /* exported= */ false, keywordLocation, {nullptr, 0}, declared, false, parseTagKind(classWord), nameLocal);
                    nested.classDecl = stat->as<AstStatClass>();
                    if (!nested.classDecl)
                        continue;

                    nested.classDecl->tagStatement.continuesList = !first;
                    tags.push_back(nested.classDecl);
                    addNested(nested, nested.classDecl->name->location, names.getOrAdd(nested.classDecl->memberName()));
                }
                reportFieldInTagList(tags);
                shareTagListTraits(tags);

                AstStatClass* body = parseTagEnding(declarationStart, tags, classWord, errorsBefore, declared, nameLocal);
                if (body)
                {
                    nested.classDecl = body;
                    nestedDeclarations.push_back(nested);
                    // The tags implement the trait, and a trait is declared before what implements it. A tag whose name was refused isn't in the list.
                    auto firstTag = std::find_if(
                        scratchNestedDeclarations.begin(),
                        scratchNestedDeclarations.end(),
                        [&](const AstClassNestedDeclaration& added)
                        {
                            return std::find(tags.begin(), tags.end(), added.classDecl) != tags.end();
                        }
                    );
                    if (firstTag != scratchNestedDeclarations.end())
                        std::rotate(firstTag, scratchNestedDeclarations.end() - 1, scratchNestedDeclarations.end());
                }
                enclosingBodyStart = outerEnclosingBodyStart;
                nestedDeclarationDepth--;
                return;
            }

            // Luwu Enums (rfcs/nested-declarations.md): a variant is always an `own const` member. Writing `own const`
            // restates it, and any other placement is an error.
            bool isVariant = takesVariantWord && (variantLocation || (isEnum && !associatedLocation));
            bool writesOwnConst = placementKeyword == PlacementKeyword::Own && constLocation;
            if (isVariant && placementWritten && !writesOwnConst)
            {
                report(*placementLocation, "Remove '%s': a variant is always an 'own const' member", placementText().c_str());
                addEditToReported(*placementLocation, *placementLocation, "");
            }

            Location nameLocation;
            AstName declaredName;

            if (declaresType)
            {
                nextLexeme(); // `type`
                TypeDeclarationSiteGuard site(*this, {});
                AstStat* stat = parseTypeAlias(keywordLocation, /* exported= */ false, keywordLocation.begin, keywordLocation);
                nested.typeAlias = stat->as<AstStatTypeAlias>();
                LUAU_ASSERT(nested.typeAlias);

                if (nested.typeAlias->qualifiers.size > 0)
                {
                    Location path(nested.typeAlias->qualifiers.data[0].location, nested.typeAlias->nameLocation);
                    const char* typeName = nested.typeAlias->name.value;
                    report(path, "Write 'type %s' here: a type in a %s body declares a member of the %s", typeName, kind, kind);
                    addEditToReported(path, path, typeName);
                }

                nameLocation = nested.typeAlias->nameLocation;
                declaredName = nested.typeAlias->name;
            }
            else
            {
                nextLexeme(); // `class` or `trait`
                // the declaration starts at its first modifier, which is where its body's indentation is measured from
                Location declarationStart = written.empty() ? keywordLocation : written.front().location;
                enterNestedDeclaration();
                AstStat* stat = parseClassStat(
                    declarationStart,
                    /* exported= */ false,
                    keywordLocation,
                    {nullptr, 0},
                    declared,
                    word == "trait" || word == "enum",
                    AstTagKind::None,
                    nameLocal,
                    renamedMember,
                    word == "enum"
                );
                nestedDeclarationDepth--;
                nested.classDecl = stat->as<AstStatClass>();
                if (nested.classDecl)
                    nested.classDecl->equalsLocation = equalsLocation;

                // a duplicate name is reported and the class dropped (classesWithinModule)
                if (!nested.classDecl)
                    return;

                nameLocation = nested.classDecl->memberNameLocation.value_or(nested.classDecl->name->location);
                // the interned member name, which name sets compare by pointer
                declaredName = names.getOrAdd(nested.classDecl->memberName());
            }

            addNested(nested, nameLocation, declaredName);
        };

        if (nestedClassDeclarationFollows())
        {
            parseNestedDeclaration(std::nullopt, std::nullopt);
            continue;
        }

        // Luwu Enums (rfcs/nested-declarations.md): `variant` and `associated` only go before a declaration
        auto reportMisplacedVariantWord = [&](bool beforeField)
        {
            std::optional<Location> variantWord = variantLocation ? variantLocation : associatedLocation;
            const char* text = variantLocation ? "variant" : "associated";
            if (variantWord && beforeField)
                report(
                    *variantWord,
                    "Write '%s: T' to declare a field named '%s'. As a modifier, '%s' only goes before a class, trait or enum",
                    text,
                    text,
                    text
                );
            else if (variantWord)
            {
                report(*variantWord, "Remove '%s': only a class, trait or enum can be a variant", text);
                addEditToReported(*variantWord, *variantWord, "");
            }
        };

        if (expectLocation && !isTrait)
            report(*expectLocation, "Only traits can 'expect' members");
        else if (expectTargetLocation && !isTrait)
            report(*expectTargetLocation, "Only traits can 'expect' members");
        else if (expectTargetLocation && !expectLocation)
        {
            Location target = *expectTargetLocation;
            report(target, "Write 'expect' before '%s': it says who provides an expected member", classExpectTargetText(expectTarget));
            addEditToReported(target, Location(target.begin, target.begin), "expect ");
        }

        // Luwu Traits (rfcs/classes/traits.md): a class that writes `scoped` on a member of a trait it implements most likely
        // means to give the trait's scoped member its value. That error names the qualified spelling once the name is known.
        std::optional<Location> scopedInClass;
        if (scopedLocation && !isTrait && implements.size > 0)
            scopedInClass = scopedLocation;
        else if (scopedLocation && !isTrait)
            report(*scopedLocation, "Only traits can have 'scoped' members");
        else if (scopedLocation && placement == kOwnPlacement)
        {
            report(*placementLocation, "Remove '%s': a scoped member is on each implementing class", placementText().c_str());
            addEditToReported(*placementLocation, *placementLocation, "");
        }

        auto reportScopedInClass = [&](const Name& memberName, bool isFunction)
        {
            std::string trait = implements.size == 1 ? printedQualifier(implements.data[0].trait) : "Trait";
            std::string spelling = isFunction ? format("function %s.%s(...)", trait.c_str(), memberName.name.value)
                                              : format("%s.%s = value", trait.c_str(), memberName.name.value);
            const char* leaveOut = constLocation && !isFunction ? "'scoped' and 'const'" : "'scoped'";
            report(
                *scopedInClass,
                "Write '%s' to %s: a class names the trait and leaves out %s",
                spelling.c_str(),
                isFunction ? "implement a trait's scoped function" : "give a trait's scoped field its value",
                leaveOut
            );

            // with one trait in the list, `scoped shared x` becomes `shared Trait.x`
            Position kept = constLocation && !isFunction ? constLocation->begin : memberName.location.begin;
            if (implements.size == 1 && scopedInClass->end < kept)
            {
                std::string between = sourceAt(Location(scopedInClass->end, kept));
                between.erase(0, between.find_first_not_of(" \t"));
                std::string replacement = between + trait + "." + memberName.name.value;
                addEditToReported(*scopedInClass, Location(*scopedInClass, memberName.location), std::move(replacement));
            }
        };

        if (finalLocation && !isTrait)
            report(*finalLocation, "Only trait members can be 'final'");
        else if (finalLocation && expectLocation)
            report(*finalLocation, "Expected members can't be 'final'");
        else if (finalLocation && placement == kOwnPlacement)
        {
            report(*finalLocation, "Remove 'final': nothing can override an 'own' member");
            addEditToReported(*finalLocation, *finalLocation, "");
        }

        // Attributes are parsed before the member kind is known, and both members can carry them, so
        // the only shapes rejected here are the ones that are no member at all -- the class's own
        // `end` above all, which must not be parsed as a field name or it swallows the rest of the
        // file. The attributes were consumed either way, so this makes progress.
        const bool attributedMemberFollows =
            lexer.current().type == Lexeme::ReservedFunction || (FFlag::LuwuAttributesEverywhere && lexer.current().type == Lexeme::Name);
        if (attributes.size > 0 && !attributedMemberFollows)
        {
            if (FFlag::LuwuAttributesEverywhere)
            {
                report(
                    lexer.current().location,
                    "Expected 'function' or a field name after attribute, but got %s instead",
                    lexer.current().toString().c_str()
                );
            }
            else
            {
                report(lexer.current().location, "Expected 'function' after attribute, but got %s instead", lexer.current().toString().c_str());
            }

            attributes = {nullptr, 0};

            // Without the feature, a field name still parses as a field, with whatever access specifier came
            // with it. Anything else, most often the class's own `end`, goes back around the loop: parsing it
            // as a field would consume the `end` and swallow the rest of the file.
            if (FFlag::LuwuAttributesEverywhere || lexer.current().type != Lexeme::Name)
                continue;
        }

        if (lexer.current().type == Lexeme::ReservedFunction)
            reportMisplacedVariantWord(/* beforeField= */ false);

        // Luwu Classes (rfcs/classes): anything but `function` starts a property, qualified or not
        // (upstream requires a qualifier here); whether the class needed qualifiers is checked after
        // the class body.
        if (lexer.current().type != Lexeme::ReservedFunction)
        {
            bool isConst = constLocation.has_value();

            if (finalLocation && constLocation)
                report(*constLocation, "'final' fields are already const");

            // Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): a numerical field's
            // name is its position, `1: string`. `position(1): string` left the name out, and is read as that field.
            std::optional<Name> propName;
            bool numericalName = numericalFieldNameFollows(lexer.current());
            bool positionWithoutName = positionModifier && positionModifier->position && (lexer.current().type == ':' || lexer.current().type == '=');

            if (numericalName)
            {
                propName = parseClassNumericalFieldName(positionModifier);
                positionModifier = std::nullopt;
            }
            else if (positionWithoutName)
            {
                std::string position = std::to_string(*positionModifier->position);
                propName = Name(names.getOrAdd(position.c_str()), positionModifier->location);
            }
            else
            {
                propName = parseNameOpt("class field name");
                if (!propName)
                {
                    nextLexeme(); // skip the unexpected token to avoid an infinite loop
                    continue;
                }
            }

            // Luwu Traits (rfcs/classes/traits.md): `Animal.species = value` gives trait Animal's scoped field its value for
            // this class
            AstExpr* qualifiedTrait = numericalName || positionWithoutName ? nullptr : parseMemberQualifier(*propName, "class field name");
            // Luwu Nested Declarations (rfcs/nested-declarations.md): `own const Argument = class InvalidArgument ... end`
            if (!qualifiedTrait && lexer.current().type == '=' && nestedClassKeywordFollowsEquals())
            {
                Location equalsLocation = lexer.current().location;
                nextLexeme(); // `=`
                parseNestedDeclaration(propName, equalsLocation);
                continue;
            }
            if (scopedInClass && !qualifiedTrait)
                reportScopedInClass(*propName, /* isFunction= */ false);

            // Luwu Enums (rfcs/nested-declarations.md): a declaration still being typed after `variant` (`variant cla`, a
            // name without a type or value) gets one error and no field
            std::optional<Location> variantWord = variantLocation ? variantLocation : associatedLocation;
            bool declarationBeingTyped = variantWord && !qualifiedTrait && lexer.current().type != ':' && lexer.current().type != '=';
            if (declarationBeingTyped)
            {
                report(*variantWord, "Expected a class, trait or enum declaration after '%s'", variantLocation ? "variant" : "associated");
                continue;
            }
            reportMisplacedVariantWord(/* beforeField= */ true);

            std::string qualifiedName;
            if (qualifiedTrait)
            {
                qualifiedName = printedQualifier(qualifiedTrait) + "." + propName->name.value;

                // Luwu Traits (rfcs/classes/traits.md): the class spells the field's placement, `shared Animal.kind = v` for a
                // `scoped shared` field and `static Animal.kind = v` for a `scoped static` one, which the runtime and Analysis
                // check against the trait. A value in each object is written without one. In a class, `own`
                // means `static`.
                const char* modifierMessage = "Remove '%s': the trait declares '%s', and a class only gives it a value";
                if (scopedLocation)
                {
                    report(*scopedLocation, modifierMessage, "scoped", qualifiedName.c_str());
                    addEditToReported(*scopedLocation, *scopedLocation, "");
                }
                if (constLocation)
                {
                    report(*constLocation, modifierMessage, "const", qualifiedName.c_str());
                    addEditToReported(*constLocation, *constLocation, "");
                }

                scopedLocation = std::nullopt;
                isConst = false;
            }
            int paramIndex = qualifiedTrait ? -1 : findPrimaryConstructorParam(propName->name);

            if (isDisallowedClassMemberName(propName->name))
                report(propName->location, "Fields are not allowed to be named '%s'", propName->name.value);

            if (!qualifierLocation)
                unqualifiedMemberLocations.push_back({propName->location, "field"});

            // Luwu Classes (rfcs/classes): restating a primary constructor parameter's field in the
            // body is how an *unqualified* parameter gets its access specifier. A parameter that already
            // has one can be restated, but not contradicted: with `public text` in the header and
            // `private text` in the body, a reader couldn't trust either.
            // Luwu Traits (rfcs/classes/traits.md): a shared, static or trait-only field is one value, on the class or the
            // trait. A scoped field is in the trait's slot. Neither can be a constructor parameter's field.
            Placement fieldPlacement = placementLocation ? placement.in(isTrait) : PlacementWord::Objects;
            bool onClassValue = fieldPlacement.isOnValue() || scopedLocation;

            // Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): a field only the class
            // value reads (`static position(1) name`) is a member of its own next to the parameter's object field
            if (paramIndex >= 0 && !scopedLocation && fieldPlacement.isValueOnly())
                paramIndex = -1;

            if (onClassValue && paramIndex >= 0)
            {
                Location modifier = scopedLocation ? *scopedLocation : *placementLocation;
                reportModifierOnParameter(modifier, propName->name.value, scopedLocation ? "scoped" : placementText());
            }

            if (paramIndex >= 0)
            {
                const AstClassPrimaryConstructorParamQualifiers& param = primaryConstructor->argsQualifiers.data[paramIndex];

                if (qualifierLocation)
                    paramsQualifiedInBody.insert(propName->name);

                if (param.qualifierLocation && qualifierLocation && param.visibility != visibility)
                {
                    // Do not inline these into the report call: MSVC miscompiles inlined ternaries
                    // feeding %s in Windows Debug CI (see the identical note further down).
                    const char* declared = param.visibility == AstClassMemberVisibility::Private ? "private" : "public";
                    const char* restated = visibility == AstClassMemberVisibility::Private ? "private" : "public";
                    report(
                        propName->location,
                        "Field '%s' was explicitly marked as %s on line %d, cannot reassign it as %s",
                        propName->name.value,
                        declared,
                        param.qualifierLocation->begin.line + 1,
                        restated
                    );
                }

                if (param.isConst && !isConst)
                    report(
                        propName->location,
                        "Field '%s' was explicitly marked as const on line %d, cannot reassign it as mutable",
                        propName->name.value,
                        param.constLocation->begin.line + 1
                    );
            }

            AstType* propType = nullptr;
            std::optional<Location> typeColonLocation;

            if (lexer.current().type == ':')
            {
                typeColonLocation = lexer.current().location;
                nextLexeme();
                const char* specifier = specifierText(qualifierLocation, visibility);
                TypeDeclarationSiteGuard site(
                    *this, {TypeDeclarationSite::Kind::ClassField, memberStart, kind, specifier, propName->location}
                );
                propType = parseType();
            }

            if (positionWithoutName)
            {
                AstTypeReference* named = propType ? propType->as<AstTypeReference>() : nullptr;
                bool plainName = named && !named->prefix && !named->hasParameterList;
                std::string example = propName->name.value + std::string(": ") + (plainName ? named->name.value : "T");
                report(
                    positionModifier->location,
                    "Did you forget this field's name? To define a nameless field, use '%s' syntax instead",
                    example.c_str()
                );
                addEditToReported(positionModifier->location, positionModifier->location, propName->name.value);
                positionModifier = std::nullopt;
            }

            // Luwu Traits (rfcs/classes/traits.md): a trait's per-object scoped field, or a class's value for one
            bool scopedValue = (qualifiedTrait || scopedLocation) && !fieldPlacement.isOnValue();

            // Luwu Traits (rfcs/classes/traits.md): a trait provides a needed trait's scoped field for its classes as one
            // value, not a value in each object
            if (isTrait && qualifiedTrait && !fieldPlacement.isOnValue())
            {
                report(
                    propName->location,
                    "A trait can only give '%s' a value on its classes: write 'shared %s = value' or 'static %s = value'",
                    qualifiedName.c_str(),
                    qualifiedName.c_str(),
                    qualifiedName.c_str()
                );
                Position before = qualifiedTrait->location.begin;
                addEditToReported(propName->location, Location(before, before), "shared ");
                addEditToReported(propName->location, Location(before, before), "static ");
            }

            std::optional<Location> equalsLocation;
            AstExpr* defaultValue = nullptr;
            if (declared && lexer.current().type == '=')
            {
                // Luwu Declare Statements (rfcs/declare-statements.md): a declared field's default is written as its type
                equalsLocation = lexer.current().location;
                nextLexeme();

                // `x: T = value` copied from a class: the annotation is the type, and the value is skipped
                if (propType)
                {
                    report(*equalsLocation, "%s", kDeclaredDefaultIsATypeError);
                    parseExpr();
                }
                else
                    propType = parseType();
            }
            else if (lexer.current().type == '=' && scopedValue)
            {
                // Luwu Traits (rfcs/classes/traits.md): each object computes the value, so it's parsed one function deeper
                // like a field default. A trait's `__traitinit` or the class's constructors compute it, and it sees no
                // constructor parameters.
                equalsLocation = lexer.current().location;
                nextLexeme();

                static Function dummyFunction;
                functionStack.emplace_back(dummyFunction);
                defaultValue = parseExpr();
                functionStack.pop_back();
            }
            else if (lexer.current().type == '=' && onClassValue)
            {
                // Luwu Traits (rfcs/classes/traits.md): a field on the class value gets its value once, when the class
                // statement runs, so its expression is part of the enclosing function and sees no constructor parameters
                equalsLocation = lexer.current().location;
                nextLexeme();

                SelfClassContext::NoClass enclosingNoClass = setNoClass(SelfClassContext::NoClass::ClassLevelField);
                if (selfClass)
                    selfClass->classLevelField = propName->name;
                defaultValue = parseExpr();
                setNoClass(enclosingNoClass);
            }
            else if (lexer.current().type == '=')
            {
                equalsLocation = lexer.current().location;
                nextLexeme();

                // Default value expressions are compiled into the class's constructor (either the
                // user's `__init` or a synthesized one), which is one function scope deeper than
                // the class declaration itself. Parse it at that depth so that references to
                // outer locals are correctly marked as upvalues (see the identical dummyFunction
                // push for default argument expressions elsewhere in this file).
                static Function dummyFunction;
                functionStack.emplace_back(dummyFunction);
                functionStack.back().defaultValue = true;

                // A field initializer is the only place a primary constructor's parameters are
                // visible; they are not in scope for the class's methods.
                unsigned int localsBegin = saveLocals();

                if (primaryConstructor)
                    pushClassPrimaryConstructorParams(primaryConstructor);

                defaultValue = parseExpr();

                restoreLocals(localsBegin);
                functionStack.pop_back();
            }

            // Luwu Traits (rfcs/classes/traits.md): `__ok` is an ordinary field, which tells the `?` operators whether a value
            // is ok
            const ClassMemberName* special = findClassMemberName(propName->name.value);
            bool fieldName = special && special->kind == ClassMemberNameKind::Field;
            // Luwu Declare Statements (rfcs/declare-statements.md): a declaration may say what `typeof` gives for its objects
            // with `__type = "namespace.Name"`, as an embedder's class reports it (rfcs/classes/native-classes-and-traits.md). A class or trait
            // with a body can't set it.
            bool typeName = declared && propName->name == "__type";
            // Luwu opaque values: a declaration describes the builtin trait itself, and other code implements it
            bool builtinTraitField = special && special->kind == ClassMemberNameKind::BuiltinTraitField;
            if (builtinTraitField && !declared && !qualifiedTrait)
                report(propName->location, "Implement the builtin trait 'class.Opaque' to mark this class as non-reflectable");
            else if (strncmp(propName->name.value, "__", 2) == 0 && !fieldName && !builtinTraitField && !qualifiedTrait && !typeName)
                report(propName->location, "%s fields cannot start with '__'", isTrait ? "Trait" : "Class");
            else if ((fieldName || builtinTraitField) && !qualifiedTrait)
                checkSpecialNameAccess(
                    *special,
                    propName->name,
                    propName->location,
                    visibility,
                    qualifierLocation,
                    fieldPlacement.isOnValue() ? placementText() : "",
                    nullptr
                );

            // Luwu Serialization (rfcs/serialization.md): a special field the registry puts on the class value (`__tag`) is
            // written `static`, since nothing applies the registry's placement for it
            bool classField = fieldName && !qualifiedTrait && special->placement == kStaticPlacement;
            if (classField && placementKeyword != PlacementKeyword::Static)
            {
                report(propName->location, "Write 'static %s': it belongs to the class, not to each object", propName->name.value);
                Position before = constLocation ? constLocation->begin : propName->location.begin;
                std::optional<Location> placedAt = inheritPattern ? inheritPattern->location : placementLocation;
                if (placedAt)
                    addEditToReported(propName->location, *placedAt, "static");
                else
                    addEditToReported(propName->location, Location(before, before), "static ");
            }

            if (expectLocation && equalsLocation)
                report(*equalsLocation, "Expected fields can't have default values");

            if (qualifiedTrait && !equalsLocation)
                report(propName->location, "'%s' needs a value: write '%s = value'", qualifiedName.c_str(), qualifiedName.c_str());

            // Luwu Traits (rfcs/classes/traits.md): a final field's value is the trait's default, which nothing else can set
            bool isFinalField = isTrait && finalLocation && !expectLocation;
            // a declared trait's final field may leave its default out: the value is the trait's business
            if (isFinalField && !defaultValue && !declared)
                report(propName->location, "Final field '%s' needs a default value", propName->name.value);
            else if (isFinalField && paramIndex >= 0)
                report(propName->location, "Final field '%s' can't be a trait parameter", propName->name.value);

            // Luwu Traits (rfcs/classes/traits.md): a trait field the trait provides needs a value to provide. Without one it
            // would be nil in every implementing class, whatever its type says.
            bool traitFieldHasNoValue = isTrait && !tagBody && !declared && !expectLocation && !finalLocation && !defaultValue && paramIndex < 0;
            if (traitFieldHasNoValue)
            {
                report(
                    propName->location, "Trait field '%s' needs a default value; did you mean 'expect %s'?", propName->name.value, propName->name.value
                );
                Position before = written.empty() ? propName->location.begin : written.front().location.begin;
                addEditToReported(propName->location, Location(before, before), "expect ");
            }

            // Luwu Declare Statements (rfcs/declare-statements.md): a declaration writes every type out
            if (declared && !propType)
                report(
                    propName->location,
                    "Declared %s field '%s' needs a type: 'name: T', or 'name = T' if it has a default",
                    kind,
                    propName->name.value
                );

            // The member turned out to be a field rather than a method, so pin the attributes down
            // to that position now -- `@native` is a method-only attribute.
            if (attributes.size > 0)
                validateAttributeContexts(attributes, AstAttr::Context::ClassField);

            bool hasSemicolon = false;
            if (lexer.current().type == ';')
            {
                nextLexeme();
                hasSemicolon = true;
            }

            bool claimed = false;
            if (qualifiedTrait)
                claimed = claimQualifiedName(qualifiedName, propName->location);
            else if (scopedLocation)
                claimed = claimScopedName(*propName);
            else
                claimed = claimMemberName(
                    *propName,
                    ClaimedMember{
                        fieldPlacement,
                        fieldPlacement.isObjectsOnly(),
                        /* isImplicitMethod= */ false,
                        placementKeyword == PlacementKeyword::Shared,
                    }
                );

            if (claimed)
            {
                // Either both of these are present or neither are, except for a declared class's `name = T`.
                LUAU_ASSERT((bool)propType == (bool)typeColonLocation || (declared && equalsLocation && !typeColonLocation));
                declarations.push_back(
                    AstClassProperty{
                        memberModifiers(fieldPlacement, qualifiedTrait),
                        propName->name,
                        propName->location,
                        typeColonLocation,
                        propType,
                        hasSemicolon,
                        isConst,
                        constLocation,
                        equalsLocation,
                        defaultValue,
                        attributes,
                        positionModifier,
                    }
                );
            }
        }
        else
        {
            validateAttributeContexts(attributes, AstAttr::Context::InlinableFunction);

            // Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md)
            if (positionModifier)
            {
                report(positionModifier->location, "Remove 'position(n)': functions can't have positions");
                addEditToReported(positionModifier->location, positionModifier->location, "");
            }

            // `const shared function`, where the `const` came before another modifier
            if (constLocation)
            {
                report(*constLocation, kConstFunctionError, kind);
                addEditToReported(*constLocation, *constLocation, "");
            }

            auto matchFunction = lexer.current();
            nextLexeme();

            Name name = parseName("method name");

            // Luwu Traits (rfcs/classes/traits.md): `function Json.name` in a class implements trait Json's `name` for Json
            // alone. A trait scopes its own functions with `scoped` instead.
            AstExpr* qualifiedTrait = parseMemberQualifier(name, "method name");

            // Luwu Traits (rfcs/classes/traits.md): `expect function name?(self)` is an expected function a class may leave out
            bool isOptional = false;
            if (lexer.current().type == '?')
            {
                if (!expectLocation)
                    report(lexer.current().location, "Only expected functions can be optional: 'expect function %s?()'", name.name.value);

                isOptional = expectLocation.has_value();
                nextLexeme();
            }

            // This is a little funky as we pass in a debug name but not a
            // local name. The reason is that // in the declaration:
            //
            //  class Student
            //      public name
            //      function print(self)
            //          print(`Hello, I'm a student and my name is {self.name}`)
            //      end
            //  end
            //
            // ... `print` inside `Student.print` is the _global_ print, and not
            // the class' print. That would be `self.print`.
            matchRecoveryStopOnToken[Lexeme::ReservedEnd]++;

            auto [body, _] = parseFunctionBody(
                false,
                matchFunction,
                name.name,
                nullptr,
                attributes,
                /* isConst= */ false,
                FFlag::LuauCstAttr ? &cstAttrLists : nullptr,
                /* endMatchLexeme= */ nullptr,
                /* isClassFunction= */ true,
                /* signatureOnly= */ declared || expectLocation.has_value()
            );

            matchRecoveryStopOnToken[Lexeme::ReservedEnd]--;

            if (declared)
                checkDeclaredClassMethod(body);

            if (isDisallowedClassMemberName(name.name))
                report(name.location, "Functions are not allowed to be named '%s'", name.name.value);

            // A declaration may annotate `self` to limit a method to some instantiations of a generic class: `Vec<T>`'s
            // `concat` takes `self: Vec<string> | Vec<number>`
            bool annotatedSelf = body->args.size > 0 && body->args.data[0]->name == "self" && body->args.data[0]->annotation != nullptr;
            if (annotatedSelf && !declared)
                report(body->args.data[0]->annotation->location, "The 'self' parameter cannot have a type annotation");

            // Luwu Traits (rfcs/classes/traits.md): a first parameter named `Self` makes a class method, called on the class
            // (`Button:f()`). The class is checked on entry, so `Self` can't be annotated or reassigned.
            for (size_t i = 0; FFlag::LuwuTraits && i < body->args.size; ++i)
            {
                AstLocal* arg = body->args.data[i];
                if (arg->name != nameSelfClass)
                    continue;

                if (i > 0)
                    report(arg->location, "'Self' must be the first parameter: it's the class a class method is called on");
                else if (arg->annotation)
                    report(arg->annotation->location, "The 'Self' parameter cannot have a type annotation");
            }

            bool scopedOrQualified = scopedLocation || qualifiedTrait;
            // Luwu Classes (rfcs/classes): a function name the language gives a meaning, which the VM looks up itself
            const ClassMemberName* special = findClassMemberName(name.name.value);
            bool specialName = special && special->kind != ClassMemberNameKind::Field && special->kind != ClassMemberNameKind::BuiltinTraitField &&
                               special->kind != ClassMemberNameKind::Internal;
            // Luwu ok operators: a function `__ok` is private like the field
            bool okFunction = special && special->kind == ClassMemberNameKind::Field;
            if ((specialName || okFunction) && !scopedOrQualified)
                checkSpecialNameAccess(*special, name.name, name.location, visibility, qualifierLocation, /* placementText= */ "", body);

            // Luwu Traits (rfcs/classes/traits.md): the VM looks for each special name in one fixed place. The only placement
            // modifier allowed is the one that names that place, like `own function __create`. `inherit(objects)` is allowed on all.
            bool placementNamesOthers = placementLocation && placement != PlacementWord::Objects;
            bool placedSpecialName = placementNamesOthers && specialName && !scopedLocation && !allowsPlacement(*special, placement);

            // Luwu Traits (rfcs/classes/traits.md): calling a class value constructs an object, and calling a trait value runs
            // its `__create`, so neither value can have its own `__call` (user, 2026-12-14)
            bool callOnValue = name.name == "__call" && !scopedOrQualified &&
                               (placement == kStaticPlacement || placement == kOwnPlacement ||
                                (body->args.size > 0 && body->args.data[0]->name == nameSelfClass));
            if (callOnValue)
            {
                // `static`, `own`, or a first parameter `Self`, whichever the member wrote
                std::string written = placementNamesOthers ? "be '" + placementText() + "'" : "take 'Self'";
                Location at = placementNamesOthers ? *placementLocation : body->args.data[0]->location;
                if (isTrait)
                    report(at, "'__call' can't %s: calling a trait value runs '__create'; write '__create' instead", written.c_str());
                else
                    report(at, "'__call' can't %s: calling a class value constructs an object; write '__init' instead", written.c_str());
            }
            else if (placedSpecialName)
                report(*placementLocation, "'%s' can't be '%s': Luwu always looks it up in the same place", name.name.value, placementText().c_str());

            // Luwu Traits (rfcs/classes/traits.md): a function's first parameter places it by default: `self` makes a shared
            // method, `Self` a class method, and anything else a static. A modifier may restate that, or make a function
            // without `self` shared, but not contradict it.
            const char* firstParam = body->args.size > 0 ? body->args.data[0]->name.value : nullptr;
            bool takesSelf = firstParam && strcmp(firstParam, "self") == 0;
            bool takesClass = firstParam && strcmp(firstParam, "Self") == 0;
            bool isOwn = placementKeyword == PlacementKeyword::Own;
            if (!specialName && takesSelf && (isOwn || placementKeyword == PlacementKeyword::Static))
            {
                const AstLocal* self = body->args.data[0];
                if (isOwn)
                    report(
                        self->location,
                        "Write 'own function %s(Self)' to take the %s, or remove 'self': objects can't call an own function",
                        name.name.value,
                        kind
                    );
                else
                    report(
                        self->location,
                        "A static function can't take 'self': write 'function %s(Self)' for a class method, or remove 'self' for a static function",
                        name.name.value
                    );

                Location parameter(self->location, self->annotation ? self->annotation->location : self->location);
                if (body->args.size > 1)
                    parameter.end = body->args.data[1]->location.begin;
                else if (body->vararg)
                    parameter.end = body->varargLocation.begin;

                addEditToReported(self->location, self->location, "Self");
                addEditToReported(self->location, parameter, "");
            }
            else if (!specialName && takesClass && placementKeyword == PlacementKeyword::Shared)
            {
                report(
                    *placementLocation,
                    "Remove '%s': an object calling a class method would be passed as 'Self' in place of the class",
                    placementText().c_str()
                );
                addEditToReported(*placementLocation, *placementLocation, "");
            }

            // Luwu Traits (rfcs/classes/traits.md): a pattern's readers pass the first parameter. Objects pass `self`, and a
            // class value `Self`, so a class value can't call a method, and an object can't call a class method.
            if (inheritPattern)
            {
                bool objects = placement.isPlacedOn(PlacementWord::Objects);
                std::string text = classInheritPatternText(*inheritPattern);

                if (!specialName && takesSelf && placement.isValueOnly())
                {
                    Location self = body->args.data[0]->location;
                    report(
                        self,
                        "'%s' can't take 'self': objects can't call it. Write 'function %s(Self)' for a class method, or add 'objects'",
                        text.c_str(),
                        name.name.value
                    );
                    addEditToReported(self, self, "Self");
                    addEditToReported(self, inheritPattern->location, text.substr(0, text.size() - 1) + " & objects)");
                }
                else if (!specialName && takesClass && objects)
                {
                    report(
                        inheritPattern->location,
                        "Remove 'objects': an object calling a class method would be passed as 'Self' in place of the class"
                    );
                    if (placement != PlacementWord::Objects)
                        addEditToReported(inheritPattern->location, inheritPattern->location, classInheritPatternText(*inheritPattern, PlacementWord::Objects));
                }
            }

            // Luwu Traits (rfcs/classes/traits.md): a metamethod is passed the operand it's found on. Objects pass themselves as
            // `self` (`__lt(self, other)`). Class and trait values pass themselves as `Self` (`static function __lt(Self, other)`),
            // when the registry allows the name on them (ClassMemberName::onValues).
            bool metamethod = special && special->kind == ClassMemberNameKind::Metamethod && !scopedOrQualified;
            bool onObjects = placementLocation ? placement.isPlacedOn(PlacementWord::Objects | PlacementWord::Tags) : !takesClass;
            bool valueMetamethod = metamethod && special->onValues && !onObjects;
            bool namesValue = placement.isOnValue() || !placementLocation;
            if (valueMetamethod && namesValue && !takesClass && body->argLocation)
            {
                const char* value = isTrait && placement == PlacementWord::Own ? "trait" : "class";
                report(
                    name.location,
                    "A %s value's '%s' takes the %s as 'Self': name its first parameter 'Self'",
                    value,
                    name.name.value,
                    value
                );
                if (firstParam)
                    addEditToReported(name.location, body->args.data[0]->location, "Self");
            }

            // The parameters of a function without its `end` may still be half written.
            if (metamethod && onObjects && !takesSelf && body->body->hasEnd)
            {
                Location at = firstParam ? body->args.data[0]->location : name.location;
                report(at, "'%s' takes the object first: name its first parameter 'self'", name.name.value);
            }

            // Luwu Traits (rfcs/classes/traits.md): a scoped or qualified function is only reached through its trait, so
            // any `__` name is free except the ones the VM looks up on the class
            if (scopedOrQualified)
            {
                if (specialName)
                    report(name.location, "'%s' can't be scoped to a trait: Luwu always reads it from the class", name.name.value);
            }
            else if (strncmp(name.name.value, "__", 2) == 0)
            {
                // Luwu Traits (rfcs/classes/traits.md): where a name can be declared (ClassMemberName::scopes). Nobody can
                // declare an internal one, which the reserved-name error below says.
                uint8_t scopeHere = tagBody ? ClassMemberName_InTraits | ClassMemberName_InTags
                                    : isTrait ? ClassMemberName_InTraits
                                              : ClassMemberName_InClasses;
                bool misplaced = special && special->kind != ClassMemberNameKind::Internal && (special->scopes & scopeHere) == 0;

                // Luwu Tags (rfcs/tags.md): tags can't define `__init` or `__eq` as classes can
                if (tagBody && reportTagBodyFunction(name, *tagBody))
                {
                    // reported above
                }
                else if (misplaced)
                {
                    const char* where = special->scopes == ClassMemberName_InTags ? "tags" : isTrait ? "classes" : "traits";
                    const char* hint = name.name == "__create" ? "; did you mean '__init'?" : "";
                    report(name.location, "Only %s can define '%s'%s", where, name.name.value, hint);
                }
                else if (name.name == "__create")
                {
                    // Luwu Traits (rfcs/classes/traits.md): `__create` makes a trait callable, as a factory: `Path("./src")` returns whatever
                    // it returns, usually an object of one of the classes implementing the trait. The trait defines it
                    // itself, and it runs before any object exists, so it takes no `self`. Trait parameters would make
                    // `Trait(...)` read two ways (trait arguments, or a factory call), so a trait has one or the other.
                    if (expectLocation)
                        report(name.location, "'__create' can't be expected");
                    else if (primaryConstructor)
                        report(name.location, "Traits with parameters can't define '__create'");
                    else if (hasSelfParameter(*body))
                        report(name.location, "'__create' can't take 'self'");
                }
                else if (name.name == "__implemented")
                {
                    // Luwu Traits (rfcs/classes/traits.md): `__implemented` runs once for each class implementing the trait, given
                    // the class. It's final so that no implementing class or needing trait can switch it off.
                    if (expectLocation)
                        report(name.location, "'__implemented' can't be expected");
                    else if (!finalLocation)
                    {
                        report(name.location, "'__implemented' must be final: write 'final function __implemented'");
                        Position before = matchFunction.location.begin;
                        addEditToReported(name.location, Location(before, before), "final ");
                    }
                    else if (hasSelfParameter(*body))
                        report(name.location, "'__implemented' can't take 'self'; it's given the implementing class");
                }
                else if (name.name == "__init" && isTrait && !expectLocation)
                {
                    // Luwu Traits (rfcs/classes/traits.md): construction belongs to the class. A trait's state comes from its field defaults and
                    // trait parameters. A trait may only expect `__init`, to require a constructor its `__create` can call.
                    report(name.location, "Traits can't define '__init'; give fields default values or trait parameters instead");
                }
                else if (name.name == "__init")
                {
                    if (isOptional)
                        report(name.location, "An expected '__init' can't be optional");

                    // The primary constructor already defines this class's `__init`
                    if (primaryConstructor && !isTrait)
                        report(
                            name.location,
                            "Cannot define an '__init' constructor because this class defines a primary constructor on line %d; remove the "
                            "primary constructor to define '__init' explicitly",
                            primaryConstructor->argLocation.begin.line + 1
                        );

                    // `__init` is not a metamethod (it applies to the class itself, not its
                    // instances), but it's a valid special method to define: it overrides the
                    // class's constructor. Once its parameter list is closed, it must take `self` as its first parameter.
                    if (!hasSelfParameter(*body) && body->argLocation)
                        report(name.location, "'__init' must take 'self' as its first parameter");
                }
                else if (name.name == "__wrap")
                {
                    // Luwu Tags (rfcs/tags.md): `Color(r, g, b)` calls `__wrap(r, g, b)` and wraps what it returns. No
                    // tag exists while it runs, and the parameter list a primary constructor gives would be a second
                    // signature for the same call.
                    if (hasSelfParameter(*body))
                        report(name.location, "'__wrap' can't take 'self': it runs before the tag exists and returns the value the tag holds");
                }
                else if (special && special->kind == ClassMemberNameKind::ForbiddenMetamethod)
                    report(name.location, "%s cannot define '%s' as a metamethod", isTrait ? "Traits" : "Classes", name.name.value);
                // Luwu: not while the parameter list is missing, which is how a special name being typed (`__ini`) reads.
                // Luwu ok operators: `__ok` may be a method that `?` calls with the value.
                else if (!(special && (special->kind == ClassMemberNameKind::Metamethod || special->kind == ClassMemberNameKind::Field)) && body->argLocation)
                    report(name.location, "Cannot use '%s' as a method name: names starting with '__' are reserved", name.name.value);
            }

            bool hasSemicolon = false;
            if (lexer.current().type == ';')
            {
                // used by linter to explicitly ignore SameLineStatement with class prop decls
                nextLexeme();
                hasSemicolon = true;
            }

            // Luwu Traits (rfcs/classes/traits.md): qualified implementations are named by their trait as written
            std::string qualifiedName;
            if (qualifiedTrait)
                qualifiedName = printedQualifier(qualifiedTrait) + "." + name.name.value;

            if (scopedInClass && !qualifiedTrait)
                reportScopedInClass(name, /* isFunction= */ true);
            else if (scopedInClass)
            {
                report(*scopedInClass, "Remove 'scoped': the trait declares '%s', and a class only implements it", qualifiedName.c_str());
                addEditToReported(*scopedInClass, *scopedInClass, "");
            }

            Placement functionPlacement = placementLocation ? placement.in(isTrait) : defaultFunctionPlacement(name.name, *body);
            ClaimedMember claim{
                functionPlacement,
                /* isObjectField= */ false,
                !placementLocation && functionPlacement == kSharedPlacement && hasSelfParameter(*body),
                placementKeyword == PlacementKeyword::Shared,
            };

            // Luwu Traits (rfcs/classes/traits.md): a metamethod of objects may be next to one of class or trait values with the
            // same name (yieldsToValueMetamethod)
            if (isTrait && metamethod && !placementLocation && takesSelf)
                claim.placement = PlacementWord::Objects | PlacementWord::Tags;

            // Luwu Traits (rfcs/classes/traits.md): the declaring value's metamethod can sit next to the objects' one of the same
            // name. A trait's `classes` metamethod takes the name too: implementing classes copy it from the trait's member slot.
            // An expected metamethod has a member slot whatever its placement.
            bool ownMetamethod = valueMetamethod && functionPlacement.isPlacedOn(PlacementWord::Own);
            bool hasMemberSlot = isTrait && (expectLocation || functionPlacement.isPlacedOn(PlacementWord::Classes));

            // `-Box` would have two functions to call if a shared `__unm(self)` were next to an `__unm(Self)`. Both belong to
            // the declaring value.
            bool sharedMetamethod =
                metamethod && takesSelf && placementLocation && onObjects && functionPlacement.isPlacedOn(PlacementWord::Own);
            std::optional<ClaimedMember> otherMetamethod;
            if (ownMetamethod || sharedMetamethod)
                otherMetamethod = claimedMemberNames[name.name].ownMetamethod;

            bool claimed = false;
            if (qualifiedTrait)
                claimed = claimQualifiedName(qualifiedName, name.location);
            // two that take `Self`, or two shared ones, are duplicates by name below
            else if (otherMetamethod && otherMetamethod->placement.isPlacedOn(PlacementWord::Objects) != onObjects)
                reportDuplicate(name, claim, *otherMetamethod, /* sameValue= */ true);
            else if (ownMetamethod)
                claimed = claimQualifiedName(std::string("Self.") + name.name.value, name.location) && (!hasMemberSlot || claimMemberName(name, claim));
            // a parameter's field is read through objects, so only a function the class value alone reads may share its name
            else if (primaryConstructorParams.contains(name.name) && !functionPlacement.isValueOnly())
                report(name.location, "Duplicate %s member '%s'", kind, name.name.value);
            else if (scopedLocation)
                claimed = claimScopedName(name);
            else
                claimed = claimMemberName(name, claim);

            if (claimed && (ownMetamethod || sharedMetamethod))
                claimedMemberNames[name.name].ownMetamethod = claim;

            if (claimed)
            {
                if (!qualifierLocation)
                    unqualifiedMemberLocations.push_back({name.location, "function"});

                declarations.push_back(
                    AstClassMethod{
                        memberModifiers(functionPlacement, qualifiedTrait),
                        matchFunction.location,
                        name.name,
                        name.location,
                        body,
                        hasSemicolon,
                        isOptional,
                    }
                );
            }
        }
    }

    // Luwu Traits (rfcs/classes/traits.md): a metamethod without a placement is its objects', and also read by name on the trait's
    // value. It's for objects and tags alone when the values have a metamethod of the same name.
    auto yieldsToValueMetamethod = [&](const AstClassMethod& method)
    {
        const ClassMemberName* special = findClassMemberName(method.functionName.value);
        bool objectsMetamethod = special && special->kind == ClassMemberNameKind::Metamethod && hasSelfParameter(*method.function);
        if (!objectsMetamethod || method.placementLocation || method.scopedLocation || method.qualifiedTrait)
            return false;

        const ClaimedName* names = claimedMemberNames.find(method.functionName);
        return names && names->onValue;
    };

    AstArray<AstClassMember> members = copy(declarations);
    for (size_t i = 0; i < members.size; ++i)
    {
        const AstClassMethod* method = members.data[i].get_if<AstClassMethod>();
        if (!isTrait || !method || !yieldsToValueMetamethod(*method))
            continue;

        AstClassMethod onInstances = *method;
        onInstances.placement = PlacementWord::Objects | PlacementWord::Tags;
        members.data[i] = AstClassMember(onInstances);
    }

    // Luwu Classes (rfcs/classes): access specifiers are all-or-nothing within a class.
    //
    // A class with no access specifiers is entirely public. That's the POD case, which the RFC keeps
    // short on purpose. Once any member or primary constructor parameter says `public` or `private`,
    // every other member and parameter must say one too, so a missing one can't be an oversight.
    //
    // The primary constructor's own specifier (`class PositiveNumber private (...)`) makes the
    // constructor private. It isn't a member's specifier, so it doesn't count here.
    //
    // These checks wait until the class parses. While a class is half-typed, a word on its way to
    // being `end` or a member parses as an unqualified field, and reporting it as one only buries the
    // syntax error.
    //
    // Luwu: upstream Luau's classes mix `public` fields with unqualified methods, which are public, so a Luau module with
    // class compat (luauClassModule) doesn't ask for the specifiers to agree
    bool classParsed = parseErrors.size() == errorsBeforeClass;
    bool specifiersMustAgree = sawPrivateMember || sawQualifiedParam || !explicitPublicQualifierLocations.empty();
    if (classParsed && specifiersMustAgree && !luauClassModule())
    {
        if (sawPrivateMember || sawQualifiedParam)
        {
            for (const auto& [loc, memberKind] : unqualifiedMemberLocations)
            {
                // Do not inline these ternaries because doing so causes MSVC to miscompile in Windows Debug CI.
                // It is some weird issue with format string %s specifically in MSVC RTC1 that will cause a segfault.

                if (sawPrivateMember)
                    report(
                        loc,
                        "This %s contains non-public members; put the 'public' or 'private' keyword in front of this %s to prevent ambiguity",
                        kind,
                        memberKind
                    );
                else
                    report(
                        loc,
                        "This %s mixes explicit and implicit 'public'; put the 'public' or 'private' keyword in front of this %s to prevent "
                        "ambiguity",
                        kind,
                        memberKind
                    );
            }
        }
        else if (!unqualifiedMemberLocations.empty())
        {
            // Everything qualified here is qualified `public`, which is the one case where deleting
            // the qualifiers is as good a fix as adding the rest, so point at them instead.
            for (const Location& loc : explicitPublicQualifierLocations)
                report(
                    loc,
                    "This %s mixes explicit and implicit 'public'; remove 'public' or add 'public' or 'private' to all other members to prevent "
                    "ambiguity",
                    kind
                );
        }

        // A parameter's field can be qualified in the parameter list, or by a class body member that
        // restates it. A field qualified in neither place is as ambiguous as an unqualified member. The
        // message points at the place that is the natural fix: the parameter list if other parameters
        // are qualified there, otherwise either one.
        if (primaryConstructor)
        {
            for (size_t i = 0; i < primaryConstructor->args.size; ++i)
            {
                AstLocal* arg = primaryConstructor->args.data[i];

                if (primaryConstructor->argsQualifiers.data[i].qualifierLocation || paramsQualifiedInBody.contains(arg->name))
                    continue;

                if (sawQualifiedParam)
                    report(arg->location, "Qualify this class field parameter as 'public' or 'private' to prevent ambiguity");
                else
                    report(
                        arg->location,
                        "Field '%s' at position %d of class field parameters must be explicitly marked as 'public' or 'private' in the class "
                        "parameter list or the class body",
                        arg->name.value,
                        int(i + 1)
                    );
            }
        }
    }

    if (!unterminated && dedentedField && lexer.current().type != Lexeme::ReservedEnd)
    {
        if (!reportDedentedClassEnd(start, kind, classKeywordLocation))
            reportMissingEnd(*dedentedField);
        unterminated = true;
    }

    // TODO: We should use `expectMatchEndAndConsume`. It is difficult as we
    // are treating "class" as a contextual keyword (and we must as we also)
    // plan to add a `class` library.
    // An unterminated class ends at its last member, not at the statement that follows it.
    Location end = unterminated ? lexer.previousLocation() : lexer.current().location;
    if (!unterminated && lexer.current().type == Lexeme::ReservedEnd)
    {
        noteEndClosing(start.begin);
        noteDedentedClassEnd(start, Location(classKeywordLocation, nameLocal->location), nameLocal->name);
    }

    bool missingEnd = !unterminated && lexer.current().type != Lexeme::ReservedEnd;
    bool explained = missingEnd && reportDedentedClassEnd(start, kind, classKeywordLocation);
    bool hasEnd = unterminated || explained ? false : expectAndConsume(Lexeme::ReservedEnd, kind);
    Location location{start, end};

    return finishClass(location, hasEnd, members);
}

// Luwu Traits (rfcs/classes/traits.md):
// traitRefList ::= traitRef {`,' traitRef}
// traitRef ::= Name {`.' Name} [`<' TypeList `>'] [`(' [explist] `)']
AstArray<AstClassTraitRef> Parser::parseClassTraitRefs(bool allowArgs, AstClassPrimaryConstructor* primaryConstructor)
{
    LUAU_ASSERT(FFlag::LuwuTraits);
    std::vector<AstClassTraitRef> refs;

    // `implements (A, B)`, so a long list can go one per line
    std::optional<MatchLexeme> parenthesized;
    if (lexer.current().type == '(')
    {
        parenthesized = lexer.current();
        nextLexeme();
    }

    while (true)
    {
        AstClassTraitRef ref;
        Location start = lexer.current().location;

        // A trait's needed traits are compiled into its `__needs` function, one function scope deeper than the trait
        // (see Compiler's ClassInitDefaultsVisitor::visitTrait); a class's traits are read by the class statement itself.
        static Function needsFunction;
        if (!allowArgs)
            functionStack.emplace_back(needsFunction);

        if (selfClass && lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == nameSelfClass)
        {
            Location self = lexer.current().location;
            report(
                self,
                "Write the trait's name without 'Self' here: 'Self' can't be used in %s list",
                allowArgs ? "an 'implements'" : "a 'needs'"
            );
            if (lexer.lookahead().type == '.')
                addEditToReported(self, Location(self, lexer.lookahead().location), "");
        }

        bool enclosingTraitList = inTraitList;
        inTraitList = true;
        AstExpr* trait = nullptr;
        if (startsClassMember())
        {
            reportNameError("trait name");
            trait = allocator.alloc<AstExprError>(lexer.current().location, copy<AstExpr*>({}), unsigned(parseErrors.size() - 1));
        }
        else
            trait = parseNameExpr("trait name");

        unsigned int oldRecursionCount = recursionCounter;
        // no class member starts with `.`, so one without a name after it is a path still being typed
        while (lexer.current().type == '.')
        {
            Position opPosition = lexer.current().location.begin;
            nextLexeme();

            Name index(nameError, Location(lexer.current().location.begin, lexer.current().location.begin));
            if (startsClassMember())
                reportNameError("trait name");
            else
                index = parseIndexName("trait name", opPosition);
            trait = allocator.alloc<AstExprIndexName>(Location(start, index.location), trait, index.name, index.location, opPosition, '.');
            // each name nests the path one level deeper in the AST, as in parsePrimaryExpr
            incrementRecursionCounter("expression");
        }
        recursionCounter = oldRecursionCount;

        if (!allowArgs)
            functionStack.pop_back();

        ref.trait = trait;

        if (lexer.current().type == '<')
            ref.typeArguments = parseTypeParams();
        inTraitList = enclosingTraitList;

        if (lexer.current().type == '(')
        {
            MatchLexeme matchParen = lexer.current();
            Location argsStart = lexer.current().location;
            nextLexeme();

            // Trait arguments are evaluated on every construction, with the class's primary constructor parameters in
            // scope, like a field default; they get the same function depth for the same reason (see parseClassStat).
            static Function dummyFunction;
            functionStack.emplace_back(dummyFunction);
            functionStack.back().defaultValue = true;

            unsigned int localsBegin = saveLocals();

            if (primaryConstructor)
                pushClassPrimaryConstructorParams(primaryConstructor);

            TempVector<AstExpr*> args(scratchExpr);

            if (lexer.current().type != ')')
            {
                args.push_back(parseExpr());

                while (lexer.current().type == ',')
                {
                    nextLexeme();
                    args.push_back(parseExpr());
                }
            }

            restoreLocals(localsBegin);
            functionStack.pop_back();

            Location argsEnd = lexer.current().location;
            expectMatchAndConsume(')', matchParen);

            ref.hasArgs = true;
            ref.args = copy(args);
            ref.argsLocation = Location(argsStart, argsEnd);

            if (!allowArgs)
                report(ref.argsLocation, "Remove these arguments: only a class's 'implements' list can pass arguments to a trait");
        }

        ref.location = Location(start, lexer.previousLocation());
        refs.push_back(ref);

        if (lexer.current().type != ',')
            break;

        nextLexeme();
    }

    if (parenthesized)
        expectMatchAndConsume(')', *parenthesized);

    return copy(refs.data(), refs.size());
}

AstDeclaredExternTypeProperty Parser::parseDeclaredExternTypeMethod(const AstArray<AstAttr*>& attributes)
{
    Location start = lexer.current().location;

    nextLexeme();

    Name fnName = parseName("function name");

    AstArray<AstGenericType*> generics;
    AstArray<AstGenericTypePack*> genericPacks;

    if (FFlag::LuwuExternTypeGenericMethods)
    {
        std::tie(generics, genericPacks) = parseGenericTypeList(/* withDefaultValues= */ false);
    }
    else
    {
        generics.size = 0;
        generics.data = nullptr;
        genericPacks.size = 0;
        genericPacks.data = nullptr;
    }

    MatchLexeme matchParen = lexer.current();
    expectAndConsume('(', "function parameter list start");

    TempVector<Binding> args(scratchBinding);

    bool vararg = false;
    Location varargLocation;
    AstTypePack* varargAnnotation = nullptr;
    if (lexer.current().type != ')')
        std::tie(vararg, varargLocation, varargAnnotation) = parseDeclaredParameters(args);

    expectMatchAndConsume(')', matchParen);

    AstTypePack* retTypes = parseOptionalReturnType();
    if (!retTypes)
        retTypes = allocator.alloc<AstTypePackExplicit>(lexer.current().location, AstTypeList{copy<AstType*>(nullptr, 0), nullptr});
    Location end = lexer.previousLocation();

    TempVector<AstType*> vars(scratchType);
    TempVector<std::optional<AstArgumentName>> varNames(scratchOptArgName);
    std::vector<AstArray<AstAttr*>> parameterAttributes;

    if (args.size() == 0 || args[0].name.name != "self" || args[0].annotation != nullptr)
    {
        return AstDeclaredExternTypeProperty{
            fnName.name, fnName.location, reportTypeError(Location(start, end), {}, "'self' must be present as the unannotated first parameter"), true
        };
    }

    // Skip the first index.
    for (size_t i = 1; i < args.size(); ++i)
    {
        varNames.push_back(AstArgumentName{args[i].name.name, args[i].name.location});
        parameterAttributes.push_back(args[i].attributes);

        if (args[i].annotation)
            vars.push_back(args[i].annotation);
        else
            vars.push_back(reportTypeError(Location(start, end), {}, "All declaration parameters aside from 'self' must be annotated"));
    }

    if (vararg && !varargAnnotation)
        report(start, "All declaration parameters aside from 'self' must be annotated");

    AstTypeFunction* fnType = allocator.alloc<AstTypeFunction>(
        Location(start, end), attributes, generics, genericPacks, AstTypeList{copy(vars), varargAnnotation}, copy(varNames), retTypes
    );
    fnType->argAttributes = copy(parameterAttributes.data(), parameterAttributes.size());

    return AstDeclaredExternTypeProperty{fnName.name, fnName.location, fnType, true, Location(start, end)};
}

bool Parser::declarationsAllowed() const
{
    return options.allowDeclarationSyntax || FFlag::LuwuDeclareStatements;
}

AstStat* Parser::parseDeclaration(const Location& start, const AstArray<AstAttr*>& attributes, std::optional<Location> exportKeywordLocation)
{
    // `declare` token is already parsed at this point

    // Luwu Declare Statements (rfcs/declare-statements.md): whether the current lexeme is the contextual keyword `keyword`.
    // Only a name lexeme holds a name: a broken Unicode character's lexeme holds its codepoint in the same place.
    auto currentIs = [&](const char* keyword)
    {
        return lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == keyword;
    };

    // Luwu Declare Statements (rfcs/declare-statements.md): outside definition files, a declaration applies to the
    // whole file, so it may only appear where the whole file can see it written: at the top level, or in a `do`
    // block there (which editors can fold).
    if (!options.allowDeclarationSyntax && !blockAllowsDeclarations)
        report(start, "%s", kDeclarationPlacementError);

    if ((attributes.size != 0) && (lexer.current().type != Lexeme::ReservedFunction))
        return reportStatError(
            lexer.current().location,
            {},
            {},
            "Expected a function type declaration after attribute, but got %s instead",
            lexer.current().toString().c_str()
        );

    // Luwu Declare Statements (rfcs/declare-statements.md): `export declare extern type`. `export` leads, as in
    // `export type` and `export class`; `declare export` is reported and parsed as meant. That keeps `declare export: T`,
    // a global named `export`, unambiguous. Only extern types can be exported: a declared value (a declared class
    // included) is a global visible to its own file, and one that every file sees belongs in a definitions file.
    std::optional<Location> exportLocation = exportKeywordLocation;
    bool misplacedExport = FFlag::LuwuDeclareStatements && lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == "export" &&
                           lexer.lookahead().type != ':';
    std::optional<Location> misplacedLocation;
    if (misplacedExport)
    {
        misplacedLocation = lexer.current().location;
        if (!exportLocation)
            exportLocation = lexer.current().location;
        nextLexeme();
    }

    // `export declare class Foo`: the error names `export class type Foo`, which also settles where `export` goes, and
    // the class is declared unexported
    bool exportsClassValue = exportLocation && (declaresClass() || declaresTrait()) && lexer.lookahead().type == Lexeme::Name &&
                             AstName(lexer.lookahead().name) != "type";
    if (exportsClassValue)
    {
        const char* keyword = lexer.current().name;
        const Lexeme& declared = lexer.lookahead();
        Location keywords(exportKeywordLocation ? *exportKeywordLocation : start, declared.location);
        report(*exportLocation, kDeclareExportClassError, keyword, declared.name);
        addEditToReported(*exportLocation, keywords, format("export %s type %s", keyword, declared.name));
        exportLocation.reset();
    }
    else if (misplacedLocation)
    {
        report(*misplacedLocation, "%s", kDeclareExportOrderError);
        bool exportsExternType = lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == "extern";
        if (exportKeywordLocation)
            addEditToReported(*misplacedLocation, *misplacedLocation, "");
        else if (exportsExternType)
            addEditToReported(*misplacedLocation, Location(start, *misplacedLocation), "export declare");
    }

    if (exportLocation && !declaresClass() && !declaresTrait())
    {
        bool exportsType = lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == "extern";
        // With nothing declarable after `declare` (`export declare` still being typed), the missing declaration is the
        // one error
        bool declaresSomething = lexer.current().type == Lexeme::Name || lexer.current().type == Lexeme::ReservedFunction;
        if (!exportsType && declaresSomething)
            report(*exportLocation, "%s", kDeclareExportValueError);
        if (!exportsType)
            exportLocation.reset();
    }

    // Luwu Traits (rfcs/classes/traits.md): `declare trait Name` declares a trait the way `declare class Name` declares a
    // class, as the same shape, and the global holding it. Luwu Enums (rfcs/nested-declarations.md): so does `declare enum Name`.
    bool isTrait = declaresTrait();
    bool isEnum = isTrait && AstName(lexer.current().name) == "enum";
    const char* traitKeyword = isEnum ? "enum" : "trait";
    if (isTrait || declaresClass())
    {
        Location classKeywordLocation = lexer.current().location;
        nextLexeme();

        // `declare class Name` declares the class: its type, and the global holding it, the way `class Name` defines both.
        // `declare class type Name` mixes that with `class type Name` (the type alone); report it and parse the type.
        bool typeKeyword = lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == "type" && lexer.lookahead().type == Lexeme::Name;
        if (typeKeyword && exportKeywordLocation)
        {
            if (isTrait)
                report(start, kExportDeclareTraitTypeError, traitKeyword, lexer.lookahead().name);
            else
                report(start, kExportDeclareClassTypeError, lexer.lookahead().name);
            addEditToReported(start, start, "");
            nextLexeme();
        }
        else if (typeKeyword)
        {
            Location keywords(classKeywordLocation, lexer.current().location);
            const char* typeName = lexer.lookahead().name;
            if (isTrait)
                report(keywords, kDeclareTraitTypeError, traitKeyword, typeName, traitKeyword, typeName, traitKeyword);
            else
                report(keywords, kDeclareClassTypeError, typeName, typeName);
            addEditToReported(keywords, start, "");
            addEditToReported(keywords, lexer.current().location, "");
            nextLexeme();
        }

        AstStat* stat = parseClassStat(
            start,
            /* exported= */ exportLocation.has_value(),
            classKeywordLocation,
            {nullptr, 0},
            /* declared= */ true,
            isTrait,
            AstTagKind::None,
            nullptr,
            std::nullopt,
            isEnum
        );
        AstStatClass* shape = stat->as<AstStatClass>();
        if (!shape)
            return stat;

        Location location = shape->location;
        if (exportKeywordLocation)
            location.begin = exportKeywordLocation->begin;

        if (!typeKeyword)
            declareClassValue(shape, isTrait ? nameTrait : nameClass, start);

        return allocator.alloc<AstStatDeclareClass>(location, shape, start);
    }

    if (lexer.current().type == Lexeme::ReservedFunction)
    {
        Location functionLocation = lexer.current().location;
        nextLexeme();

        Name globalName = parseName("global function name");
        auto [generics, genericPacks] = parseGenericTypeList(/* withDefaultValues= */ false);

        MatchLexeme matchParen = lexer.current();

        expectAndConsume('(', "global function declaration");

        TempVector<Binding> args(scratchBinding);

        bool vararg = false;
        Location varargLocation;
        AstTypePack* varargAnnotation = nullptr;

        if (lexer.current().type != ')')
            std::tie(vararg, varargLocation, varargAnnotation) = parseDeclaredParameters(args);

        expectMatchAndConsume(')', matchParen);

        AstTypePack* retTypes;
        retTypes = parseOptionalReturnType();
        if (!retTypes)
            retTypes = allocator.alloc<AstTypePackExplicit>(lexer.current().location, AstTypeList{copy<AstType*>(nullptr, 0), nullptr});
        AstType* errorHint = parseOptionalErrorHint();
        // Luwu: upstream ends the declaration at the token after it, so whatever follows a `declare function` looks
        // like it's on the same line (the SameLineStatement lint reports it, once declarations can be in source).
        Location end = lexer.previousLocation();

        TempVector<AstType*> vars(scratchType);
        TempVector<AstArgumentName> varNames(scratchArgName);
        std::vector<AstArray<AstAttr*>> parameterAttributes;

        // Luwu Declare Statements (rfcs/declare-statements.md): a declared *value* may leave its types out, so an
        // untyped parameter is `any` and an untyped `...` is `...any`. Upstream requires every parameter's type.
        for (size_t i = 0; i < args.size(); ++i)
        {
            AstType* annotation = args[i].annotation;
            if (!annotation)
            {
                if (!FFlag::LuwuDeclareStatements)
                    return reportStatError(Location(start, end), {}, {}, "All declaration parameters must be annotated");

                annotation = untypedDeclarationType(args[i].name.location);
            }

            vars.push_back(annotation);
            varNames.push_back({args[i].name.name, args[i].name.location});
            parameterAttributes.push_back(args[i].attributes);
        }

        if (vararg && !varargAnnotation)
        {
            if (!FFlag::LuwuDeclareStatements)
                return reportStatError(Location(start, end), {}, {}, "All declaration parameters must be annotated");

            varargAnnotation = allocator.alloc<AstTypePackVariadic>(varargLocation, untypedDeclarationType(varargLocation));
        }

        checkDuplicateDeclaration(globalName);

        AstStatDeclareFunction* declaration = allocator.alloc<AstStatDeclareFunction>(
            Location(start, end),
            attributes,
            globalName.name,
            globalName.location,
            generics,
            genericPacks,
            AstTypeList{copy(vars), varargAnnotation},
            copy(varNames),
            vararg,
            varargLocation,
            retTypes,
            start,
            functionLocation
        );
        declaration->errorHint = errorHint;
        declaration->paramAttributes = copy(parameterAttributes.data(), parameterAttributes.size());
        return declaration;
    }
    // When FFlag::LuauAllowGlobalDeclarationToBeCalledClass is set, `declare class : T` is parsed as a
    // global variable declaration whose name is `class`, not as a malformed class declaration. This allows
    // us to support a global table like string/math/bit32 called `class`. CLI-203833 tracks the work to actually
    // remove support for `declare class X [extends Y]` syntax.
    //
    // Luwu: `declare class X` never declares an extern type. With Luwu Declare Statements (rfcs/declare-statements.md) it
    // declares a Luwu class (see declaresClass above). Otherwise it is an error naming `declare extern type`, and it is
    // parsed as the extern type it meant so nothing cascades.
    // `declare class: T` is always a global named `class`.
    else if (currentIs("extern") || legacyDeclareClass())
    {
        bool isExtern = currentIs("extern");
        if (!isExtern)
            report(lexer.current().location, "%s", kLegacyDeclareClassError);
        else
        {
            nextLexeme();
            if (!currentIs("type"))
            {
                std::string got = lexer.current().type == Lexeme::Name ? lexer.current().name : lexer.current().toString();
                return reportStatError(
                    lexer.current().location, {}, {}, "Expected `type` keyword after `extern`, but got %s instead", got.c_str()
                );
            }
        }

        Location classLocation = lexer.current().location;
        nextLexeme();

        Name className = parseName("type name");
        checkTypeName(className, /* declared= */ true);

        AstArray<AstGenericType*> classGenerics;
        AstArray<AstGenericTypePack*> classGenericPacks;

        if (FFlag::LuwuGenericNominals)
        {
            // Luwu Generic Nominals (rfcs/generics-on-extern-types.md): an extern type's generic parameter list may carry defaults:
            // `declare extern type Box<T = string> with ... end`.
            std::tie(classGenerics, classGenericPacks) = parseGenericTypeList(/* withDefaultValues= */ true);
        }
        else
        {
            classGenerics.size = 0;
            classGenerics.data = nullptr;
            classGenericPacks.size = 0;
            classGenericPacks.data = nullptr;
        }

        std::optional<AstName> superName = std::nullopt;
        std::optional<Location> superNameLocation = std::nullopt;
        std::optional<Location> extendsLocation = std::nullopt;

        if (currentIs("extends"))
        {
            extendsLocation = lexer.current().location;
            nextLexeme();
            Name parsedSuperName = parseName("supertype name");
            superName = parsedSuperName.name;
            superNameLocation = parsedSuperName.location;
        }

        // Luwu Declare Statements (rfcs/declare-statements.md): `with` is optional, as in a class, and kept only for
        // compatibility with upstream, which requires it. A `with` followed by `:` is the first property, named `with`;
        // the keyword is never followed by `:`.
        std::optional<Location> withLocation;
        if (isExtern)
        {
            bool withKeyword = currentIs("with") && (!FFlag::LuwuDeclareStatements || lexer.lookahead().type != ':');
            if (withKeyword)
            {
                withLocation = lexer.current().location;
                nextLexeme();
            }
            else if (!FFlag::LuwuDeclareStatements)
                report(
                    lexer.current().location,
                    "Expected `with` keyword before listing properties of the external type, but got %s instead",
                    lexer.current().name
                );
        }

        TempVector<AstDeclaredExternTypeProperty> props(scratchDeclaredClassProps);
        AstTableIndexer* indexer = nullptr;

        while (lexer.current().type != Lexeme::ReservedEnd)
        {
            AstArray<AstAttr*> attributes{nullptr, 0};

            skipClassOnlyExternTypeKeywords();

            if (lexer.current().type == Lexeme::Attribute || lexer.current().type == Lexeme::AttributeOpen)
            {
                attributes = Parser::parseAttributes(AstAttr::Context::Function);

                if (lexer.current().type != Lexeme::ReservedFunction)
                    return reportStatError(
                        lexer.current().location,
                        {},
                        {},
                        "Expected a method type declaration after attribute, but got %s instead",
                        lexer.current().toString().c_str()
                    );
            }

            // There are two possibilities: Either it's a property or a function.
            if (lexer.current().type == Lexeme::ReservedFunction)
            {
                props.push_back(parseDeclaredExternTypeMethod(attributes));
            }
            else if (lexer.current().type == '[')
            {
                const Lexeme begin = lexer.current();
                nextLexeme(); // [

                if ((lexer.current().type == Lexeme::RawString || lexer.current().type == Lexeme::QuotedString) && lexer.lookahead().type == ']')
                {
                    const Location nameBegin = lexer.current().location;
                    std::optional<AstArray<char>> chars = parseCharArray();

                    const Location nameEnd = lexer.previousLocation();

                    expectMatchAndConsume(']', begin);
                    expectAndConsume(':', "property type annotation");
                    AstType* type = parseType();

                    // since AstName contains a char*, it can't contain null
                    bool containsNull = chars && (memchr(chars->data, 0, chars->size) != nullptr);

                    if (chars && !containsNull)
                    {
                        props.push_back(
                            AstDeclaredExternTypeProperty{
                                AstName(chars->data), Location(nameBegin, nameEnd), type, false, Location(begin.location, lexer.previousLocation())
                            }
                        );
                    }
                    else
                    {
                        report(begin.location, "String literal contains malformed escape sequence or \\0");
                    }
                }
                else if (indexer)
                {
                    // maybe we don't need to parse the entire badIndexer...
                    // however, we either have { or [ to lint, not the entire table type or the bad indexer.
                    AstTableIndexer* badIndexer = parseTableIndexer(AstTableAccess::ReadWrite, std::nullopt, begin).node;

                    // we lose all additional indexer expressions from the AST after error recovery here
                    report(badIndexer->location, "Cannot have more than one indexer on an extern type");
                }
                else
                {
                    indexer = parseTableIndexer(AstTableAccess::ReadWrite, std::nullopt, begin).node;
                }
            }
            else
            {
                AstTableAccess access = AstTableAccess::ReadWrite;

                // Luwu: `name = T` is a property with a (rejected) default below, not an access modifier
                if (lexer.current().type == Lexeme::Name && lexer.lookahead().type != ':' && lexer.lookahead().type != '=')
                {
                    if (AstName(lexer.current().name) == "read")
                    {
                        access = AstTableAccess::Read;
                        lexer.next();
                    }
                    else if (AstName(lexer.current().name) == "write")
                    {
                        access = AstTableAccess::Write;
                        lexer.next();
                    }
                    else
                    {
                        report(lexer.current().location, "Expected blank or 'read' or 'write' attribute, got '%s'", lexer.current().name);
                        lexer.next();
                    }
                }

                Location propStart = lexer.current().location;
                std::optional<Name> propName = parseNameOpt("property name");

                if (!propName)
                    break;

                // Luwu: `name = T` is how a declared class writes a default; an extern type has no defaults
                if (lexer.current().type == '=')
                {
                    Location equals = lexer.current().location;
                    report(equals, "Write 'name: T' here: extern type properties have no defaults");
                    addEditToReported(equals, Location(lexer.previousLocation().end, equals.end), ":");
                    nextLexeme();
                }
                else
                    expectAndConsume(':', "property type annotation");

                AstType* propType = parseType();
                props.push_back(
                    AstDeclaredExternTypeProperty{
                        propName->name, propName->location, propType, false, Location(propStart, lexer.previousLocation()), access
                    }
                );
            }
        }

        Location classEnd = lexer.current().location;
        nextLexeme(); // skip past `end`

        // Luwu: upstream starts the statement at the type's name, so `declare extern type` falls outside it and tools
        // can't find the statement from its keywords. It starts at `declare` (or `export`); the name has nameLocation.
        Position statementBegin = exportLocation ? exportLocation->begin : start.begin;
        AstStatDeclareExternType* declaration = allocator.alloc<AstStatDeclareExternType>(
            Location(statementBegin, classEnd.end),
            className.name,
            superName,
            copy(props),
            start,
            classLocation,
            extendsLocation,
            indexer,
            classGenerics,
            classGenericPacks
        );
        declaration->exportLocation = exportLocation;
        declaration->withLocation = withLocation;
        declaration->nameLocation = className.location;
        declaration->superNameLocation = superNameLocation;
        bool withOmitted = isExtern && !withLocation;
        if (exportLocation || withOmitted)
            declaration->luwuOnly = true;
        return declaration;
    }
    // Luwu Declare Statements (rfcs/declare-statements.md): one error for a `declare` with nothing it can declare after it.
    // parseNameOpt would report a missing name, and the error below another.
    else if (FFlag::LuwuDeclareStatements && lexer.current().type != Lexeme::Name)
    {
        return reportStatError(start, {}, {}, "'declare' must be followed by a name, 'function', 'class', or 'extern type'");
    }
    else if (std::optional<Name> globalName = parseNameOpt("global variable name"))
    {
        // Luwu Declare Statements (rfcs/declare-statements.md): `declare name` with no type says the global exists and
        // leaves its type to the environment (see ConstraintGenerator). Upstream requires the type.
        AstType* type = nullptr;
        if (lexer.current().type == ':' || !FFlag::LuwuDeclareStatements)
        {
            expectAndConsume(':', "global variable declaration");

            type = parseType(/* in declaration context */ true);
        }

        // Luwu Declare Statements (rfcs/declare-statements.md): a declaration has no value; `declare cat = 2` is reported
        // and the value is skipped, so the declaration still stands
        if (FFlag::LuwuDeclareStatements && lexer.current().type == '=')
        {
            report(
                lexer.current().location,
                "Assign to '%s' on a new line: 'declare' can't give a global its value",
                globalName->name.value
            );
            nextLexeme();
            parseExpr();
        }

        checkDuplicateDeclaration(*globalName);
        Location end = type ? type->location : globalName->location;
        return allocator.alloc<AstStatDeclareGlobal>(Location(start, end), globalName->name, globalName->location, type, start);
    }
    else
    {
        return reportStatError(start, {}, {}, "'declare' must be followed by a name, 'function', or 'extern type'");
    }
}

// Luwu Declare Statements (rfcs/declare-statements.md): `declare class type Name` (or the `declare class Name` it is
// reported for), as opposed to `declare class: T`, a global named `class`. It takes the place of upstream's legacy
// `declare class`, which declares an extern type.
// Luwu: class and trait member keywords in an extern type body each get one error naming the fix, and are skipped so
// the member itself still parses. They only count when a member follows: `public: number` is a property named `public`.
void Parser::skipClassOnlyExternTypeKeywords()
{
    while (lexer.current().type == Lexeme::Name)
    {
        Lexeme::Type next = lexer.lookahead().type;
        bool memberFollows = next == Lexeme::Name || next == Lexeme::ReservedFunction || next == Lexeme::Attribute || next == Lexeme::AttributeOpen;
        if (!memberFollows)
            return;

        AstName keyword(lexer.current().name);
        Location location = lexer.current().location;
        if (keyword == "public" || keyword == "private")
        {
            report(location, "Remove '%s': every member of an extern type is public. For a class's type, use 'class type'", keyword.value);
            if (keyword == "public")
                addEditToReported(location, location, "");
        }
        else if (keyword == "const")
        {
            report(location, "Write 'read' to make a property read-only: extern types have no 'const'");
            if (next == Lexeme::Name)
                addEditToReported(location, location, "read");
        }
        else if (keyword == "expect" || keyword == "final")
            report(location, "'%s' belongs in a trait, not an extern type", keyword.value);
        else
            return;

        nextLexeme();
    }
}

// Luwu Declare Statements (rfcs/declare-statements.md): whether `class` is followed by `type Name`. `class type` alone
// (`class type(...)`) is a class named `type`.
bool Parser::startsClassType()
{
    return FFlag::LuwuDeclareStatements && lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == "type" &&
           lexer.lookahead().type == Lexeme::Name;
}

// Luwu Classes (rfcs/classes): whether `class` follows upstream Luau's `open` on the same line, as in `open class Name`.
// Luwu has no inheritance, so reportOpenClass reports `open`, and the class is parsed without it.
bool Parser::classFollowsOpen(const Location& openLocation)
{
    return FFlag::LuwuClasses && lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == "class" &&
           lexer.current().location.begin.line == openLocation.end.line;
}

AstStat* Parser::reportOpenClass(const Location& openLocation, AstStat* stat)
{
    report(openLocation, "%s", kOpenClassError);
    if (AstStatClass* classStat = stat->as<AstStatClass>())
        classStat->openLocation = openLocation;

    return stat;
}

// Luwu Classes (rfcs/classes): the base class in upstream Luau's `extends Base`, a name followed by any `.name` and `[key]`
// lookups. Luwu reports it and keeps it in the AST.
AstExpr* Parser::parseClassRefExpr()
{
    AstExpr* expr = parseNameExpr("base class name");
    unsigned int oldRecursionCount = recursionCounter;
    while (true)
    {
        Position opPosition = lexer.current().location.begin;
        if (lexer.current().type == '.' && lexer.lookahead().type == Lexeme::Name)
        {
            nextLexeme();
            Name index = parseName("base class name");
            expr = allocator.alloc<AstExprIndexName>(Location(expr->location, index.location), expr, index.name, index.location, opPosition, '.');
        }
        else if (lexer.current().type == '[')
        {
            nextLexeme();
            AstExpr* key = parseExpr();
            expectAndConsume(']', "base class name");
            expr = allocator.alloc<AstExprIndexExpr>(Location(expr->location, lexer.previousLocation()), expr, key);
        }
        else
            break;

        // each lookup nests the expression one level deeper in the AST, as in parsePrimaryExpr
        incrementRecursionCounter("expression");
    }
    recursionCounter = oldRecursionCount;
    return expr;
}

// Luwu Declare Statements (rfcs/declare-statements.md): `class type Name ... end` (or `trait type`, `enum type`), a class's type with no
// value, for objects that come from elsewhere. `declare class Name` declares the class value too. `class` is already parsed.
AstStat* Parser::parseClassType(const Location& start, const Location& classKeywordLocation, bool exported, bool isTrait, bool isEnum)
{
    nextLexeme(); // type

    AstStat* stat = parseClassStat(start, exported, classKeywordLocation, {nullptr, 0}, /* declared= */ true, isTrait, AstTagKind::None, nullptr, std::nullopt, isEnum);
    AstStatClass* shape = stat->as<AstStatClass>();
    if (!shape)
        return stat;

    return allocator.alloc<AstStatDeclareClass>(shape->location, shape, std::nullopt);
}
// Luwu Declare Statements (rfcs/declare-statements.md): the global a `declare class` (or `declare trait`) brings into
// scope, `declare Name: class<Name>`, queued to follow the declaration. `valueType` is `class` or `trait`.
void Parser::declareClassValue(AstStatClass* shape, AstName valueType, const Location& declareLocation)
{
    Name name{shape->name->name, shape->name->location};
    checkDuplicateDeclaration(name);

    AstType* objectType = allocator.alloc<AstTypeReference>(name.location, std::nullopt, name.name, std::nullopt, name.location);
    AstTypeOrPack parameter{objectType, nullptr};
    AstType* type = allocator.alloc<AstTypeReference>(
        shape->keywordLocation, std::nullopt, valueType, std::nullopt, shape->keywordLocation, /* hasParameterList= */ true, copy(&parameter, 1)
    );

    pendingStatements.push_back(allocator.alloc<AstStatDeclareGlobal>(shape->location, name.name, name.location, type, declareLocation));
}
// Upstream's legacy `declare class Name`, an extern type, where it isn't a Luwu class
bool Parser::legacyDeclareClass()
{
    return !declaresClass() && lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == "class" &&
           lexer.lookahead().type == Lexeme::Name;
}

bool Parser::declaresClass()
{
    return FFlag::LuwuDeclareStatements && FFlag::LuwuClasses && lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == "class" &&
           lexer.lookahead().type == Lexeme::Name;
}

// Luwu Traits (rfcs/classes/traits.md): `declare trait Name`. Luwu Enums (rfcs/nested-declarations.md): `declare enum Name`.
// `declare trait: T` is still a global named `trait`.
bool Parser::declaresTrait()
{
    return FFlag::LuwuDeclareStatements && traitsEnabled() && lexer.current().type == Lexeme::Name &&
           (AstName(lexer.current().name) == "trait" || AstName(lexer.current().name) == "enum") && lexer.lookahead().type == Lexeme::Name;
}

Parser::DeclaredParameters::DeclaredParameters(Parser& parser)
    : parser(parser)
    , outer(parser.parsingDeclaredParameters)
{
    parser.parsingDeclaredParameters = FFlag::LuwuDeclareStatements;
}

Parser::DeclaredParameters::~DeclaredParameters()
{
    parser.parsingDeclaredParameters = outer;
}

// The `any` an untyped part of a declared value stands for, e.g. a `declare function` parameter.
AstType* Parser::untypedDeclarationType(const Location& location)
{
    return allocator.alloc<AstTypeReference>(location, std::nullopt, nameAny, std::nullopt, location);
}

// A declared class's primary constructor parameter: `name: T`, or `name = T` for one with a default.
Parser::Binding Parser::parseDeclaredClassBinding(std::optional<Location>& declaredDefaultLocation)
{
    std::optional<Name> name = parseNameOpt("variable name");
    if (!name)
        name = Name(nameError, lexer.current().location);

    misplacedTypes.site.name = name->location;
    AstType* annotation = nullptr;
    if (lexer.current().type == ':')
    {
        nextLexeme();
        annotation = parseType();
    }

    if (lexer.current().type == '=')
    {
        declaredDefaultLocation = lexer.current().location;
        nextLexeme();

        // `x: T = value` copied from a class: the annotation is the type, and the value is skipped
        if (annotation)
        {
            report(*declaredDefaultLocation, "%s", kDeclaredDefaultIsATypeError);
            parseExpr();
        }
        else
            annotation = parseType();
    }

    if (!annotation)
        report(name->location, "All declaration parameters must be annotated");

    return Binding(*name, annotation);
}

// A declared method is a signature, so everything but `self` or `Self` needs a type.
void Parser::checkDeclaredClassMethod(AstExprFunction* function)
{
    for (size_t i = 0; i < function->args.size; ++i)
    {
        AstLocal* arg = function->args.data[i];
        bool isSelf = i == 0 && (arg->name == "self" || arg->name == "Self");
        if (!isSelf && !arg->annotation)
            report(arg->location, "All declaration parameters must be annotated");
    }

    if (function->vararg && !function->varargAnnotation)
        report(function->varargLocation, "All declaration parameters must be annotated");
}

// Luwu Declare Statements (rfcs/declare-statements.md): a file may declare each global once. Definition files keep
// upstream's rules, which allow redeclaring.
void Parser::checkDuplicateDeclaration(const Name& name)
{
    if (options.allowDeclarationSyntax)
        return;

    if (const Location* previous = fileDeclarations.find(name.name))
    {
        report(name.location, "'%s' is already declared on line %d", name.name.value, previous->begin.line + 1);
        return;
    }

    fileDeclarations[name.name] = name.location;
}

} // namespace Luau
