// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/Error.h"
#include "Luau/LuaIntegers.h"

#include "Luau/BuiltinDefinitions.h"
#include "Luau/BuiltinTypeFunctions.h"
#include "Luau/Clone.h"
#include "Luau/Common.h"
#include "Luau/FileResolver.h"
#include "Luau/MismatchExplanation.h"
#include "Luau/MismatchWording.h"
#include "Luau/Typos.h"
#include "Luau/NotNull.h"
#include "Luau/Scope.h"
#include "Luau/StringUtils.h"
#include "Luau/ToString.h"
#include "Luau/Type.h"
#include "Luau/TypeChecker2.h"
#include "Luau/TypeFunction.h"
#include "Luau/TypeUtils.h"
#include "Luau/UnknownVariable.h"
#include "Luau/VisitType.h"

#include <optional>
#include <set>
#include <string>
#include <type_traits>
#include <unordered_set>

LUAU_FASTINTVARIABLE(LuauIndentTypeMismatchMaxTypeLength, 10)
LUAU_FASTFLAGVARIABLE(LuauBetterMissingPropertiesTypeError)
LUAU_FASTFLAG(LuauBetterPackAndVariadicMismatchErrors)
LUAU_FASTFLAG(LuwuHelpfulSubtypingErrors)
LUAU_FASTFLAG(LuwuDeclareStatements)

static std::string wrongNumberOfArgsString(
    size_t expectedCount,
    std::optional<size_t> maximumCount,
    size_t actualCount,
    const char* argPrefix = nullptr,
    bool isVariadic = false
)
{
    std::string s = "expects ";

    if (isVariadic)
        s += "at least ";

    s += std::to_string(expectedCount) + " ";

    if (maximumCount && expectedCount != *maximumCount)
        s += "to " + std::to_string(*maximumCount) + " ";

    if (argPrefix)
        s += std::string(argPrefix) + " ";

    s += "argument";
    if ((maximumCount ? *maximumCount : expectedCount) != 1)
        s += "s";

    s += ", but ";

    if (actualCount == 0)
    {
        s += "none";
    }
    else
    {
        if (actualCount < expectedCount)
            s += "only ";

        s += std::to_string(actualCount);
    }

    s += (actualCount == 1) ? " is" : " are";

    s += " specified";

    return s;
}

namespace Luau
{

// this list of binary operator type functions is used for better stringification of type functions errors
static const std::unordered_map<std::string, const char*> kBinaryOps{
    {"add", "+"},
    {"sub", "-"},
    {"mul", "*"},
    {"div", "/"},
    {"idiv", "//"},
    {"pow", "^"},
    {"mod", "%"},
    {"concat", ".."},
    {"lt", "< or >="},
    {"le", "<= or >"},
    {"eq", "== or ~="}
};

// this list of unary operator type functions is used for better stringification of type functions errors
static const std::unordered_map<std::string, const char*> kUnaryOps{{"unm", "-"}, {"len", "#"}, {"not", "not"}};

// this list of type functions will receive a special error indicating that the user should file a bug on the GitHub repository
// putting a type function in this list indicates that it is expected to _always_ reduce
// Luwu Traits (rfcs/classes/traits.md): the help on reading a trait the object's class implements as a member
static constexpr const char* kTraitScopedHint = "Did you mean to put a ':' here to use a trait-scoped member?";

static const std::unordered_set<std::string> kUnreachableTypeFunctions{"refine", "singleton", "union", "intersect", "and", "or"};

// An ExternType is only "external" when the embedder handed it to us. A Luwu class value is rooted
// at `class` and one of its instances at `object` (rfcs/classes), and those are the words the
// language itself uses -- `typeof` on an instance answers "object" -- so name the type after its
// hierarchy root rather than telling someone that `Dog` is an external type.
static const char* externTypeNoun(TypeId t)
{
    std::optional<LuwuNominalKind> kind = get<ExternType>(t) ? luwuNominalKindOf(t) : std::nullopt;
    return kind ? luwuNominalKindName(*kind) : "external type";
}

// Luwu Classes (rfcs/classes): objects, tags, classes, traits and vectors have members (fields and functions).
// Tables and embedder types have keys.
static const char* memberNoun(TypeId t)
{
    return luwuNominalKindOf(t) ? "Member" : "Key";
}

// Luwu: the libraries every Luau runtime has. Their tables are named `typeof(debug)` and so on, which is what
// upstream prints when a key is missing ("Key 'profilebegin' not found in table 'typeof(debug)'").
static const char* const kStandardLibraries[] = {
    "bit32", "buffer", "class", "coroutine", "debug", "math", "os", "string", "table", "utf8", "vector",
};

// Members some environments add to a standard library and others don't have, so a missing one is reported as
// unsupported here rather than as a typo. Code checking for one (`debug.profilebegin or fallback`) can't `declare` it
// either: a library's table can't be extended.
static const char* const kEnvironmentLibraryMembers[] = {
    // Roblox.
    "debug.profilebegin",
    "debug.profileend",
    "debug.setmemorycategory",
    "debug.resetmemorycategory",
    "debug.getmemorycategory",
    "debug.dumpcodesize",
    "utf8.graphemes",
    "utf8.nfcnormalize",
    "utf8.nfdnormalize",
    // Luwu's own, missing when their flags (`LuwuTableDiscard`, `LuwuBufferIsFrozen`) are off.
    "table.discard",
    "buffer.isfrozen",
};

// Globals common environments provide that Luau doesn't: `warn` (Roblox, Lune, seal) and Roblox's own. Upstream says
// "consider assigning to it first", which is the wrong fix for a global the environment is meant to provide.
static const char* const kEnvironmentGlobals[] = {
    "warn",
    "task",
    "tick",
    "time",
    "wait",
    "spawn",
    "delay",
    "elapsedTime",
    "game",
    "workspace",
    "script",
    "plugin",
    "Instance",
    "Enum",
    "Vector2",
    "Vector3",
    "CFrame",
    "Color3",
    "UDim",
    "UDim2",
    "BrickColor",
    "TweenInfo",
    "Random",
    "DateTime",
    "RaycastParams",
};

static bool isEnvironmentGlobal(const std::string& name)
{
    for (const char* global : kEnvironmentGlobals)
    {
        if (name == global)
            return true;
    }
    return false;
}

static std::string describeMissingEnvironmentGlobal(const std::string& name)
{
    std::string message = "This environment doesn't support the global '" + name + "'.\n\n"
                          "Help (environment-specific global):\n"
                          "  - Some environments provide '" + name + "'; this one doesn't";
    if (FFlag::LuwuDeclareStatements)
        message += "\n  - If yours does, add a 'declare' for it";
    return message;
}

static std::optional<std::string> standardLibraryName(TypeId t)
{
    const TableType* ttv = get<TableType>(t);
    if (!ttv || !ttv->name)
        return std::nullopt;

    for (const char* library : kStandardLibraries)
    {
        if (*ttv->name == "typeof(" + std::string(library) + ")")
            return library;
    }
    return std::nullopt;
}

// Library members upstream Luau has and Luwu doesn't, with Luwu's equivalent.
struct LuauOnlyMember
{
    const char* name;
    const char* luwuEquivalent;
};

static const LuauOnlyMember kLuauOnlyLibraryMembers[] = {
    // Luwu Classes (rfcs/classes): upstream's `class` library spells it `classof`.
    {"class.classof", "class.of"},
};

// In Luwu code, point at Luwu's equivalent. In Luau code, the member is a real Luau API that Luwu can't check.
static std::string describeLuauOnlyMember(const LuauOnlyMember& member, bool inLuwuFile)
{
    std::string message = "'" + std::string(member.name) + "' is a Luau-only API and doesn't exist in Luwu";
    if (inLuwuFile)
        return message + ". Did you mean '" + member.luwuEquivalent + "'?";
    return message + "; diagnostics for it may be limited.";
}

static std::string readThroughAny(const std::string& library, const std::string& key)
{
    return "(" + library + " :: any)." + key;
}

static bool isEnvironmentLibraryMember(const std::string& qualified)
{
    for (const char* member : kEnvironmentLibraryMembers)
    {
        if (qualified == member)
            return true;
    }
    return false;
}

std::optional<std::string> UnknownProperty::suggestedExpression() const
{
    std::optional<std::string> library = standardLibraryName(follow(table));
    if (!library)
        return std::nullopt;

    const std::string qualified = *library + "." + key;
    for (const LuauOnlyMember& member : kLuauOnlyLibraryMembers)
    {
        if (qualified == member.name)
            return language == Language::Luwu ? std::optional<std::string>{member.luwuEquivalent} : std::nullopt;
    }

    if (isEnvironmentLibraryMember(qualified))
        return readThroughAny(*library, key);
    return std::nullopt;
}

static std::string describeMissingLibraryMember(const std::string& library, const std::string& key, bool inLuwuFile)
{
    const std::string qualified = library + "." + key;
    for (const LuauOnlyMember& member : kLuauOnlyLibraryMembers)
    {
        if (qualified == member.name)
            return describeLuauOnlyMember(member, inLuwuFile);
    }

    if (isEnvironmentLibraryMember(qualified))
    {
        return "This environment doesn't support '" + qualified + "'.\n\n" +
               "Help (environment-specific API):\n"
               "  - Some environments add '" + key + "' to the '" + library + "' library; this one doesn't\n"
               "  - To use it where it exists, read it through 'any': '" + readThroughAny(library, key) + "'";
    }
    return "The '" + library + "' library has no member '" + key + "'";
}

// A class declaration produces two extern types that both stringify as the bare class name, so a
// mismatch between them otherwise reads "Expected this to be 'Item', but got 'Item'". `class<Item>`
// is the language's own spelling for the class value, so say that instead of inventing a gloss.
// A trait's value is `trait<Item>` the same way.
static std::optional<std::string> nominalDisplayName(TypeId t)
{
    const ExternType* etv = get<ExternType>(follow(t));
    const char* kind = etv ? nominalValueKind(*etv) : nullptr;
    if (!kind)
        return std::nullopt;

    return std::string(kind) + "<" + etv->name + ">";
}

// Luwu Traits (rfcs/classes/traits.md): what to call the declaration `t` (a class, trait, tag, or object) comes
// from in a message about one of its members
static const char* declarationKind(TypeId t)
{
    std::optional<LuwuNominalKind> kind = luwuNominalKindOf(t);
    bool isTag = kind == LuwuNominalKind::Tag || kind == LuwuNominalKind::TagConstructor;
    if (isTag)
        return "tag";

    const ExternType* etv = get<ExternType>(follow(t));
    if (!etv)
        return "class";

    const ExternType* rootEtv = etv->root ? get<ExternType>(follow(*etv->root)) : nullptr;
    bool isTrait = etv->traitInfo || !etv->traitIntersection.empty() || (rootEtv && rootEtv->name == "trait");
    return isTrait ? "trait" : "class";
}

// The classes, traits, and tags in a type
struct DeclaredTypes : TypeOnceVisitor
{
    std::vector<TypeId> found;

    DeclaredTypes()
        : TypeOnceVisitor("DeclaredTypes", /* skipBoundTypes */ true)
    {
    }

    bool visit(TypeId ty, const ExternType& etv) override
    {
        if (etv.definitionLocation && !etv.printsAsBundle && luwuNominalKindOf(ty))
            found.push_back(ty);

        return false;
    }
};

// Where the declaration of `etv` is, as seen from the module `from`
static std::string declaredPlace(const ExternType& etv, const ModuleName& from, FileResolver* fileResolver)
{
    std::string line = std::to_string(etv.definitionLocation->begin.line + 1);
    if (etv.definitionModuleName == from)
        return "on line " + line;

    const ModuleName& module = etv.definitionModuleName;
    return "in module " + (fileResolver ? fileResolver->getHumanReadableModuleName(module) : module) + ":" + line;
}

// Luwu Classes (rfcs/classes): a note for a message that prints `given` and `other` when they have different classes,
// traits, or tags with the same name in them. `position` is where the message has `given`, like "on the right".
static std::optional<std::string> sameNameNote(
    TypeId given,
    TypeId other,
    const std::string& position,
    FileResolver* fileResolver
)
{
    DeclaredTypes givenTypes;
    DeclaredTypes otherTypes;
    givenTypes.traverse(given);
    otherTypes.traverse(other);

    for (TypeId left : givenTypes.found)
    {
        for (TypeId right : otherTypes.found)
        {
            const ExternType* a = get<ExternType>(left);
            const ExternType* b = get<ExternType>(right);
            if (a->name != b->name)
                continue;

            std::string place = declaredPlace(*a, b->definitionModuleName, fileResolver);
            std::string otherPlace = declaredPlace(*b, a->definitionModuleName, fileResolver);
            // a class and its objects are two types of one declaration
            if (place == otherPlace)
                continue;

            std::string kind = declarationKind(left);
            std::string otherKind = declarationKind(right);
            std::string kinds = kind != otherKind ? "types" : kind == "class" ? "classes" : kind + "s";
            // prose: user's wording
            return "The '" + a->name + "' " + position + " is the " + kind + " defined " + place + ", not the " +
                   (kind == otherKind ? "one" : otherKind) + " defined " + otherPlace + " (different " + kinds + " with the same name)";
        }
    }

    return std::nullopt;
}

// Luwu bundles: whether `t` is a bundle class instance
static bool isBundleType(TypeId t)
{
    const ExternType* etv = get<ExternType>(follow(t));
    const ExternType* declared = etv && etv->genericTemplate ? get<ExternType>(follow(*etv->genericTemplate)) : etv;
    return declared && declared->printsAsBundle;
}

// Luwu Traits (rfcs/classes/traits.md): a trait's value where any class is expected (`class.isinstance(x, Trait)`), or a
// class's value where any trait is: "Expected this to be a class, got trait 'Item'". Both are extern types, so the
// ordinary message would print the bare declaration name against 'class'.
static std::optional<std::string> classTraitValueMismatch(TypeId given, TypeId wanted)
{
    // the root itself, `class` or `trait`, which has no root or relation of its own
    const ExternType* wantedEtv = get<ExternType>(follow(wanted));
    bool wantsRoot = wantedEtv && !wantedEtv->root && !wantedEtv->relation && (wantedEtv->name == "class" || wantedEtv->name == "trait");
    if (!wantsRoot)
        return std::nullopt;

    // a class or trait value: under one of those roots, with an `Obj` relation (an object has a `Klass` one)
    const ExternType* givenEtv = get<ExternType>(follow(given));
    const ExternType* givenRoot = givenEtv && givenEtv->root ? get<ExternType>(follow(*givenEtv->root)) : nullptr;
    bool givenIsValue = givenRoot && givenEtv->relation && givenEtv->relation->get_if<Obj>();
    if (!givenIsValue)
        return std::nullopt;

    bool otherRoot = (givenRoot->name == "class" || givenRoot->name == "trait" || givenRoot->name == "tag") && givenRoot->name != wantedEtv->name;
    if (!otherRoot)
        return std::nullopt;

    return format("Expected this to be a %s, got %s '%s'", wantedEtv->name.c_str(), givenRoot->name.c_str(), givenEtv->name.c_str());
}

static bool isClassValueAgainstItsObject(TypeId given, TypeId wanted)
{
    const ExternType* givenEtv = get<ExternType>(follow(given));
    const ExternType* wantedEtv = get<ExternType>(follow(wanted));
    if (!givenEtv || !wantedEtv || givenEtv->name != wantedEtv->name)
        return false;

    return nominalDisplayName(given).has_value() != nominalDisplayName(wanted).has_value();
}

// Luwu Classes (rfcs/classes): a class or trait value, or one of its objects, in words for a message about mixing the two
// up. `kind` is the value's: "class" or "trait". The given side ends the message, so it closes with "itself" or "instead".
static std::string valueOrObjectInWords(TypeId t, const char* kind, bool endsMessage)
{
    const ExternType* etv = get<ExternType>(follow(t));
    const bool isValue = etv && nominalValueKind(*etv);
    const std::string name = "'" + toString(t) + "'";

    // Luwu Tags (rfcs/tags.md): the wanted side has already named the singleton
    const bool isSingleton = luwuNominalKindOf(t) == LuwuNominalKind::TagConstructor;
    if (isSingleton && endsMessage)
        return "the singleton itself";

    std::string words;
    if (isValue)
        words = std::string("the ") + kind + (isSingleton ? " singleton " : " ") + name;
    else if (std::string(kind) == "trait")
        words = "an object that implements " + name;
    else if (luwuNominalKindOf(t) == LuwuNominalKind::Tag)
        words = endsMessage ? "a tag value made by it" : "a tag value made by the tag singleton " + name;
    else
        words = "an object of class " + name;

    if (endsMessage)
        words += isValue ? " itself" : " instead";
    return words;
}

// Luwu Tags (rfcs/tags.md): the end of the message when a tag's singleton is given where a union or an enum is wanted.
// Suggests the call when a tag it makes would fit. nullopt for any other mismatch.
// allow(similar-code): isLuwuNominalValue only says whether a type is declared by Luwu code. This writes the message's text.
static std::optional<std::string> givenTagSingletonInWords(TypeId given, TypeId wanted)
{
    if (luwuNominalKindOf(given) != LuwuNominalKind::TagConstructor)
        return std::nullopt;

    wanted = follow(wanted);
    const ExternType* wantedEtv = get<ExternType>(wanted);
    const UnionType* wantedUnion = get<UnionType>(wanted);
    const bool wantsEnum = wantedEtv && wantedEtv->traitInfo && wantedEtv->traitInfo->isEnum;
    if (!wantedUnion && !wantsEnum)
        return std::nullopt;

    const ExternType* givenEtv = get<ExternType>(follow(given));
    const ExternType* made = get<ExternType>(follow(givenEtv->relation->get_if<Obj>()->ty));
    auto acceptsMade = [&](TypeId option)
    {
        const ExternType* optionEtv = get<ExternType>(follow(option));
        return made && optionEtv && isSubclass(made, optionEtv);
    };
    const bool fits = wantedUnion ? std::any_of(begin(wantedUnion), end(wantedUnion), acceptsMade) : acceptsMade(wanted);

    std::string words = "the tag singleton '" + givenEtv->name + "' itself";
    if (fits)
        words += ". Call '" + givenEtv->name + "(...)' to make a tag value";
    return words;
}

// "a table", "a string or a table", ...: what `wanted` accepts when it only accepts tables and strings. nullopt for
// anything else.
static std::optional<std::string> tableOrStringNoun(TypeId wanted)
{
    bool acceptsTable = false;
    bool acceptsString = false;

    auto classify = [&](TypeId option) -> bool
    {
        option = follow(option);
        const PrimitiveType* primitive = get<PrimitiveType>(option);
        if (get<TableType>(option) || get<MetatableType>(option) || (primitive && primitive->type == PrimitiveType::Table))
            acceptsTable = true;
        else if (primitive && primitive->type == PrimitiveType::String)
            acceptsString = true;
        else
            return false;

        return true;
    };

    wanted = follow(wanted);
    if (const UnionType* utv = get<UnionType>(wanted))
    {
        for (TypeId option : utv)
        {
            if (!classify(option))
                return std::nullopt;
        }
    }
    else if (!classify(wanted))
        return std::nullopt;

    if (!acceptsTable)
        return std::nullopt;

    return acceptsString ? "a string or a table" : "a table";
}

// Luwu Classes (rfcs/classes): objects, classes and traits are not tables, but a function that takes a table prints its
// parameter as a table shape (`next` wants `{+ [K]: V +}`). Say what the value is instead of comparing it to that shape.
static std::optional<std::string> luwuNominalWhereTableExpected(TypeId given, TypeId wanted)
{
    std::optional<LuwuNominalKind> kind = luwuNominalKindOf(given);
    if (!kind)
        return std::nullopt;

    std::optional<std::string> wantedNoun = tableOrStringNoun(wanted);
    if (!wantedNoun)
        return std::nullopt;

    std::string_view plural;
    switch (*kind)
    {
    case LuwuNominalKind::Object:
        plural = "objects";
        break;
    case LuwuNominalKind::Tag:
    case LuwuNominalKind::TagConstructor:
        plural = "tags";
        break;
    case LuwuNominalKind::Class:
        plural = "classes";
        break;
    case LuwuNominalKind::Trait:
        plural = "traits";
        break;
    case LuwuNominalKind::Vector:
        plural = "vectors";
        break;
    }

    return "Expected this to be " + *wantedNoun + ", but got " + describeLuwuNominalValue(given) + "; " + std::string(plural) + " are not tables";
}

// Luwu Classes (rfcs/classes): how the object side of `obj == Cat` relates to the class or trait value it's compared with
enum class ObjectAgainstDeclaration
{
    Is,        // `obj: Cat` against `Cat`
    CouldBe,   // `obj: Cat | Dog` (or `Cat?`) against `Cat`
    AnyObject, // `obj: object`, or a value typed by a trait, which could be an object of any class
    Unrelated, // `obj: Dog` against `Cat`
};

// nullopt when `objectSide` isn't made of objects (and `nil`)
static std::optional<ObjectAgainstDeclaration> classifyObjectAgainstDeclaration(TypeId objectSide, TypeId declarationValue)
{
    std::vector<TypeId> options;
    objectSide = follow(objectSide);
    if (const UnionType* utv = get<UnionType>(objectSide))
        options.assign(begin(utv), end(utv));
    else
        options.push_back(objectSide);

    // the type of the declaration's objects: `Cat` for `class<Cat>`
    const ExternType* declarationEtv = get<ExternType>(follow(declarationValue));
    const Obj* obj = declarationEtv && declarationEtv->relation ? declarationEtv->relation->get_if<Obj>() : nullptr;
    const ExternType* declarationObject = obj ? get<ExternType>(follow(obj->ty)) : nullptr;

    bool matches = false;
    bool anyObject = false;
    bool sawNil = false;
    size_t objectCount = 0;

    for (TypeId option : options)
    {
        option = follow(option);
        if (const PrimitiveType* primitive = get<PrimitiveType>(option); primitive && primitive->type == PrimitiveType::NilType)
        {
            sawNil = true;
            continue;
        }

        const ExternType* etv = get<ExternType>(option);
        if (!etv || !isMadeByClass(option))
            return std::nullopt;

        ++objectCount;

        // the `object` root itself has no relation
        std::optional<TypeId> declaration = declaringValueOf(option);
        bool typedByTrait = declaration && luwuNominalKindOf(*declaration) == LuwuNominalKind::Trait;

        // isSubclass also answers whether the object's class implements a trait, through `needs` too
        if (declarationObject && isSubclass(etv, declarationObject))
            matches = true;
        else if (!declaration || typedByTrait)
            anyObject = true;
    }

    if (objectCount == 0)
        return std::nullopt;

    if (matches)
    {
        bool exactly = objectCount == 1 && !sawNil;
        return exactly ? ObjectAgainstDeclaration::Is : ObjectAgainstDeclaration::CouldBe;
    }

    if (anyObject)
        return ObjectAgainstDeclaration::AnyObject;

    return ObjectAgainstDeclaration::Unrelated;
}

// Luwu Classes (rfcs/classes): comparing an object with a class or trait value (`obj == Cat`) is almost always an
// attempt to check what the object is. Explains that, and how to narrow instead.
static std::optional<std::string> classComparisonHelp(const CannotCompareUnrelatedTypes& e)
{
    bool leftIsDeclaration = nominalDisplayName(e.left).has_value();
    bool rightIsDeclaration = nominalDisplayName(e.right).has_value();
    if (leftIsDeclaration == rightIsDeclaration)
        return std::nullopt;

    TypeId declarationValue = leftIsDeclaration ? e.left : e.right;
    TypeId objectSide = leftIsDeclaration ? e.right : e.left;
    const std::optional<std::string>& declarationSpelling = leftIsDeclaration ? e.leftName : e.rightName;
    const std::optional<std::string>& objectName = leftIsDeclaration ? e.rightName : e.leftName;

    const ExternType* declarationEtv = get<ExternType>(follow(declarationValue));
    std::optional<ObjectAgainstDeclaration> relation = classifyObjectAgainstDeclaration(objectSide, declarationValue);
    if (!declarationEtv || !relation)
        return std::nullopt;

    bool isTrait = luwuNominalKindOf(declarationValue) == LuwuNominalKind::Trait;
    const std::string& name = declarationEtv->name;
    std::string display = nominalDisplayName(declarationValue).value_or(name);
    const std::optional<LuwuNominalKind> madeByDeclaration = luwuNominalKindOfMade(declarationValue);

    std::string checkFunction = isTrait ? "class.implements" : "class.isinstance";
    std::string check = checkFunction + "(" + objectName.value_or("value") + ", " + declarationSpelling.value_or(name) + ")";
    std::string subject = objectName ? "'" + *objectName + "'" : "the value";
    const bool comparesTag = luwuNominalKindOf(objectSide) == LuwuNominalKind::Tag;
    const std::string noun = comparesTag ? "tag" : "object";
    std::string narrowLine = "To narrow " + subject + " into a '" + name + "', use '" + check + "'";

    std::vector<std::string> lines;
    switch (*relation)
    {
    case ObjectAgainstDeclaration::Unrelated:
    {
        const ExternType* objectEtv = get<ExternType>(follow(objectSide));
        if (std::optional<TypeId> declaration = declaringValueOf(objectSide))
        {
            std::string objectClass = nominalDisplayName(*declaration).value_or(objectEtv->name);
            lines.push_back("the type annotation '" + toString(objectSide) + "' refers to " + (comparesTag ? "a tag" : "an object") + " of '" + objectClass + "'");
        }
        if (isTrait)
        {
            lines.push_back("'" + display + "' is a trait itself, not an object that implements it");
            lines.push_back("A '" + toString(objectSide) + "' doesn't implement '" + name + "'");
        }
        else
        {
            lines.push_back("'" + display + "' is a class itself (what you call to make '" + name + "' " + (madeByDeclaration == LuwuNominalKind::Tag ? "tags" : "objects") + ")");
            lines.push_back("A '" + toString(objectSide) + "' cannot be a '" + name + "'");
        }
        break;
    }
    case ObjectAgainstDeclaration::AnyObject:
        lines.push_back((comparesTag ? "A tag" : "An object") + std::string(isTrait ? " cannot be a trait" : " cannot be a class"));
        lines.push_back(narrowLine);
        break;
    case ObjectAgainstDeclaration::CouldBe:
    case ObjectAgainstDeclaration::Is:
    {
        bool is = *relation == ObjectAgainstDeclaration::Is;
        std::string object = "the " + noun + (objectName ? " '" + *objectName + "'" : "");

        std::string claim = is ? " is a '" : " could be a '";
        std::string itself = "the class itself";
        if (isTrait)
        {
            claim = is ? " implements '" : " could implement '";
            itself = "the trait itself";
        }

        lines.push_back(object + claim + name + "', but you're comparing it with " + itself + " (did you mean to narrow it instead?)");
        lines.push_back(narrowLine);
        break;
    }
    }

    std::string help = std::string("Help (") + (isTrait ? "comparing trait with " + noun : "comparing class with " + noun + " of class") + "):";
    for (const std::string& line : lines)
        help += "\n  - " + line;

    return help;
}

std::string disabledBuiltinMessage(const std::string& name, const std::vector<std::string>& flags, bool showHelp)
{
    std::string flagList;
    for (size_t i = 0; i < flags.size(); ++i)
    {
        if (i > 0)
            flagList += i + 1 == flags.size() ? " and " : ", ";
        flagList += "'" + flags[i] + "'";
    }

    const char* flagWord = flags.size() == 1 ? "FFlag" : "FFlags";
    std::string enable = "If this environment supports '" + name + "' at runtime, enable the " + flagList + " " + flagWord +
                         " in your editor's configuration options";

    std::string message = "'" + name + "' is currently disabled";
    Helpifier{showHelp}.appendTo(message, "Disabled Luwu feature", {enable});
    return message;
}

std::string mismatchNotationLegend(uint8_t notation, const Helpifier& helpifier)
{
    // At most one part per kind of notation, and one for the roots
    constexpr size_t kMaxLegendParts = 5;
    std::string_view parts[kMaxLegendParts];
    size_t count = 0;
    if (notation & MismatchNotationUnionMember)
        parts[count++] = "'#2' is the 2nd variant of a union, counting in the order printed";
    if (notation & MismatchNotationOverload)
        parts[count++] = "'#2' is the 2nd overload of a function, counting in the order printed";
    if (notation & MismatchNotationIndexer)
        parts[count++] = "'[string]' is any value in a map with string keys";
    if (notation & MismatchNotationArrayElement)
        parts[count++] = "'[i]' is any element of an array";

    bool expectedRoot = (notation & MismatchNotationExpectedRoot) != 0;
    bool gotRoot = (notation & MismatchNotationGotRoot) != 0;
    if (expectedRoot && gotRoot)
        parts[count++] = "'expected' is the type we expected, and 'given' is the type we were given";
    else if (expectedRoot)
        parts[count++] = "'expected' is the type we expected";
    else if (gotRoot)
        parts[count++] = "'given' is the type we were given";

    return helpifier("paths above", parts, count);
}

// A reason that starts on its own line joins the message as a line, not as a clause: `"; "` before a line
// break is punctuation attached to nothing.
static void appendReason(std::string& message, const std::string& reason)
{
    if (reason.empty())
        return;

    if (reason.front() == '\n')
        message += reason;
    else
        message += "; " + reason;
}

// Luwu (helpful subtyping errors): `type Drop = A | B`, with a long expansion on the line below its name.
static std::string typeDeclaration(const std::string& name, const std::string& expansion)
{
    constexpr size_t maxDeclarationLineLength = 80;

    // A summarized expansion ("a union of 37 members, including:" then one member per line)
    // stays on the `=` line and indents the rest under it.
    if (size_t firstBreak = expansion.find('\n'); firstBreak != std::string::npos)
    {
        std::string result = "type " + name + " = " + expansion.substr(0, firstBreak);
        size_t lineStart = firstBreak + 1;
        while (lineStart <= expansion.size())
        {
            size_t lineEnd = expansion.find('\n', lineStart);
            if (lineEnd == std::string::npos)
                lineEnd = expansion.size();
            result += "\n        " + expansion.substr(lineStart, lineEnd - lineStart);
            lineStart = lineEnd + 1;
        }
        return result;
    }

    std::string oneLine = "type " + name + " = " + expansion;
    if (oneLine.size() <= maxDeclarationLineLength)
        return oneLine;
    return "type " + name + " =\n        " + expansion;
}

// Luwu (helpful subtyping errors): `text` with every line after the first indented by `indent`, so a type
// printed a field per line stays together under the line it's on.
static std::string indentContinuationLines(const std::string& text, const std::string& indent)
{
    std::string result;
    for (char c : text)
    {
        result += c;
        if (c == '\n')
            result += indent;
    }
    return result;
}

// Luwu (helpful subtyping errors): a type in an expected/got message. One on a line of its own is quoted, as
// in the rest of the message; one printed a field per line is a block, which quotes would only clutter.
static std::string shownType(const std::string& type)
{
    if (type.find('\n') == std::string::npos)
        return "'" + type + "'";
    return indentContinuationLines(type, "    ");
}

// Luwu (helpful subtyping errors): adds the types that `ty` leaves out to `result`: `Cat` and `Dog` for `~Cat & ~Dog`.
// Returns false when `ty` says anything else about a value.
static bool collectExceptions(TypeId ty, DenseHashSet<TypeId>& seen, std::vector<TypeId>& result)
{
    ty = follow(ty);
    if (seen.contains(ty))
        return false;
    seen.insert(ty);

    if (const NegationType* negation = get<NegationType>(ty))
    {
        const TypeId negated = follow(negation->ty);
        if (const UnionType* options = get<UnionType>(negated))
            result.insert(result.end(), begin(options), end(options));
        else
            result.push_back(negated);
        return true;
    }

    const IntersectionType* intersection = get<IntersectionType>(ty);
    if (!intersection)
        return false;

    for (TypeId part : intersection)
    {
        if (!collectExceptions(part, seen, result))
            return false;
    }
    return true;
}

// Luwu (helpful subtyping errors): what a type made only of negations leaves out, as in `'Cat' and 'Dog'`.
static std::optional<std::string> describeExceptions(TypeId ty, ToStringOptions options)
{
    DenseHashSet<TypeId> seen{nullptr};
    std::vector<TypeId> exceptions;
    if (!collectExceptions(ty, seen, exceptions) || exceptions.empty())
        return std::nullopt;

    const size_t shown = std::min(exceptions.size(), MismatchWording::kMaxListedFields);
    std::vector<std::string> names;
    names.reserve(shown + 1);
    for (size_t i = 0; i < shown; ++i)
        names.push_back("'" + toString(exceptions[i], options) + "'");
    if (shown < exceptions.size())
        names.push_back(std::to_string(exceptions.size() - shown) + " more");

    return MismatchWording::joinedWithAnd(names);
}

// Luwu (helpful subtyping errors): a `where` line. A table printed a field per line is laid out the same way,
// indented under `type X = {`.
static std::string whereDeclaration(const NamedTypeDeclaration& declaration)
{
    if (declaration.expansion.find('\n') == std::string::npos)
        return typeDeclaration(declaration.name, declaration.expansion);
    return "type " + declaration.name + " = " + indentContinuationLines(declaration.expansion, "    ");
}

// Luwu (helpful subtyping errors): the expected/got types, then the names they use, then the reason. A
// reason on lines of its own refers to the names too, so it comes after them; one appended with `; `
// stays on the line it continues, and the names follow it.
static void appendNamesAndReason(std::string& message, const std::vector<NamedTypeDeclaration>& declarations, const std::string& reason)
{
    bool reasonContinuesLine = !reason.empty() && reason.front() != '\n';
    if (reasonContinuesLine)
        appendReason(message, reason);

    if (!declarations.empty())
    {
        message += "\nwhere";
        for (const NamedTypeDeclaration& declaration : declarations)
            message += "\n    " + whereDeclaration(declaration);
    }

    if (!reasonContinuesLine)
        appendReason(message, reason);
}

// Luwu: where to report a bug in Luwu
static const char* const kIssuesUrl = "https://github.com/luwu-community/luwu/issues";

// Luwu: how an improper use reads in "Attempt to ...". Indexing is any use that isn't a call.
static std::string improperUseVerb(ImproperUse use)
{
    return use == ImproperUse::Call ? "call" : "use";
}

std::string noTypeNote(const std::string& name, std::optional<Location> origin)
{
    if (origin)
        return "'" + name + "' has no type here; fix error on line " + std::to_string(origin->begin.line + 1) + " first to use it safely";
    return "'" + name + "' has no type";
}

// Luwu: how to tell the members of a union of table types apart by a field some of them lack; nullopt when a member
// that lacks it isn't a table type, which no field can be added to
// Luwu: the singleton type `field` has in `option`, printed; nullopt when it isn't a singleton there
static std::optional<std::string> singletonFieldValue(TypeId option, const std::string& field)
{
    const TableType* table = get<TableType>(follow(option));
    if (!table)
        return std::nullopt;

    auto it = table->props.find(field);
    if (it == table->props.end() || !it->second.readTy || !get<SingletonType>(follow(*it->second.readTy)))
        return std::nullopt;
    return toString(*it->second.readTy);
}

// Luwu: whether `field` is a singleton in every member of `ut` and no value of it is shared by a member lacking the key
// (`missing`) and one that has it
static bool separatesMembers(const UnionType* ut, const std::string& field, const std::vector<TypeId>& missing)
{
    std::set<std::string> lackingValues;
    std::set<std::string> havingValues;
    for (TypeId option : ut->options)
    {
        std::optional<std::string> value = singletonFieldValue(option, field);
        if (!value)
            return false;

        bool lacks = std::find(missing.begin(), missing.end(), option) != missing.end();
        (lacks ? lackingValues : havingValues).insert(*value);
    }

    for (const std::string& value : havingValues)
    {
        if (lackingValues.count(value))
            return false;
    }
    return true;
}

// Luwu: a field whose value tells the members lacking the key from the rest: `ok` in
// `{ ok: true, out: string } | { ok: false, err: string }`
static std::optional<std::string> discriminantField(const UnionType* ut, const std::vector<TypeId>& missing)
{
    const TableType* first = get<TableType>(follow(ut->options.front()));
    if (!first)
        return std::nullopt;

    for (const auto& [name, _] : first->props)
    {
        if (separatesMembers(ut, name, missing))
            return name;
    }
    return std::nullopt;
}

// Luwu: `members` as a quoted list
static std::string quotedTypes(const std::vector<TypeId>& members)
{
    std::string list;
    for (TypeId member : members)
        list += (list.empty() ? "'" : ", '") + toString(member) + "'";
    return list;
}

// Luwu: a check on `type(value)` that the union's members in `having` pass and those in `lacking` fail, or nullopt when there
// is none. `type(value) == "table"` isn't one: a vector or an object can fit a table type and fails it. The check for tables
// rules out the other members: `type(value) ~= "string"`.
static std::optional<std::string> typeNameCheck(const std::string& value, const std::vector<TypeId>& having, const std::vector<TypeId>& lacking)
{
    auto isTable = [](TypeId member)
    {
        return get<TableType>(follow(member)) != nullptr;
    };

    if (std::all_of(having.begin(), having.end(), isTable))
    {
        std::set<std::string_view> ruledOut;
        std::string check;
        for (TypeId member : lacking)
        {
            std::optional<std::string_view> name = runtimeTypeName(member);
            if (!name)
                return std::nullopt;
            if (ruledOut.insert(*name).second)
                check += (check.empty() ? "" : " and ") + ("type(" + value + ") ~= \"") + std::string(*name) + "\"";
        }
        return check;
    }

    std::optional<std::string_view> shared = runtimeTypeName(having.front());
    if (!shared)
        return std::nullopt;

    for (TypeId member : having)
    {
        if (runtimeTypeName(member) != shared)
            return std::nullopt;
    }
    for (TypeId member : lacking)
    {
        std::optional<std::string_view> name = runtimeTypeName(member);
        bool passes = name ? name == shared : !isTable(member);
        if (passes)
            return std::nullopt;
    }
    return "type(" + value + ") == \"" + std::string(*shared) + "\"";
}

// Luwu: the class whose objects `member` is; nullopt when it isn't a class object
static std::optional<std::string> classOfObject(TypeId member)
{
    const ExternType* etv = get<ExternType>(follow(member));
    if (!declaringValueOf(etv))
        return std::nullopt;
    return etv->name;
}

// Luwu: the check that narrows a union to its members that have the key, with no change to the types: a field that tells
// them apart (`r.ok`), `type()`, or `class.isinstance`. Nullopt when none of them can.
// Luwu: the condition that `field`, read as `read`, has a value the members in `having` give it: `r.ok`, `not r.ok`, or
// `arg.is == "Flag" or arg.is == "Named"`. A string field is always truthy, so it needs the comparison.
static std::string discriminantCheck(const std::string& read, const std::string& field, const std::vector<TypeId>& having)
{
    std::vector<std::string> values;
    for (TypeId member : having)
    {
        std::optional<std::string> value = singletonFieldValue(member, field);
        if (value && std::find(values.begin(), values.end(), *value) == values.end())
            values.push_back(*value);
    }

    if (values.size() == 1 && values[0] == "true")
        return read;
    if (values.size() == 1 && values[0] == "false")
        return "not " + read;

    std::string check;
    for (const std::string& value : values)
        check += (check.empty() ? "" : " or ") + read + " == " + value;
    return check;
}

static std::optional<std::string> narrowingCheck(const MissingUnionProperty& e, const UnionType* ut, const std::vector<TypeId>& having)
{
    std::string value = e.receiver.empty() ? "the value" : e.receiver;

    bool allTables = true;
    for (TypeId option : ut->options)
        allTables = allTables && get<TableType>(follow(option));
    if (std::optional<std::string> field = allTables ? discriminantField(ut, e.missing) : std::nullopt)
        return discriminantCheck(e.receiver.empty() ? *field : e.receiver + "." + *field, *field, having);

    if (std::optional<std::string> check = typeNameCheck(value, having, e.missing))
        return check;

    std::optional<std::string> cls = having.size() == 1 ? classOfObject(having.front()) : std::nullopt;
    if (cls)
        return "class.isinstance(" + value + ", " + *cls + ")";
    return std::nullopt;
}

// Luwu: how to read a key only some members of a union have. Narrowing comes first because it needs no change to the
// types; changing them is only suggested for types declared in the module being checked.
// Luwu: the union a missing key is reported in: the type itself, or the one union in an intersection that adds methods
// to it (`(Ok | Err) & { methods }`). Null when there's no such union.
static TypeId unionIn(TypeId ty)
{
    ty = follow(ty);
    if (get<UnionType>(ty))
        return ty;

    const IntersectionType* intersection = get<IntersectionType>(ty);
    if (!intersection)
        return nullptr;

    TypeId found = nullptr;
    for (TypeId part : intersection->parts)
    {
        if (!get<UnionType>(follow(part)))
            continue;
        if (found)
            return nullptr;
        found = follow(part);
    }
    return found;
}

// Luwu bundles: what changes a bundle's size, when a cast from one size of bundle to another was tried
static std::optional<std::string> bundleCastHelp(const TypesAreUnrelated& e)
{
    const ExternType* left = get<ExternType>(follow(e.left));
    const ExternType* right = get<ExternType>(follow(e.right));
    std::optional<BundleShape> from = left ? bundleShape(left) : std::nullopt;
    std::optional<BundleShape> to = right ? bundleShape(right) : std::nullopt;
    bool sizesDiffer = from && to && !from->rest && !to->rest && from->head.size() != to->head.size();
    if (!sizesDiffer)
        return std::nullopt;

    size_t given = from->head.size();
    size_t wanted = to->head.size();
    if (given > wanted)
        return "A cast never changes a bundle's size: use ':sub(1, " + std::to_string(wanted) + ")' to keep " +
               MismatchWording::firstValues(wanted);
    return "A cast never changes a bundle's size: use 'bundle.concat' to add " + MismatchWording::missingValues(wanted - given);
}

static std::optional<std::string> missingUnionPropertyHelp(const MissingUnionProperty& e)
{
    TypeId unionTy = unionIn(e.type);
    const UnionType* ut = unionTy ? get<UnionType>(unionTy) : nullptr;
    if (!ut || !e.showHelp)
        return std::nullopt;

    std::vector<TypeId> having;
    for (TypeId option : ut->options)
    {
        if (std::find(e.missing.begin(), e.missing.end(), option) == e.missing.end())
            having.push_back(option);
    }
    if (having.empty())
        return std::nullopt;

    std::vector<std::string> bullets;
    if (std::optional<std::string> check = narrowingCheck(e, ut, having))
        bullets.push_back("Make sure this is the correct variant by checking '" + *check + "' before reading '" + e.key + "'");

    if (e.membersDeclaredHere)
    {
        std::string addNil = "'" + e.key + ": nil' to " + quotedTypes(e.missing) + " so that checking '" + e.key + "' tells the variants apart";
        bullets.push_back((bullets.empty() ? "Add " : "Or add ") + addNil);

        std::string members;
        for (TypeId option : ut->options)
            members += (members.empty() ? "" : ", ") + toString(option);
        bullets.push_back("Or write the type as 'oneof<" + members + ">', which adds each variant's missing fields as 'nil'");
    }

    if (bullets.empty())
    {
        std::string value = e.receiver.empty() ? "the value" : "'" + e.receiver + "'";
        bullets.push_back("Narrow " + value + " to a variant that has '" + e.key + "' before reading it");
    }
    std::vector<std::string_view> views(bullets.begin(), bullets.end());
    return Helpifier{e.showHelp}("telling variants apart", views.data(), views.size());
}

// Luwu Traits (rfcs/classes/traits.md): `Json` in `cat:Json:encode()` names no variable
static std::string unknownTraitQualifierMessage(const UnknownSymbol& e, const UnknownSymbol::TraitQualifier& qualifier)
{
    const std::string& receiver = qualifier.receiver;
    const std::string trait = "'" + e.name + "'";
    const char* kind = qualifier.receiverIsClass ? "class" : "object";
    std::string message = format(
        "Attempt to trait-qualify %s '%s' with %s, which should be a trait '%s' implements but is an unknown variable",
        kind,
        receiver.c_str(),
        trait.c_str(),
        receiver.c_str()
    );

    const std::string written = receiver + ":" + e.name + qualifier.access;
    const std::string qualifies = "'" + written + "' trait-qualifies '" + receiver + "' with local variable " + trait;
    std::string remedy;
    if (qualifier.path.empty())
        remedy = "Consider importing " + trait + " above ('const " + e.name + " = module." + e.name +
                 "') or use dynamic trait-qualifying syntax ('" + receiver + ":[traits[\"" + e.name + "\"]]" + qualifier.access + "')";
    else
        remedy = "Consider importing " + trait + " above ('const " + e.name + " = " + qualifier.path + "') or qualify with its path ('" +
                 receiver + ":" + qualifier.path + qualifier.access + "')";

    Helpifier{e.showHelp}.appendTo(message, "trait not in scope", {qualifies, remedy});
    return message;
}

// Luwu Classes (rfcs/classes): why `3 - v` failed when `v`'s class has no `__rsub`. A primitive on the left has no `__sub`.
// Only the object's reflected operator could have taken the call. nullopt when that isn't the reason.
static std::optional<std::string> missingReflectedOperator(TypeId lhsTy, TypeId rhsTy, const std::string& function, const char* symbol)
{
    lhsTy = follow(lhsTy);
    rhsTy = follow(rhsTy);

    bool lhsIsPrimitive = get<PrimitiveType>(lhsTy) || get<SingletonType>(lhsTy);
    if (!isLuwuNominalValue(rhsTy) || !lhsIsPrimitive)
        return std::nullopt;

    std::optional<std::string> reflected = reflectedOperatorName("__" + function);
    if (!reflected)
        return std::nullopt;

    const ExternType* object = get<ExternType>(rhsTy);
    const TableType* metatable = object->metatable ? get<TableType>(follow(*object->metatable)) : nullptr;
    if (metatable && metatable->props.count(*reflected))
        return std::nullopt;

    return "'" + Luau::toString(rhsTy) + "' needs a '" + *reflected + "' method to be on the right of '" + symbol + "'";
}

struct ErrorConverter
{
    FileResolver* fileResolver = nullptr;
    // the module the error is in
    ModuleName moduleName;

    std::string operator()(const Luau::TypeMismatch& tm) const
    {
        if (tm.overrideMessage)
            return *tm.overrideMessage;

        if (std::optional<std::string> message = classTraitValueMismatch(tm.givenType, tm.wantedType))
            return *message;

        if (std::optional<std::string> message = luwuNominalWhereTableExpected(tm.givenType, tm.wantedType))
            return *message;

        ToStringOptions typeOptions;
        const bool explained = tm.explained.has_value();
        typeOptions.sortUnionMembers = !explained;
        // Luwu (helpful subtyping errors): an explained mismatch prints parameter names, so the two function types can
        // be compared parameter by parameter and its bullets can refer to them by name.
        typeOptions.functionTypeArguments = explained;
        typeOptions.classAndTraitValuesInTypeForm = true;

        std::string givenTypeName = tm.givenName ? *tm.givenName : Luau::toString(tm.givenType, typeOptions);
        std::string wantedTypeName = tm.wantedName ? *tm.wantedName : Luau::toString(tm.wantedType, typeOptions);

        // When the preamble names a part of the type, print that part rather than the root, or the
        // message promises one thing and shows another. The disambiguation below is skipped with
        // it: it compares TypeIds, which are the roots these strings deliberately aren't.
        const bool hasContextDisplay = tm.contextWantedDisplay.has_value() && tm.contextGivenDisplay.has_value();
        if (hasContextDisplay)
        {
            givenTypeName = *tm.contextGivenDisplay;
            wantedTypeName = *tm.contextWantedDisplay;
        }

        std::string result;

        auto quote = [&](std::string s)
        {
            return "'" + s + "'";
        };

        // An explained mismatch roots its paths at `given` (or the variable's name), so it says it was given.
        // Except about a function's parameters or returns, where "was given 'Stack, number'" reads as
        // being called with them: there it says what the function it got takes or returns.
        const bool aboutParameters = tm.contextVerb && *tm.contextVerb == mismatchContextFunctionTakes;
        const bool aboutReturns = tm.contextVerb && *tm.contextVerb == mismatchContextFunctionReturns;
        std::string butGot = explained ? "but was given" : "but got";
        if (explained && aboutParameters)
            butGot = "but it takes";
        else if (explained && aboutReturns)
            butGot = "but it returns";

        // Luwu (helpful subtyping errors): a type that only says what a value isn't, like `~Cat`, reads as a sentence
        const std::optional<std::string> exceptions = hasContextDisplay ? std::nullopt : describeExceptions(tm.givenType, typeOptions);
        if (exceptions)
            butGot = "but it can be anything except";

        // A qualifier is rendered already formatted (" from 'a.luau'", " defined on line 3") because
        // the two kinds of qualifier don't read the same way after the type name.
        // Luwu (helpful subtyping errors): a message calls a value by its name, as in `Expected 'totals' to be`. The two
        // types printed under that line are then easy to compare. The message says `this` instead when the name is one of
        // the two types (`Expected 'Item' to be 'Item'`), including a type spelled out as `'Config: { port: number }'`.
        auto subjectFor = [&](const std::string& givenType, const std::string& wantedType) -> std::string
        {
            auto printsAs = [&](const std::string& type)
            {
                return type == *tm.givenVariable || type.rfind(*tm.givenVariable + ": ", 0) == 0;
            };
            bool nameIsAType = tm.givenVariable && (printsAs(givenType) || printsAs(wantedType));
            return tm.givenVariable && !nameIsAType ? quote(*tm.givenVariable) : "this";
        };

        auto constructErrorMessage = [&](std::string givenType,
                                         std::string wantedType,
                                         std::optional<std::string> givenQualifier,
                                         std::optional<std::string> wantedQualifier) -> std::string
        {
            std::string subject = subjectFor(givenType, wantedType);
            // Normally this preamble just reads "Expected this to be"; when the mismatch reasoning
            // was entirely about one specific, recognizable aspect of the type (e.g. a function's
            // return type, or its arguments), a more specific phrase reads a lot more naturally,
            // e.g. "Expected this function to return" instead of forcing the reader to infer that
            // context from a wordy explanation below.
            std::string preamble = tm.contextVerb ? ("Expected " + *tm.contextVerb) : "Expected " + subject + " to be";

            std::string given = givenQualifier ? shownType(givenType) + *givenQualifier : shownType(givenType);
            if (exceptions)
                given = *exceptions;
            std::string wanted = wantedQualifier ? shownType(wantedType) + *wantedQualifier : shownType(wantedType);
            size_t luauIndentTypeMismatchMaxTypeLength = size_t(FInt::LuauIndentTypeMismatchMaxTypeLength);
            // Luwu (helpful subtyping errors): two types go on lines of their own when one is printed a field per
            // line, which can't share a line with the sentence, and when Luwu printed or explained them and either has
            // a table in it: tables side by side on one line can't be compared.
            bool blockTypes = givenType.find('\n') != std::string::npos || wantedType.find('\n') != std::string::npos;
            bool hasTables = givenType.find('{') != std::string::npos || wantedType.find('{') != std::string::npos;
            bool printedByLuwu = tm.wantedName || tm.givenName || explained;
            // A mismatch with a note (read/write) has nothing to compare field by field: two short types share the line,
            // with the note at its end.
            bool bothShort = givenType.length() <= luauIndentTypeMismatchMaxTypeLength && wantedType.length() <= luauIndentTypeMismatchMaxTypeLength;
            bool tablesStack = printedByLuwu && hasTables && !(tm.givenNote && bothShort);
            bool stacked = blockTypes || tablesStack;
            bool givenIsShort = !stacked && givenType.length() <= luauIndentTypeMismatchMaxTypeLength;
            bool eitherIsShort = givenIsShort || (!stacked && wantedType.length() <= luauIndentTypeMismatchMaxTypeLength);

            // The given type's note follows it on one line, and follows "but was given" when the type is on a line
            // of its own.
            const std::string note = tm.givenNote ? " " + *tm.givenNote : std::string();
            const std::string givenInline = given + note;
            const std::string butGotAbove = butGot + note;

            // An aliased union is printed as its declaration, `type Drop = A | B`, so its members are
            // there to count; a long one goes on the line below its name.
            const bool hasExpansion = explained && (tm.explained->givenExpansion || tm.explained->wantedExpansion);
            if (hasExpansion)
            {
                if (tm.explained->wantedExpansion)
                    wanted = typeDeclaration(wantedType, *tm.explained->wantedExpansion);
                if (tm.explained->givenExpansion)
                    given = typeDeclaration(givenType, *tm.explained->givenExpansion);
                return preamble + "\n    " + wanted + "\n" + butGotAbove + "\n    " + given;
            }

            if (get<NeverType>(follow(tm.wantedType)))
            {
                if (givenIsShort)
                    return "Expected " + subject + " to be unreachable, " + butGot + " " + givenInline;
                return "Expected " + subject + " to be unreachable, " + butGotAbove + "\n    " + given;
            }

            if (tm.context == TypeMismatch::InvariantContext)
            {
                if (eitherIsShort)
                    return "Expected " + subject + " to be exactly " + wanted + ", " + butGot + " " + givenInline;
                return "Expected " + subject + " to be exactly\n    " + wanted + "\n" + butGotAbove + "\n    " + given;
            }

            if (eitherIsShort)
                return preamble + " " + wanted + ", " + butGot + " " + givenInline;
            return preamble + "\n    " + wanted + "\n" + butGotAbove + "\n    " + given;
        };

        // Two types that stringify identically need something appended to tell them apart. Only
        // append a fact that actually differs between them: try each distinguishing fact in turn,
        // and if none separates the two, append nothing rather than the same qualifier on both sides.
        // Luwu: upstream appends the defining module whenever the names match, even when both types
        // come from the same module, which reads "Expected this to be 'X' from 'a.luau', but got 'X'
        // from 'a.luau'".
        //
        // Nothing is appended when the message prints a part of the type (hasContextDisplay).
        //
        // Luwu Classes (rfcs/classes): an object passed as its own class or trait, or the reverse, is said in words.
        // Printed as types, `class<Item>` against `Item` leaves the reader to work out which side is which.
        if (!hasContextDisplay && isClassValueAgainstItsObject(tm.givenType, tm.wantedType))
        {
            const ExternType* givenEtv = get<ExternType>(follow(tm.givenType));
            const ExternType* wantedEtv = get<ExternType>(follow(tm.wantedType));
            const char* kind = nominalValueKind(*givenEtv);
            if (!kind)
                kind = nominalValueKind(*wantedEtv);

            result = "Expected " + subjectFor(givenTypeName, wantedTypeName) + " to be " +
                     valueOrObjectInWords(tm.wantedType, kind, /* endsMessage */ false) + ", " + butGot + " " +
                     valueOrObjectInWords(tm.givenType, kind, /* endsMessage */ true);
        }

        if (result.empty() && !hasContextDisplay && wantedTypeName.find('\n') == std::string::npos)
        {
            if (std::optional<std::string> singleton = givenTagSingletonInWords(tm.givenType, tm.wantedType))
                result = "Expected " + subjectFor(givenTypeName, wantedTypeName) + " to be " + quote(wantedTypeName) + ", " + butGot + " " + *singleton;
        }

        // Luwu (helpful subtyping errors): a declared `string` or `buffer` and the builtin of that name print the same
        if (result.empty() && !hasContextDisplay)
        {
            if (std::optional<ShadowedBuiltinWording> wording = describeShadowedBuiltin(tm.givenType, tm.wantedType, moduleName))
            {
                const std::string subject = subjectFor(givenTypeName, wantedTypeName);
                result = (tm.contextVerb ? "Expected " + *tm.contextVerb : "Expected " + subject + " to be") + " " + wording->wanted +
                         ", but got " + wording->given;
            }
        }

        const bool disambiguateByModule = result.empty() && !hasContextDisplay && givenTypeName == wantedTypeName;
        if (disambiguateByModule)
        {
            if (auto givenDefinitionModule = getDefinitionModuleName(tm.givenType))
            {
                if (auto wantedDefinitionModule = getDefinitionModuleName(tm.wantedType))
                {
                    std::string givenModuleName = *givenDefinitionModule;
                    std::string wantedModuleName = *wantedDefinitionModule;

                    if (fileResolver != nullptr)
                    {
                        givenModuleName = fileResolver->getHumanReadableModuleName(*givenDefinitionModule);
                        wantedModuleName = fileResolver->getHumanReadableModuleName(*wantedDefinitionModule);
                    }

                    if (givenModuleName != wantedModuleName)
                        result = constructErrorMessage(
                            givenTypeName, wantedTypeName, " from " + quote(givenModuleName), " from " + quote(wantedModuleName)
                        );
                }
            }
        }

        // the messages above already tell the two apart
        std::optional<std::string> note =
            result.empty() ? sameNameNote(tm.givenType, tm.wantedType, "given", fileResolver) : std::nullopt;
        if (result.empty())
            result = constructErrorMessage(std::move(givenTypeName), std::move(wantedTypeName), std::nullopt, std::nullopt);

        if (tm.error)
        {
            result += "\ncaused by:\n  ";

            if (!tm.reason.empty())
                result += tm.reason + "\n";

            result += Luau::toString(*tm.error, TypeErrorToStringOptions{fileResolver});
        }
        else
            appendNamesAndReason(result, tm.whereDeclarations, tm.reason);

        if (note)
            result += "\n\n" + *note;

        return result;
    }

    std::string operator()(const Luau::UnknownSymbol& e) const
    {
        switch (e.context)
        {
        case UnknownSymbol::Binding:
        {
            if (e.traitQualifier && e.unbound == UnknownSymbol::Unbound::NotDefined)
                return unknownTraitQualifierMessage(e, *e.traitQualifier);
            if (isEnvironmentGlobal(e.name))
                return describeMissingEnvironmentGlobal(e.name);

            std::string message = unknownVariableMessage(e);
            // prose: user's wording
            if (e.finalHint == UnknownSymbol::FinalHint::Function)
                Helpifier{e.showHelp}.appendTo(message, "Final bindings", {"Use 'final function " + e.name + "' to call it from functions above"});
            else if (e.finalHint == UnknownSymbol::FinalHint::Value)
                Helpifier{e.showHelp}.appendTo(message, "Final bindings", {"Use 'final " + e.name + "' to read it from functions above"});
            return message;
        }
        case UnknownSymbol::Type:
            if (!e.disabledFlags.empty())
                return disabledBuiltinMessage(e.qualifier == UnknownSymbol::Qualifier::NotAModule ? e.module : e.name, e.disabledFlags, e.showHelp);

            switch (e.qualifier)
            {
            case UnknownSymbol::Qualifier::NotAModule:
                return "Unknown type '" + e.name + "': '" + e.module + "' isn't a required module";
            case UnknownSymbol::Qualifier::NotExported:
                return "Unknown type '" + e.name + "': module '" + e.module + "' exports no type named '" + e.member + "'";
            case UnknownSymbol::Qualifier::NoMemberType:
                return "Unknown type '" + e.name + "': '" + e.module + "' has no member type named '" + e.member + "'";
            case UnknownSymbol::Qualifier::PrivateMemberType:
                return "Type '" + e.name + "' is private to '" + e.module + "'; only code in '" + e.module + "' can name it";
            case UnknownSymbol::Qualifier::SelfMemberType:
                return "Write 'Self." + e.name + "' here: a member type a class gets from its trait is named through 'Self'";
            case UnknownSymbol::Qualifier::Unknown:
                break;
            }
            // Luwu: a type name misspelled from one in scope reads like a misspelled local
            if (e.unbound == UnknownSymbol::Unbound::Typo)
                return unknownVariableMessage(e);
            return "Unknown type '" + e.name + "'";
        }

        LUAU_ASSERT(!"Unexpected context for UnknownSymbol");
        return "";
    }

    std::string operator()(const Luau::UnknownProperty& e) const
    {
        if (!e.disabledFlags.empty())
            return disabledBuiltinMessage(e.library + "." + e.key, e.disabledFlags, e.showHelp);

        TypeId t = follow(e.table);
        if (std::optional<std::string> library = standardLibraryName(t))
            return describeMissingLibraryMember(*library, e.key, e.language == Language::Luwu);
        if (get<TableType>(t))
            return "Key '" + e.key + "' not found in table '" + Luau::toString(t) + "'";
        else if (get<ExternType>(t))
        {
            std::string message =
                std::string(memberNoun(t)) + " '" + e.key + "' not found in " + externTypeNoun(t) + " '" + Luau::toString(t) + "'";
            // Luwu Classes (rfcs/classes): the runtime says this in one long line. A hover gets the short message with
            // this help under it when help is on.
            if (e.traitScoped)
                Helpifier{e.showHelp}.appendTo(message, "trait-scoped member", {kTraitScopedHint});

            if (e.fieldOfItsObjects)
            {
                std::string name = Luau::toString(t);
                // Luwu Tags (rfcs/tags.md): `Some.value` reads the field of the tags `Some` makes
                bool isConstructor = luwuNominalKindOf(t) == LuwuNominalKind::TagConstructor;
                const bool makesTags = luwuNominalKindOfMade(t) == LuwuNominalKind::Tag;
                if (isConstructor)
                    Helpifier{e.showHelp}.appendTo(
                        message, "tag field", {"'" + e.key + "' is a member of the tags '" + name + "(...)' makes, not of '" + name + "' itself"}
                    );
                else
                    Helpifier{e.showHelp}.appendTo(
                        message,
                        makesTags ? "tag field" : "object field",
                        {std::string(e.functionOfItsObjects ? "Function '" : "Field '") + e.key + "' is a member of " +
                         (makesTags ? "tags" : "objects") + " of class '" + name + "'; did you mean to access it on " +
                         (makesTags ? "a tag" : "an object") + " of '" + name + "' instead of the class?"}
                    );
            }
            return message;
        }
        else
            return "Type '" + Luau::toString(e.table) + "' does not have key '" + e.key + "'";
    }

    std::string operator()(const Luau::NotATable& e) const
    {
        return "Expected type table, got '" + Luau::toString(e.ty) + "' instead";
    }

    std::string operator()(const Luau::CannotExtendTable& e) const
    {
        switch (e.context)
        {
        case Luau::CannotExtendTable::Property:
            return "Cannot add property '" + e.prop + "' to table '" + Luau::toString(e.tableType) + "'";
        case Luau::CannotExtendTable::Metatable:
            return "Cannot add metatable to table '" + Luau::toString(e.tableType) + "'";
        case Luau::CannotExtendTable::Indexer:
            return "Cannot add indexer to table '" + Luau::toString(e.tableType) + "'";
        }

        LUAU_ASSERT(!"Unknown context");
        return "";
    }

    std::string operator()(const Luau::CannotCompareUnrelatedTypes& e) const
    {
        // Luwu Classes (rfcs/classes): a class value and its objects both print as the class name, so `obj == Cat` would read
        // "unrelated types 'Cat' and 'Cat'". Spell the class side `class<Cat>` and point at the check that was meant.
        std::string left = nominalDisplayName(e.left).value_or(toString(e.left));
        std::string right = nominalDisplayName(e.right).value_or(toString(e.right));
        std::string message = "Cannot compare unrelated types '" + left + "' and '" + right + "' with '" + toString(e.op) + "'";

        if (std::optional<std::string> help = classComparisonHelp(e))
            message += "\n\n" + *help;
        else if (std::optional<std::string> note = sameNameNote(e.right, e.left, "on the right", fileResolver))
            message += "\n\n" + *note;

        return message;
    }

    std::string operator()(const Luau::OnlyTablesCanHaveMethods& e) const
    {
        return "Cannot add method to non-table type '" + Luau::toString(e.tableType) + "'";
    }

    std::string operator()(const Luau::DuplicateTypeDefinition& e) const
    {
        std::string s = "Redefinition of type '" + e.name + "'";
        if (e.previousLocation)
            s += ", previously defined at line " + std::to_string(e.previousLocation->begin.line + 1);
        return s;
    }

    std::string operator()(const Luau::CountMismatch& e) const
    {
        const std::string expectedS = e.expected == 1 ? "" : "s";
        const std::string actualVerb = e.actual == 1 ? "is" : "are";

        switch (e.context)
        {
        case CountMismatch::Return:
            return "Expected to return " + std::to_string(e.expected) + " value" + expectedS + ", but " + std::to_string(e.actual) + " " +
                   actualVerb + " returned here";
        case CountMismatch::FunctionResult:
            // It is alright if right hand side produces more values than the
            // left hand side accepts. In this context consider only the opposite case.
            return "Function only returns " + std::to_string(e.expected) + " value" + expectedS + ", but " + std::to_string(e.actual) + " " +
                   actualVerb + " required here";
        case CountMismatch::ExprListResult:
            return "Expression list has " + std::to_string(e.expected) + " value" + expectedS + ", but " + std::to_string(e.actual) + " " +
                   actualVerb + " required here";
        case CountMismatch::Arg:
            if (!e.function.empty())
                return "Argument count mismatch. Function '" + e.function + "' " +
                       wrongNumberOfArgsString(e.expected, e.maximum, e.actual, /*argPrefix*/ nullptr, e.isVariadic);
            else
                return "Argument count mismatch. Function " +
                       wrongNumberOfArgsString(e.expected, e.maximum, e.actual, /*argPrefix*/ nullptr, e.isVariadic);
        }

        LUAU_ASSERT(!"Unknown context");
        return "";
    }

    std::string operator()(const Luau::FunctionDoesNotTakeSelf&) const
    {
        // Luwu: upstream says "This function does not take self. Did you mean to use a dot instead of a colon?"
        return "Call this function with a '.' instead of ':'";
    }

    std::string operator()(const Luau::FunctionRequiresSelf& e) const
    {
        return "This function must be called with self. Did you mean to use a colon instead of a dot?";
    }

    std::string operator()(const Luau::OccursCheckFailed&) const
    {
        return "Type contains a self-recursive construct that cannot be resolved";
    }

    std::string operator()(const Luau::UnknownRequire& e) const
    {
        if (e.modulePath.empty())
            return "Unknown require: unsupported path";
        else
            return "Unknown require: " + e.modulePath;
    }

    std::string operator()(const Luau::IncorrectGenericParameterCount& e) const
    {
        std::string name = e.name;
        if (!e.typeFun.typeParams.empty() || !e.typeFun.typePackParams.empty())
        {
            name += "<";
            bool first = true;
            for (auto param : e.typeFun.typeParams)
            {
                if (first)
                    first = false;
                else
                    name += ", ";

                name += toString(param.ty);
            }

            for (auto param : e.typeFun.typePackParams)
            {
                if (first)
                    first = false;
                else
                    name += ", ";

                name += toString(param.tp);
            }

            name += ">";
        }

        if (e.typeFun.typeParams.size() != e.actualParameters)
            return "Generic type '" + name + "' " +
                   wrongNumberOfArgsString(e.typeFun.typeParams.size(), std::nullopt, e.actualParameters, "type", !e.typeFun.typePackParams.empty());

        return "Generic type '" + name + "' " +
               wrongNumberOfArgsString(e.typeFun.typePackParams.size(), std::nullopt, e.actualPackParameters, "type pack", /*isVariadic*/ false);
    }

    std::string operator()(const Luau::SyntaxError& e) const
    {
        return e.message;
    }

    std::string operator()(const Luau::CodeTooComplex&) const
    {
        return "Code is too complex to typecheck! Consider simplifying the code around this area";
    }

    std::string operator()(const Luau::UnificationTooComplex&) const
    {
        return "Internal error: Code is too complex to typecheck! Consider adding type annotations around this area";
    }

    std::string operator()(const Luau::UnknownPropButFoundLikeProp& e) const
    {
        std::string candidatesSuggestion = "Did you mean ";
        if (e.candidates.size() != 1)
            candidatesSuggestion += "one of ";

        bool first = true;
        for (Name name : e.candidates)
        {
            if (first)
                first = false;
            else
                candidatesSuggestion += ", ";

            candidatesSuggestion += "'" + name + "'";
        }

        TypeId t = follow(e.table);
        std::string s = std::string(memberNoun(t)) + " '" + e.key + "' not found in ";

        if (get<ExternType>(t))
            s += externTypeNoun(t);
        else
            s += "table";

        s += " '" + toString(e.table) + "'.  " + candidatesSuggestion + "?";
        return s;
    }

    std::string operator()(const Luau::GenericError& e) const
    {
        return e.message;
    }

    std::string operator()(const Luau::InternalError& e) const
    {
        return e.message;
    }

    std::string operator()(const Luau::ConstraintSolvingIncompleteError& e) const
    {
        return "Type inference failed to complete, you may see some confusing types and type errors.";
    }

    std::optional<TypeId> findCallMetamethod(TypeId type) const
    {
        type = follow(type);

        std::optional<TypeId> metatable;
        if (const MetatableType* mtType = get<MetatableType>(type))
            metatable = mtType->metatable;
        else if (const ExternType* externType = get<ExternType>(type))
            metatable = externType->metatable;

        if (!metatable)
            return std::nullopt;

        TypeId unwrapped = follow(*metatable);

        if (get<AnyType>(unwrapped))
            return unwrapped;

        const TableType* mtt = getTableType(unwrapped);
        if (!mtt)
            return std::nullopt;

        auto it = mtt->props.find("__call");
        if (it != mtt->props.end())
        {
            return it->second.readTy;
        }
        else
            return std::nullopt;
    }

    std::string operator()(const Luau::CannotCallNonFunction& e) const
    {
        if (auto unionTy = get<UnionType>(follow(e.ty)))
        {
            std::string err = "Cannot call a value of the union type:";

            for (auto option : unionTy)
            {
                option = follow(option);

                if (get<FunctionType>(option) || findCallMetamethod(option))
                {
                    err += "\n  | " + toString(option);
                    continue;
                }

                // early-exit if we find something that isn't callable in the union.
                return "Cannot call a value of type " + toString(option) + " in union:\n  " + toString(e.ty);
            }

            err += "\nWe are unable to determine the appropriate result type for such a call.";

            return err;
        }

        if (auto primitiveTy = get<PrimitiveType>(follow(e.ty)); primitiveTy && primitiveTy->type == PrimitiveType::Function)
            return "The type " + toString(e.ty) + " is not precise enough for us to determine the appropriate result type of this call.";

        return "Cannot call a value of type " + toString(e.ty);
    }
    std::string operator()(const Luau::ExtraInformation& e) const
    {
        return e.message;
    }

    std::string operator()(const Luau::DeprecatedApiUsed& e) const
    {
        return "The property ." + e.symbol + " is deprecated.  Use ." + e.useInstead + " instead.";
    }

    std::string operator()(const Luau::ModuleHasCyclicDependency& e) const
    {
        if (e.cycle.empty())
            return "Cyclic module dependency detected";

        std::string s = "Cyclic module dependency: ";

        bool first = true;
        for (const ModuleName& name : e.cycle)
        {
            if (first)
                first = false;
            else
                s += " -> ";

            if (fileResolver != nullptr)
                s += fileResolver->getHumanReadableModuleName(name);
            else
                s += name;
        }

        return s;
    }

    std::string operator()(const Luau::FunctionExitsWithoutReturning& e) const
    {
        if (e.overrideMessage)
            return *e.overrideMessage;

        // Luwu (helpful subtyping errors): upstream says "Not all codepaths in this function return 'T'.". This
        // error sits beside a second one on the escaping code path, so "in this function" is dropped.
        return "Not all code paths return '" + toString(e.expectedReturnType) + "'.";
    }

    std::string operator()(const Luau::IllegalRequire& e) const
    {
        // Luwu: upstream reads "Cannot require module <path>: <reason>", which buries the reason behind a long absolute
        // path. Luwu says why first and puts the path on a line of its own.
        const std::string path = "\nModule at path: " + e.moduleName;

        switch (e.returns)
        {
        case IllegalRequire::Returns::Nothing:
            return "Cannot require this module because it doesn't evaluate to a value" + path +
                   "\n\nHelp (requiring modules):"
                   "\n  - You probably forgot to return a value"
                   "\n  - A required module may return exactly one value or export one or more values"
                   "\n  - If you don't need to return any values, return 'nil'";
        case IllegalRequire::Returns::TooMany:
            return format("This module returns too many values (%s%zu)", e.returnCountIsMinimum ? "at least " : "", e.returnCount) + path +
                   "\n\nHelp (requiring modules):"
                   "\n  - Luwu expects modules to return exactly one value"
                   "\n  - Not all runtimes support returning multiple values";
        case IllegalRequire::Returns::Other:
            break;
        }

        return "Cannot require this module because " + e.reason + path;
    }

    std::string operator()(const Luau::MissingProperties& e) const
    {
        // Luwu (helpful subtyping errors): the squiggle is already on the table literal, and the missing properties
        // are all that's wrong with it, so neither type is printed: name the literal and what it's for, then
        // list each missing property with the type it should have.
        if (e.fromTableLiteral && e.context == MissingProperties::Missing)
        {
            ToStringOptions typeOptions;
            typeOptions.sortUnionMembers = false;
            typeOptions.classAndTraitValuesInTypeForm = true;

            // A name longer than this is an expression the reader has to parse, not a name.
            constexpr size_t maxSubjectNameLength = 30;
            const bool nameIsShort = e.givenName && e.givenName->size() <= maxSubjectNameLength;
            std::string subject = nameIsShort ? "'" + *e.givenName + "'" : "The given table";
            std::string count = e.properties.size() == 1 ? std::string("a property") : std::to_string(e.properties.size()) + " properties";
            std::string s = subject + " is missing " + count;
            if (e.wantedName)
                s += " for '" + *e.wantedName + "'";
            s += ":";

            const TableType* expectedTable = get<TableType>(follow(e.superType));
            if (const MetatableType* metatable = get<MetatableType>(follow(e.superType)))
                expectedTable = get<TableType>(follow(metatable->table));

            for (const Name& name : e.properties)
            {
                std::string field = name;
                if (expectedTable)
                {
                    if (auto it = expectedTable->props.find(name); it != expectedTable->props.end() && it->second.readTy)
                        field += ": " + Luau::toString(*it->second.readTy, typeOptions);
                }
                s += "\n  • '" + field + "'";
            }
            return s;
        }

        // Luwu: a table has properties, not fields (a class's members are its fields). Upstream says "field" in
        // both messages below.
        const bool severalProperties = e.properties.size() > 1;
        const std::string properties = severalProperties ? "properties " : "property ";

        if (!FFlag::LuauBetterMissingPropertiesTypeError)
        {
            std::string s = "Table type '" + toString(e.subType) + "' not compatible with type '" + toString(e.superType) + "' because the former";

            switch (e.context)
            {
            case MissingProperties::Missing:
                s += " is missing " + properties;
                break;
            case MissingProperties::Extra:
                s += " has extra " + properties;
                break;
            }

            for (size_t i = 0; i < e.properties.size(); ++i)
            {
                if (i > 0)
                    s += ", ";

                if (i > 0 && i == e.properties.size() - 1)
                    s += "and ";

                s += "'" + e.properties[i] + "'";
            }

            return s;
        }

        std::string s;
        std::string afterFieldList;
        switch (e.context)
        {
        case MissingProperties::Missing:
            s += "required " + properties;
            afterFieldList = " not";
            break;
        case MissingProperties::Extra:
            s += "extra " + properties;
            break;
        }

        for (size_t i = 0; i < e.properties.size(); ++i)
        {
            if (i > 0)
                s += ", ";

            if (i > 0 && i == e.properties.size() - 1)
                s += "and ";

            s += "'" + e.properties[i] + "'";
        }

        s += afterFieldList + " found in type\n  '" + toString(e.subType) + "'\nexpected type:\n  '" + toString(e.superType) + "'";

        return s;
    }

    std::string operator()(const Luau::DuplicateGenericParameter& e) const
    {
        return "Duplicate type parameter '" + e.parameterName + "'";
    }

    std::string operator()(const Luau::CannotInferBinaryOperation& e) const
    {
        std::string ss = "Unknown type used in " + toString(e.op);

        switch (e.kind)
        {
        case Luau::CannotInferBinaryOperation::Comparison:
            ss += " comparison";
            break;
        case Luau::CannotInferBinaryOperation::Operation:
            ss += " operation";
        }

        if (e.suggestedToAnnotate)
            ss += "; consider adding a type annotation to '" + *e.suggestedToAnnotate + "'";

        return ss;
    }

    std::string operator()(const Luau::SwappedGenericTypeParameter& e) const
    {
        switch (e.kind)
        {
        case Luau::SwappedGenericTypeParameter::Type:
        {
            if (FFlag::LuauBetterPackAndVariadicMismatchErrors)
                return "Generic pack '" + e.name + "...' is used like a generic type; consider changing it to '" +
                    e.name + "' in the generic argument list or using it as '" + e.name + "...'";
            else
                return "Variadic type parameter '" + e.name + "...' is used as a regular generic type; consider changing '" + e.name + "...' to '" +
                    e.name + "' in the generic argument list";
        }
        case Luau::SwappedGenericTypeParameter::Pack:
        {
            if (FFlag::LuauBetterPackAndVariadicMismatchErrors)
                return "Generic type '" + e.name + "' is used like a generic pack; consider changing it to '" + e.name +
                    "...' in the generic argument list or using it as '" + e.name + "' or '..." + e.name + "'";
            else
                return "Generic type '" + e.name + "' is used as a variadic type parameter; consider changing '" + e.name + "' to '" + e.name +
                    "...' in the generic argument list";
        }
        default:
            LUAU_ASSERT(!"Unknown kind");
            return "";
        }
    }

    std::string operator()(const Luau::OptionalValueAccess& e) const
    {
        return "Value of type '" + toString(e.optional) + "' could be nil";
    }

    std::string operator()(const Luau::MissingUnionProperty& e) const
    {
        std::string ss = "Key '" + e.key + "' is missing from ";

        // Luwu: a named union is printed by its name and a count of the variants lacking the key, and so is a union too
        // long for one line. The reader finds its variants in the hover over the value.
        std::string variants = std::to_string(e.missing.size()) + (e.missing.size() == 1 ? " variant" : " variants");
        TypeId unionTy = unionIn(e.type);
        std::string printed = toString(unionTy ? unionTy : e.type);
        if (std::optional<std::string> name = aliasName(e.type))
            ss += variants + " of the union '" + *name + "'";
        else if (printed.size() > MismatchWording::kLineWidth)
            ss += variants + " of the union";
        else
            ss += quotedTypes(e.missing) + " in the type '" + printed + "'";

        // Luwu: a table type is a shape, so reading a field a member doesn't declare can raise (a class object, a vector
        // or an extern value fits it). Declaring the field as `nil` makes testing it tell the members apart.
        if (std::optional<std::string> help = missingUnionPropertyHelp(e))
            ss += "\n\n" + *help;
        return ss;
    }

    std::string operator()(const TypesAreUnrelated& e) const
    {
        std::string message = "Cannot cast '" + toString(e.left) + "' into '" + toString(e.right) + "' because the types are unrelated";
        if (std::optional<std::string> help = bundleCastHelp(e))
            message += "\n\n" + *help;
        else if (std::optional<std::string> note = sameNameNote(e.left, e.right, "being cast", fileResolver))
            message += "\n\n" + *note;
        return message;
    }

    std::string operator()(const NormalizationTooComplex&) const
    {
        return "Code is too complex to typecheck! Consider simplifying the code around this area";
    }

    std::string operator()(const TypePackMismatch& e) const
    {
        if (e.overrideMessage)
            return *e.overrideMessage;

        std::string wanted = e.wantedName ? *e.wantedName : toString(e.wantedTp);
        std::string given = e.givenName ? *e.givenName : toString(e.givenTp);
        // Luwu (helpful subtyping errors): a pack holding a type printed a field per line can't share a line
        // with the sentence.
        bool blockTypes = wanted.find('\n') != std::string::npos || given.find('\n') != std::string::npos;
        std::string ss;
        if (blockTypes)
            ss = "Expected this to be\n    " + shownType(wanted) + "\nbut got\n    " + shownType(given);
        else
            ss = "Expected this to be '" + wanted + "', but got '" + given + "'";

        appendNamesAndReason(ss, e.whereDeclarations, e.reason);

        return ss;
    }

    std::string operator()(const DynamicPropertyLookupOnExternTypesUnsafe& e) const
    {
        std::string message =
            "Attempting a dynamic property access on type '" + Luau::toString(e.ty) + "' is unsafe and may cause exceptions at runtime";
        if (e.traitScoped)
            Helpifier{e.showHelp}.appendTo(message, "trait-scoped member", {kTraitScopedHint});
        return message;
    }

    std::string operator()(const UninhabitedTypeFunction& e) const
    {
        auto tfit = get<TypeFunctionInstanceType>(e.ty);
        LUAU_ASSERT(tfit); // Luau analysis has actually done something wrong if this type is not a type function.
        if (!tfit)
            return "Internal error: Unexpected type " + Luau::toString(e.ty) + " flagged as an uninhabited type function.";

        // Luwu Negation Types
        if (tfit->function->name == "negate" && tfit->typeArguments.size() == 1)
        {
            TypeId negated = follow(tfit->typeArguments[0]);
            std::optional<TypeId> found = findNonNegatableType(negated);

            if (!found)
                return "A type can't be the negation of itself";

            // `types.negationof` words it the same way
            std::string result = "Cannot perform negation on `" + Luau::toString(negated) + "` type";
            if (*found != negated)
                result += " that holds `" + Luau::toString(*found) + "` type";

            std::string kind = get<FunctionType>(*found) ? "function" : "table";
            return result + "; values can't be tested for a specific " + kind + " type at runtime";
        }

        // unary operators
        if (auto unaryString = kUnaryOps.find(tfit->function->name); unaryString != kUnaryOps.end())
        {
            std::string result = "Operator '" + std::string(unaryString->second) + "' could not be applied to ";

            if (tfit->typeArguments.size() == 1 && tfit->packArguments.empty())
            {
                result += "operand of type " + Luau::toString(tfit->typeArguments[0]);

                // `nil` never carries a metamethod, so an operand that could be `nil` is the reason
                // the operator failed, and the one the reader can do something about. Pointing at a
                // missing `__unm` instead sends them looking at the wrong type.
                std::optional<std::string> nilClause = describeOptionalOperands(tfit->typeArguments[0], std::nullopt);

                if (nilClause)
                    result += "; " + *nilClause;
                else if (tfit->function->name != "not")
                    result += "; there is no corresponding overload for __" + tfit->function->name;
            }
            else
            {
                // if it's not the expected case, we ought to add a specialization later, but this is a sane default.
                result += "operands of types ";

                bool isFirst = true;
                for (auto arg : tfit->typeArguments)
                {
                    if (!isFirst)
                        result += ", ";

                    result += Luau::toString(arg);
                    isFirst = false;
                }

                for (auto packArg : tfit->packArguments)
                    result += ", " + Luau::toString(packArg);
            }

            return result;
        }

        // binary operators
        if (auto binaryString = kBinaryOps.find(tfit->function->name); binaryString != kBinaryOps.end())
        {
            std::string result = "Operator '" + std::string(binaryString->second) + "' could not be applied to operands of types ";

            // Set in the two-operand case below: names the operands that could be `nil`. See
            // describeOptionalOperands.
            std::optional<std::string> nilClause;

            if (tfit->typeArguments.size() == 2 && tfit->packArguments.empty())
            {
                // this is the expected case.
                result += Luau::toString(tfit->typeArguments[0]) + " and " + Luau::toString(tfit->typeArguments[1]);

                nilClause = describeOptionalOperands(tfit->typeArguments[0], tfit->typeArguments[1]);
            }
            else
            {
                // if it's not the expected case, we ought to add a specialization later, but this is a sane default.

                bool isFirst = true;
                for (auto arg : tfit->typeArguments)
                {
                    if (!isFirst)
                        result += ", ";

                    result += Luau::toString(arg);
                    isFirst = false;
                }

                for (auto packArg : tfit->packArguments)
                    result += ", " + Luau::toString(packArg);
            }

            // `number? + number?` has a perfectly good `__add`; what it does not have is a guarantee
            // that either side is there. Naming the metamethod as well would send the reader after a
            // second, often imaginary problem -- `string? .. number` concatenates fine once the `nil`
            // is gone -- so when an operand could be `nil`, that is the whole message. A genuine
            // second mismatch surfaces on the next check, once the `nil` is handled.
            std::optional<std::string> reflectedClause;
            if (!nilClause && tfit->typeArguments.size() == 2)
                reflectedClause = missingReflectedOperator(tfit->typeArguments[0], tfit->typeArguments[1], tfit->function->name, binaryString->second);

            if (nilClause)
                result += "; " + *nilClause;
            else if (reflectedClause)
                result += "; " + *reflectedClause;
            else
                result += "; there is no corresponding overload for __" + tfit->function->name;

            return result;
        }

        // miscellaneous

        if ("class" == tfit->function->name)
        {
            if (tfit->typeArguments.size() == 1 && tfit->packArguments.empty())
                return "Type '" + toString(tfit->typeArguments[0]) +
                       "' is not the object type of a class, so '" + Luau::toString(e.ty) + "' is invalid";
            else
                return "Type function instance " + Luau::toString(e.ty) + " is ill-formed, and thus invalid";
        }

        if ("keyof" == tfit->function->name || "rawkeyof" == tfit->function->name)
        {
            if (tfit->typeArguments.size() == 1 && tfit->packArguments.empty())
                return "Type '" + toString(tfit->typeArguments[0]) + "' does not have keys, so '" + Luau::toString(e.ty) + "' is invalid";
            else
                return "Type function instance " + Luau::toString(e.ty) + " is ill-formed, and thus invalid";
        }

        if ("index" == tfit->function->name || "rawget" == tfit->function->name)
        {
            if (tfit->typeArguments.size() != 2)
                return "Type function instance " + Luau::toString(e.ty) + " is ill-formed, and thus invalid";

            if (get<ErrorType>(tfit->typeArguments[1])) // Second argument to (index | rawget)<_,_> is not a type
                return "Second argument to " + tfit->function->name + "<" + Luau::toString(tfit->typeArguments[0]) + ", _> is not a valid index type";
            else // Property `indexer` does not exist on type `indexee`
                return "Property '" + Luau::toString(tfit->typeArguments[1]) + "' does not exist on type '" + Luau::toString(tfit->typeArguments[0]) +
                       "'";
        }

        if (kUnreachableTypeFunctions.count(tfit->function->name))
        {
            return "Type function instance " + Luau::toString(e.ty) + " is uninhabited\n" +
                   "This is likely to be a bug, please report it at https://github.com/luwu-community/luwu/issues";
        }

        // Everything should be specialized above to report a more descriptive error that hopefully does not mention "type functions" explicitly.
        // If we produce this message, it's an indication that we've missed a specialization and it should be fixed!
        return "Type function instance " + Luau::toString(e.ty) + " is uninhabited";
    }

    std::string operator()(const ExplicitFunctionAnnotationRecommended& r) const
    {
        std::string toReturn = toString(r.recommendedReturn);
        std::string argAnnotations;
        for (auto [arg, type] : r.recommendedArgs)
        {
            argAnnotations += arg + ": " + toString(type) + ", ";
        }
        if (argAnnotations.length() >= 2)
        {
            argAnnotations.pop_back();
            argAnnotations.pop_back();
        }

        if (argAnnotations.empty())
            return "Consider annotating the return with " + toReturn;

        return "Consider placing the following annotations on the arguments: " + argAnnotations + " or instead annotating the return as " + toReturn;
    }

    std::string operator()(const UninhabitedTypePackFunction& e) const
    {
        return "Type pack function instance " + Luau::toString(e.tp) + " is uninhabited";
    }

    std::string operator()(const WhereClauseNeeded& e) const
    {
        return "Type function instance " + Luau::toString(e.ty) +
               " depends on generic function parameters but does not appear in the function signature; this construct cannot be type-checked at this "
               "time";
    }

    std::string operator()(const PackWhereClauseNeeded& e) const
    {
        return "Type pack function instance " + Luau::toString(e.tp) +
               " depends on generic function parameters but does not appear in the function signature; this construct cannot be type-checked at this "
               "time";
    }

    std::string operator()(const CheckedFunctionCallError& e) const
    {
        return "the function '" + e.checkedFunctionName + "' expects to get a " + toString(e.expected) + " as its " +
               toHumanReadableIndex(e.argumentIndex) + " argument, but is being given a " + toString(e.passed) + "";
    }

    std::string operator()(const NonStrictFunctionDefinitionError& e) const
    {
        std::string prefix = e.functionName.empty() ? "" : "in the function '" + e.functionName + "', '";
        return prefix + "the argument '" + e.argument + "' is used in a way that will error at runtime";
    }

    std::string operator()(const PropertyAccessViolation& e) const
    {
        const std::string stringKey = isIdentifier(e.key) ? e.key : "\"" + e.key + "\"";
        const std::string kind = getTableType(e.table) ? "table" : "type";

        switch (e.context)
        {
        case PropertyAccessViolation::CannotRead:
            return "Property " + stringKey + " of " + kind + " '" + toString(e.table) + "' is write-only";
        case PropertyAccessViolation::CannotWrite:
            // Luwu bundles: a write to a position, which only a changed copy can do
            if (isBundleType(e.table))
                return "A bundle can't be changed; b:with(position, value) makes a copy with that position replaced";
            return "Property " + stringKey + " of " + kind + " '" + toString(e.table) + "' is read-only";
        }

        LUAU_UNREACHABLE();
        return "<Invalid PropertyAccessViolation>";
    }

    std::string operator()(const PrivatePropertyAccess& e) const
    {
        const std::string member = "'" + e.key + "' of " + declarationKind(e.table) + " '" + e.className + "' is private; ";
        if (e.nestedKind)
            return std::string(strcmp(e.nestedKind, "trait") == 0 ? "Trait " : "Class ") + member + "using it here will raise a runtime error";
        if (e.isFunction)
            return "Function " + member + "calling it here will raise a runtime error";
        return "Field " + member + "accessing it here will raise a runtime error";
    }

    std::string operator()(const ConstPropertyAssignment& e) const
    {
        return "Field '" + e.key + "' of " + declarationKind(e.table) + " '" + e.className +
               "' is constant; assigning to it outside of '__init' will raise a runtime error";
    }

    std::string operator()(const UnusableClass& e) const
    {
        return "This class cannot be used because it only has private fields";
    }

    std::string operator()(const UninstantiableClass& e) const
    {
        return "This class can never be instantiated because its constructor is private and is never called; did you mean to return "
               "an instance of this class from a `public function` instead? Call the constructor to silence";
    }

    std::string operator()(const Typo& e) const
    {
        return typoMessage(e.written, e.meant);
    }

    std::string operator()(const UnreachableCodeUse& e) const
    {
        if (e.reason == UnreachableCodeUse::Reason::PossibleTypeBug)
        {
            std::string subject = e.name.empty() ? "This value" : "'" + e.name + "'";
            std::string message = subject + " is 'never' here but we're not sure it's truly unreachable. If this looks like a bug, report it to " +
                                  kIssuesUrl;
            std::string what = e.name.empty() ? "this value" : "'" + e.name + "'";
            Helpifier{e.showHelp}.appendTo(message, "possible type bug", {"Until it's fixed, nothing " + what + " is used for here is checked"});
            return message;
        }

        std::string message = "Attempt to " + improperUseVerb(e.use) + " unreachable code: '" + e.name + "' is 'never' here";

        std::string reason;
        switch (e.reason)
        {
        case UnreachableCodeUse::Reason::NarrowedAway:
            reason = "The checks before this line rule out every type '" + e.name + "' could have, so this line never runs";
            break;
        case UnreachableCodeUse::Reason::NeverReturningCall:
            reason = "'" + e.name + "' holds the result of a call that never returns, so this line never runs";
            break;
        case UnreachableCodeUse::Reason::DeclaredNever:
            reason = "'" + e.name + "' is declared as 'never', so this line never runs";
            break;
        case UnreachableCodeUse::Reason::DeclaredUninhabited:
            reason = "'" + e.name + "' is declared with a type no value has, so this line never runs";
            break;
        case UnreachableCodeUse::Reason::CastToNever:
            reason = "'" + e.name + "' is cast to 'never', a type no value has, so this line never runs";
            break;
        case UnreachableCodeUse::Reason::PossibleTypeBug:
            LUAU_ASSERT(!"worded above");
            break;
        }
        Helpifier{e.showHelp}.appendTo(message, "unreachable code", {reason});
        return message;
    }

    std::string operator()(const LuaIntegerUse& e) const
    {
        return luaIntegerUseMessage(e.language, e.name);
    }

    std::string operator()(const ClassTypeofSpelling& e) const
    {
        const std::string kind = e.isTrait ? "trait" : "class";
        const std::string spelling =
            e.nameable ? "'" + kind + "<" + e.className + ">'" : "'" + kind + "<T>', where T is the type of '" + e.className + "' objects,";
        const std::string target = e.isTrait ? "the trait '" + e.className + "'" : "the class of '" + e.className + "'";
        return "Use " + spelling + " instead of '" + e.written + "' to get " + target;
    }

    std::string operator()(const ScopedFieldPlacement& e) const
    {
        const char* modifier = toString(keywordOf(e.placement));
        const std::string member = e.traitName + "." + e.field;
        std::string requirement = "shared";
        if (e.placement == PlacementWord::Objects)
            requirement = "a field of each object";
        else if (e.placement == kStaticPlacement)
            requirement = "static";

        return "'" + member + "' must be " + requirement + " for '" + e.className + "' to implement '" + e.traitName + "': write '" +
               (modifier ? std::string(modifier) + " " : "") + member + " = value'";
    }

    std::string operator()(const MetamethodMissingSelf& e) const
    {
        return "Add 'self' before '" + e.parameter + "': '" + e.metamethod + "' gets the table as its first argument";
    }

    std::string operator()(const ImpossiblePattern& e) const
    {
        std::string message = e.value + " can never be " + e.className + ": it's '" + toString(e.valueType) + "'";
        if (e.missingTry)
            message += ". Write 'try' before the call to test its result";
        return message;
    }

    std::string operator()(const ContradictoryMemberWords& e) const
    {
        return "No member is both '" + e.first + "' and '" + e.second + "'. This call always raises an error";
    }

    std::string operator()(const ExpandingTraitEntry& e) const
    {
        const char* verb = e.isTrait ? "need" : "implement";
        return "'" + e.name + "' can't " + verb + " '" + e.entry + "': it would need an endless chain of types, each wrapping '" + e.param + "' deeper";
    }

    std::string operator()(const UnlistedNeededTrait& e) const
    {
        return "Class '" + e.className + "' has to write '" + e.traitName + "(...)' after 'implements' to pass the arguments of a trait that '" + e.neededBy +
               "' needs";
    }

    std::string operator()(const LoopVariableMistake& e) const
    {
        return e.message;
    }

    std::string operator()(const EnumImplemented& e) const
    {
        return format(
            "'%s' can't %s enum '%s': only the variants declared in its body can",
            e.user.c_str(),
            e.userIsTrait ? "need" : "implement",
            e.enumName.c_str()
        );
    }

    std::string operator()(const UnsharedTagComparison& e) const
    {
        return toString(e.problem);
    }

    std::string operator()(const NoTypeUse& e) const
    {
        Helpifier helpifier{e.showHelp};
        if (e.origin)
        {
            std::string line = std::to_string(e.origin->begin.line + 1);
            std::string message = "'" + e.name + "' has no type here due to error on line " + line;

            // The cause's message is quoted on the bullet's one line, cut to fit
            std::string fix = "Fix the error on line " + line + " first";
            if (!e.originMessage.empty())
                fix += ": " + e.originMessage;
            if (fix.size() > MismatchWording::kLineWidth)
                fix = fix.substr(0, MismatchWording::kLineWidth - 3) + "...";

            helpifier.appendTo(message, "no type", {fix});
            return message;
        }

        std::string message = noTypeNote(e.name, e.origin);
        helpifier.appendTo(
            message,
            "no type",
            // continuation lines are indented to line up under the bullet's text
            {"Oh no! Luwu can't figure out a type for '" + e.name +
                 "'.\n    This is because the error behind it is in another module, or Luwu's type checker lost track of it.\n"
                 "    If this seems like a bug, please report it to " + kIssuesUrl,
             "Annotating '" + e.name + "' gives it a type"}
        );
        return message;
    }

    std::string operator()(const InconsistentReturn& e) const
    {
        return "This function's other " + std::to_string(e.otherReturns) + " codepaths return '" + toString(e.othersReturn) +
               "', are you sure you meant to return '" + toString(e.returned) +
               "' here? Explicitly annotate this function's return type to silence";
    }

    std::string operator()(const DocSyntaxError& e) const
    {
        return e.message;
    }

    std::string operator()(const ConstructorReadByName& e) const
    {
        return "Cannot read '__init' of class '" + e.className + "'; constructing the class with '" + e.className +
               "(...)' is the only way to run it, and reading it here will raise a runtime error";
    }

    std::string operator()(const GlobDestructure& e) const
    {
        switch (e.shape)
        {
        case GlobDestructure::Names:
            return globPatternMessage(e.source, e.pattern, GlobReader::Checker);
        case GlobDestructure::Array:
            return globArrayTypeMessage(e.source);
        case GlobDestructure::Nothing:
            return globNothingMessage(e.source, e.detail, GlobReader::Checker);
        case GlobDestructure::Unlistable:
            return globUnlistableMessage(e.source, e.detail, GlobReader::Checker);
        }
        LUAU_UNREACHABLE();
    }

    std::string operator()(const PositionalDestructuring& e) const
    {
        if (e.zeroOnObject)
            return "Attempt to access a tag-only field on an object; did you mean position '.1' instead?";
        if (e.positionOnTag)
            return "Tags only have position '.0'; did you mean '.0' instead?";
        if (e.bundleSize)
            return "'" + e.className + "' has no position " + std::to_string(e.position + 1) + "; it holds " + MismatchWording::countValues(*e.bundleSize);
        if (e.notObject && e.needsNarrowing)
        {
            std::string value = e.valueName.empty() ? "the value" : "'" + e.valueName + "'";
            return "'" + e.className + "' has no positions; narrow " + value + " into something that has positions first";
        }
        if (e.notObject && e.inPattern)
            return "'" + e.className + "' has no positions; destructure it by index with '.[...]' instead";
        if (e.notObject)
            return "'" + e.className + "' has no positions; index it with '[" + std::to_string(e.position + 1) + "]' instead";

        if (!e.positions)
            return "'" + e.className + "' can't be destructured positionally without a primary constructor; take its fields by name with '.{...}'";

        // Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): the positions objects
        // can read, which a primary constructor or the fields' `position(n)` gave
        std::vector<std::string> readable;
        for (size_t i = 0; i < e.positions->size(); ++i)
            if (!(*e.positions)[i].empty())
                readable.push_back("." + std::to_string(i + 1) + " ('" + (*e.positions)[i] + "')");

        std::string result = "'" + e.className + "' has no position " + std::to_string(e.position + 1) + "; ";
        if (readable.empty())
            return result + "its objects have no positions";

        result += readable.size() == 1 ? "its objects have position " : "its objects have positions ";
        for (size_t i = 0; i < readable.size(); ++i)
        {
            if (i > 0)
                result += i + 1 == readable.size() ? " and " : ", ";
            result += readable[i];
        }
        return result;
    }

    std::string operator()(const PrivateConstructorAccess& e) const
    {
        const ExternType* cls = get<ExternType>(follow(e.classTy));
        const ExternType* root = cls && cls->root ? get<ExternType>(follow(*cls->root)) : nullptr;
        std::string kind = root && root->name == "tag" ? "tag" : "class";
        return "This " + kind + "'s constructor is private; call a factory function instead of calling the constructor directly";
    }

    std::string operator()(const UninitializableClassField& e) const
    {
        return "Field '" + e.key +
               "' will always be initialized to `nil` but its type doesn't allow `nil`. Give it a default value, add a class parameter of the "
               "same name, or add `?` to its type";
    }

    std::string operator()(const CheckedFunctionIncorrectArgs& e) const
    {

        return "the function '" + e.functionName + "' will error at runtime if it is not called with " + std::to_string(e.expected) +
               " arguments, but we are calling it here with " + std::to_string(e.actual) + " arguments";
    }

    std::string operator()(const UnexpectedTypeInSubtyping& e) const
    {
        return "Encountered an unexpected type in subtyping: " + toString(e.ty);
    }

    std::string operator()(const UnexpectedTypePackInSubtyping& e) const
    {
        return "Encountered an unexpected type pack in subtyping: " + toString(e.tp);
    }

    std::string operator()(const UserDefinedTypeFunctionError& e) const
    {
        return e.message;
    }

    std::string operator()(const BuiltInTypeFunctionError& e) const
    {
        return toString(e.error);
    }

    std::string operator()(const ReservedIdentifier& e) const
    {
        return e.name + " cannot be used as an identifier for a type function or alias";
    }

    std::string operator()(const CannotAssignToNever& e) const
    {
        // Luwu: a table has properties, not fields; upstream says "a field of type never".
        std::string result = "Cannot assign a value of type " + toString(e.rhsType) + " to a property of type never";

        switch (e.reason)
        {
        case CannotAssignToNever::Reason::PropertyNarrowed:
            if (!e.cause.empty())
            {
                result += "\ncaused by the property being given the following incompatible types:\n";
                for (auto ty : e.cause)
                    result += "    " + toString(ty) + "\n";
                result += "There are no values that could safely satisfy all of these types at once.";
            }
        }

        return result;
    }

    std::string operator()(const UnexpectedArrayLikeTableItem&) const
    {
        return "Unexpected array-like table item: the indexer key type of this table is not `number`.";
    }

    std::string operator()(const CannotCheckDynamicStringFormatCalls& e) const
    {
        return "We cannot statically check the type of `string.format` when called with a format string that is not statically known.\n"
               "If you'd like to use an unchecked `string.format` call, you can cast the format string to `any` using `:: any`.";
    }


    std::string operator()(const GenericTypeCountMismatch& e) const
    {
        return "Different number of generic type parameters: subtype had " + std::to_string(e.subTyGenericCount) + ", supertype had " +
               std::to_string(e.superTyGenericCount) + ".";
    }

    std::string operator()(const GenericTypePackCountMismatch& e) const
    {
        return "Different number of generic type pack parameters: subtype had " + std::to_string(e.subTyGenericPackCount) + ", supertype had " +
               std::to_string(e.superTyGenericPackCount) + ".";
    }

    std::string operator()(const MultipleNonviableOverloads& e) const
    {
        if (e.overloads.empty())
            return "None of the overloads for function that accept " + std::to_string(e.attemptedArgCount) + " arguments are compatible.";

        std::string function = e.callee.empty() ? "this function" : "'" + e.callee + "'";
        std::string arguments = e.attemptedArgCount == 1 ? "this argument" : "these " + std::to_string(e.attemptedArgCount) + " arguments";
        if (!e.arguments.empty())
            arguments = "'" + e.arguments + "'";
        return "None of the overloads of " + function + " accept " + arguments + ":\n" + numberedOverloads(e.overloads);
    }

    std::string operator()(const RecursiveRestraintViolation& e) const
    {
        return "Recursive type being used with different parameters.";
    }

    std::string operator()(const GenericBoundsMismatch& e) const
    {
        // Luwu: upstream reads "No valid instantiation could be inferred for generic type parameter T. It was expected
        // to be at least: <lower> and at most: <upper>", the solver's vocabulary for the bounds. Luwu says what each
        // bound means in the call, and an empty bound gets no line of its own instead of an empty one.
        const std::string name = "'" + std::string{e.genericName} + "'";
        const std::string given = joinBounds(e.lowerBounds, " | ");
        const std::string usedAs = joinBounds(e.upperBounds, " & ");

        std::string message = "This call has no valid type for " + name + " that fits every place " + name + " is used.";
        if (!given.empty())
            message += "\n  " + name + " is given:   " + given;
        if (!usedAs.empty())
            message += "\n  " + name + " is used as: " + usedAs;

        // With nothing given, the uses conflict among themselves: no value is all of them at once
        const bool usesConflict = given.empty() && e.upperBounds.size() > 1;

        message += "\n\nHelp (impossible generic parameter instantiation):"
                   "\n  - A call picks one type for " + name + " and uses it everywhere " + name + " appears in the function's signature";
        if (usesConflict)
        {
            message += "\n  - The arguments provided force " + name + " to be '" + usedAs + "' to fit"
                       "\n  - No value can be '" + usedAs + "', so this " + name + " is impossible"
                       "\n  - To fix this, pass arguments that agree on one valid type for " + name +
                       "\n  - Consider adding another type parameter to the function's signature if the types are meant to differ";
        }
        else
        {
            message += "\n  - What " + name + " is given has to fit everywhere " + name + " is used";
            if (!given.empty() && !usedAs.empty())
                message += "\n  - To fix this, pass a value that fits '" + usedAs + "', or make the code that uses " + name +
                           " accept '" + given + "'";
        }

        return message;
    }

    static std::string joinBounds(const std::vector<TypeId>& bounds, const char* separator)
    {
        std::string joined;
        for (TypeId bound : bounds)
        {
            if (!joined.empty())
                joined += separator;
            joined += Luau::toString(bound);
        }
        return joined;
    }

    std::string operator()(const InstantiateGenericsOnNonFunction& e) const
    {
        switch (e.interestingEdgeCase)
        {
        case InstantiateGenericsOnNonFunction::InterestingEdgeCase::None:
            return "Cannot instantiate type parameters on something without type parameters.";
        case InstantiateGenericsOnNonFunction::InterestingEdgeCase::MetatableCall:
            // `__call` is complicated because `f<<T>>()` is interpreted as `f<<T>>` as its own expression that is then called.
            // This is so that you can write code like `local f2 = f<<number>>`, and then call `f2()`.
            // With metatables, it's not so obvious what this would result in.
            return "Luau does not currently support explicitly instantiating a table with a `__call` metamethod. \
                You may be able to work around this by creating a function that calls the table, and using that instead.";
        case InstantiateGenericsOnNonFunction::InterestingEdgeCase::Intersection:
            return "Luau does not currently support explicitly instantiating an overloaded function type.";
        default:
            LUAU_ASSERT(false);
            return ""; // MSVC exhaustive
        }
    }

    std::string operator()(const TypeInstantiationCountMismatch& e) const
    {
        LUAU_ASSERT(e.providedTypes > e.maximumTypes || e.providedTypePacks > e.maximumTypePacks);

        std::string result = "Too many type parameters passed to ";

        if (e.functionName)
        {
            result += "'";
            result += *e.functionName;
            result += "', which is typed as ";
        }
        else
        {
            result += "function typed as ";
        }

        result += toString(e.functionType);
        result += ". Expected ";

        if (e.providedTypes > e.maximumTypes)
        {
            result += "at most ";
            result += std::to_string(e.maximumTypes);
            result += " type parameter";
            if (e.maximumTypes != 1)
            {
                result += "s";
            }
            result += ", but ";
            result += std::to_string(e.providedTypes);
            result += " provided";

            if (e.providedTypePacks > e.maximumTypePacks)
            {
                result += ". Also expected ";
            }
        }

        if (e.providedTypePacks > e.maximumTypePacks)
        {
            result += "at most ";
            result += std::to_string(e.maximumTypePacks);
            result += " type pack";
            if (e.maximumTypePacks != 1)
            {
                result += "s";
            }
            result += ", but ";
            result += std::to_string(e.providedTypePacks);
            result += " provided";
        }

        result += ".";

        return result;
    }

    std::string operator()(const CannotNegateGeneric& e) const
    {
        std::string generic = Luau::toString(e.generic);
        return "Cannot perform negation on generic `" + generic + "`; it could be a table or function type and those can't be negated";
    }

    std::string operator()(const UnappliedTypeFunction&) const
    {
        return "Type functions always require `<>` when referenced.";
    }

    std::string operator()(const AmbiguousFunctionCall& afc) const
    {
        return "Calling function " + toString(afc.function) + " with argument pack " + toString(afc.arguments) + " is ambiguous.";
    }
};

struct InvalidNameChecker
{
    std::string invalidName = "%error-id%";

    bool operator()(const Luau::UnknownProperty& e) const
    {
        return e.key == invalidName;
    }
    bool operator()(const Luau::CannotExtendTable& e) const
    {
        return e.prop == invalidName;
    }
    bool operator()(const Luau::DuplicateTypeDefinition& e) const
    {
        return e.name == invalidName;
    }

    template<typename T>
    bool operator()(const T& other) const
    {
        return false;
    }
};

TypeMismatch::TypeMismatch(TypeId wantedType, TypeId givenType)
    : wantedType(wantedType)
    , givenType(givenType)
{
}

TypeMismatch::TypeMismatch(TypeId wantedType, TypeId givenType, std::string reason)
    : wantedType(wantedType)
    , givenType(givenType)
    , reason(std::move(reason))
{
}

TypeMismatch::TypeMismatch(TypeId wantedType, TypeId givenType, std::string reason, std::optional<TypeError> error)
    : wantedType(wantedType)
    , givenType(givenType)
    , reason(std::move(reason))
    , error(error ? std::make_shared<TypeError>(std::move(*error)) : nullptr)
{
}

TypeMismatch::TypeMismatch(TypeId wantedType, TypeId givenType, TypeMismatch::Context context)
    : wantedType(wantedType)
    , givenType(givenType)
    , context(context)
{
}

TypeMismatch::TypeMismatch(TypeId wantedType, TypeId givenType, std::string reason, TypeMismatch::Context context)
    : wantedType(wantedType)
    , givenType(givenType)
    , context(context)
    , reason(std::move(reason))
{
}

TypeMismatch::TypeMismatch(TypeId wantedType, TypeId givenType, std::string reason, std::optional<TypeError> error, TypeMismatch::Context context)
    : wantedType(wantedType)
    , givenType(givenType)
    , context(context)
    , reason(std::move(reason))
    , error(error ? std::make_shared<TypeError>(std::move(*error)) : nullptr)
{
}

bool TypeMismatch::operator==(const TypeMismatch& rhs) const
{
    if (!!error != !!rhs.error)
        return false;

    if (error && !(*error == *rhs.error))
        return false;

    // Luwu (helpful subtyping errors): errors are deduplicated with ==, so everything that changes what the
    // message says takes part. Whether the mismatch was explained doesn't, nor does `fromTableLiteral` on
    // MissingProperties: they only select the rendering style ("but was given" for "but got", union members in
    // written order, the missing-fields layout), so two errors that agree on everything else say the same thing
    // and keeping one loses nothing. What an explanation adds (expansions, notation) does take part.
    const Explained noExplanation;
    const Explained& lhsExplained = explained ? *explained : noExplanation;
    const Explained& rhsExplained = rhs.explained ? *rhs.explained : noExplanation;
    const bool sameContext =
        contextVerb == rhs.contextVerb && contextWantedDisplay == rhs.contextWantedDisplay && contextGivenDisplay == rhs.contextGivenDisplay;
    const bool sameNames = wantedName == rhs.wantedName && givenName == rhs.givenName && givenVariable == rhs.givenVariable &&
                           givenNote == rhs.givenNote && whereDeclarations == rhs.whereDeclarations;
    const bool sameLuwuRendering = sameContext && sameNames && overrideMessage == rhs.overrideMessage && lhsExplained == rhsExplained;

    return *wantedType == *rhs.wantedType && *givenType == *rhs.givenType && reason == rhs.reason && context == rhs.context &&
           sameLuwuRendering;
}

bool TypeMismatch::Explained::operator==(const Explained& rhs) const
{
    return wantedExpansion == rhs.wantedExpansion && givenExpansion == rhs.givenExpansion && notation == rhs.notation && wraps == rhs.wraps;
}

bool UnknownSymbol::operator==(const UnknownSymbol& rhs) const
{
    return name == rhs.name && qualifier == rhs.qualifier && unbound == rhs.unbound && meant == rhs.meant && definition == rhs.definition &&
           traitQualifier == rhs.traitQualifier && disabledFlags == rhs.disabledFlags && finalHint == rhs.finalHint && showHelp == rhs.showHelp;
}

// Luwu (helpful subtyping errors): the type names in scope at `scope`, nearest first.
static std::vector<std::string> typeNamesInScope(const Scope& scope)
{
    std::vector<std::string> names;
    for (const Scope* s = &scope; s; s = s->parent.get())
    {
        for (const auto& [name, _] : s->exportedTypeBindings)
            names.push_back(name);
        for (const auto& [name, _] : s->privateTypeBindings)
            names.push_back(name);
        for (const Scope* body = s; body; body = body->enclosingBody)
        {
            for (const auto& [name, _] : body->nestedDeclarations)
                names.push_back(name);
        }
    }
    return names;
}

UnknownSymbol unknownTypeReference(const Scope& scope, const AstTypeReference& reference)
{
    if (!reference.prefix)
    {
        UnknownSymbol error{reference.name.value, UnknownSymbol::Context::Type};

        // Luwu Nested Declarations (rfcs/nested-declarations.md): a member type of the class whose body this is
        for (const Scope* s = &scope; s; s = s->parent.get())
        {
            auto self = s->importedTypeBindings.find("Self");
            if (self != s->importedTypeBindings.end() && self->second.count(error.name))
            {
                error.qualifier = UnknownSymbol::Qualifier::SelfMemberType;
                return error;
            }
        }

        // A value with this name (`keyof<Colours>` for a local `Colours`) is what was meant, not a type spelled like it
        bool namesAValue = scope.linearSearchForBinding(error.name).has_value();
        if (!FFlag::LuwuHelpfulSubtypingErrors || namesAValue)
            return error;
        if (std::optional<std::string> meant = closestSpelling(error.name, typeNamesInScope(scope)))
        {
            error.unbound = UnknownSymbol::Unbound::Typo;
            error.meant = *meant;
        }
        return error;
    }

    // Luwu Nested Declarations (rfcs/nested-declarations.md): `Response.Success.X` qualifies `X` with `Response.Success`
    return unknownMemberType(scope, reference.prefixKey(), reference.name.value);
}

UnknownSymbol unknownMemberType(const Scope& scope, std::string module, std::string member)
{
    UnknownSymbol error{module + "." + member, UnknownSymbol::Context::Type};

    for (const Scope* s = &scope; s; s = s->parent.get())
    {
        if (s->privateMemberTypes.count(error.name))
        {
            error.qualifier = UnknownSymbol::Qualifier::PrivateMemberType;
            break;
        }

        // a type with member types is a prefix too, which no module is bound to
        if (s->importedTypeBindings.count(module))
        {
            bool isModule = s->importedModules.count(module) > 0;
            error.qualifier = isModule ? UnknownSymbol::Qualifier::NotExported : UnknownSymbol::Qualifier::NoMemberType;
            break;
        }

        // Already reported as an unknown require; saying `x` isn't a module would contradict the code
        if (s->unresolvedRequires.count(module))
            return error;
    }

    // Luwu Nested Declarations (rfcs/nested-declarations.md): a type that declares no member types
    if (error.qualifier == UnknownSymbol::Qualifier::Unknown && scope.lookupType(module))
        error.qualifier = UnknownSymbol::Qualifier::NoMemberType;

    if (error.qualifier == UnknownSymbol::Qualifier::Unknown)
        error.qualifier = UnknownSymbol::Qualifier::NotAModule;

    // Luwu builtin classes: `collections.Vec` while the library is off, or `collections.Text` while `Text` is
    std::vector<const char*> off = disabledBuiltinFlags(module);
    if (off.empty() && error.qualifier == UnknownSymbol::Qualifier::NotExported)
        off = disabledBuiltinFlags(module + "." + member);
    error.disabledFlags.assign(off.begin(), off.end());

    error.module = std::move(module);
    error.member = std::move(member);
    return error;
}

bool UnknownProperty::operator==(const UnknownProperty& rhs) const
{
    return *table == *rhs.table && key == rhs.key && fieldOfItsObjects == rhs.fieldOfItsObjects &&
           functionOfItsObjects == rhs.functionOfItsObjects && traitScoped == rhs.traitScoped && disabledFlags == rhs.disabledFlags &&
           library == rhs.library;
}

bool PropertyAccessViolation::operator==(const PropertyAccessViolation& rhs) const
{
    return *table == *rhs.table && key == rhs.key && context == rhs.context;
}

bool PrivatePropertyAccess::operator==(const PrivatePropertyAccess& rhs) const
{
    return *table == *rhs.table && key == rhs.key && isFunction == rhs.isFunction && className == rhs.className &&
           nestedKind == rhs.nestedKind;
}

bool ConstPropertyAssignment::operator==(const ConstPropertyAssignment& rhs) const
{
    return *table == *rhs.table && key == rhs.key && className == rhs.className;
}

bool UninitializableClassField::operator==(const UninitializableClassField& rhs) const
{
    return classTy == rhs.classTy && key == rhs.key;
}

bool UnusableClass::operator==(const UnusableClass& rhs) const
{
    return classTy == rhs.classTy;
}

bool UninstantiableClass::operator==(const UninstantiableClass& rhs) const
{
    return classTy == rhs.classTy;
}

bool Typo::operator==(const Typo& rhs) const
{
    return written == rhs.written && meant == rhs.meant;
}

bool UnreachableCodeUse::operator==(const UnreachableCodeUse& rhs) const
{
    return use == rhs.use && name == rhs.name && reason == rhs.reason && showHelp == rhs.showHelp;
}

bool LuaIntegerUse::operator==(const LuaIntegerUse& rhs) const
{
    return name == rhs.name && language == rhs.language;
}

bool ClassTypeofSpelling::operator==(const ClassTypeofSpelling& rhs) const
{
    return className == rhs.className && isTrait == rhs.isTrait && written == rhs.written && nameable == rhs.nameable;
}

bool ScopedFieldPlacement::operator==(const ScopedFieldPlacement& rhs) const
{
    return traitName == rhs.traitName && field == rhs.field && className == rhs.className && placement == rhs.placement;
}

bool MetamethodMissingSelf::operator==(const MetamethodMissingSelf& rhs) const
{
    return metamethod == rhs.metamethod && parameter == rhs.parameter;
}

bool ImpossiblePattern::operator==(const ImpossiblePattern& rhs) const
{
    return value == rhs.value && className == rhs.className && *valueType == *rhs.valueType && missingTry == rhs.missingTry;
}

bool ContradictoryMemberWords::operator==(const ContradictoryMemberWords& rhs) const
{
    return first == rhs.first && second == rhs.second;
}

bool ExpandingTraitEntry::operator==(const ExpandingTraitEntry& rhs) const
{
    return name == rhs.name && isTrait == rhs.isTrait && entry == rhs.entry && param == rhs.param;
}

bool UnlistedNeededTrait::operator==(const UnlistedNeededTrait& rhs) const
{
    return className == rhs.className && traitName == rhs.traitName && neededBy == rhs.neededBy;
}

bool LoopVariableMistake::operator==(const LoopVariableMistake& rhs) const
{
    return message == rhs.message && fix == rhs.fix;
}

bool EnumImplemented::operator==(const EnumImplemented& rhs) const
{
    return user == rhs.user && userIsTrait == rhs.userIsTrait && enumName == rhs.enumName;
}

bool UnsharedTagComparison::operator==(const UnsharedTagComparison& rhs) const
{
    return problem == rhs.problem;
}

bool NoTypeUse::operator==(const NoTypeUse& rhs) const
{
    return use == rhs.use && name == rhs.name && origin == rhs.origin && originMessage == rhs.originMessage && showHelp == rhs.showHelp;
}

bool InconsistentReturn::operator==(const InconsistentReturn& rhs) const
{
    return otherReturns == rhs.otherReturns && othersReturn == rhs.othersReturn && returned == rhs.returned;
}

bool DocSyntaxError::operator==(const DocSyntaxError& rhs) const
{
    return message == rhs.message;
}

bool ConstructorReadByName::operator==(const ConstructorReadByName& rhs) const
{
    return *table == *rhs.table && className == rhs.className;
}

std::string GlobDestructure::replacement() const
{
    if (shape == Names)
        return toString(pattern);
    return shape == Array ? ".[a, b, c]" : "";
}

bool GlobDestructure::operator==(const GlobDestructure& rhs) const
{
    return shape == rhs.shape && encodeGlobSource(source) == encodeGlobSource(rhs.source) && replacement() == rhs.replacement() &&
           pattern.total == rhs.pattern.total && detail == rhs.detail;
}

bool PositionalDestructuring::operator==(const PositionalDestructuring& rhs) const
{
    return className == rhs.className && position == rhs.position && positions == rhs.positions && notObject == rhs.notObject &&
           inPattern == rhs.inPattern && needsNarrowing == rhs.needsNarrowing && valueName == rhs.valueName && bundleSize == rhs.bundleSize &&
           zeroOnObject == rhs.zeroOnObject && positionOnTag == rhs.positionOnTag;
}

bool PrivateConstructorAccess::operator==(const PrivateConstructorAccess& rhs) const
{
    return *classTy == *rhs.classTy;
}

bool NotATable::operator==(const NotATable& rhs) const
{
    return ty == rhs.ty;
}

bool CannotExtendTable::operator==(const CannotExtendTable& rhs) const
{
    return *tableType == *rhs.tableType && prop == rhs.prop && context == rhs.context;
}

bool CannotCompareUnrelatedTypes::operator==(const CannotCompareUnrelatedTypes& rhs) const
{
    return *left == *rhs.left && right == rhs.right && op == rhs.op;
}

bool OnlyTablesCanHaveMethods::operator==(const OnlyTablesCanHaveMethods& rhs) const
{
    return *tableType == *rhs.tableType;
}

bool DuplicateTypeDefinition::operator==(const DuplicateTypeDefinition& rhs) const
{
    return name == rhs.name && previousLocation == rhs.previousLocation;
}

bool CountMismatch::operator==(const CountMismatch& rhs) const
{
    return expected == rhs.expected && maximum == rhs.maximum && actual == rhs.actual && context == rhs.context && function == rhs.function;
}

bool FunctionDoesNotTakeSelf::operator==(const FunctionDoesNotTakeSelf&) const
{
    return true;
}

bool FunctionRequiresSelf::operator==(const FunctionRequiresSelf& e) const
{
    return true;
}

bool OccursCheckFailed::operator==(const OccursCheckFailed&) const
{
    return true;
}

bool UnknownRequire::operator==(const UnknownRequire& rhs) const
{
    return modulePath == rhs.modulePath;
}

bool IncorrectGenericParameterCount::operator==(const IncorrectGenericParameterCount& rhs) const
{
    if (name != rhs.name)
        return false;

    if (typeFun.type != rhs.typeFun.type)
        return false;

    if (typeFun.typeParams.size() != rhs.typeFun.typeParams.size())
        return false;

    if (typeFun.typePackParams.size() != rhs.typeFun.typePackParams.size())
        return false;

    for (size_t i = 0; i < typeFun.typeParams.size(); ++i)
    {
        if (typeFun.typeParams[i].ty != rhs.typeFun.typeParams[i].ty)
            return false;
    }

    for (size_t i = 0; i < typeFun.typePackParams.size(); ++i)
    {
        if (typeFun.typePackParams[i].tp != rhs.typeFun.typePackParams[i].tp)
            return false;
    }

    return true;
}

bool SyntaxError::operator==(const SyntaxError& rhs) const
{
    return message == rhs.message && fixes == rhs.fixes;
}

bool CodeTooComplex::operator==(const CodeTooComplex&) const
{
    return true;
}

bool UnificationTooComplex::operator==(const UnificationTooComplex&) const
{
    return true;
}

bool UnknownPropButFoundLikeProp::operator==(const UnknownPropButFoundLikeProp& rhs) const
{
    return *table == *rhs.table && key == rhs.key && candidates.size() == rhs.candidates.size() &&
           std::equal(candidates.begin(), candidates.end(), rhs.candidates.begin());
}

bool GenericError::operator==(const GenericError& rhs) const
{
    return message == rhs.message;
}

bool InternalError::operator==(const InternalError& rhs) const
{
    return message == rhs.message;
}

bool ConstraintSolvingIncompleteError::operator==(const ConstraintSolvingIncompleteError& rhs) const
{
    return true;
}

bool CannotCallNonFunction::operator==(const CannotCallNonFunction& rhs) const
{
    return ty == rhs.ty;
}

bool ExtraInformation::operator==(const ExtraInformation& rhs) const
{
    return message == rhs.message;
}

bool DeprecatedApiUsed::operator==(const DeprecatedApiUsed& rhs) const
{
    return symbol == rhs.symbol && useInstead == rhs.useInstead;
}

bool FunctionExitsWithoutReturning::operator==(const FunctionExitsWithoutReturning& rhs) const
{
    return expectedReturnType == rhs.expectedReturnType && overrideMessage == rhs.overrideMessage;
}

int TypeError::code() const
{
    return minCode() + int(data.index());
}

int TypeError::minCode()
{
    return 1000;
}

TypeErrorSummary TypeError::summary() const
{
    return TypeErrorSummary{location, moduleName, code()};
}

bool TypeError::operator==(const TypeError& rhs) const
{
    return location == rhs.location && data == rhs.data;
}

bool ModuleHasCyclicDependency::operator==(const ModuleHasCyclicDependency& rhs) const
{
    return cycle.size() == rhs.cycle.size() && std::equal(cycle.begin(), cycle.end(), rhs.cycle.begin());
}

bool IllegalRequire::operator==(const IllegalRequire& rhs) const
{
    return moduleName == rhs.moduleName && reason == rhs.reason && returns == rhs.returns && returnCount == rhs.returnCount &&
           returnCountIsMinimum == rhs.returnCountIsMinimum;
}

bool MissingProperties::operator==(const MissingProperties& rhs) const
{
    return *superType == *rhs.superType && *subType == *rhs.subType && properties.size() == rhs.properties.size() &&
           std::equal(properties.begin(), properties.end(), rhs.properties.begin()) && context == rhs.context &&
           givenName == rhs.givenName && wantedName == rhs.wantedName;
}

bool DuplicateGenericParameter::operator==(const DuplicateGenericParameter& rhs) const
{
    return parameterName == rhs.parameterName;
}

bool CannotInferBinaryOperation::operator==(const CannotInferBinaryOperation& rhs) const
{
    return op == rhs.op && suggestedToAnnotate == rhs.suggestedToAnnotate && kind == rhs.kind;
}

bool SwappedGenericTypeParameter::operator==(const SwappedGenericTypeParameter& rhs) const
{
    return name == rhs.name && kind == rhs.kind;
}

bool OptionalValueAccess::operator==(const OptionalValueAccess& rhs) const
{
    return *optional == *rhs.optional;
}

bool MissingUnionProperty::operator==(const MissingUnionProperty& rhs) const
{
    if (missing.size() != rhs.missing.size())
        return false;

    for (size_t i = 0; i < missing.size(); ++i)
    {
        if (*missing[i] != *rhs.missing[i])
            return false;
    }

    return *type == *rhs.type && key == rhs.key;
}

bool TypesAreUnrelated::operator==(const TypesAreUnrelated& rhs) const
{
    return left == rhs.left && right == rhs.right;
}

bool TypePackMismatch::operator==(const TypePackMismatch& rhs) const
{
    return *wantedTp == *rhs.wantedTp && *givenTp == *rhs.givenTp && overrideMessage == rhs.overrideMessage && wantedName == rhs.wantedName &&
           givenName == rhs.givenName && whereDeclarations == rhs.whereDeclarations;
}

bool DynamicPropertyLookupOnExternTypesUnsafe::operator==(const DynamicPropertyLookupOnExternTypesUnsafe& rhs) const
{
    return ty == rhs.ty && traitScoped == rhs.traitScoped;
}

bool UninhabitedTypeFunction::operator==(const UninhabitedTypeFunction& rhs) const
{
    return ty == rhs.ty;
}


bool ExplicitFunctionAnnotationRecommended::operator==(const ExplicitFunctionAnnotationRecommended& rhs) const
{
    return recommendedReturn == rhs.recommendedReturn && recommendedArgs == rhs.recommendedArgs;
}

bool UninhabitedTypePackFunction::operator==(const UninhabitedTypePackFunction& rhs) const
{
    return tp == rhs.tp;
}

bool WhereClauseNeeded::operator==(const WhereClauseNeeded& rhs) const
{
    return ty == rhs.ty;
}

bool PackWhereClauseNeeded::operator==(const PackWhereClauseNeeded& rhs) const
{
    return tp == rhs.tp;
}

bool CheckedFunctionCallError::operator==(const CheckedFunctionCallError& rhs) const
{
    return *expected == *rhs.expected && *passed == *rhs.passed && checkedFunctionName == rhs.checkedFunctionName &&
           argumentIndex == rhs.argumentIndex;
}

bool NonStrictFunctionDefinitionError::operator==(const NonStrictFunctionDefinitionError& rhs) const
{
    return functionName == rhs.functionName && argument == rhs.argument && argumentType == rhs.argumentType;
}

bool CheckedFunctionIncorrectArgs::operator==(const CheckedFunctionIncorrectArgs& rhs) const
{
    return functionName == rhs.functionName && expected == rhs.expected && actual == rhs.actual;
}

bool UnexpectedTypeInSubtyping::operator==(const UnexpectedTypeInSubtyping& rhs) const
{
    return ty == rhs.ty;
}

bool UnexpectedTypePackInSubtyping::operator==(const UnexpectedTypePackInSubtyping& rhs) const
{
    return tp == rhs.tp;
}

bool UserDefinedTypeFunctionError::operator==(const UserDefinedTypeFunctionError& rhs) const
{
    return message == rhs.message;
}

bool BuiltInTypeFunctionError::operator==(const BuiltInTypeFunctionError& rhs) const
{
    return error == rhs.error;
}

bool ReservedIdentifier::operator==(const ReservedIdentifier& rhs) const
{
    return name == rhs.name;
}

bool CannotAssignToNever::operator==(const CannotAssignToNever& rhs) const
{
    if (cause.size() != rhs.cause.size())
        return false;

    for (size_t i = 0; i < cause.size(); ++i)
    {
        if (*cause[i] != *rhs.cause[i])
            return false;
    }

    return *rhsType == *rhs.rhsType && reason == rhs.reason;
}

bool GenericTypeCountMismatch::operator==(const GenericTypeCountMismatch& rhs) const
{
    return subTyGenericCount == rhs.subTyGenericCount && superTyGenericCount == rhs.superTyGenericCount;
}

bool GenericTypePackCountMismatch::operator==(const GenericTypePackCountMismatch& rhs) const
{
    return subTyGenericPackCount == rhs.subTyGenericPackCount && superTyGenericPackCount == rhs.superTyGenericPackCount;
}

bool MultipleNonviableOverloads::operator==(const MultipleNonviableOverloads& rhs) const
{
    return attemptedArgCount == rhs.attemptedArgCount && callee == rhs.callee && overloads == rhs.overloads && arguments == rhs.arguments;
}

std::string numberedOverloads(const std::vector<std::string>& signatures)
{
    // Past this many, the rest are counted: a hover shouldn't scroll.
    constexpr size_t kMaxListedOverloads = 8;

    std::string list;
    size_t shown = std::min(signatures.size(), kMaxListedOverloads);
    for (size_t i = 0; i < shown; ++i)
        list += (i == 0 ? "" : "\n") + std::string("  • #") + std::to_string(i + 1) + " '" + signatures[i] + "'";
    if (signatures.size() > shown)
        list += "\n  • ...and " + std::to_string(signatures.size() - shown) + " more";
    return list;
}

bool InstantiateGenericsOnNonFunction::operator==(const InstantiateGenericsOnNonFunction& rhs) const
{
    return interestingEdgeCase == rhs.interestingEdgeCase;
}

bool TypeInstantiationCountMismatch::operator==(const TypeInstantiationCountMismatch& rhs) const
{
    return functionName == rhs.functionName && functionType == rhs.functionType && providedTypes == rhs.providedTypes &&
           maximumTypes == rhs.maximumTypes && providedTypePacks == rhs.providedTypePacks && maximumTypePacks == rhs.maximumTypePacks;
}

GenericBoundsMismatch::GenericBoundsMismatch(std::string genericName, TypeIds lowerBoundSet, TypeIds upperBoundSet)
    : genericName(std::move(genericName))
    , lowerBounds(lowerBoundSet.take())
    , upperBounds(upperBoundSet.take())
{
}

bool GenericBoundsMismatch::operator==(const GenericBoundsMismatch& rhs) const
{
    return genericName == rhs.genericName && lowerBounds == rhs.lowerBounds && upperBounds == rhs.upperBounds;
}

bool CannotNegateGeneric::operator==(const CannotNegateGeneric& rhs) const
{
    return generic == rhs.generic;
}

bool UnappliedTypeFunction::operator==(const UnappliedTypeFunction& rhs) const
{
    return true;
}

bool AmbiguousFunctionCall::operator==(const AmbiguousFunctionCall& rhs) const
{
    return function == rhs.function && arguments == rhs.arguments;
}


bool isTypo(const TypeError& error)
{
    if (get_if<Typo>(&error.data))
        return true;

    const UnknownSymbol* unknown = get_if<UnknownSymbol>(&error.data);
    return unknown && unknown->unbound == UnknownSymbol::Unbound::Typo;
}

std::string typoMessage(const std::string& written, const std::string& meant)
{
    return "Did you mean '" + meant + "' instead of '" + written + "'?";
}

std::string toString(const TypeError& error)
{
    return toString(error, TypeErrorToStringOptions{});
}

std::string toString(const TypeError& error, TypeErrorToStringOptions options)
{
    ErrorConverter converter{options.fileResolver, error.moduleName};
    return Luau::visit(converter, error.data);
}

bool containsParseErrorName(const TypeError& error)
{
    return Luau::visit(InvalidNameChecker{}, error.data);
}

template<typename T>
void copyError(T& e, TypeArena& destArena, CloneState& cloneState)
{
    auto clone = [&](auto&& ty)
    {
        return ::Luau::clone(ty, destArena, cloneState);
    };

    auto visitErrorData = [&](auto&& e)
    {
        copyError(e, destArena, cloneState);
    };

    if constexpr (false)
    {
    }
    else if constexpr (std::is_same_v<T, TypeMismatch>)
    {
        e.wantedType = clone(e.wantedType);
        e.givenType = clone(e.givenType);

        if (e.error)
            visit(visitErrorData, e.error->data);
    }
    else if constexpr (std::is_same_v<T, UnknownSymbol>)
    {
    }
    else if constexpr (std::is_same_v<T, UnknownProperty>)
    {
        e.table = clone(e.table);
    }
    else if constexpr (std::is_same_v<T, NotATable>)
    {
        e.ty = clone(e.ty);
    }
    else if constexpr (std::is_same_v<T, CannotExtendTable>)
    {
        e.tableType = clone(e.tableType);
    }
    else if constexpr (std::is_same_v<T, CannotCompareUnrelatedTypes>)
    {
        e.left = clone(e.left);
        e.right = clone(e.right);
    }
    else if constexpr (std::is_same_v<T, OnlyTablesCanHaveMethods>)
    {
        e.tableType = clone(e.tableType);
    }
    else if constexpr (std::is_same_v<T, DuplicateTypeDefinition>)
    {
    }
    else if constexpr (std::is_same_v<T, CountMismatch>)
    {
    }
    else if constexpr (std::is_same_v<T, FunctionDoesNotTakeSelf>)
    {
    }
    else if constexpr (std::is_same_v<T, FunctionRequiresSelf>)
    {
    }
    else if constexpr (std::is_same_v<T, OccursCheckFailed>)
    {
    }
    else if constexpr (std::is_same_v<T, UnknownRequire>)
    {
    }
    else if constexpr (std::is_same_v<T, IncorrectGenericParameterCount>)
    {
        e.typeFun = clone(e.typeFun);
    }
    else if constexpr (std::is_same_v<T, SyntaxError>)
    {
    }
    else if constexpr (std::is_same_v<T, CodeTooComplex>)
    {
    }
    else if constexpr (std::is_same_v<T, UnificationTooComplex>)
    {
    }
    else if constexpr (std::is_same_v<T, UnknownPropButFoundLikeProp>)
    {
        e.table = clone(e.table);
    }
    else if constexpr (std::is_same_v<T, GenericError>)
    {
    }
    else if constexpr (std::is_same_v<T, InternalError>)
    {
    }
    else if constexpr (std::is_same_v<T, ConstraintSolvingIncompleteError>)
    {
    }
    else if constexpr (std::is_same_v<T, CannotCallNonFunction>)
    {
        e.ty = clone(e.ty);
    }
    else if constexpr (std::is_same_v<T, ExtraInformation>)
    {
    }
    else if constexpr (std::is_same_v<T, DeprecatedApiUsed>)
    {
    }
    else if constexpr (std::is_same_v<T, ModuleHasCyclicDependency>)
    {
    }
    else if constexpr (std::is_same_v<T, IllegalRequire>)
    {
    }
    else if constexpr (std::is_same_v<T, FunctionExitsWithoutReturning>)
    {
        e.expectedReturnType = clone(e.expectedReturnType);
    }
    else if constexpr (std::is_same_v<T, DuplicateGenericParameter>)
    {
    }
    else if constexpr (std::is_same_v<T, CannotInferBinaryOperation>)
    {
    }
    else if constexpr (std::is_same_v<T, MissingProperties>)
    {
        e.superType = clone(e.superType);
        e.subType = clone(e.subType);
    }
    else if constexpr (std::is_same_v<T, SwappedGenericTypeParameter>)
    {
    }
    else if constexpr (std::is_same_v<T, OptionalValueAccess>)
    {
        e.optional = clone(e.optional);
    }
    else if constexpr (std::is_same_v<T, MissingUnionProperty>)
    {
        e.type = clone(e.type);

        for (auto& ty : e.missing)
            ty = clone(ty);
    }
    else if constexpr (std::is_same_v<T, TypesAreUnrelated>)
    {
        e.left = clone(e.left);
        e.right = clone(e.right);
    }
    else if constexpr (std::is_same_v<T, NormalizationTooComplex>)
    {
    }
    else if constexpr (std::is_same_v<T, TypePackMismatch>)
    {
        e.wantedTp = clone(e.wantedTp);
        e.givenTp = clone(e.givenTp);
    }
    else if constexpr (std::is_same_v<T, DynamicPropertyLookupOnExternTypesUnsafe>)
        e.ty = clone(e.ty);
    else if constexpr (std::is_same_v<T, UninhabitedTypeFunction>)
        e.ty = clone(e.ty);
    else if constexpr (std::is_same_v<T, ExplicitFunctionAnnotationRecommended>)
    {
        e.recommendedReturn = clone(e.recommendedReturn);
        for (auto& [_, t] : e.recommendedArgs)
            t = clone(t);
    }
    else if constexpr (std::is_same_v<T, UninhabitedTypePackFunction>)
        e.tp = clone(e.tp);
    else if constexpr (std::is_same_v<T, WhereClauseNeeded>)
        e.ty = clone(e.ty);
    else if constexpr (std::is_same_v<T, PackWhereClauseNeeded>)
        e.tp = clone(e.tp);
    else if constexpr (std::is_same_v<T, CheckedFunctionCallError>)
    {
        e.expected = clone(e.expected);
        e.passed = clone(e.passed);
    }
    else if constexpr (std::is_same_v<T, NonStrictFunctionDefinitionError>)
    {
        e.argumentType = clone(e.argumentType);
    }
    else if constexpr (std::is_same_v<T, PropertyAccessViolation>)
        e.table = clone(e.table);
    else if constexpr (std::is_same_v<T, PrivatePropertyAccess>)
        e.table = clone(e.table);
    else if constexpr (std::is_same_v<T, ConstPropertyAssignment>)
        e.table = clone(e.table);
    else if constexpr (std::is_same_v<T, PrivateConstructorAccess>)
        e.classTy = clone(e.classTy);
    else if constexpr (std::is_same_v<T, ConstructorReadByName>)
        e.table = clone(e.table);
    else if constexpr (std::is_same_v<T, Typo> || std::is_same_v<T, UnreachableCodeUse> || std::is_same_v<T, NoTypeUse> ||
                       std::is_same_v<T, LuaIntegerUse>)
    {
    }
    else if constexpr (std::is_same_v<T, ImpossiblePattern>)
        e.valueType = clone(e.valueType);
    else if constexpr (std::is_same_v<T, InconsistentReturn>)
    {
        e.othersReturn = clone(e.othersReturn);
        e.returned = clone(e.returned);
    }
    else if constexpr (std::is_same_v<T, DocSyntaxError>)
    {
    }
    else if constexpr (std::is_same_v<T, PositionalDestructuring> || std::is_same_v<T, GlobDestructure>)
    {
    }
    else if constexpr (std::is_same_v<T, LoopVariableMistake> || std::is_same_v<T, ClassTypeofSpelling> ||
                       std::is_same_v<T, ScopedFieldPlacement> || std::is_same_v<T, MetamethodMissingSelf> ||
                       std::is_same_v<T, EnumImplemented> || std::is_same_v<T, ContradictoryMemberWords> ||
                       std::is_same_v<T, UnsharedTagComparison> ||
                       std::is_same_v<T, ExpandingTraitEntry> || std::is_same_v<T, UnlistedNeededTrait>)
    {
    }
    else if constexpr (std::is_same_v<T, UninitializableClassField>)
        e.classTy = clone(e.classTy);
    else if constexpr (std::is_same_v<T, UnusableClass>)
        e.classTy = clone(e.classTy);
    else if constexpr (std::is_same_v<T, UninstantiableClass>)
        e.classTy = clone(e.classTy);
    else if constexpr (std::is_same_v<T, CheckedFunctionIncorrectArgs>)
    {
    }
    else if constexpr (std::is_same_v<T, UnexpectedTypeInSubtyping>)
        e.ty = clone(e.ty);
    else if constexpr (std::is_same_v<T, UnexpectedTypePackInSubtyping>)
        e.tp = clone(e.tp);
    else if constexpr (std::is_same_v<T, UserDefinedTypeFunctionError>)
    {
    }
    else if constexpr (std::is_same_v<T, BuiltInTypeFunctionError>)
    {
    }
    else if constexpr (std::is_same_v<T, CannotAssignToNever>)
    {
        e.rhsType = clone(e.rhsType);

        for (auto& ty : e.cause)
            ty = clone(ty);
    }
    else if constexpr (std::is_same_v<T, UnexpectedArrayLikeTableItem>)
    {
    }
    else if constexpr (std::is_same_v<T, ReservedIdentifier>)
    {
    }
    else if constexpr (std::is_same_v<T, CannotCheckDynamicStringFormatCalls>)
    {
    }
    else if constexpr (std::is_same_v<T, GenericTypeCountMismatch>)
    {
    }
    else if constexpr (std::is_same_v<T, GenericTypePackCountMismatch>)
    {
    }
    else if constexpr (std::is_same_v<T, MultipleNonviableOverloads>)
    {
    }
    else if constexpr (std::is_same_v<T, RecursiveRestraintViolation>)
    {
    }
    else if constexpr (std::is_same_v<T, GenericBoundsMismatch>)
    {
        for (auto& lowerBound : e.lowerBounds)
            lowerBound = clone(lowerBound);
        for (auto& upperBound : e.upperBounds)
            upperBound = clone(upperBound);
    }
    else if constexpr (std::is_same_v<T, InstantiateGenericsOnNonFunction>)
    {
    }
    else if constexpr (std::is_same_v<T, TypeInstantiationCountMismatch>)
    {
        e.functionType = clone(e.functionType);
    }
    else if constexpr (std::is_same_v<T, UnappliedTypeFunction>)
    {
    }
    else if constexpr (std::is_same_v<T, CannotNegateGeneric>)
    {
        e.generic = clone(e.generic);
    }
    else if constexpr (std::is_same_v<T, AmbiguousFunctionCall>)
    {
        e.function = clone(e.function);
        e.arguments = clone(e.arguments);
    }
    else
        static_assert(always_false_v<T>, "Non-exhaustive type switch");
}

void copyErrors(ErrorVec& errors, TypeArena& destArena, NotNull<BuiltinTypes> builtinTypes)
{
    CloneState cloneState{builtinTypes};

    auto visitErrorData = [&](auto&& e)
    {
        copyError(e, destArena, cloneState);
    };

    LUAU_ASSERT(!destArena.types.isFrozen());
    LUAU_ASSERT(!destArena.typePacks.isFrozen());

    for (TypeError& error : errors)
        visit(visitErrorData, error.data);
}

void InternalErrorReporter::ice(const std::string& message, const Location& location) const
{
    InternalCompilerError error(message, moduleName, location);

    if (onInternalError)
        onInternalError(error.what());

    throw error;
}

void InternalErrorReporter::ice(const std::string& message) const
{
    InternalCompilerError error(message, moduleName);

    if (onInternalError)
        onInternalError(error.what());

    throw error;
}

const char* InternalCompilerError::what() const throw()
{
    return this->message.data();
}

} // namespace Luau
