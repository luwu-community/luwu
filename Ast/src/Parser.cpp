// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/Parser.h"

#include "Luau/Ast.h"
#include "Luau/ClassMemberNames.h"
#include "Luau/Common.h"
#include "Luau/Confusables.h"
#include "Luau/Helpifier.h"
#include "Luau/LuwuFlags.h"
#include "Luau/IntegerParsing.h"
#include "Luau/LuwonSyntax.h"
#include "Luau/StringUtils.h"
#include "Luau/TimeTrace.h"
#include "Luau/Unicode.h"

#include <algorithm>
#include <unordered_set>
#include <utility>

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

LUAU_FASTINTVARIABLE(LuauRecursionLimit, 1000)
LUAU_FASTINTVARIABLE(LuauTypeLengthLimit, 1000)
LUAU_FASTINTVARIABLE(LuauParseErrorLimit, 100)
LUAU_FASTFLAG(DebugLuwuEncourageInline)
LUAU_FASTFLAG(DebugLuwuOkOperators)
LUAU_FASTFLAG(DebugLuwuUnicodeIdentifiers)

// Warning: If you are introducing new syntax, ensure that it is behind a separate
// flag so that we don't break production games by reverting syntax changes.
// See docs/SyntaxChanges.md for an explanation.
LUAU_FASTFLAGVARIABLE(LuauSolverV2)
LUAU_DYNAMIC_FASTFLAGVARIABLE(DebugLuauReportReturnTypeVariadicWithTypeSuffix, false)
LUAU_FASTFLAGVARIABLE(LuauIntegerType2)
LUAU_FASTFLAGVARIABLE(LuauExportValueSyntax)
LUAU_FASTFLAG(DebugLuwuTryExpressions)
LUAU_FASTFLAG(DebugLuwuIntegers)
LUAU_FASTFLAG(DebugLuwuUnicodeText)
LUAU_FASTFLAG(DebugLuwuTags)
LUAU_FLAGVERSION(LuauExportValueSyntax, 3)

// Luwu @noinline (rfcs/noinline-attribute.md): gates parsing `@noinline`, and the compiler honoring it (no
// inlining, no LPF_INLINABLE). Upstream spells this `@debugnoinline` behind the Debug flag `DebugLuauNoInline`;
// Luwu ships it as `@noinline` and drops the debug spelling.
LUAU_FASTFLAGVARIABLE(LuwuNoinlineAttribute)
LUAU_FASTFLAGVARIABLE(DebugLuwuUserDefinedRefinements)
// Luwu Attributes (rfcs/attributes-for-types-variables-fields-classes.md): attributes on variables, type
// aliases, table fields, classes, class fields, parameters and assignments, where upstream only allows them on
// functions.
LUAU_FASTFLAGVARIABLE(LuwuAttributesEverywhere)
// Luwu If Local (rfcs/control-flow/if-local.md): `if local`/`if const` bindings and `when` chains in `if`/`elseif` conditions, in
// statements and expressions. A language feature still in progress.
LUAU_FASTFLAGVARIABLE(LuwuIfLocal)
// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): `do ... give exp` expressions. Experimental.
LUAU_FASTFLAGVARIABLE(LuwuDoExpr)
LUAU_FASTFLAG(DebugLuwuMatchExpressions)

namespace
{
// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the name of a `match` subject the code didn't name. It
// can't be written, so nothing reads it but the arms' tests.
constexpr const char* kMatchedLocalName = "(matched)";
} // namespace
LUAU_FASTFLAG(LuwuTableComprehensions)
LUAU_FASTFLAG(DebugLuwuPoperators)
// Luwu: `{ function foo() end }` in a table literal, meaning `{ foo = function() end }`.
LUAU_FASTFLAGVARIABLE(LuwuTableFunctionFields)
// Luwu Declare Statements (rfcs/declare-statements.md): `declare` in ordinary source, where upstream only accepts it
// in definition files. Still in progress.
LUAU_FASTFLAGVARIABLE(LuwuDeclareStatements)
LUAU_FASTFLAG(LuwuDestructuring)
LUAU_FASTFLAG(DebugLuwuBuiltinClasses)
LUAU_FASTFLAG(DebugLuwuBundles)
LUAU_FASTFLAGVARIABLE(LuauAllowGlobalDeclarationToBeCalledClass)
LUAU_FASTFLAGVARIABLE(LuauCstAttr)
LUAU_FASTFLAGVARIABLE(LuwuDefaultArguments)
LUAU_FASTFLAGVARIABLE(LuwuExternTypeGenericMethods)
LUAU_FASTFLAGVARIABLE(LuwuGenericNominals)
LUAU_FASTFLAG(DebugLuwuNestedDeclarations)
// Luwu Octal Literals (rfcs/octal-literals.md): `0o755` number literals. With the flag off they're a "Malformed number" parse error like in upstream.
LUAU_FASTFLAGVARIABLE(LuwuOctalLiterals)
// Luwu: `.5` is a parse error in Luwu files that asks for `0.5`. Upstream, and Luau and Lua files here, accept `.5`.
// On by default; an embedder can turn it off to keep compiling Luwu code that writes `.5`.
namespace FFlag
{
Luau::FValue<bool> LuwuDecimalsNeedLeadingZero("LuwuDecimalsNeedLeadingZero", true, false);
}
LUAU_FASTFLAG(DebugLuwuNamelessFields)
LUAU_FASTFLAGVARIABLE(LuwuComparisonChaining)
LUAU_FASTFLAGVARIABLE(DebugLuwuNegationTypes)

// Clip with DebugLuauReportReturnTypeVariadicWithTypeSuffix
bool luau_telemetry_parsed_return_type_variadic_with_type_suffix = false;

namespace Luau
{

void appendMatchCatchAllHelp(std::string& message, const Helpifier& helpifier)
{
    helpifier.appendTo(
        message,
        "unmatched cases",
        {"Add 'else' to handle every case no arm matches", "Or end with 'case other then' to also bind the unmatched value to 'other'"}
    );
}

// Luwu Comparison Chaining: the operators that can be chained
static bool isRelationalOp(AstExprBinary::Op op)
{
    return op == AstExprBinary::CompareLt || op == AstExprBinary::CompareLe || op == AstExprBinary::CompareGt || op == AstExprBinary::CompareGe;
}

// Luwu Comparison Chaining: whether a relational operator compares in the `<` direction rather than the `>` one
static bool isAscendingOp(AstExprBinary::Op op)
{
    return op == AstExprBinary::CompareLt || op == AstExprBinary::CompareLe;
}

static bool isEqualityOp(AstExprBinary::Op op)
{
    return op == AstExprBinary::CompareEq || op == AstExprBinary::CompareNe;
}

static bool isCompoundAssignment(const Lexeme& l)
{
    switch (l.type)
    {
    case Lexeme::AddAssign:
    case Lexeme::SubAssign:
    case Lexeme::MulAssign:
    case Lexeme::DivAssign:
    case Lexeme::FloorDivAssign:
    case Lexeme::ModAssign:
    case Lexeme::PowAssign:
    case Lexeme::ConcatAssign:
        return true;
    default:
        return false;
    }
}

// Luwu: after a name that would be a value (`x =` above `total += 1`), only a new statement goes on with these
static bool cantFollowValueName(const Lexeme& l)
{
    return l.type == '=' || isCompoundAssignment(l);
}

// Luwu: after a name that would be a variable being declared (`local` above `print(x)`), only a new statement goes on
// with these: a call, an index or an update
static bool cantFollowBindingName(const Lexeme& l)
{
    bool callOrIndex = l.type == '(' || l.type == '.' || l.type == '[' || l.type == '{';
    bool stringCall = l.type == Lexeme::QuotedString || l.type == Lexeme::RawString || l.type == Lexeme::InterpStringBegin ||
                      l.type == Lexeme::InterpStringSimple;
    return callOrIndex || stringCall || isCompoundAssignment(l);
}

// Luwu: after a name that would be a type annotation (`local a:` above `print(a)`), only a new statement goes on with
// these. A type goes on with `.`, `<`, `|`, `?` and the like, and the declaration with `=`.
static bool cantFollowTypeName(const Lexeme& l)
{
    return l.type != '.' && cantFollowBindingName(l);
}

// Luwu: the token after `probe`'s current one, past comments
static const Lexeme& nextToken(Lexer& probe)
{
    const Lexeme* next = &probe.next();
    while (next->type == Lexeme::Comment || next->type == Lexeme::BlockComment)
        next = &probe.next();
    return *next;
}

// Luwu Export Values (rfcs/export-values.md): `t.a.b:c`, the name of `function t.a.b:c()`, or "" when part of it is missing
static std::string functionPath(AstExpr* name, AstName missingName)
{
    if (AstExprIndexName* index = name->as<AstExprIndexName>())
    {
        std::string prefix = functionPath(index->expr, missingName);
        if (prefix.empty() || index->index == missingName)
            return "";

        return prefix + index->op + index->index.value;
    }

    if (AstExprLocal* local = name->as<AstExprLocal>())
        return local->local->name.value;
    if (AstExprGlobal* global = name->as<AstExprGlobal>())
        return global->name.value;

    return "";
}

namespace
{

// Luwu Classes (rfcs/classes): `class` is a contextual keyword, so with the classes flags off a
// class declaration parses as a nonsense expression statement and reports something about assignments
// (upstream: "Incomplete statement: expected assignment or a function call").
// Users have read that as "my Luwu build is broken", so say what is actually wrong.
const LuwuFeature kClassesFeature{"classes", /* plural= */ true, "LuwuClasses"};
// Luwu Nested Declarations (rfcs/nested-declarations.md): types, classes and traits declared in class and trait bodies,
// type entries in table types and dotted type declarations
const LuwuFeature kNestedDeclarationsFeature{"nested declarations", /* plural= */ true, "DebugLuwuNestedDeclarations"};
// Luwu Enums (rfcs/nested-declarations.md): `enum Name`, a trait that only the variants declared in its body implement
const LuwuFeature kEnumsFeature{"enums", /* plural= */ true, "DebugLuwuNestedDeclarations"};
const LuwuFeature kDefaultArgumentsFeature{"default arguments", /* plural= */ true, "LuwuDefaultArguments"};
// Luwu Export Values (rfcs/export-values.md): exporting values (`export x = v`, `export function`). Upstream only has
// them behind LuauExportValueSyntax, which its library and Roblox leave off, so they're Luwu's. `export type` is ordinary
// Luau.
const LuwuFeature kExportsFeature{"exported values", /* plural= */ true, "LuauExportValueSyntax"};
const LuwuFeature kOkOperatorsFeature{"'?' operators", /* plural= */ true, "DebugLuwuOkOperators"};
const LuwuFeature kTryExpressionsFeature{"'try' expressions", /* plural= */ true, "DebugLuwuTryExpressions"};
const LuwuFeature kErrorHintsFeature{"error hints", /* plural= */ true, "DebugLuwuTryExpressions"};
const LuwuFeature kIntegersFeature{"integers", /* plural= */ true, "DebugLuwuIntegers"};
const LuwuFeature kTagsFeature{"tags", /* plural= */ true, "DebugLuwuTags"};
// Luwu Declare Statements (rfcs/declare-statements.md): outside definition files, `declare` is only allowed where it
// visibly applies to the whole file.
const char* const kDeclarationPlacementError =
    "'declare' applies to the whole file, so it must be at the top level of the file or in a 'do' block there";
// Luwu Declare Statements (rfcs/declare-statements.md): a declaration has no implementation to take a default from, so
// its defaults (class fields, primary constructor and function parameters) are written as types.
const char* const kDeclaredDefaultIsATypeError = "In a declaration, a default is written as its type: 'name = T'";
// Luwu Declare Statements (rfcs/declare-statements.md): a declared value belongs to its file; values shared by
// several files come from a definitions file. Only extern types are exported, like `export type`.
const char* const kDeclareExportValueError =
    "'export declare' exports extern types only; to declare a global for several files, use a definitions file";
// Luwu Declare Statements (rfcs/declare-statements.md): `declare class Foo` declares the global `Foo`, and globals
// can't be exported. The class's type can be.
const char* const kDeclareExportClassError = "Globals can't be exported; to export the type, write 'export %s type %s'";
const char* const kIncompleteStatement = "Incomplete statement: expected assignment or a function call";
// Luwu try expressions: `try e` with arms that hold statements, see parseTryStat
const char* const kTryStatementNeedsMatch = "Write 'match try' here: a 'try' can't protect the blocks of a 'match' statement";
// Luwu try expressions: `try const x = e then v` with nothing to do about an error
const char* const kExpectedTriedExpression = "Expected an expression after 'try'";
const char* const kExpectedCatchArm = "Expected a 'catch' arm for the errors that 'try' catches";
// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): an expression statement can also end in a leave form, and in a `do`
// expression a value where a statement goes was usually meant as the result.
const char* const kOrLeaveIncompleteStatement =
    "Incomplete statement: expected assignment, a function call, or an expression ending in 'or return', 'or break' or 'or continue'";
const char* const kGiveIncompleteStatement = "Incomplete statement: to give a value from a 'do' expression, write 'give <value>'";
// Luwu: an `end` after an expression that takes none (see noteStrayEnd)
const char* const kStrayEndAfterDoExpr = "Remove this 'end'; a 'do' expression ends at its 'give', 'return', 'break' or 'continue'";
const char* const kStrayEndAfterIfElseExpr = "Remove this 'end'; an if-else expression ends at the value after its 'else'";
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

// Luwu Destructuring (rfcs/destructuring.md): destructuring always declares new locals, never assigns existing ones.
const char* const kDestructuringNeedsKeywordError = "Destructuring declares new locals; start it with 'local' or 'const'";
const LuwuFeature kDestructuringFeature{"destructuring", /* plural= */ false, "LuwuDestructuring"};
const LuwuFeature kDotTableFeature{"'.{...}' table constructors", /* plural= */ true, "LuwuDestructuring"};
const char* const kDotTableMissingBraceError = "Expected '{' after '.': '.{x, y}' builds a table from the locals 'x' and 'y'";
const char* const kDotTableFieldError = "Fields in '.{...}' are names or 'key = value'; use '{...}' for list items and '[key]' fields";
const LuwuFeature kOctalLiteralsFeature{"octal number literals", /* plural= */ true, "LuwuOctalLiterals"};
const LuwuFeature kUnicodeNamesFeature{"Unicode names", /* plural= */ true, "DebugLuwuUnicodeIdentifiers"};
const LuwuFeature kNegationTypesFeature{"negation types", /* plural= */ true, "DebugLuwuNegationTypes"};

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

// Luwu Traits (rfcs/classes/traits.md): the contextual keywords of classes and traits, which can't name a trait
const std::unordered_set<std::string> CLASS_AND_TRAIT_KEYWORDS{
    "class",
    "trait",
    "public",
    "private",
    "const",
    "extends",
    "implements",
    "needs",
    "expect",
    "final",
    "shared",
    "static",
    "own",
    "scoped",
    "inherit",
};

const AstClassInheritWord kClassInheritWords[] = {
    AstClassInherit_Own,
    AstClassInherit_Classes,
    AstClassInherit_Objects,
    AstClassInherit_Traits,
    AstClassInherit_Tags,
};

// Luwu Tags (rfcs/tags.md): `tags` is a word only with tags on
bool isClassInheritWordEnabled(AstClassInheritWord word)
{
    return word != AstClassInherit_Tags || FFlag::DebugLuwuTags;
}

// Luwu Traits (rfcs/classes/traits.md): the word of an `inherit(...)` pattern a name is, or nullopt for any other name
std::optional<AstClassInheritWord> classInheritWordOf(AstName name)
{
    for (AstClassInheritWord word : kClassInheritWords)
        if (isClassInheritWordEnabled(word) && name == toString(word))
            return word;

    return std::nullopt;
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
    for (AstClassInheritWord word : kClassInheritWords)
        if (isClassInheritWordEnabled(word) && strncmp(toString(word), name, strlen(name)) == 0)
            return true;

    return false;
}

// Luwu Traits (rfcs/classes/traits.md): the bits of an `inherit(...)` pattern. In a class, `own` and `classes` both mean
// the class value, so either gives both.
uint8_t classInheritBits(const AstClassInheritPattern& pattern, bool isTrait)
{
    const uint8_t onValue = AstClassInherit_Own | AstClassInherit_Classes;

    uint8_t bits = pattern.bits;
    if (!isTrait && (bits & onValue) != 0)
        bits |= onValue;

    return bits;
}

// Luwu Traits (rfcs/classes/traits.md): the keyword placement `classInheritBits` spell, `Default` for
// `inherit(objects)`, or nullopt for a pattern no keyword spells
std::optional<AstClassMemberPlacement> classPlacementOfPattern(uint8_t bits)
{
    // Luwu Tags (rfcs/tags.md): `shared` is `inherit(own & classes & objects & tags)`
    const uint8_t shared = AstClassInherit_Own | AstClassInherit_Classes | AstClassInherit_Objects | (FFlag::DebugLuwuTags ? AstClassInherit_Tags : 0);
    if (bits == shared)
        return AstClassMemberPlacement::Shared;

    switch (bits)
    {
    case AstClassInherit_Objects:
        return AstClassMemberPlacement::Default;
    case AstClassInherit_Own:
        return AstClassMemberPlacement::TraitOnly;
    case AstClassInherit_Own | AstClassInherit_Classes:
        return AstClassMemberPlacement::Static;
    default:
        return std::nullopt;
    }
}

// Luwu Traits (rfcs/classes/traits.md): `inherit(own & classes)`, the words as they're written
std::string classInheritPatternText(const AstClassInheritPattern& pattern)
{
    std::string text = "inherit(";
    for (const AstClassInheritWordAt& word : pattern.words)
    {
        if (word.ampersandLocation)
            text += " & ";
        text += toString(word.word);
    }
    return text + ")";
}

// Luwu Traits (rfcs/classes/traits.md): the pattern without one of its words, or an empty string when it has no other
std::string classInheritPatternWithout(const AstClassInheritPattern& pattern, AstClassInheritWord removed)
{
    std::string words;
    for (const AstClassInheritWordAt& word : pattern.words)
    {
        if (word.word == removed)
            continue;
        if (!words.empty())
            words += " & ";
        words += toString(word.word);
    }
    return words.empty() ? std::string() : "inherit(" + words + ")";
}

// Luwu Traits (rfcs/classes/traits.md): the placement a modifier word gives a member, or nullopt for any other word
std::optional<AstClassMemberPlacement> classMemberPlacementOf(AstName word)
{
    if (word == "shared")
        return AstClassMemberPlacement::Shared;
    if (word == "static")
        return AstClassMemberPlacement::Static;
    if (word == "own")
        return AstClassMemberPlacement::TraitOnly;
    return std::nullopt;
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

// How a base class reference is written, `Animal` or `m.Animal`, or nullopt for anything else
std::optional<std::string> classRefName(AstExpr* expr)
{
    if (AstExprGlobal* global = expr->as<AstExprGlobal>())
        return global->name.value;

    if (AstExprLocal* local = expr->as<AstExprLocal>())
        return local->local->name.value;

    AstExprIndexName* index = expr->as<AstExprIndexName>();
    if (!index)
        return std::nullopt;

    std::optional<std::string> prefix = classRefName(index->expr);
    if (!prefix)
        return std::nullopt;

    return *prefix + "." + index->index.value;
}

} // namespace

// A plain function pointer keeps the attribute tables below constant-initialized. gcc 16 leaves part of a
// namespace-scope table zeroed when its entries need dynamic initialization.
using AttributeArgumentsValidator = std::vector<std::pair<Location, std::string>> (*)(Location, const AstArray<AstExpr*>&);

struct AttributeEntry
{
    const char* name;
    AstAttr::Type type;
    // Every syntactic position this attribute may be written on. An attribute that reaches a
    // position outside this set is a parse error, so a new attribute declares where it makes
    // sense once, here, instead of each position growing a check for it.
    AstAttr::Context allowedContexts;
    // What to say when the attribute reaches a position it does not allow, for an attribute whose
    // allowed set is not something a reader would recognize from the position's name alone. Null
    // falls back to naming the position that was written on.
    const char* allowedPositionsHint;
    // The record fields the attribute takes, ending in nullptr, for editors to offer; nullptr for an
    // attribute that takes no arguments. argsValidator is what enforces them.
    const char* const* argumentFields;
    AttributeArgumentsValidator argsValidator;
    // The arguments the attribute can't be written without, for editors to insert with its name; nullptr
    // when it needs none.
    const char* requiredArguments = nullptr;
};

// A table entry, in a value or a type, may itself *be* a table or a string, so `@deprecated {1, 2}`
// there is a legitimately attributed entry rather than someone writing arguments. Everywhere else the
// attributed thing starts with a keyword or a name, so a `{` or a string can only be a mistake.
static bool contextCanStartWithTableOrString(AstAttr::Context context)
{
    return AstAttr::contextAllows(context, AstAttr::Context::TableField) ||
           AstAttr::contextAllows(context, AstAttr::Context::TableTypeField) ||
           AstAttr::contextAllows(context, AstAttr::Context::TableIndexer);
}

// For "Attribute '@x' cannot be applied to %s". Takes a single context, never a set.
static const char* attributeContextName(AstAttr::Context context)
{
    switch (context)
    {
    case AstAttr::Context::Function:
    case AstAttr::Context::InlinableFunction:
        return "a function";
    case AstAttr::Context::Local:
        return "a local variable";
    case AstAttr::Context::TypeAlias:
        return "a type alias";
    case AstAttr::Context::TableField:
        return "a table field";
    case AstAttr::Context::TableTypeField:
        return "a table type field";
    case AstAttr::Context::TableIndexer:
        return "a table indexer";
    case AstAttr::Context::Class:
        return "a class";
    case AstAttr::Context::ClassField:
        return "a class field";
    case AstAttr::Context::Parameter:
        return "a parameter";
    case AstAttr::Context::Assignment:
        return "an assignment";
    case AstAttr::Context::Chain:
        return "an 'if' or a 'match'";
    case AstAttr::Context::Return:
        return "a 'return'";
    default:
        return "this";
    }
}

std::vector<std::pair<Location, std::string>> deprecatedArgsValidator(Location attrLoc, const AstArray<AstExpr*>& args)
{

    if (args.size == 0)
        return {};
    if (args.size > 1)
        return {{attrLoc, "@deprecated can be parametrized only by 1 argument"}};

    if (!args.data[0]->is<AstExprTable>())
        return {{args.data[0]->location, "Unknown argument type for @deprecated"}};

    std::vector<std::pair<Location, std::string>> errors;
    for (const AstExprTable::Item& item : args.data[0]->as<AstExprTable>()->items)
    {
        if (item.kind == AstExprTable::Item::Kind::Record)
        {
            AstArray<char> keyString = item.key->as<AstExprConstantString>()->value;
            std::string key(keyString.data, keyString.size);
            if (key != "use" && key != "reason")
            {
                errors.emplace_back(
                    item.key->location,
                    format("Unknown argument '%s' for @deprecated. Only string constants for 'use' and 'reason' are allowed", key.c_str())
                );
            }
            else if (!item.value->is<AstExprConstantString>())
            {
                errors.emplace_back(item.value->location, format("Only constant string allowed as value for '%s'", key.c_str()));
            }
        }
        else
        {
            errors.emplace_back(item.value->location, "Only constants keys 'use' and 'reason' are allowed for @deprecated attribute");
        }
    }
    return errors;
}

// Luwu: `@[nolint(...)]` and `@[lint(...)]` take lint names, written bare like `--!nolint` takes them
// (`@[nolint(LocalUnused)]`), or as strings. The linter checks that the names exist; the parser doesn't know them.
std::vector<std::pair<Location, std::string>> lintNamesArgsValidator(Location attrLoc, const AstArray<AstExpr*>& args)
{
    std::vector<std::pair<Location, std::string>> errors;
    for (AstExpr* arg : args)
    {
        bool isName = arg->is<AstExprGlobal>() || arg->is<AstExprLocal>() || arg->is<AstExprConstantString>();
        if (!isName)
            errors.emplace_back(arg->location, "Lint attributes take lint names, like '@[nolint(LocalUnused)]'");
    }
    return errors;
}

// Luwu: `@nodiscard`, or `@[nodiscard("reason")]` with one string saying what to do with the result
std::vector<std::pair<Location, std::string>> nodiscardArgsValidator(Location attrLoc, const AstArray<AstExpr*>& args)
{
    bool valid = args.size == 0 || (args.size == 1 && args.data[0]->is<AstExprConstantString>());
    if (!valid)
        return {{attrLoc, "@nodiscard takes at most one string, the reason: '@[nodiscard(\"use the returned copy\")]'"}};

    return {};
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `@nonexhaustive` takes no arguments
std::vector<std::pair<Location, std::string>> nonexhaustiveArgsValidator(Location attrLoc, const AstArray<AstExpr*>& args)
{
    if (args.size != 0)
        return {{attrLoc, "@nonexhaustive takes no arguments"}};

    return {};
}

// Luwu: `@[lint]` has to name what it turns on. "Every lint" would include the ones the type checking mode turns off
// because the checker already reports them, such as UnknownGlobal in strict mode.
std::vector<std::pair<Location, std::string>> lintOnArgsValidator(Location attrLoc, const AstArray<AstExpr*>& args)
{
    if (args.size == 0)
        return {{attrLoc, "@lint needs the lints to turn on, like '@[lint(LocalUnused)]'"}};

    return lintNamesArgsValidator(attrLoc, args);
}

// Luwu: the attributes whose arguments are names rather than literals
static bool takesNameArguments(const char* attributeName)
{
    return strcmp(attributeName, "nolint") == 0 || strcmp(attributeName, "lint") == 0;
}

// @checked and @native describe how a function is compiled or typechecked, so they mean nothing
// anywhere else. @deprecated marks an API as one callers should stop using, which every position
// can have.
// The fields deprecatedArgsValidator accepts.
const char* const kDeprecatedArgumentFields[] = {"use", "reason", nullptr};

// Luwu: where `@[nolint]` and `@[lint]` may be written: anything with a body whose warnings they scope, and a `local`
// or `const`, whose bindings they cover wherever a lint reports their use
const AstAttr::Context kLintScopeContexts = AstAttr::Context(
    unsigned(AstAttr::Context::AnyFunction) | unsigned(AstAttr::Context::Class) | unsigned(AstAttr::Context::ClassField) |
    unsigned(AstAttr::Context::Local)
);

// Luwu: `@[inline(reason)]` takes one string constant, why the function should be inlined
std::vector<std::pair<Location, std::string>> inlineArgsValidator(Location attrLoc, const AstArray<AstExpr*>& args)
{
    if (args.size != 1)
        return {{attrLoc, "@inline needs one reason: write @[inline(\"why this function should be inlined\")]"}};

    if (!args.data[0]->is<AstExprConstantString>())
        return {{args.data[0]->location, "@inline's reason must be a string constant"}};

    return {};
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): where `@nonexhaustive` may be written: on an `if` or a
// `match`, or on what holds one's value
const AstAttr::Context kNonexhaustiveContexts = AstAttr::Context(
    unsigned(AstAttr::Context::Chain) | unsigned(AstAttr::Context::Local) | unsigned(AstAttr::Context::Assignment) |
    unsigned(AstAttr::Context::TableField) | unsigned(AstAttr::Context::Return)
);

AttributeEntry kAttributeEntries[] = {
    {"checked", AstAttr::Type::Checked, AstAttr::Context::AnyFunction, "functions", nullptr, {}},
    {"native", AstAttr::Type::Native, AstAttr::Context::AnyFunction, "functions", nullptr, {}},
    {"deprecated", AstAttr::Type::Deprecated, AstAttr::Context::Any, nullptr, kDeprecatedArgumentFields, deprecatedArgsValidator},
    {"nolint", AstAttr::Type::Nolint, kLintScopeContexts, "functions, classes, class fields and locals", nullptr, lintNamesArgsValidator, "()"},
    {"lint", AstAttr::Type::Lint, kLintScopeContexts, "functions, classes, class fields and locals", nullptr, lintOnArgsValidator, "()"},
    {"nodiscard", AstAttr::Type::Nodiscard, AstAttr::Context::AnyFunction, "functions", nullptr, nodiscardArgsValidator},
    {"nonexhaustive",
     AstAttr::Type::Nonexhaustive,
     kNonexhaustiveContexts,
     "'if' and 'match', or a local, assignment, table property, or 'return' with one as the value",
     nullptr,
     nonexhaustiveArgsValidator},
    {nullptr, AstAttr::Type::Checked, AstAttr::Context::None, nullptr, nullptr, {}}
};

// An attribute that is still behind a flag. The flag is checked before the entry is offered, so an attribute whose
// flag is off is simply not a known attribute.
struct FlaggedAttributeEntry
{
    AttributeEntry entry;
    Luau::FValue<bool>* flag;
};

// Luwu: upstream holds the flag in a `std::pair<AttributeEntry, Luau::FValue<bool>&>`. Built as C++20 (GCC 16's default,
// which `cxx_std_17` doesn't override), GCC 16 never initializes the first entry of that array, so the parser read a null
// name and crashed on any attribute. A plain struct with a pointer is initialized either way.
FlaggedAttributeEntry kFlaggedAttributeEntries[] = {
    {{"noinline",
      AstAttr::Type::Noinline,
      AstAttr::Context::InlinableFunction,
      "a local function, a const function, a class method or a function expression",
      nullptr,
      {}},
     &FFlag::LuwuNoinlineAttribute},
    // Luwu user-defined refinements: parsed by parseTruthyAttribute, since its second argument is a type
    {{"truthy", AstAttr::Type::Truthy, AstAttr::Context::AnyFunction, "functions", nullptr, {}}, &FFlag::DebugLuwuUserDefinedRefinements},
    {{"inline",
      AstAttr::Type::Inline,
      AstAttr::Context::InlinableFunction,
      "a local function, a const function, a class method or a function expression",
      nullptr,
      inlineArgsValidator,
      "(\"why this function should be inlined\")"},
     &FFlag::DebugLuwuEncourageInline},
};

std::vector<AttributeInfo> getKnownAttributes()
{
    std::vector<AttributeInfo> result;

    for (int i = 0; kAttributeEntries[i].name; ++i)
    {
        const AttributeEntry& entry = kAttributeEntries[i];
        result.push_back(AttributeInfo{entry.name, entry.type, entry.allowedContexts, entry.argumentFields, entry.requiredArguments});
    }

    for (const auto& entry : kFlaggedAttributeEntries)
    {
        if (*entry.flag)
            result.push_back(
                AttributeInfo{entry.entry.name, entry.entry.type, entry.entry.allowedContexts, entry.entry.argumentFields, entry.entry.requiredArguments}
            );
    }

    return result;
}

// The one place an attribute name is resolved to its registration; returns nullptr for a name that
// isn't a known attribute, or one whose flag is off.
static const AttributeEntry* findAttributeEntry(const char* attributeName)
{
    for (int i = 0; kAttributeEntries[i].name; ++i)
    {
        if (strcmp(attributeName, kAttributeEntries[i].name) == 0)
            return &kAttributeEntries[i];
    }

    for (const auto& entry : kFlaggedAttributeEntries)
    {
        if (*entry.flag && strcmp(attributeName, entry.entry.name) == 0)
            return &entry.entry;
    }

    return nullptr;
}

ParseError::ParseError(const Location& location, std::string message)
    : location(location)
    , message(std::move(message))
{
}

const char* ParseError::what() const throw()
{
    return message.c_str();
}

const Location& ParseError::getLocation() const
{
    return location;
}

const std::string& ParseError::getMessage() const
{
    return message;
}

const std::optional<ParseError::Note>& ParseError::getNote() const
{
    return note;
}

void ParseError::setNote(const Location& noteLocation, std::string noteMessage)
{
    note = Note{noteLocation, std::move(noteMessage)};
}

bool ParseError::Fix::operator==(const Fix& rhs) const
{
    return title == rhs.title && range == rhs.range && replacement == rhs.replacement;
}

const std::vector<ParseError::Fix>& ParseError::getFixes() const
{
    return fixes;
}

void ParseError::addFix(Fix fix)
{
    fixes.push_back(std::move(fix));
}

// LUAU_NOINLINE is used to limit the stack cost of this function due to std::string object / exception plumbing
LUAU_NOINLINE void ParseError::raise(const Location& location, const char* format, ...)
{
    va_list args;
    va_start(args, format);
    std::string message = vformat(format, args);
    va_end(args);

    throw ParseError(location, message);
}

ParseErrors::ParseErrors(std::vector<ParseError> errors)
    : errors(std::move(errors))
{
    LUAU_ASSERT(!this->errors.empty());

    if (this->errors.size() == 1)
        message = this->errors.front().what();
    else
        message = format("%d parse errors", int(this->errors.size()));
}

const char* ParseErrors::what() const throw()
{
    return message.c_str();
}

const std::vector<ParseError>& ParseErrors::getErrors() const
{
    return errors;
}

template<typename T>
TempVector<T>::TempVector(std::vector<T>& storage)
    : storage(storage)
    , offset(storage.size())
    , size_(0)
{
}

template<typename T>
TempVector<T>::~TempVector()
{
    LUAU_ASSERT(storage.size() == offset + size_);
    storage.erase(storage.begin() + offset, storage.end());
}

template<typename T>
const T& TempVector<T>::operator[](size_t index) const
{
    LUAU_ASSERT(index < size_);
    return storage[offset + index];
}

template<typename T>
const T& TempVector<T>::front() const
{
    LUAU_ASSERT(size_ > 0);
    return storage[offset];
}

template<typename T>
const T& TempVector<T>::back() const
{
    LUAU_ASSERT(size_ > 0);
    return storage.back();
}

template<typename T>
bool TempVector<T>::empty() const
{
    return size_ == 0;
}

template<typename T>
size_t TempVector<T>::size() const
{
    return size_;
}

template<typename T>
void TempVector<T>::push_back(const T& item)
{
    LUAU_ASSERT(storage.size() == offset + size_);
    storage.push_back(item);
    size_++;
}

static bool shouldParseTypePack(Lexer& lexer)
{
    if (lexer.current().type == Lexeme::Dot3)
        return true;
    else if (lexer.current().type == Lexeme::Name && lexer.lookahead().type == Lexeme::Dot3)
        return true;

    return false;
}

// Luwu: the most `end`s a file with errors is parsed again without (see Parser::parse)
constexpr size_t kMaxExtraEndRetries = 3;

// Luwu Destructuring (rfcs/destructuring.md): the longest code the error for a `.{ * }` quotes
constexpr size_t kGlobSubjectLimit = 60;
constexpr size_t kGlobDeclarationLimit = 120;

// Luwu: one parse of `buffer`, with `extraEnd` skipped as an extra `end` when set. The `end`s that may be extra are
// written to `extraEndSuspects`.
ParseResult Parser::parseOnce(
    const char* buffer,
    size_t bufferSize,
    AstNameTable& names,
    Allocator& allocator,
    const ParseOptions& options,
    std::optional<Location> extraEnd,
    std::vector<Location>* extraEndSuspects
)
{
    Parser p(buffer, bufferSize, names, allocator, options);
    p.extraEnd = extraEnd;

    try
    {
        AstStatBlock* root = p.parseChunk();

        // Luwu: a stray `end` after an if-else or `do` expression closed a block early, so the rest of the file parsed
        // in the wrong blocks or not at all. Parse it again with that `end` skipped, which reports it where it is.
        if (p.blamedStrayEnd)
        {
            Parser retry(buffer, bufferSize, names, allocator, options);
            retry.skippedStrayEnd = p.blamedStrayEnd;
            retry.extraEnd = extraEnd;
            return finishParse(retry, retry.parseChunk(), buffer, bufferSize);
        }

        if (extraEndSuspects)
            *extraEndSuspects = std::move(p.extraEndSuspects);
        return finishParse(p, root, buffer, bufferSize);
    }
    catch (ParseError& err)
    {
        // when catching a fatal error, append it to the list of non-fatal errors and return
        p.parseErrors.push_back(err);

        return ParseResult{nullptr, 0, {}, p.parseErrors, {}, std::move(p.cstNodeMap)};
    }
}

ParseResult Parser::finishParse(Parser& p, AstStatBlock* root, const char* buffer, size_t bufferSize)
{
    if (p.options.luwon)
        checkLuwonSyntax(root, p.parseErrors);

    if (!p.globs.empty())
        p.useCamelCaseInGlobs(root);

    size_t lines = p.lexer.current().location.end.line + (bufferSize > 0 && buffer[bufferSize - 1] != '\n');

    return ParseResult{root, lines, std::move(p.hotcomments), std::move(p.parseErrors), std::move(p.commentLocations), std::move(p.cstNodeMap)};
}

// Luwu: an extra `end` closes the block around it early, and everything after it fails to parse up to the end of the
// file. Upstream reports those errors. When a file has errors and an `end` looked extra while parsing (noteEndClosing),
// Luwu parses it again without that `end` and keeps that parse unless it has more errors. Skipping an `end` that was
// needed leaves its block unclosed, which adds an error, so code without errors keeps its parse however it's indented.
// Luwu Unicode (rfcs/utf8-source.md): a byte in a Luwu module that isn't part of a UTF-8 character
static const char* const kInvalidUtf8SourceError =
    "Byte 0x%02x isn't part of a UTF-8 character; Luwu code is UTF-8 text, so write a byte that isn't text as an escape like "
    "'\\%u' in a string, or use a .luau file";

// Luwu Unicode (rfcs/utf8-source.md): where the byte at `offset` of `buffer` is
static Location locationOfOffset(const char* buffer, size_t offset)
{
    unsigned int line = 0;
    size_t lineStart = 0;
    for (size_t i = 0; i < offset; i++)
    {
        if (buffer[i] == '\n')
        {
            line++;
            lineStart = i + 1;
        }
    }
    Position position{line, unsigned(offset - lineStart)};
    return Location(position, Position{line, position.column + 1});
}

ParseResult Parser::parse(const char* buffer, size_t bufferSize, AstNameTable& names, Allocator& allocator, ParseOptions options)
{
    LUAU_TIMETRACE_SCOPE("Parser::parse", "Parser");

    std::vector<Location> suspects;
    ParseResult result = parseOnce(buffer, bufferSize, names, allocator, options, std::nullopt, &suspects);

    for (size_t i = 0; i < suspects.size() && i < kMaxExtraEndRetries && !result.errors.empty(); i++)
    {
        ParseResult recovered = parseOnce(buffer, bufferSize, names, allocator, options, suspects[i], nullptr);

        // Luwu: a budget stop ends the retries, and the stop is the error to report
        if (options.budget && options.budget->stopped)
        {
            result = std::move(recovered);
            break;
        }

        bool noMoreErrors = recovered.root && recovered.errors.size() <= result.errors.size();
        if (noMoreErrors)
            result = std::move(recovered);
    }

    // Luwu Unicode (rfcs/utf8-source.md): a Luwu module is UTF-8 text. A Luau or Lua module can hold any bytes, which
    // Roblox code relies on.
    if (FFlag::DebugLuwuUnicodeIdentifiers && options.language == Language::Luwu)
    {
        size_t invalid = Unicode::findInvalidUtf8(buffer, bufferSize);
        if (invalid != bufferSize)
        {
            unsigned byte = (unsigned char)buffer[invalid];
            result.errors.insert(result.errors.begin(), ParseError(locationOfOffset(buffer, invalid), format(kInvalidUtf8SourceError, byte, byte)));
        }
    }

    return result;
}

template<typename Node, typename F>
ParseNodeResult<Node> Parser::runParse(const char* buffer, size_t bufferSize, AstNameTable& names, Allocator& allocator, ParseOptions options, F f)
{
    LUAU_TIMETRACE_SCOPE("Parser::parse", "Parser");

    Parser p(buffer, bufferSize, names, allocator, options);

    try
    {
        Node* expr = f(p);
        size_t lines = p.lexer.current().location.end.line + (bufferSize > 0 && buffer[bufferSize - 1] != '\n');

        Lexeme eof = p.lexer.next();
        if (eof.type != Lexeme::Eof)
        {
            expr = nullptr;
            p.parseErrors.emplace_back(eof.location, "Expected end of file");
        }

        return ParseNodeResult<Node>{
            expr, lines, std::move(p.hotcomments), std::move(p.parseErrors), std::move(p.commentLocations), std::move(p.cstNodeMap)
        };
    }
    catch (ParseError& err)
    {
        // when catching a fatal error, append it to the list of non-fatal errors and return
        p.parseErrors.push_back(err);

        return ParseNodeResult<Node>{nullptr, 0, {}, p.parseErrors, {}, std::move(p.cstNodeMap)};
    }
}

ParseNodeResult<AstExpr> Parser::parseExpr(const char* buffer, size_t bufferSize, AstNameTable& names, Allocator& allocator, ParseOptions options)
{
    return Parser::runParse<AstExpr>(
        buffer,
        bufferSize,
        names,
        allocator,
        std::move(options),
        [](auto&& parser)
        {
            return parser.parseExpr();
        }
    );
}

ParseNodeResult<AstType> Parser::parseType(const char* buffer, size_t bufferSize, AstNameTable& names, Allocator& allocator, ParseOptions options)
{
    return Parser::runParse<AstType>(
        buffer,
        bufferSize,
        names,
        allocator,
        std::move(options),
        [](auto&& parser)
        {
            return parser.parseType();
        }
    );
}

Parser::Parser(const char* buffer, size_t bufferSize, AstNameTable& names, Allocator& allocator, const ParseOptions& options)
    : options(options)
    , lexer(buffer, bufferSize, names, options.parseFragment ? options.parseFragment->resumePosition : Position(0, 0))
    , allocator(allocator)
    , names(names)
    , recursionCounter(0)
    , nestedDeclarationDepth(0)
    , endMismatchSuspect(Lexeme(Location(), Lexeme::Eof))
    , localMap(AstName())
    , declaredExportBindings(AstName())
    , cstNodeMap(nullptr)
{
    Function top;
    top.vararg = true;

    functionStack.reserve(8);
    functionStack.push_back(top);

    nameSelf = names.getOrAdd("self");
    nameSelfClass = names.getOrAdd("Self");
    nameOf = names.getOrAdd("of");
    nameIt = names.getOrAdd("it");
    nameClass = names.getOrAdd("class");
    nameType = names.getOrAdd("type");
    nameIsinstance = names.getOrAdd("isinstance");
    nameImplements = names.getOrAdd("implements");
    nameMatched = names.getOrAdd(kMatchedLocalName);
    nameOk = names.getOrAdd("Ok");
    nameErr = names.getOrAdd("Err");
    nameValue = names.getOrAdd("value");
    nameErrorField = names.getOrAdd("error");
    nameNone = names.getOrAdd("none");
    nameNoneGlobal = names.getOrAdd("None");
    nameBundle = names.getOrAdd("bundle");
    const char* const bundleClasses[] = {
        "Bundle0", "Bundle1", "Bundle2", "Bundle3", "Bundle4", "Bundle5", "Bundle6",
    };
    for (size_t size = 0; size < kFixedBundleSizes; size++)
        nameBundleClasses[size] = names.getOrAdd(bundleClasses[size]);
    nameBigBundle = names.getOrAdd("BigBundle");
    nameBundlePack = names.getOrAdd("pack");
    nameBundleSub = names.getOrAdd("sub");
    nameUnknown = names.getOrAdd("unknown");
    nameErrorFunction = names.getOrAdd("error");
    nameTypeof = names.getOrAdd("typeof");
    nameContinue = names.getOrAdd("continue");
    nameNumber = names.getOrAdd("number");
    nameAny = names.getOrAdd("any");
    nameError = names.getOrAdd(kParseNameError);
    nameDestructured = names.getOrAdd(kDestructuredLocalName);
    nameNil = names.getOrAdd("nil"); // nil is a reserved keyword
    nameTrait = names.getOrAdd("trait");

    matchRecoveryStopOnToken.assign(Lexeme::Type::Reserved_END, 0);
    matchRecoveryStopOnToken[Lexeme::Type::Eof] = 1;

    // required for lookahead() to work across a comment boundary and for nextLexeme() to work when captureComments is false
    lexer.setSkipComments(true);
    lexer.setUnicodeNames(FFlag::DebugLuwuUnicodeIdentifiers);

    // read first lexeme (any hot comments get .header = true)
    LUAU_ASSERT(hotcommentHeader);
    nextLexeme();

    // Luwu: the budget only counts lexemes read inside the parse's try block, where a stop can be caught
    lexer.setBudget(options.budget);

    // all hot comments parsed after the first non-comment lexeme are special in that they don't affect type checking / linting mode
    hotcommentHeader = false;

    // preallocate some buffers that are very likely to grow anyway; this works around std::vector's inefficient growth policy for small arrays
    localStack.reserve(16);
    scratchStat.reserve(16);
    scratchExpr.reserve(16);
    scratchLocal.reserve(16);
    scratchBinding.reserve(16);

    if (options.parseFragment)
    {
        localMap = options.parseFragment->localMap;
        localStack = options.parseFragment->localStack;
    }
}

bool Parser::blockFollow(const Lexeme& l)
{
    return l.type == Lexeme::Eof || l.type == Lexeme::ReservedElse || l.type == Lexeme::ReservedElseif || l.type == Lexeme::ReservedEnd ||
           l.type == Lexeme::ReservedUntil;
}

AstStatBlock* Parser::parseChunk()
{
    nextBlockAllowsDeclarations = true;
    AstStatBlock* result = parseBlock();

    if (lexer.current().type != Lexeme::Eof && !reportEndAfterBodylessTag(result))
        reportLeftoverAtEndOfChunk();

    resolveOrContinues();

    reportPatternNamesOfLaterClasses();
    reportValuelessExports(result);
    reportExportedClassNames();

    if (traitsEnabled())
        checkTraitsDeclaredBeforeUse(result);

    return result;
}

// Luwu: the chunk ended before the file did. An `end` noted after an if-else or `do` expression (noteStrayEnd) closed
// an enclosing block early, leaving that block's own `end` (or `else`, `elseif`, `until`) over: blame the stray `end`,
// or stay quiet when its error was already reported.
void Parser::reportLeftoverAtEndOfChunk()
{
    if (blockFollow(lexer.current()) && !strayEnds.empty())
    {
        for (const StrayEnd& stray : strayEnds)
        {
            if (stray.reported)
                return;
        }

        const StrayEnd& stray = strayEnds.front();
        report(stray.location, "%s", stray.message);
        blamedStrayEnd = stray.location;
        return;
    }

    expectAndConsumeFail(Lexeme::Eof, nullptr);
}

bool Parser::reportEndAfterBodylessTag(AstStatBlock* chunk)
{
    if (lexer.current().type != Lexeme::ReservedEnd)
        return false;

    // The functions between the tag and the `end` are what it was meant to hold
    size_t functions = 0;
    for (size_t i = chunk->body.size; i > 0; i--)
    {
        AstStat* stat = chunk->body.data[i - 1];
        if (stat->is<AstStatFunction>())
        {
            functions++;
            continue;
        }

        AstStatClass* tag = stat->as<AstStatClass>();
        bool hasNoBody = tag && (tag->tagKind == AstTagKind::Bodyless || tag->tagKind == AstTagKind::OneValue);
        if (!hasNoBody)
            return false;

        const char* name = tag->name->name.value;
        Location beforeName(tag->name->location.begin, tag->name->location.begin);
        if (functions == 0)
        {
            report(lexer.current().location, "Remove this 'end' for a tag, or write 'tag class %s' for a class that creates tags", name);
            addEditToReported(lexer.current().location, lexer.current().location, "");
        }
        else
        {
            report(beforeName, "Write 'tag class %s' here to give the tag class a body and functions", name);
            addEditToReported(beforeName, beforeName, "class ");
        }

        nextLexeme();
        return true;
    }

    return false;
}

// Luwu Traits (rfcs/classes/traits.md): a class reads its traits when its statement runs, so a trait declared further down
// the chunk is nil there. The same goes for the traits those traits need: implementing the class resolves their
// `needs`. Its name in the `implements` list parsed as a global, which would fail at runtime. Classes and traits are only
// declared at the top level, so the whole chunk says whether that global is really a later trait.
void Parser::checkTraitsDeclaredBeforeUse(AstStatBlock* chunk)
{
    // Luwu Nested Declarations (rfcs/nested-declarations.md): nested classes and traits run in the order they're written too
    std::vector<const AstStatClass*> declarations;
    for (AstStat* stat : chunk->body)
    {
        if (const AstStatClass* decl = stat->as<AstStatClass>())
            declarations.push_back(decl);
    }
    for (size_t i = 0; i < declarations.size(); ++i)
    {
        for (const AstClassNestedDeclaration& nested : declarations[i]->nestedDeclarations)
        {
            if (nested.classDecl)
                declarations.push_back(nested.classDecl);
        }
    }

    // by qualified name, `Status.Markers`
    std::unordered_map<std::string, const AstStatClass*> traits;
    for (const AstStatClass* decl : declarations)
    {
        if (decl->isTrait)
            traits.emplace(decl->name->name.value, decl);
    }

    // A trait of the chunk a reference names. One declared above it is a local by then, and one below a global.
    auto chunkTrait = [&](AstExpr* expr) -> const AstStatClass*
    {
        std::optional<std::string> name = classRefName(expr);
        auto trait = name ? traits.find(*name) : traits.end();
        return trait != traits.end() ? trait->second : nullptr;
    };

    // `class Cat` or `trait B`, which the error and its note span
    auto header = [](const AstStatClass* decl)
    {
        return Location(decl->location.begin, decl->name->location.end);
    };

    // The error goes on the class and a note on the trait to move it below
    auto reportOrder = [&](const AstStatClass* cls, const AstStatClass* trait, const AstStatClass* neededBy)
    {
        std::string note = format("Move '%s' below this trait", cls->name->name.value);
        unsigned line = trait->location.begin.line + 1;

        if (neededBy)
            reportWithNote(
                header(cls),
                header(trait),
                note,
                "Move this class below trait '%s' (line %u): class '%s' relies on '%s' (needed by trait '%s') being fully initialized "
                "before its declaration",
                trait->name->name.value,
                line,
                cls->name->name.value,
                trait->name->name.value,
                neededBy->name->name.value
            );
        else
            reportWithNote(
                header(cls),
                header(trait),
                note,
                "Move this class below trait '%s' (line %u): class '%s' relies on '%s' being fully initialized before its declaration",
                trait->name->name.value,
                line,
                cls->name->name.value,
                trait->name->name.value
            );
    };

    for (const AstStatClass* cls : declarations)
    {
        if (cls->isTrait)
            continue;

        for (const AstClassTraitRef& ref : cls->implements)
        {
            const AstStatClass* listed = chunkTrait(ref.trait);
            if (!listed)
                continue;

            if (listed->location.begin > cls->location.begin)
            {
                reportOrder(cls, listed, nullptr);
                continue;
            }

            // The traits the listed one needs, directly or through others, are implemented with it. Each is reported once.
            std::vector<const AstStatClass*> pending{listed};
            DenseHashSet<const AstStatClass*> visited{nullptr};
            while (!pending.empty())
            {
                const AstStatClass* trait = pending.back();
                pending.pop_back();

                for (const AstClassTraitRef& needed : trait->needs)
                {
                    const AstStatClass* neededTrait = chunkTrait(needed.trait);
                    if (!neededTrait || visited.contains(neededTrait))
                        continue;

                    visited.insert(neededTrait);
                    pending.push_back(neededTrait);

                    if (neededTrait->location.begin > cls->location.begin)
                        reportOrder(cls, neededTrait, trait);
                }
            }
        }
    }
}

// chunk ::= {stat [`;']} [laststat [`;']]
// block ::= chunk
AstStatBlock* Parser::parseBlock()
{
    unsigned int localsBegin = saveLocals();

    AstStatBlock* result = parseBlockNoScope();

    restoreLocals(localsBegin);

    return result;
}

static bool isStatLast(AstStat* stat)
{
    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): `give` ends its block like `return`
    return stat->is<AstStatBreak>() || stat->is<AstStatContinue>() || stat->is<AstStatReturn>() || stat->is<AstStatGive>();
}

// Luwu: the `end` about to close the block that `openerBegin` opens looks extra when it's indented past the opener and
// the next line continues at the block's indent: it most likely closes the block early. Parser::parse tries the file
// again without it if the file has errors.
void Parser::noteEndClosing(const Position& openerBegin)
{
    const Location& end = lexer.current().location;
    bool indentedPastOpener = end.begin.line > openerBegin.line && end.begin.column > openerBegin.column;
    if (!indentedPastOpener || extraEnd || extraEndSuspects.size() >= kMaxExtraEndRetries)
        return;

    Lexeme next = lexer.lookahead();
    bool blockContinues = next.location.begin.line > end.end.line && next.location.begin.column > openerBegin.column && !blockFollow(next);
    if (blockContinues)
        extraEndSuspects.push_back(end);
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): a nested class closed by an `end` indented less than it is has
// probably taken the enclosing declaration's `end`
void Parser::noteDedentedClassEnd(const Location& classStart, const Location& header, AstName name)
{
    const Location& end = lexer.current().location;
    bool dedented = end.begin.line > classStart.begin.line && end.begin.column < classStart.begin.column;
    if (nestedDeclarationDepth > 0 && dedented)
        dedentedClassEnd = DedentedClassEnd{header, name, end.begin};
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): reports a missing `end` at the nested class that took the one
// lined up with the declaration starting at `outerStart`. False when no nested class did.
bool Parser::reportDedentedClassEnd(const Location& outerStart, const char* outerKind, const Location& outerKeyword)
{
    bool takenFromOuter = dedentedClassEnd && dedentedClassEnd->header.begin.line > outerStart.begin.line &&
                          dedentedClassEnd->end.column == outerStart.begin.column;
    if (!takenFromOuter)
        return false;

    report(
        dedentedClassEnd->header,
        "Expected 'end' (to close '%s'); the 'end' at line %d lines up with '%s' at line %d",
        dedentedClassEnd->name.value,
        dedentedClassEnd->end.line + 1,
        outerKind,
        outerKeyword.begin.line + 1
    );
    dedentedClassEnd.reset();
    return true;
}

// Luwu: in a recovery parse (Parser::parse), reports and skips the `end` marked as extra
void Parser::skipExtraEnd()
{
    bool atExtraEnd = extraEnd && lexer.current().type == Lexeme::ReservedEnd && lexer.current().location == *extraEnd;
    if (!atExtraEnd)
        return;

    report(*extraEnd, "This extra 'end' doesn't close a function or statement; remove it and see if syntax errors persist");
    addEditToReported(*extraEnd, *extraEnd, "");
    nextLexeme();
}

// Luwu: whether the block being parsed ends at the current token, past an `end` skipped as extra
bool Parser::blockEnds()
{
    skipExtraEnd();
    return blockFollow(lexer.current());
}

// Luwu: whether the class body being parsed ends at the current token, past an `end` skipped as extra
bool Parser::classBodyEnds()
{
    skipExtraEnd();
    return lexer.current().type == Lexeme::ReservedEnd || lexer.current().type == Lexeme::Eof;
}

AstStatBlock* Parser::parseBlockNoScope(bool doExprBody)
{
    TempVector<AstStat*> body(scratchStat);

    bool outerDoExprTopLevel = doExprTopLevel;
    doExprTopLevel = doExprBody;

    bool outerBlockAllowsDeclarations = blockAllowsDeclarations;
    blockAllowsDeclarations = nextBlockAllowsDeclarations;
    nextBlockAllowsDeclarations = false;

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a `match` statement's arm ends where the next one starts
    bool matchArm = nextBlockIsMatchArm;
    bool outerInArmBeforeAnother = inArmBeforeAnother;
    inArmBeforeAnother = matchArm && !nextBlockIsElseArm;
    nextBlockIsMatchArm = false;
    nextBlockIsElseArm = false;

    const Position prevPosition = lexer.previousLocation().end;

    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): no statement starts with a closing bracket, `,` or `then`, so inside
    // a `do` expression one belongs to the code around the expression. A nested block still missing its `end` stops
    // there too.
    bool inDoExpr = doExprBody || functionStack.back().doExprDepth > 0;

    std::optional<Position> outerEnclosingBodyStart = enclosingBodyStart;
    enclosingBodyStart = recursionCounter == 0 ? std::nullopt : std::optional<Position>(statementStart);

    while (!blockEnds() && !(inDoExpr && doExprBodyFollow(lexer.current())) && !closesOpenBracket(lexer.current()) &&
           !(matchArm && (matchArmFollows() || catchArmFollows())))
    {
        unsigned int oldRecursionCount = recursionCounter;

        incrementRecursionCounter("block");

        Position outerStatementStart = statementStart;
        statementStart = lexer.current().location.begin;

        AstStat* stat = parseStat();

        // Luwu Guards (rfcs/control-flow/guards.md): `continue if x` isn't the block's last statement
        if (leaveGuardFollows(stat))
            stat = parseLeaveGuard(stat);

        statementStart = outerStatementStart;
        recursionCounter = oldRecursionCount;

        // Luwu Destructuring (rfcs/destructuring.md): a trailing `;` belongs to the last statement a
        // destructuring declaration desugared to.
        AstStat* last = pendingStatements.empty() ? stat : pendingStatements.back();

        if (lexer.current().type == ';')
        {
            nextLexeme();
            last->hasSemicolon = true;
            last->location.end = lexer.previousLocation().end;
        }

        body.push_back(stat);

        for (AstStat* desugared : pendingStatements)
            body.push_back(desugared);
        pendingStatements.clear();

        if (isStatLast(stat))
            break;
    }

    blockAllowsDeclarations = outerBlockAllowsDeclarations;
    doExprTopLevel = outerDoExprTopLevel;
    enclosingBodyStart = outerEnclosingBodyStart;
    inArmBeforeAnother = outerInArmBeforeAnother;

    const Location location = Location(prevPosition, lexer.current().location.begin);

    return allocator.alloc<AstStatBlock>(location, copy(body));
}

// Luwu Classes (rfcs/classes): the grammar below adds classStatement (see parseClassStat).
// stat ::=
// varlist `=' explist |
// functioncall |
// do block end |
// while exp do block end |
// repeat block until exp |
// if exp then block {elseif exp then block} [else block] end |
// for binding `=' exp `,' exp [`,' exp] do block end |
// for namelist in explist do block end |
// function funcname funcbody |
// attributes function funcname funcbody |
// local function Name funcbody |
// local attributes function Name funcbody |
// local namelist [`=' explist] |
// classStatement
// laststat ::= return [explist] | break
AstStat* Parser::parseStat()
{
    // Luwu Attributes (rfcs/attributes-for-types-variables-fields-classes.md): `--@[...]` comments over a statement
    // are its attributes. parseAttributeStat takes them itself when the statement also has written ones.
    AstArray<AstAttr*> commentAttributes{nullptr, 0};
    if (!attributeLexemeFollows())
        commentAttributes = takeCommentAttributes(AstAttr::Context::Statement);

    // guess the type from the token type
    switch (lexer.current().type)
    {
    case Lexeme::ReservedIf:
        return parseAttributedIf(commentAttributes);
    case Lexeme::ReservedWhile:
        reportStatementAttributes(commentAttributes);
        return parseWhile();
    case Lexeme::ReservedDo:
        reportStatementAttributes(commentAttributes);
        return parseDo();
    case Lexeme::ReservedFor:
        reportStatementAttributes(commentAttributes);
        return parseFor();
    case Lexeme::ReservedRepeat:
        reportStatementAttributes(commentAttributes);
        return parseRepeat();
    case Lexeme::ReservedFunction:
        validateAttributeContexts(commentAttributes, AstAttr::Context::Function);
        return parseFunctionStat(commentAttributes);
    case Lexeme::ReservedLocal:
    {
        Location start = lexer.current().location;
        return parseLocal(start, start, commentAttributes, false);
    }
    case Lexeme::ReservedReturn:
        return parseAttributedReturn(commentAttributes);
    case Lexeme::ReservedBreak:
        reportStatementAttributes(commentAttributes);
        return parseBreak();
    case Lexeme::Attribute:
    case Lexeme::AttributeOpen:
        return parseAttributeStat();
    default:;
    }

    Location start = lexer.current().location;

    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): inside a `do` expression, `give` and `continue` are hard keywords,
    // decided on the token. Parsing a primary expression first, as for contextual keywords, would read
    // `give (f)(x)` or `continue` followed by a line starting with `(` as a call.
    if (functionStack.back().doExprDepth > 0 && lexer.current().type == Lexeme::Name)
    {
        AstName keyword(lexer.current().name);

        if (keyword == "give")
            return parseGive();

        if (keyword == "continue")
        {
            nextLexeme();
            return parseContinue(start);
        }
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `match` with arms where a statement goes
    if (matchExpressionFollows() || matchStatementFollows())
        return parseAttributedMatch(commentAttributes);

    // Luwu try expressions: a statement that starts with a `try` expression, such as `try e` with arms whose bodies are blocks
    if (matchExpressionsAvailable() && tryExpressionFollows())
        return parseTryStat();

    // Luwu Destructuring (rfcs/destructuring.md): `.{x} = t` with no `local`/`const`. Parsed as a `local` so the
    // rest of the file still sees its names.
    if (destructurePatternFollows())
    {
        reportDestructuringNeedsKeyword(start);
        return parseDestructuring(start, start, /* isConst= */ false);
    }

    // we need to disambiguate a few cases, primarily assignment (lvalue = ...) vs statements-that-are calls
    size_t errorsBeforeExpr = parseErrors.size();

    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): `#t > 0 or continue` and `not ok or return`. A token that can only
    // start a value starts one of those statements.
    if (FFlag::LuwuDoExpr && onlyStartsValue(lexer.current()))
        return parseOrLeaveStatement(parseExpr(), errorsBeforeExpr);

    AstExpr* expr = parsePrimaryExpr(/* asStatement= */ true);

    // Luwu Destructuring (rfcs/destructuring.md): `name.{x} = t` with no `local`/`const`, see parsePrimaryExpr.
    // `type .{A} = module` is a type destructuring (parseTypeDestructuring).
    AstName leading = getIdentifier(expr);

    // Luwu Destructuring (rfcs/destructuring.md): `export .{x, y} = v` is `export const .{x, y} = v`
    if (FFlag::LuauExportValueSyntax && destructurePatternFollows() && leading == "export")
        return parseExportValue(expr->location, expr->location, AstArray<AstAttr*>({nullptr, 0}));

    bool destructuringWithoutKeyword = destructurePatternFollows() && leading != "const" && leading != "type";
    if (destructuringWithoutKeyword)
    {
        reportDestructuringNeedsKeyword(expr->location);
        return parseDestructuring(start, start, /* isConst= */ false, Name(getIdentifier(expr), expr->location));
    }

    // Luwu Push and Pop Operators (rfcs/push-pop-operators.md), `<-` syntax: `x <- y` is a comparison as an expression,
    // which can't be a statement, so as a statement it's someone reaching for a push or a pop
    if (FFlag::DebugLuwuPoperators && !expr->is<AstExprError>() && popFollows())
        return parseMistakenPushArrow(expr);

    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): `x or return v`, `f() or continue` and the like as statements. An
    // expression statement is otherwise always a call, so no Luau statement starts like this. A pattern counts too:
    // `r is Ok and return 1`.
    bool operatorFollows = !expr->is<AstExprError>() && (parseBinaryOp(lexer.current()) || patternFollows());
    if (operatorFollows)
        return parseOrLeaveStatement(parseBinaryTail(expr, start, 0), errorsBeforeExpr);

    // `n ~` while `~=` is being typed: one incomplete statement, see parseOrLeaveStatement
    if (FFlag::LuwuDoExpr && !expr->is<AstExprError>() && lexer.current().type == '~')
        return parseOrLeaveStatement(expr, errorsBeforeExpr);

    // Luwu Push and Pop Operators (rfcs/push-pop-operators.md): `t() <+ x` pushes to a call, which parsePush reports.
    // Luwu ok operators: `f() ? v` is one statement, handled with `x ? v` below
    if (expr->is<AstExprCall>() && lexer.current().type != Lexeme::Push && !okCoalesceFollows())
    {
        reportStatementAttributes(commentAttributes);
        return allocator.alloc<AstStatExpr>(expr->location, expr);
    }

    // if the next token is , or =, it's an assignment (, means it's an assignment with multiple variables)
    if (lexer.current().type == ',' || lexer.current().type == '=')
    {
        validateAttributeContexts(commentAttributes, AstAttr::Context::Assignment);

        AstStat* node = parseAssignment(expr);
        if (AstStatAssign* assign = node->as<AstStatAssign>())
            assign->attributes = commentAttributes;
        return node;
    }

    // Luwu ok operators: `x ?= v`, and a chain that ends in a call, `file?:close()`
    if (okAssignFollows())
    {
        reportStatementAttributes(commentAttributes);
        return parseOkAssign(expr);
    }

    AstExprOkChain* chain = expr->as<AstExprOkChain>();
    if (chain && chain->expr->is<AstExprCall>())
    {
        reportStatementAttributes(commentAttributes);
        return allocator.alloc<AstStatExpr>(expr->location, expr);
    }

    // Luwu ok operators: `n ?` while `?=` is being typed, or `a ? b` as a statement. The `?` and a value after it on its
    // line belong to this incomplete statement instead of starting the next one.
    if (!expr->is<AstExprError>() && okCoalesceFollows())
    {
        Location question = lexer.current().location;
        Position opPosition = question.begin;
        unsigned int line = opPosition.line;
        nextLexeme();
        reportOkFallbackSpacing(question);

        // `x ? return v`, `x ? continue` and `x ? case ...` as statements
        if (okLeaveFollows() || okArmFollows())
            return parseOrLeaveStatement(parseOkRight(expr->location, expr, opPosition), errorsBeforeExpr);

        bool valueFollows = lexer.current().location.begin.line == line && !blockFollow(lexer.current()) && lexer.current().type != ';';
        if (valueFollows)
        {
            AstExpr* right = parseExpr();
            expr = allocator.alloc<AstExprOkCoalesce>(Location(expr->location, right->location), expr, right, opPosition);
        }
    }

    // if the next token is a compound assignment operator, it's a compound assignment (these don't support multiple variables)
    if (std::optional<AstExprBinary::Op> op = parseCompoundOp(lexer.current()))
    {
        reportStatementAttributes(commentAttributes);
        return parseCompoundAssignment(expr, *op);
    }

    if (lexer.current().type == Lexeme::Push)
        return parsePush(expr);

    // we know this isn't a call or an assignment; therefore it must be a context-sensitive keyword such as `type` or `continue`
    AstName ident = getIdentifier(expr);

    if (ident == "type")
    {
        if (lexer.current().type == Lexeme::ReservedFunction)
            reportStatementAttributes(commentAttributes);
        else
            validateAttributeContexts(commentAttributes, AstAttr::Context::TypeAlias);

        return parseTypeAlias(expr->location, /* exported= */ false, expr->location.begin, expr->location, commentAttributes);
    }

    if (ident == "class")
    {
        if (FFlag::LuwuClasses && startsClassType())
            return parseClassType(start, expr->location, /* exported= */ false);
        if (FFlag::LuwuClasses)
        {
            validateAttributeContexts(commentAttributes, AstAttr::Context::Class);
            return parseClassStat(start, /*exported*/ false, start, commentAttributes);
        }

        // Without the feature, `class` is an ordinary identifier, so only diagnose the shape a class
        // declaration actually has (`class Name`); anything else is someone's variable named `class`.
        if (lexer.current().type == Lexeme::Name)
            return reportLuwuFeatureStat(expr->location, copy({expr}), kClassesFeature);
    }

    // Luwu Classes (rfcs/classes): upstream Luau's `open class Name`
    if (ident == "open" && classFollowsOpen(expr->location))
    {
        validateAttributeContexts(commentAttributes, AstAttr::Context::Class);
        Location classKeywordLocation = lexer.current().location;
        nextLexeme();
        return reportOpenClass(expr->location, parseClassStat(start, /* exported= */ false, classKeywordLocation, commentAttributes));
    }

    // Luwu Traits (rfcs/classes/traits.md): `trait Name`. Like `class`, `trait` is only a keyword where a declaration starts,
    // so a variable named `trait` keeps working.
    // Luwu Declare Statements (rfcs/declare-statements.md): `trait type Name`, a trait's type with no value
    if (ident == "trait" && traitsEnabled() && startsClassType())
        return parseClassType(start, expr->location, /* exported= */ false, /* isTrait= */ true);
    if (ident == "trait" && traitsEnabled() && lexer.current().type == Lexeme::Name)
        return parseClassStat(start, /* exported= */ false, start, {nullptr, 0}, /* declared= */ false, /* isTrait= */ true);
    // Luwu Enums (rfcs/nested-declarations.md): `enum type Name`
    if (ident == "enum" && traitsEnabled() && startsClassType())
        return parseClassType(start, expr->location, /* exported= */ false, /* isTrait= */ true, /* isEnum= */ true);
    // Luwu Enums (rfcs/nested-declarations.md): `enum Name`. No statement starts with a name followed by another, so a
    // variable named `enum` keeps working.
    if (ident == "enum" && traitsEnabled() && lexer.current().type == Lexeme::Name)
        return parseClassStat(
            start, /* exported= */ false, start, commentAttributes, /* declared= */ false, /* isTrait= */ true, AstTagKind::None, nullptr, std::nullopt, /* isEnum= */ true
        );

    // Luwu Tags (rfcs/tags.md): `tag Name` and `tag class Name ... end`. `tag` is only a keyword where a declaration
    // starts, so a variable named `tag` keeps working.
    if (ident == "tag" && FFlag::LuwuClasses && lexer.current().type == Lexeme::Name)
        return parseTagStat(start, /* exported= */ false, start, commentAttributes);

    if (ident == "export")
    {
        // Luwu Classes (rfcs/classes): upstream Luau's `export open class Name`
        Lexeme open = lexer.current();
        bool exportsOpenClass = FFlag::LuwuClasses && open.type == Lexeme::Name && AstName(open.name) == "open" &&
                                lexer.lookahead().type == Lexeme::Name && AstName(lexer.lookahead().name) == "class" &&
                                lexer.lookahead().location.begin.line == open.location.end.line;
        if (exportsOpenClass)
        {
            nextLexeme();
            return reportOpenClass(open.location, parseExportValue(expr->location, expr->location, commentAttributes));
        }

        // Luwu Declare Statements (rfcs/declare-statements.md): `export declare extern type`, `export declare class`
        bool exportsDeclaration = FFlag::LuwuDeclareStatements && lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == "declare";
        if (exportsDeclaration)
        {
            Location declareLocation = lexer.current().location;
            nextLexeme();
            return parseDeclaration(declareLocation, AstArray<AstAttr*>({nullptr, 0}), expr->location);
        }

        // Luwu Declare Statements (rfcs/declare-statements.md): `export class type Name`
        bool exportsClassType = FFlag::LuwuClasses && lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == "class" &&
                                lexer.lookahead().type == Lexeme::Name && AstName(lexer.lookahead().name) == "type";
        if (exportsClassType)
        {
            Location classKeywordLocation = lexer.current().location;
            nextLexeme();
            if (startsClassType())
                return parseClassType(start, classKeywordLocation, /* exported= */ true);
            return parseClassStat(start, /*exported*/ true, classKeywordLocation);
        }

        // Luwu Traits (rfcs/classes/traits.md): `export trait type Name`. Luwu Enums (rfcs/nested-declarations.md): `export enum type Name`
        bool exportsEnumType = lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == "enum";
        bool exportsTraitType = traitsEnabled() && lexer.current().type == Lexeme::Name &&
                                (AstName(lexer.current().name) == "trait" || exportsEnumType) &&
                                lexer.lookahead().type == Lexeme::Name && AstName(lexer.lookahead().name) == "type";
        if (exportsTraitType)
        {
            Location traitKeywordLocation = lexer.current().location;
            nextLexeme();
            if (startsClassType())
                return parseClassType(start, traitKeywordLocation, /* exported= */ true, /* isTrait= */ true, exportsEnumType);
            return parseClassStat(
                start,
                /* exported= */ true,
                traitKeywordLocation,
                {nullptr, 0},
                /* declared= */ false,
                /* isTrait= */ true,
                AstTagKind::None,
                nullptr,
                std::nullopt,
                exportsEnumType
            );
        }

        if (FFlag::LuauExportValueSyntax)
        {
            Lexeme current = lexer.current();

            // Luwu Traits (rfcs/classes/traits.md): `export trait Name`. Luwu Enums (rfcs/nested-declarations.md): `export enum Name`
            bool exportsTrait = current.type == Lexeme::Name && (AstName(current.name) == "trait" || AstName(current.name) == "enum") &&
                                traitsEnabled() && lexer.lookahead().type == Lexeme::Name;

            if (current.type == Lexeme::ReservedLocal || current.type == Lexeme::ReservedFunction ||
                (current.type == Lexeme::Name && AstName(current.name) == "const") ||
                (current.type == Lexeme::Name && AstName(current.name) == "class") || exportsTrait)
            {
                // `export class` routes here with the classes feature off too, so that it reports the
                // feature being disabled rather than 'export' wanting an identifier.
                return parseExportValue(expr->location, expr->location, commentAttributes);
            }
            else if (current.type == Lexeme::Name && AstName(current.name) == "type")
            {
                validateAttributeContexts(commentAttributes, AstAttr::Context::TypeAlias);

                Position typeKeywordPosition = current.location.begin;
                Location typeKeywordLocation = current.location;
                nextLexeme();
                return parseTypeAlias(expr->location, /* exported= */ true, typeKeywordPosition, typeKeywordLocation, commentAttributes);
            }
            // Luwu: `export value = y` is `export const value = y`
            else if (current.type == Lexeme::Name)
            {
                return parseExportValue(expr->location, expr->location, AstArray<AstAttr*>({nullptr, 0}));
            }
        }
        // TODO: remove with LuauExportValueSyntax
        else if (lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == "class")
        {
            if (!FFlag::LuwuClasses)
                return reportLuwuFeatureStat(expr->location, copy({expr}), kClassesFeature);

            Location classKeywordLocation = lexer.current().location;
            nextLexeme();
            return parseClassStat(start, /*exported*/ true, classKeywordLocation);
        }
        else
        {
            if (lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == "type")
            {
                Position typeKeywordPosition = lexer.current().location.begin;
                Location typeKeywordLocation = lexer.current().location;
                nextLexeme();
                return parseTypeAlias(expr->location, /* exported= */ true, typeKeywordPosition, typeKeywordLocation);
            }
        }
    }


    if (ident == "continue")
    {
        // The statement keyword, which parsePrimaryExpr counted as a use of the name
        continueNameUses--;
        reportStatementAttributes(commentAttributes);
        return parseContinue(expr->location);
    }

    if (ident == "const")
        return parseLocal(expr->location, expr->location, commentAttributes, true);

    if (ident == "declare" && declarationsAllowed())
    {
        validateAttributeContexts(commentAttributes, AstAttr::Context::Function);
        return parseDeclaration(expr->location, commentAttributes);
    }

    // skip unexpected symbol if lexer couldn't advance at all (statements are parsed in a loop)
    if (start == lexer.current().location)
        nextLexeme();

    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): in a `do` expression, a value where a statement goes was usually meant
    // as the result. The rest of an operator chain (`do x + 1`) is part of the same mistake, not more statements.
    if (functionStack.back().doExprDepth > 0)
    {
        while (parseBinaryOp(lexer.current()))
        {
            nextLexeme();
            parseExpr();
        }

        return reportIncompleteStatement(expr, errorsBeforeExpr, kGiveIncompleteStatement);
    }

    return reportIncompleteStatement(expr, errorsBeforeExpr, kIncompleteStatement);
}

// Luwu: an expression that already reported an error (`obj.` with no name yet) is incomplete for that reason, so the
// statement doesn't report it again, and neither does a second incomplete statement on the same line (`n o`). Upstream
// reports "Incomplete statement" for each. `errorsBeforeStatement` is how many errors there were where it starts.
AstStatError* Parser::reportIncompleteStatement(AstExpr* expr, size_t errorsBeforeStatement, const char* message)
{
    bool alreadyReported = parseErrors.size() > errorsBeforeStatement || incompleteStatementLine == expr->location.begin.line;
    if (alreadyReported)
    {
        unreportedIncompleteStatements++;
        return allocator.alloc<AstStatError>(expr->location, copy({expr}), AstArray<AstStat*>{}, unsigned(parseErrors.size() - 1));
    }

    incompleteStatementLine = expr->location.begin.line;
    AstStatError* node = reportStatError(expr->location, copy({expr}), {}, "%s", message);
    if (message == kGiveIncompleteStatement)
        addEditToReported(expr->location, Location(expr->location.begin, expr->location.begin), "give ");
    return node;
}

// Luwu: the token an "Expected 'end' (to close ...)" error names: the `then` or `do`, or the statement's keyword when
// that's missing. Upstream names whatever stood where the `then` or `do` should have been, often the next line's first
// word ("to close 'local'").
static const Lexeme& blockOpener(const Lexeme& keyword, const Lexeme& separator, bool hasSeparator)
{
    return hasSeparator ? separator : keyword;
}

// if exp then block {elseif exp then block} [else block] end
AstStat* Parser::parseIf()
{
    Location start = lexer.current().location;

    Lexeme matchIf = lexer.current();
    nextLexeme(); // if / elseif

    unsigned int localsBegin = saveLocals();
    AstArray<AstIfClause> clauses{nullptr, 0};
    AstExpr* cond = parseIfCondition(clauses);

    Lexeme matchThen = lexer.current();
    std::optional<Location> thenLocation;
    bool hasThen = expectAndConsume(Lexeme::ReservedThen, "if statement");
    if (hasThen)
        thenLocation = matchThen.location;
    matchThen = blockOpener(matchIf, matchThen, hasThen);

    AstStatBlock* thenbody = parseBlock();

    // Luwu If Local (rfcs/control-flow/if-local.md): the chain's bindings end with the branch they guard
    restoreLocals(localsBegin);

    AstStat* elsebody = nullptr;
    Location end = start;
    std::optional<Location> elseLocation;

    if (lexer.current().type == Lexeme::ReservedElseif)
    {
        thenbody->hasEnd = true;
        unsigned int oldRecursionCount = recursionCounter;
        incrementRecursionCounter("elseif");
        elseLocation = lexer.current().location;
        elsebody = parseIf();
        end = elsebody->location;
        recursionCounter = oldRecursionCount;
    }
    else
    {
        Lexeme matchThenElse = matchThen;

        if (lexer.current().type == Lexeme::ReservedElse)
        {
            thenbody->hasEnd = true;
            elseLocation = lexer.current().location;
            matchThenElse = lexer.current();
            nextLexeme();

            elsebody = parseBlock();
            elsebody->location.begin = matchThenElse.location.end;
        }

        end = lexer.current().location;

        bool hasEnd = expectMatchEndAndConsume(Lexeme::ReservedEnd, matchThenElse);

        if (elsebody)
        {
            if (AstStatBlock* elseBlock = elsebody->as<AstStatBlock>())
                elseBlock->hasEnd = hasEnd;
        }
        else
            thenbody->hasEnd = hasEnd;
    }

    AstStatIf* node = allocator.alloc<AstStatIf>(Location(start, end), cond, thenbody, elsebody, thenLocation, elseLocation, start);
    node->clauses = clauses;
    node->luwuOnly = clauses.size != 0;
    return node;
}

// Luwu If Local (rfcs/control-flow/if-local.md): parses an `if`/`elseif` condition, in a statement or an expression. An
// ordinary condition is returned as is, with `clauses` left empty. A `when` chain fills `clauses` and returns
// the first clause's expression. Each binding is pushed as soon as its initializer is parsed, so the clauses
// after it and the branch can see it; the caller restores the locals after the branch.
//
// Upstream's `if local` (DebugLuauIfLocalSyntax, 0.737) takes a single binding and no `when`, and stores it as
// AstStatIf::conditionLocal; it has no expression form. Luwu's chain covers it: `if local x = e then` is a
// chain of one clause.
//
// condition ::= exp | clause {`when' clause}
// clause ::= (`local' | `const') (binding | destructuring) `=' exp | exp
AstExpr* Parser::parseIfCondition(AstArray<AstIfClause>& clauses, const char* head)
{
    Location start = lexer.current().location;

    bool outerInIfCondition = inIfCondition;
    std::optional<Location> outerAndBeforeBinding = andBeforeBinding;
    inIfCondition = true;
    andBeforeBinding.reset();

    AstExpr* result = parseIfConditionClauses(clauses, head, start);

    inIfCondition = outerInIfCondition;
    andBeforeBinding = outerAndBeforeBinding;
    return result;
}

// Luwu If Local (rfcs/control-flow/if-local.md): parseIfCondition's clauses, with `start` the condition's first token
AstExpr* Parser::parseIfConditionClauses(AstArray<AstIfClause>& clauses, const char* head, const Location& start)
{
    std::vector<AstIfClause> chain;
    bool firstParsed = false;

    if (!ifBindingFollows())
    {
        PatternBindingsFrame outer = allowPatternBindings();
        appendConditionClauses(chain, parseExpr(), std::nullopt, std::move(outer));
        firstParsed = true;

        // a plain condition, unless a type test's pattern made it a chain
        if (chain.size() == 1 && !whenFollows() && !andBeforeBinding)
            return chain.front().expr;
    }

    std::optional<Location> whenLocation;
    bool usesIfLocal = !firstParsed || whenFollows() || andBeforeBinding;

    while (true)
    {
        if (firstParsed)
        {
            firstParsed = false;
        }
        else if (ifBindingFollows())
        {
            parseIfBindingClause(chain, whenLocation);
        }
        else
        {
            PatternBindingsFrame outer = allowPatternBindings();
            appendConditionClauses(chain, parseExpr(), whenLocation, std::move(outer));
        }

        // An `and` meant as `when` was reported and consumed by the expression before it
        if (andBeforeBinding)
        {
            whenLocation = andBeforeBinding;
            andBeforeBinding.reset();
            continue;
        }

        if (!whenFollows())
            break;

        whenLocation = lexer.current().location;
        nextLexeme();
    }

    // On the first keyword only Luwu has: the first binding's `local`/`const`, or the first `when`
    const AstIfClause& first = chain.front();
    Location keyword = start;

    if (first.declaration && first.declaration->keywordLocation)
        keyword = *first.declaration->keywordLocation;
    else if (chain.size() > 1 && chain[1].whenLocation)
        keyword = *chain[1].whenLocation;

    if (usesIfLocal)
    {
        std::string name = format("'%s local' and 'when'", head);
        checkLuwuFeature(keyword, LuwuFeature{name.c_str(), /* plural= */ true, "LuwuIfLocal"}, FFlag::LuwuIfLocal);
    }

    clauses = copy(chain.data(), chain.size());
    return clauses.data[0].expr;
}

// Luwu If Local (rfcs/control-flow/if-local.md): parses one `local`/`const` clause, from the keyword through its value, and
// appends it to `chain`. A destructuring clause appends one clause per name it binds.
void Parser::parseIfBindingClause(std::vector<AstIfClause>& chain, const std::optional<Location>& whenLocation)
{
    bool isConst = lexer.current().type != Lexeme::ReservedLocal;
    const char* keyword = isConst ? "const" : "local";
    Location keywordLocation = lexer.current().location;
    nextLexeme(); // local / const

    if (destructuringFollows())
    {
        DestructureTarget target;
        Location equalsLocation;
        AstExpr* value = parseDestructuringDeclaration(keywordLocation, target, equalsLocation);
        Location location(keywordLocation, value->location);

        std::vector<AstStat*> statements;
        size_t globsBefore = globs.size();
        AstDestructurePattern pattern = desugarDestructuring(target, value, location, equalsLocation, isConst, statements);
        if (globs.size() > globsBefore)
            describeDeclaredGlobs(pattern, value, location);

        AstStatLocal* first = statements.front()->as<AstStatLocal>();
        LUAU_ASSERT(first);
        first->keywordLocation = keywordLocation;
        first->destructure = allocator.alloc<AstDestructurePattern>(pattern);

        // Each desugared `local name = read` becomes a clause, so every name has to be truthy for the branch to run.
        for (AstStat* statement : statements)
        {
            AstStatLocal* declaration = statement->as<AstStatLocal>();
            LUAU_ASSERT(declaration && declaration->vars.size == 1 && declaration->values.size == 1);

            declaration->luwuOnly = true;
            if (declaration != first)
                declaration->destructuredFrom = first;

            AstIfClause clause;
            clause.declaration = declaration;
            clause.local = declaration->vars.data[0];
            clause.expr = declaration->values.data[0];
            clause.whenLocation = declaration == first ? whenLocation : std::nullopt;
            chain.push_back(clause);
        }

        return;
    }

    Binding binding = parseBinding(isConst);
    bool extraNames = lexer.current().type == ',';

    if (extraNames)
    {
        Location extra = lexer.current().location;
        TempVector<Binding> rest(scratchBinding);
        nextLexeme();
        parseBindingList(rest, false, false, nullptr, nullptr, nullptr, isConst);
        report(
            Location(extra, lexer.previousLocation()),
            "'if %s' binds one name; bind the next one in a 'when' clause: 'if %s a = x() when %s b = y() then'",
            keyword,
            keyword,
            keyword
        );
    }

    std::optional<Location> equalsLocation;
    AstExpr* value = nullptr;

    if (lexer.current().type == '=')
    {
        equalsLocation = lexer.current().location;
        nextLexeme();
        value = parseExpr();
    }
    else
    {
        value = reportExprError(lexer.current().location, {}, "Expected '=' and a value after '%s %s'", keyword, binding.name.name.value);
    }

    if (lexer.current().type == ',')
    {
        Location extra = lexer.current().location;
        TempVector<AstExpr*> rest(scratchExpr);
        nextLexeme();
        parseExprList(rest);

        // `if local a, b = x(), y()` already got the error that says how to bind both
        if (!extraNames)
            report(Location(extra, lexer.previousLocation()), "'if %s' takes exactly one value", keyword);
    }

    AstLocal* local = pushLocal(binding);
    AstStatLocal* declaration =
        allocator.alloc<AstStatLocal>(Location(keywordLocation, value->location), copy({local}), copy({value}), equalsLocation, isConst);
    declaration->keywordLocation = keywordLocation;

    AstIfClause clause;
    clause.declaration = declaration;
    clause.local = local;
    clause.expr = value;
    clause.whenLocation = whenLocation;
    chain.push_back(clause);
}

// Luwu If Local (rfcs/control-flow/if-local.md): does a `local`/`const` binding clause start here? `local` is reserved, but
// `const` is not: `if const then`, `if const.x then` and `if const {1} then` read a variable named `const`.
// `const name` and `const .{` can't start an expression, so only those are bindings.
bool Parser::ifBindingFollows()
{
    if (lexer.current().type == Lexeme::ReservedLocal)
        return true;

    if (lexer.current().type != Lexeme::Name || AstName(lexer.current().name) != "const")
        return false;

    Lexeme next = lexer.lookahead();

    if (next.type == Lexeme::Name)
        return true;

    return next.type == '.' && lexer.lookaheadSecond().type == '{';
}

// Luwu If Local (rfcs/control-flow/if-local.md): `when` is only a keyword right after a clause in a condition, where a name
// can't continue the expression.
bool Parser::whenFollows()
{
    return lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == "when";
}

// Luwu If Local (rfcs/control-flow/if-local.md): reports the `and` before a binding (see andStartsBinding) and consumes it
void Parser::reportAndBeforeBinding()
{
    Location andLocation = lexer.current().location;
    nextLexeme(); // and

    // the name after `local` or `const`
    Lexeme name = lexer.lookahead();
    if (name.type == Lexeme::Name)
        report(andLocation, "Use 'when' instead of 'and' to bind '%s' in a condition", name.name);
    else
        report(andLocation, "Use 'when' instead of 'and' to bind a name in a condition");
    addEditToReported(andLocation, andLocation, "when");

    andBeforeBinding = andLocation;
}

// Luwu If Local (rfcs/control-flow/if-local.md): the current token is an `and` followed by a `local`/`const` binding, in a condition.
// No statement can start inside a condition, so the binding was meant as a `when` clause.
bool Parser::andStartsBinding()
{
    if (!inIfCondition || lexer.current().type != Lexeme::ReservedAnd)
        return false;

    Lexeme next = lexer.lookahead();
    if (next.type == Lexeme::ReservedLocal)
        return true;

    bool isConst = next.type == Lexeme::Name && AstName(next.name) == "const";
    return isConst && lexer.lookaheadSecond().type == Lexeme::Name;
}

// Luwu If Local (rfcs/control-flow/if-local.md): the `when` chain after a `for` clause's header, in a loop statement or a table
// comprehension: every clause starts with `when`. Returns an empty array without one; `whenLocation` is the first
// `when`. A comprehension's chain is part of the comprehension, which its own flag gates.
const LuwuFeature kLoopWhenFeature{"'when' on a loop", /* plural= */ false, "LuwuIfLocal"};

AstArray<AstIfClause> Parser::parseLoopWhenChain(Location& whenLocation, bool inComprehension)
{
    if (!whenFollows())
        return {nullptr, 0};

    whenLocation = lexer.current().location;

    if (!inComprehension)
        checkLuwuFeature(whenLocation, kLoopWhenFeature, FFlag::LuwuIfLocal);

    std::vector<AstIfClause> chain;

    while (whenFollows())
    {
        std::optional<Location> clauseWhen = lexer.current().location;
        nextLexeme(); // when

        if (ifBindingFollows())
        {
            parseIfBindingClause(chain, clauseWhen);
        }
        else
        {
            // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a `when` binds a pattern's names here as it
            // does after `if`, so `for _, item in items when item is Pod { x, y } do` has `x` and `y` in its body
            PatternBindingsFrame outer = allowPatternBindings();
            appendConditionClauses(chain, parseExpr(), clauseWhen, std::move(outer));
        }
    }

    return copy(chain.data(), chain.size());
}

// Luwu If Local (rfcs/control-flow/if-local.md): a block holding only an `if` that runs `body` when the `when` chain passes, which
// is how a loop stores its chain (AstStatFor::whenGuard).
AstStatBlock* Parser::wrapInWhenGuard(const AstArray<AstIfClause>& when, const Location& whenLocation, AstStatBlock* body, AstStatIf*& guard)
{
    LUAU_ASSERT(when.size != 0);
    guard = allocator.alloc<AstStatIf>(
        Location(whenLocation, body->location), when.data[0].expr, body, nullptr, std::nullopt, std::nullopt, whenLocation
    );
    // a single plain condition is an ordinary `if`, which gets every shortcut an ordinary condition does (constant
    // folding, fused compares); a chain with a binding or several conditions stays a chain of clauses
    bool plainCondition = when.size == 1 && !when.data[0].declaration;
    if (!plainCondition)
        guard->clauses = when;
    guard->luwuOnly = true;
    guard->isWhenGuard = true;

    return allocator.alloc<AstStatBlock>(guard->location, copy({static_cast<AstStat*>(guard)}), body->hasEnd);
}

// Luwu Destructuring (rfcs/destructuring.md): `body` with a loop's destructured fields (pushLoopLocals) in front of it.
AstStatBlock* Parser::prependLoopFields(const std::vector<AstStat*>& fields, AstStatBlock* body)
{
    if (fields.empty())
        return body;

    std::vector<AstStat*> statements = fields;
    statements.insert(statements.end(), body->body.begin(), body->body.end());

    // The block starts at the fields, in the loop's header: its scope holds them, and the editor finds them by position
    // (hover, go to definition), so both have to reach back to where they're written
    Location location(fields.front()->location.begin, body->location.end);
    return allocator.alloc<AstStatBlock>(location, copy(statements.data(), statements.size()), body->hasEnd);
}

// Luwu Destructuring (rfcs/destructuring.md): `.{` or `name.{` where a loop variable goes. In Luwu code with
// destructuring on, also `.` or `name.` with no `{` yet, while the pattern is being typed: a loop variable can't be
// followed by `.` otherwise.
bool Parser::loopPatternFollows()
{
    if (destructurePatternFollows() || dotTableMissingBraceFollows())
        return true;

    bool namedPattern = lexer.current().type == Lexeme::Name && lexer.lookahead().type == '.' && !nextLineStartsUnpatternedStatement();
    Lexeme::Type afterDot = lexer.lookaheadSecond().type;
    return namedPattern && (afterDot == '{' || afterDot == '(' || afterDot == '[' || destructuringAvailable());
}

// Luwu Destructuring (rfcs/destructuring.md): a loop binding written as a pattern, `[name].{fields}` or `[name].(elements)`. Appends
// the pattern to `patterns` and returns the binding for the loop variable: the name, or a hidden one for `.{...}`.
Parser::Binding Parser::parseLoopPattern(std::vector<std::optional<DestructureTarget>>& patterns)
{
    Location start = lexer.current().location;
    DestructureTarget target;

    if (lexer.current().type == Lexeme::Name)
        target.name = parseName("variable name");

    parseDestructurePattern(target);

    Position colonPosition = Position::missing();
    if (lexer.current().type == ':')
    {
        colonPosition = lexer.current().location.begin;
        nextLexeme();
        target.annotation = parseType();
    }

    checkLuwuFeature(Location(start, lexer.previousLocation()), kDestructuringFeature, FFlag::LuwuDestructuring);

    Name name = target.name ? *target.name : Name(nameDestructured, target.patternLocation.value_or(start));
    Binding binding(name, target.annotation, colonPosition);
    patterns.push_back(std::move(target));
    return binding;
}

// The bindings after a `for` loop's first one, where any can be a pattern. Like parseBindingList otherwise.
void Parser::parseLoopBindings(
    TempVector<Binding>& names,
    std::vector<std::optional<DestructureTarget>>& patterns,
    AstArray<Position>* commaPositions,
    Position* initialCommaPosition
)
{
    TempVector<Position> localCommaPositions(scratchPosition);

    if (commaPositions && initialCommaPosition)
        localCommaPositions.push_back(*initialCommaPosition);

    while (true)
    {
        if (loopPatternFollows())
        {
            names.push_back(parseLoopPattern(patterns));
        }
        else
        {
            names.push_back(parseBinding());
            patterns.push_back(std::nullopt);
        }

        if (lexer.current().type != ',')
            break;
        if (commaPositions)
            localCommaPositions.push_back(lexer.current().location.begin);
        nextLexeme();
    }

    if (commaPositions)
        *commaPositions = copy(localCommaPositions);
}

// Declares a `for ... in` loop's variables, after its values are parsed. A pattern's loop variable is its name, or a
// hidden local that code can't name; the pattern's fields go to `fields` as the `local`s the loop body starts with,
// and every pattern (null for a plain name) to `destructure`, which stays empty when there are none.
AstArray<AstLocal*> Parser::pushLoopLocals(
    const Location& header,
    const TempVector<AstExpr*>& values,
    const TempVector<Binding>& names,
    const std::vector<std::optional<DestructureTarget>>& patterns,
    std::vector<AstStat*>& fields,
    AstArray<AstDestructurePattern*>& destructure
)
{
    LUAU_ASSERT(names.size() == patterns.size());

    TempVector<AstLocal*> vars(scratchLocal);
    bool anyPattern = false;

    for (size_t i = 0; i < names.size(); ++i)
    {
        if (patterns[i] && !patterns[i]->name)
        {
            // as in desugarDestructuring: the hidden local never enters the scope
            vars.push_back(allocator.alloc<AstLocal>(
                nameDestructured,
                names[i].name.location,
                /* shadow= */ nullptr,
                functionStack.size() - 1,
                functionStack.back().loopDepth,
                names[i].annotation
            ));
        }
        else
        {
            vars.push_back(pushLocal(names[i]));
        }

        anyPattern |= patterns[i].has_value();
    }

    AstArray<AstLocal*> result = copy(vars);

    if (!anyPattern)
        return result;

    std::vector<AstDestructurePattern*> sources;
    size_t globsBefore = globs.size();

    // Fields are pushed after every loop variable, so a field can shadow a loop variable but not the other way around
    for (size_t i = 0; i < names.size(); ++i)
    {
        if (!patterns[i])
        {
            sources.push_back(nullptr);
            continue;
        }

        size_t first = fields.size();
        sources.push_back(allocator.alloc<AstDestructurePattern>(desugarDestructureFields(*patterns[i], result.data[i], false, fields)));

        for (size_t j = first; j < fields.size(); ++j)
        {
            AstStatLocal* field = fields[j]->as<AstStatLocal>();
            LUAU_ASSERT(field);
            field->destructuredFromLoop = true;
            field->luwuOnly = true;
        }
    }

    if (globs.size() > globsBefore)
    {
        for (const AstDestructurePattern* pattern : sources)
        {
            if (!pattern)
                continue;
            GlobSource source;
            source.inLoop = true;
            source.prefix = "item";
            bool hasTable = writesTable(Location(values.front()->location, values.back()->location));
            if (values.size() == 1 && !hasTable)
                source.loopValue = quotableSource(values[0]->location, kGlobSubjectLimit);
            describeGlobs(*pattern, source, hasTable ? std::nullopt : std::optional<Location>(header));
        }
    }

    destructure = copy(sources.data(), sources.size());
    return result;
}

// while exp do block end
AstStat* Parser::parseWhile()
{
    Location start = lexer.current().location;

    Lexeme matchWhile = lexer.current();
    nextLexeme(); // while

    // Luwu If Local (rfcs/control-flow/if-local.md): `while local x = f() when x.ok do`; the chain's bindings are fresh on every
    // iteration and end with the loop
    unsigned int localsBegin = saveLocals();
    AstArray<AstIfClause> clauses{nullptr, 0};
    AstExpr* cond = parseIfCondition(clauses, "while");

    Lexeme matchDo = lexer.current();
    bool hasDo = expectAndConsume(Lexeme::ReservedDo, "while loop");
    const Lexeme& matchEnd = blockOpener(matchWhile, matchDo, hasDo);

    functionStack.back().loopDepth++;

    AstStatBlock* body = parseBlock();

    functionStack.back().loopDepth--;

    restoreLocals(localsBegin);

    Location end = lexer.current().location;

    bool hasEnd = expectMatchEndAndConsume(Lexeme::ReservedEnd, matchEnd);
    body->hasEnd = hasEnd;

    AstStatWhile* node = allocator.alloc<AstStatWhile>(Location(start, end), cond, body, hasDo, matchDo.location, start);
    node->clauses = clauses;
    node->luwuOnly = clauses.size != 0;
    return node;
}

// repeat block until exp
AstStat* Parser::parseRepeat()
{
    Location start = lexer.current().location;

    Lexeme matchRepeat = lexer.current();
    nextLexeme(); // repeat

    unsigned int localsBegin = saveLocals();

    functionStack.back().loopDepth++;

    AstStatBlock* body = parseBlockNoScope();

    functionStack.back().loopDepth--;

    Lexeme matchUntil = lexer.current();
    bool hasUntil = expectMatchEndAndConsume(Lexeme::ReservedUntil, matchRepeat);
    body->hasEnd = hasUntil;
    Position untilPosition = hasUntil ? lexer.previousLocation().begin : Position::missing();

    AstExpr* cond = parseExpr();

    restoreLocals(localsBegin);

    AstStatRepeat* node = allocator.alloc<AstStatRepeat>(Location(start, cond->location), cond, body, hasUntil, start, matchUntil.location);
    if (options.storeCstData)
        cstNodeMap[node] = allocator.alloc<CstStatRepeat>(untilPosition);
    return node;
}

// do block end
AstStat* Parser::parseDo()
{
    Location start = lexer.current().location;

    Lexeme matchDo = lexer.current();
    nextLexeme(); // do

    Position statsStart = lexer.current().location.begin;

    nextBlockAllowsDeclarations = blockAllowsDeclarations;
    AstStatBlock* body = parseBlock();

    body->location.begin = start.begin;

    Location endLocation = lexer.current().location;
    body->hasEnd = expectMatchEndAndConsume(Lexeme::ReservedEnd, matchDo);
    if (body->hasEnd)
        body->location.end = endLocation.end;

    if (options.storeCstData)
        cstNodeMap[body] = allocator.alloc<CstStatDo>(statsStart, body->hasEnd ? endLocation.begin : Position::missing());

    return body;
}

// break
AstStat* Parser::parseBreak()
{
    Location start = lexer.current().location;

    nextLexeme(); // break

    if (functionStack.back().loopDepth == 0)
        return reportStatError(start, {}, copy<AstStat*>({allocator.alloc<AstStatBreak>(start)}), "break statement must be inside a loop");

    return allocator.alloc<AstStatBreak>(start);
}

// continue
AstStat* Parser::parseContinue(const Location& start)
{
    if (functionStack.back().loopDepth == 0)
        return reportStatError(start, {}, copy<AstStat*>({allocator.alloc<AstStatContinue>(start)}), "continue statement must be inside a loop");

    // note: the token is already parsed for us!

    return allocator.alloc<AstStatContinue>(start);
}

// for binding `=' exp `,' exp [`,' exp] do block end |
// for bindinglist in explist do block end |
AstStat* Parser::parseFor()
{
    Location start = lexer.current().location;

    Lexeme matchFor = lexer.current();
    nextLexeme(); // for

    // Luwu: once the header has reported an error and the code goes on to the next line, the header is still being
    // typed (`for` above `total += 1`). Its remaining parts are left missing instead of reported against that line.
    size_t errorsBefore = parseErrors.size();
    auto headerStopped = [&]()
    {
        return parseErrors.size() > errorsBefore && !continuesOnSameLine();
    };
    // At the next token, not the end of the header: the cursor is there, and autocomplete wants the node before it
    auto missingValue = [&]()
    {
        Position at = lexer.current().location.begin;
        return allocator.alloc<AstExprError>(Location(at, at), copy<AstExpr*>({}), unsigned(parseErrors.size() - 1));
    };
    // The next part of the header: a missing one is reported at the end of its own line, once
    auto expectHeaderPart = [&](Lexeme::Type type, const char* context)
    {
        if (lexer.current().type == type || continuesOnSameLine())
            return expectAndConsume(type, context);

        if (!headerStopped())
            report(lexer.previousLocation(), "Expected %s when parsing %s", Lexeme(Location(), type).toString().c_str(), context);
        return false;
    };

    // Luwu Destructuring (rfcs/destructuring.md): `for _, p.{x, y} in ps`
    size_t errorsBeforeBindings = parseErrors.size();
    std::vector<std::optional<DestructureTarget>> patterns;
    bool firstIsPattern = loopPatternFollows();
    Binding varname = firstIsPattern ? parseLoopPattern(patterns) : parseBinding();
    if (!firstIsPattern)
        patterns.push_back(std::nullopt);

    if (lexer.current().type == '=')
    {
        if (firstIsPattern)
            report(varname.name.location, "A numeric 'for' loop's variable is a number; only 'for ... in' bindings can be destructured");

        Position equalsPosition = lexer.current().location.begin;
        nextLexeme();

        AstExpr* from = parseExpr();

        bool hasEndComma = expectHeaderPart(Lexeme::Type(','), "index range");
        bool stopped = headerStopped();
        Position endCommaPosition = hasEndComma ? lexer.previousLocation().begin : Position::missing();

        AstExpr* to = stopped ? missingValue() : parseExpr();

        Position stepCommaPosition = Position::missing();
        AstExpr* step = nullptr;

        if (lexer.current().type == ',')
        {
            stepCommaPosition = lexer.current().location.begin;
            nextLexeme();

            step = parseExpr();
        }

        unsigned int localsBegin = saveLocals();

        AstLocal* var = pushLocal(varname);

        // Luwu If Local (rfcs/control-flow/if-local.md): `for i = 1, n when i % 2 == 0 do`; a failing chain skips the iteration
        functionStack.back().loopDepth++;

        Location whenLocation;
        AstArray<AstIfClause> when = parseLoopWhenChain(whenLocation);

        Lexeme matchDo = lexer.current();
        bool hasDo = expectHeaderPart(Lexeme::ReservedDo, "for loop");
        const Lexeme& matchEnd = blockOpener(matchFor, matchDo, hasDo);

        AstStatBlock* body = parseBlock();

        functionStack.back().loopDepth--;

        restoreLocals(localsBegin);

        Location end = lexer.current().location;

        bool hasEnd = expectMatchEndAndConsume(Lexeme::ReservedEnd, matchEnd);
        body->hasEnd = hasEnd;

        AstStatIf* guard = nullptr;
        AstStatBlock* loopBody = when.size ? wrapInWhenGuard(when, whenLocation, body, guard) : body;

        AstStatFor* node =
            allocator.alloc<AstStatFor>(Location(start, end), var, from, to, step, loopBody, hasDo, matchDo.location, start);
        node->whenGuard = guard;
        node->luwuOnly = guard != nullptr;
        if (options.storeCstData)
            cstNodeMap[node] = allocator.alloc<CstStatFor>(varname.colonPosition, equalsPosition, endCommaPosition, stepCommaPosition);

        return node;
    }
    else
    {
        TempVector<Binding> names(scratchBinding);
        AstArray<Position> varsCommaPosition;
        names.push_back(varname);

        if (lexer.current().type == ',')
        {
            if (options.storeCstData)
            {
                Position initialCommaPosition = lexer.current().location.begin;
                nextLexeme();
                parseLoopBindings(names, patterns, &varsCommaPosition, &initialCommaPosition);
            }
            else
            {
                nextLexeme();

                parseLoopBindings(names, patterns, nullptr, nullptr);
            }
        }

        Location inLocation = lexer.current().location;
        TempVector<AstExpr*> values(scratchExpr);
        TempVector<Position> valuesCommaPositions(scratchPosition);
        bool hasIn = false;

        // Luwu Destructuring (rfcs/destructuring.md): a pattern still being typed (`for _, .{`) already reported what's
        // wrong with it, so a missing `in` and values aren't reported on top
        bool patternInProgress = parseErrors.size() > errorsBeforeBindings && lexer.current().type != Lexeme::ReservedIn;
        if (patternInProgress)
        {
            Position at = lexer.previousLocation().end;
            values.push_back(allocator.alloc<AstExprError>(Location(at, at), copy<AstExpr*>({}), unsigned(parseErrors.size() - 1)));
        }
        else
        {
            hasIn = expectHeaderPart(Lexeme::ReservedIn, "for loop");
            if (headerStopped())
                values.push_back(missingValue());
            else
                parseExprList(values, options.storeCstData ? &valuesCommaPositions : nullptr);
        }

        unsigned int localsBegin = saveLocals();

        functionStack.back().loopDepth++;

        std::vector<AstStat*> fields;
        AstArray<AstDestructurePattern*> destructure{nullptr, 0};
        // What a `.{ * }` error writes again: up to the `do`, or up to the values when a `when` or an error follows them
        Location header(start, lexer.current().type == Lexeme::ReservedDo ? lexer.current().location : lexer.previousLocation());
        AstArray<AstLocal*> vars = pushLoopLocals(header, values, names, patterns, fields, destructure);

        // Luwu If Local (rfcs/control-flow/if-local.md): `for _, v in t when v.ok do`; a failing chain skips the element
        Location whenLocation;
        AstArray<AstIfClause> when = parseLoopWhenChain(whenLocation);

        Lexeme matchDo = lexer.current();
        bool hasDo = expectHeaderPart(Lexeme::ReservedDo, "for loop");
        const Lexeme& matchEnd = blockOpener(matchFor, matchDo, hasDo);

        AstStatBlock* body = parseBlock();

        functionStack.back().loopDepth--;

        restoreLocals(localsBegin);

        Location end = lexer.current().location;

        bool hasEnd = expectMatchEndAndConsume(Lexeme::ReservedEnd, matchEnd);
        body->hasEnd = hasEnd;

        AstStatIf* guard = nullptr;
        AstStatBlock* loopBody = when.size ? wrapInWhenGuard(when, whenLocation, body, guard) : body;

        // Destructured fields are read at the start of every iteration, before the `when` chain
        loopBody = prependLoopFields(fields, loopBody);

        AstStatForIn* node = allocator.alloc<AstStatForIn>(
            Location(start, end), vars, copy(values), loopBody, hasIn, inLocation, hasDo, matchDo.location, start
        );
        node->whenGuard = guard;
        node->destructure = destructure;
        node->luwuOnly = guard != nullptr || destructure.size != 0;
        if (options.storeCstData)
        {
            cstNodeMap[node] = allocator.alloc<CstStatForIn>(extractAnnotationColonPositions(names), varsCommaPosition, copy(valuesCommaPositions));
        }
        return node;
    }
}

// funcname ::= Name {`.' Name} [`:' Name]
AstExpr* Parser::parseFunctionName(bool& hasself, AstName& debugname)
{
    if (lexer.current().type == Lexeme::Name)
        debugname = AstName(lexer.current().name);

    // parse funcname into a chain of indexing operators
    AstExpr* expr = parseNameExpr("function name");

    unsigned int oldRecursionCount = recursionCounter;

    while (lexer.current().type == '.')
    {
        Position opPosition = lexer.current().location.begin;
        nextLexeme();

        Name name = parseName("field name");

        // while we could concatenate the name chain, for now let's just write the short name
        debugname = name.name;

        expr = allocator.alloc<AstExprIndexName>(Location(expr->location, name.location), expr, name.name, name.location, opPosition, '.');

        // note: while the parser isn't recursive here, we're generating recursive structures of unbounded depth
        incrementRecursionCounter("function name");
    }

    recursionCounter = oldRecursionCount;

    // finish with :
    if (lexer.current().type == ':')
    {
        Position opPosition = lexer.current().location.begin;
        nextLexeme();

        Name name = parseName("method name");

        // while we could concatenate the name chain, for now let's just write the short name
        debugname = name.name;

        expr = allocator.alloc<AstExprIndexName>(Location(expr->location, name.location), expr, name.name, name.location, opPosition, ':');

        hasself = true;
    }

    return expr;
}

AstStatClass* Parser::getMatchingClass(AstExpr* expr)
{
    LUAU_ASSERT(FFlag::LuwuClasses);
    if (AstExprGlobal* g = expr->as<AstExprGlobal>())
    {
        if (AstStatClass** classDecl = classesWithinModule.find(g->name))
            return *classDecl;
    }
    return nullptr;
}

// Luwu Tags (rfcs/tags.md): `x.0`, which reads a tag's field
static bool isTagFieldIndex(AstExpr* expr)
{
    AstExprIndexExpr* index = expr->as<AstExprIndexExpr>();
    AstExprConstantNumber* position = index && index->positional ? index->index->as<AstExprConstantNumber>() : nullptr;
    return position && position->value == 0;
}

bool Parser::isExprLValue(AstExpr* expr)
{
    // Luwu Tags (rfcs/tags.md): a tag's field can't be changed
    if (isTagFieldIndex(expr))
        return false;

    // Luwu Traits (rfcs/classes/traits.md): `obj:Trait.name = value` writes a scoped field. `obj:Trait:name` is only ever
    // called.
    AstExprIndexName* index = expr->as<AstExprIndexName>();
    AstExprGlobal* global = expr->as<AstExprGlobal>();
    // Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): a position (`x.1`) is
    // written like a field

    // the target was parsed just now, so it's the last name when it is one
    if (!bodyNames.empty() && bodyNames.back().node == expr)
        bodyNames.back().isAssigned = true;

    return (expr->is<AstExprLocal>() && !expr->as<AstExprLocal>()->local->isConst) ||
           (global && !global->writtenAsSelf && !(FFlag::LuwuClasses && getMatchingClass(expr) != nullptr)) || expr->is<AstExprIndexExpr>() ||
           (index && (!index->qualifiedTrait || index->op == '.'));
}

// function funcname funcbody
AstStatFunction* Parser::parseFunctionStat(const AstArray<AstAttr*>& attributes, TempVector<CstAttrList*>* cstAttrLists)
{
    if (cstAttrLists != nullptr)
        LUAU_ASSERT(FFlag::LuauCstAttr);

    Location start = lexer.current().location;
    if (FFlag::LuauCstAttr)
        start = getAttributeStartLocation(attributes, cstAttrLists, lexer.current().location);
    else if (attributes.size > 0)
        start = attributes.data[0]->location;

    Lexeme matchFunction = lexer.current();
    nextLexeme();

    bool hasself = false;
    AstName debugname;
    AstExpr* expr = parseFunctionName(hasself, debugname);

    if (!isExprLValue(expr))
    {
        expr = reportLValueError(expr);
    }
    recordAssignment(expr);

    matchRecoveryStopOnToken[Lexeme::ReservedEnd]++;

    AstExprFunction* body = parseFunctionBody(hasself, matchFunction, debugname, nullptr, attributes).first;

    matchRecoveryStopOnToken[Lexeme::ReservedEnd]--;

    AstStatFunction* node = allocator.alloc<AstStatFunction>(Location(start, body->location), expr, body, matchFunction.location);
    if (options.storeCstData)
        cstNodeMap[node] = FFlag::LuauCstAttr && cstAttrLists ? allocator.alloc<CstStatFunction>(copy(*cstAttrLists), matchFunction.location.begin)
                                                              : allocator.alloc<CstStatFunction>(matchFunction.location.begin);

    return node;
}

std::optional<AstAttr::Type> Parser::validateAttribute(
    Location loc,
    const char* attributeName,
    const TempVector<AstAttr*>& attributes,
    const AstArray<AstExpr*>& args,
    AstAttr::Context context
)
{
    // check if the attribute name is valid
    std::optional<AstAttr::Type> type;
    AttributeArgumentsValidator argsValidator = nullptr;
    AstAttr::Context allowedContexts = AstAttr::Context::None;
    const char* allowedPositionsHint = nullptr;

    if (const AttributeEntry* entry = findAttributeEntry(attributeName))
    {
        type = entry->type;
        allowedContexts = entry->allowedContexts;
        allowedPositionsHint = entry->allowedPositionsHint;
        argsValidator = entry->argsValidator;
    }

    if (!type)
    {
        if (strlen(attributeName) == 0)
            report(loc, "Attribute name is missing");
        else
            report(loc, "Invalid attribute '@%s'", attributeName);
    }
    else
    {
        // check that the attribute means something where it was written
        if (AstAttr::isSingleContext(context) && !AstAttr::contextAllows(allowedContexts, context))
            reportAttributeNotAllowed(loc, attributeName, allowedPositionsHint, context);
        else if (AstAttr::isSingleContext(context))
            checkAttributeLanguage(loc, attributeName, args.size != 0, context);

        // check that attribute is not duplicated
        for (const AstAttr* attr : attributes)
        {
            if (attr->type == *type && reportsAttributeErrors(attr))
                report(loc, "Cannot duplicate attribute '@%s'", attributeName);
        }
        if (argsValidator)
        {
            auto errorsToReport = (*argsValidator)(loc, args);
            for (const auto& [errorLoc, msg] : errorsToReport)
            {
                report(errorLoc, "%s", msg.c_str());
            }
        }
    }

    return type;
}

// Luwu user-defined refinements:
// truthyattr = 'truthy' '(' Name ',' Type ')'
AstAttr* Parser::parseTruthyAttribute(const TempVector<AstAttr*>& attributes, const Name& name, AstAttr::Context context)
{
    AstArray<AstExpr*> empty;
    validateAttribute(name.location, name.name.value, attributes, empty, context);

    Location end = name.location;
    AstAttr* node = allocator.alloc<AstAttr>(name.location, AstAttr::Type::Truthy, empty, name.name);

    if (lexer.current().type != '(')
    {
        report(name.location, "'truthy' needs a parameter and the type it has when the function returns a truthy value: truthy(param, Type)");
        return node;
    }

    Lexeme open = lexer.current();
    nextLexeme();

    Name param = parseName("parameter name");
    node->refinedParam = param.name;
    node->refinedParamLocation = param.location;

    expectAndConsume(',', "truthy attribute");
    node->refinedType = parseType();

    end = lexer.current().location;
    expectMatchAndConsume(')', open);

    node->location = Location(name.location, end);
    if (options.storeCstData)
        cstNodeMap[node] = allocator.alloc<CstAttr>(/* hasAt */ false);

    return node;
}

// attrlist = '@[' parattr {',' parattr} ']'
void Parser::parseAttrList(TempVector<AstAttr*>& attributes, TempVector<CstAttrList*>* cstAttrLists, AstAttr::Context context)
{
    LUAU_ASSERT(FFlag::LuauCstAttr);

    Lexeme open = lexer.current();

    LUAU_ASSERT(open.type == Lexeme::Type::AttributeOpen);

    nextLexeme();

    AstArray<AstExpr*> empty;
    TempVector<Position> commaPositions(scratchPosition);
    const size_t firstInList = attributes.size();

    if (lexer.current().type != ']')
    {
        while (true)
        {
            Name name = parseName("attribute name");

            Location nameLoc = name.location;
            const char* attrName = name.name.value;

            Lexeme argOpen = lexer.current();
            Lexeme::Type argOpenType = argOpen.type;

            if (FFlag::DebugLuwuUserDefinedRefinements && strcmp(attrName, "truthy") == 0)
            {
                attributes.push_back(parseTruthyAttribute(attributes, name, context));
            }
            else if (argOpenType == Lexeme::RawString || argOpenType == Lexeme::QuotedString || argOpenType == '{' || argOpenType == '(')
            {
                Position openParenPosition = argOpenType == '(' ? argOpen.location.begin : Position::missing();
                TempVector<Position> argCommaPositions(scratchPosition2);
                Position closeParenPosition = Position::missing();

                const size_t errorsBeforeArgs = parseErrors.size();
                auto [args, argsLocation, _exprLocation] =
                    options.storeCstData ? parseCallList(&argCommaPositions, &closeParenPosition) : parseCallList(nullptr, nullptr);

                // A mistake in the arguments gets one error: the validator only checks literal arguments, or names for an
                // attribute that takes names
                const bool literalArgs = takesNameArguments(attrName) || checkAttributeArgsAreLiterals(args, argsLocation, errorsBeforeArgs);

                std::optional<AstAttr::Type> type = validateAttribute(nameLoc, attrName, attributes, literalArgs ? args : empty, context);

                AstAttr* node =
                    allocator.alloc<AstAttr>(Location(nameLoc, argsLocation), type.value_or(AstAttr::Type::Unknown), args, AstName(attrName));

                if (options.storeCstData)
                    cstNodeMap[node] = allocator.alloc<CstParametrizedAttr>(openParenPosition, closeParenPosition, copy(argCommaPositions));

                attributes.push_back(node);
            }
            else
            {
                std::optional<AstAttr::Type> type = validateAttribute(nameLoc, attrName, attributes, empty, context);

                AstAttr* node = allocator.alloc<AstAttr>(nameLoc, type.value_or(AstAttr::Type::Unknown), empty, AstName(attrName));

                if (options.storeCstData)
                    cstNodeMap[node] = allocator.alloc<CstAttr>(/* hasAt */ false);

                attributes.push_back(node);
            }

            const Lexeme& current = lexer.current();
            if (current.type == ',')
            {
                if (options.storeCstData)
                    commaPositions.push_back(current.location.begin);

                nextLexeme();
            }
            else
            {
                break;
            }
        }
    }
    else
    {
        report(Location(open.location, lexer.current().location), "Attribute list cannot be empty");

        // autocomplete expects at least one unknown attribute.
        AstAttr* node = allocator.alloc<AstAttr>(Location(open.location, lexer.current().location), AstAttr::Type::Unknown, empty, nameError);

        if (options.storeCstData)
            cstNodeMap[node] = allocator.alloc<CstAttr>(/* hasAt */ false);

        attributes.push_back(node);
    }

    bool closingBracketFound = expectMatchAndConsume(']', open);

    if (options.storeCstData)
    {
        CstAttrList* list = allocator.alloc<CstAttrList>(
            open.location.begin, closingBracketFound ? lexer.previousLocation().begin : Position::missing(), copy(commaPositions)
        );

        // Luwu Attributes (rfcs/attributes-for-types-variables-fields-classes.md): the list is also recorded on
        // its first attribute, so a position that has no CST list of its own can still print it. Upstream
        // asserts that every caller passes `cstAttrLists`; positions that only Luwu allows attributes on don't.
        LUAU_ASSERT(firstInList < attributes.size());
        if (CstNode** first = cstNodeMap.find(attributes[firstInList]))
        {
            if (CstAttr* attr = (*first)->as<CstAttr>())
                attr->openedList = list;
            else if (CstParametrizedAttr* parametrized = (*first)->as<CstParametrizedAttr>())
                parametrized->openedList = list;
        }

        if (cstAttrLists)
            cstAttrLists->push_back(list);
    }
}

bool Parser::parseMisplacedBareAttributeArgs(const char* name, AstAttr::Context context, AstArray<AstExpr*>& args, Location& argsLocation)
{
    // Luwu Attributes (rfcs/attributes-for-types-variables-fields-classes.md): upstream reports whatever the
    // next token then fails to be.
    if (!FFlag::LuwuAttributesEverywhere)
        return false;

    // In a table entry, value or type, the entry may itself *be* a table or a string, so there is
    // nothing misplaced to report.
    if (contextCanStartWithTableOrString(context))
        return false;

    const Lexeme::Type next = lexer.current().type;
    const bool argumentsFollow = next == '{' || next == Lexeme::RawString || next == Lexeme::QuotedString;
    if (!argumentsFollow)
        return false;

    report(lexer.current().location, "Attribute arguments must be written as '@[%s ...]'; a bare '@%s' cannot take arguments", name, name);

    const size_t errorsBeforeArgs = parseErrors.size();
    std::tie(args, argsLocation, std::ignore) = parseCallList(nullptr);
    checkAttributeArgsAreLiterals(args, argsLocation, errorsBeforeArgs);

    return true;
}

// attribute ::= '@' NAME
void Parser::parseAttribute_DEPRECATED(TempVector<AstAttr*>& attributes, AstAttr::Context context)
{
    LUAU_ASSERT(!FFlag::LuauCstAttr);

    AstArray<AstExpr*> empty;

    LUAU_ASSERT(lexer.current().type == Lexeme::Type::Attribute || lexer.current().type == Lexeme::Type::AttributeOpen);

    if (lexer.current().type == Lexeme::Type::Attribute)
    {
        Location loc = lexer.current().location;

        const char* name = lexer.current().name;

        nextLexeme();

        AstArray<AstExpr*> args = empty;
        Location argsLocation;
        const bool misplaced = parseMisplacedBareAttributeArgs(name, context, args, argsLocation);

        std::optional<AstAttr::Type> type = validateAttribute(loc, name, attributes, args, context);

        AstAttr* node = allocator.alloc<AstAttr>(
            misplaced ? Location(loc, argsLocation) : loc, type.value_or(AstAttr::Type::Unknown), args, AstName(name)
        );
        node->bare = true;
        attributes.push_back(node);
    }
    else
    {
        Lexeme open = lexer.current();
        nextLexeme();

        if (lexer.current().type != ']')
        {
            while (true)
            {
                Name name = parseName("attribute name");

                Location nameLoc = name.location;
                const char* attrName = name.name.value;

                // Luwu user-defined refinements: as in parseAttrList, so the attribute doesn't depend on LuauCstAttr
                if (FFlag::DebugLuwuUserDefinedRefinements && strcmp(attrName, "truthy") == 0)
                {
                    attributes.push_back(parseTruthyAttribute(attributes, name, context));
                }
                else if (lexer.current().type == Lexeme::RawString || lexer.current().type == Lexeme::QuotedString || lexer.current().type == '{' ||
                    lexer.current().type == '(')
                {

                    const size_t errorsBeforeArgs = parseErrors.size();
                    auto [args, argsLocation, _exprLocation] = parseCallList(nullptr);

                    const bool literalArgs = takesNameArguments(attrName) || checkAttributeArgsAreLiterals(args, argsLocation, errorsBeforeArgs);

                    std::optional<AstAttr::Type> type = validateAttribute(nameLoc, attrName, attributes, literalArgs ? args : empty, context);

                    attributes.push_back(
                        allocator.alloc<AstAttr>(Location(nameLoc, argsLocation), type.value_or(AstAttr::Type::Unknown), args, AstName(attrName))
                    );
                }
                else
                {
                    std::optional<AstAttr::Type> type = validateAttribute(nameLoc, attrName, attributes, empty, context);
                    attributes.push_back(allocator.alloc<AstAttr>(nameLoc, type.value_or(AstAttr::Type::Unknown), empty, AstName(attrName)));
                }

                if (lexer.current().type == ',')
                {
                    nextLexeme();
                }
                else
                {
                    break;
                }
            }
        }
        else
        {
            report(Location(open.location, lexer.current().location), "Attribute list cannot be empty");

            // autocomplete expects at least one unknown attribute.
            attributes.push_back(
                allocator.alloc<AstAttr>(Location(open.location, lexer.current().location), AstAttr::Type::Unknown, empty, nameError)
            );
        }

        expectMatchAndConsume(']', open);
    }
}

// attribute ::= '@' NAME
void Parser::parseAttribute(TempVector<AstAttr*>& attributes, AstAttr::Context context)
{
    LUAU_ASSERT(FFlag::LuauCstAttr);

    AstArray<AstExpr*> empty;

    LUAU_ASSERT(lexer.current().type == Lexeme::Type::Attribute);

    Location loc = lexer.current().location;

    const char* name = lexer.current().name;

    nextLexeme();

    // Luwu Attributes (rfcs/attributes-for-types-variables-fields-classes.md): a bare `@name` never takes
    // arguments; `@[name { ... }]` is the form that does. Arguments written bare anyway are reported as that,
    // and parsed so this is the only error.
    AstArray<AstExpr*> args = empty;
    Location argsLocation;
    const bool argumentsFollowBare = parseMisplacedBareAttributeArgs(name, context, args, argsLocation);

    std::optional<AstAttr::Type> type = validateAttribute(loc, name, attributes, args, context);

    // Luwu user-defined refinements: its arguments are a name and a type, which only the list form parses
    if (type == AstAttr::Type::Truthy)
        report(loc, "'truthy' takes a parameter and a type: write it as @[truthy(param, Type)]");

    AstAttr* node = allocator.alloc<AstAttr>(
        argumentsFollowBare ? Location(loc, argsLocation) : loc, type.value_or(AstAttr::Type::Unknown), args, AstName(name)
    );
    node->bare = true;
    attributes.push_back(node);
    if (options.storeCstData)
        cstNodeMap[node] = allocator.alloc<CstAttr>(/* hasAt */ true);
}

// attributes ::= {attribute}
AstArray<AstAttr*> Parser::parseAttributes(AstAttr::Context context, TempVector<CstAttrList*>* cstAttrLists)
{
    LUAU_ASSERT(cstAttrLists != nullptr ? FFlag::LuauCstAttr : true);

    LUAU_ASSERT(attributesFollow());

    // Luwu Attributes (rfcs/attributes-for-types-variables-fields-classes.md): `--@[...]` comments go first: they're
    // written above the code's attributes.
    AstArray<AstAttr*> commentAttributes = takeCommentAttributes(context);

    TempVector<AstAttr*> attributes(scratchAttr);
    for (AstAttr* attribute : commentAttributes)
        attributes.push_back(attribute);

    while (lexer.current().type == Lexeme::Attribute || lexer.current().type == Lexeme::AttributeOpen)
    {
        if (FFlag::LuauCstAttr)
        {
            if (lexer.current().type == Lexeme::Type::Attribute)
                parseAttribute(attributes, context);
            else
                parseAttrList(attributes, cstAttrLists, context);
        }
        else
            parseAttribute_DEPRECATED(attributes, context);
    }

    return copy(attributes);
}

AstArray<AstAttr*> Parser::concatAttributes(const AstArray<AstAttr*>& first, const AstArray<AstAttr*>& second)
{
    if (first.size == 0)
        return second;
    if (second.size == 0)
        return first;

    TempVector<AstAttr*> merged(scratchAttr);
    for (AstAttr* attr : first)
        merged.push_back(attr);
    for (AstAttr* attr : second)
        merged.push_back(attr);

    return copy(merged);
}

void Parser::validateAttributeContexts(const AstArray<AstAttr*>& attributes, AstAttr::Context context)
{
    for (const AstAttr* attr : attributes)
    {
        // An unknown attribute was already reported when it was parsed; don't pile a second error on it.
        if (attr->type == AstAttr::Type::Unknown)
            continue;

        if (!reportsAttributeErrors(attr))
            continue;

        const AttributeEntry* entry = findAttributeEntry(attr->name.value);
        if (entry && !AstAttr::contextAllows(entry->allowedContexts, context))
            reportAttributeNotAllowed(attr->location, attr->name.value, entry->allowedPositionsHint, context);
        else if (!attr->comment)
            checkAttributeLanguage(attr->location, attr->name.value, attr->args.size != 0, context);
    }
}

bool Parser::reportsAttributeErrors(const AstAttr* attr) const
{
    return !attr->comment || options.analysisErrors;
}

void Parser::reportStatementAttributes(const AstArray<AstAttr*>& attributes)
{
    for (const AstAttr* attr : attributes)
    {
        // An unknown attribute was already reported when it was parsed
        if (attr->type != AstAttr::Type::Unknown && reportsAttributeErrors(attr))
            report(attr->location, "Attribute '@%s' cannot be applied to this statement", attr->name.value);
    }
}

void Parser::reportAttributeNotAllowed(const Location& location, const char* attributeName, const char* allowedPositionsHint, AstAttr::Context context)
{
    if (allowedPositionsHint)
        report(location, "Attribute '@%s' can only be applied to %s", attributeName, allowedPositionsHint);
    else
        report(location, "Attribute '@%s' cannot be applied to %s", attributeName, attributeContextName(context));
}

bool Parser::checkAttributeArgsAreLiterals(const AstArray<AstExpr*>& args, const Location& argsLocation, size_t errorsBeforeArgs)
{
    // A half-typed argument has already reported why it doesn't parse
    if (parseErrors.size() != errorsBeforeArgs)
        return false;

    for (const AstExpr* arg : args)
    {
        if (!isConstantLiteral(arg) && !isLiteralTable(arg))
        {
            report(argsLocation, "Only literals can be passed as arguments for attributes");
            return false;
        }
    }

    return true;
}

bool Parser::attributesFollow() const
{
    return attributeLexemeFollows() || !pendingCommentAttributes.empty();
}

bool Parser::attributeLexemeFollows() const
{
    return lexer.current().type == Lexeme::Attribute || lexer.current().type == Lexeme::AttributeOpen;
}

AstArray<AstAttr*> Parser::takeCommentAttributes(AstAttr::Context context)
{
    if (pendingCommentAttributes.empty())
        return {nullptr, 0};

    TempVector<AstAttr*> attributes(scratchAttr);
    for (const Lexeme& comment : pendingCommentAttributes)
    {
        // Parsing the text after `--` at the comment's position makes every location point into the comment.
        const Position textStart(comment.location.begin.line, comment.location.begin.column + 2);
        FragmentParseResumeSettings resume{DenseHashMap<AstName, AstLocal*>{AstName()}, {}, textStart};

        ParseOptions commentOptions = options;
        commentOptions.parseFragment = resume;
        commentOptions.captureComments = false;
        commentOptions.storeCstData = false;

        Parser parser(comment.data, comment.getLength(), names, allocator, commentOptions);
        parser.parsingCommentAttributes = true;

        // Text after the closing `]` is ignored.
        AstArray<AstAttr*> parsed = parser.parseAttributes(context);

        // A compiler skips a comment it can't read: valid Luau has to keep compiling. reportsAttributeErrors does the same
        // for the checks made after parsing.
        if (!parser.parseErrors.empty() && !options.analysisErrors)
            continue;

        for (AstAttr* attribute : parsed)
        {
            attribute->comment = true;
            attributes.push_back(attribute);
        }

        for (const ParseError& error : parser.parseErrors)
            parseErrors.push_back(error);
    }

    pendingCommentAttributes.clear();
    return copy(attributes);
}

void Parser::checkAttributeLanguage(const Location& location, const char* attributeName, bool hasArguments, AstAttr::Context context)
{
    // Attributes on functions are valid Luau: upstream parses those.
    const bool onFunction = AstAttr::contextAllows(AstAttr::Context::AnyFunction, context);
    if (parsingCommentAttributes || options.language == Language::Luwu || onFunction)
        return;

    const char* language = options.language == Language::Lua ? "Lua" : "Luau";
    report(
        location,
        "Attributes on %s are Luwu-only; in a %s file, write it as the comment '--@[%s%s]' on the line above",
        attributeContextName(context),
        language,
        attributeName,
        hasArguments ? " ..." : ""
    );
    addCommentAttributeFix(location);
}

// Luwu Attributes (rfcs/attributes-for-types-variables-fields-classes.md): the fix that writes the attribute just reported
// at `location` as a comment. It needs an attribute that starts its line, alone in its brackets.
void Parser::addCommentAttributeFix(const Location& location)
{
    size_t begin = lexer.offsetOf(location.begin);
    size_t end = lexer.offsetOf(location.end);
    Location written = location;
    std::string attribute = sourceAt(location);

    if (attribute.front() == '@')
    {
        attribute.erase(0, 1);
    }
    else
    {
        bool aloneInBrackets = location.begin.column >= 2 && lexer.source(begin - 2, begin) == "@[" && lexer.source(end, end + 1) == "]";
        if (!aloneInBrackets)
            return;
        written.begin.column -= 2;
        written.end.column += 1;
        end++;
    }

    std::string indent = sourceAt(Location(Position(written.begin.line, 0), written.begin));
    if (indent.find_first_not_of(" \t") != std::string::npos)
        return;

    std::string comment = "--@[" + attribute + "]";
    std::string title = "Replace '" + sourceAt(written) + "' with '" + comment + "'";
    while (lexer.source(end, end + 1) == " " || lexer.source(end, end + 1) == "\t")
    {
        end++;
        written.end.column++;
    }

    std::string_view next = lexer.source(end, end + 1);
    bool codeFollows = next != "\n" && next != "\r";
    addFixToReported(location, {std::move(title), written, codeFollows ? comment + "\n" + indent : comment});
}

Location Parser::getAttributeStartLocation(
    const AstArray<AstAttr*>& attributes,
    const TempVector<CstAttrList*>* cstAttrLists,
    const Location& defaultLocation
)
{
    LUAU_ASSERT(FFlag::LuauCstAttr);
    if (attributes.size > 0)
    {
        if (cstAttrLists && cstAttrLists->size() > 0)
        {
            Location firstAttrLocation = attributes.data[0]->location;
            const Position atBracketPosition = (*cstAttrLists)[0]->atBracketPosition;

            if (firstAttrLocation.begin < atBracketPosition)
                return firstAttrLocation;
            else
                return Location(atBracketPosition, atBracketPosition);
        }
        else
            return attributes.data[0]->location;
    }
    else if (cstAttrLists && cstAttrLists->size() > 0)
    {
        const Position atBracketPosition = (*cstAttrLists)[0]->atBracketPosition;
        return Location(atBracketPosition, atBracketPosition);
    }
    else
        return defaultLocation;
}

AstStat* Parser::parseAttributedIf(const AstArray<AstAttr*>& attributes)
{
    validateAttributeContexts(attributes, AstAttr::Context::Chain);

    AstStat* node = parseIf();
    if (AstStatIf* stat = node->as<AstStatIf>())
        stat->attributes = attributes;
    return node;
}

AstStat* Parser::parseAttributedMatch(const AstArray<AstAttr*>& attributes)
{
    validateAttributeContexts(attributes, AstAttr::Context::Chain);

    AstStat* node = parseMatchStat();
    if (AstStatMatch* stat = node->as<AstStatMatch>())
        stat->attributes = attributes;
    return node;
}

AstStat* Parser::parseAttributedReturn(const AstArray<AstAttr*>& attributes)
{
    validateAttributeContexts(attributes, AstAttr::Context::Return);

    AstStat* node = parseReturn();

    // Luwu Guards (rfcs/control-flow/guards.md): `return x if c` is an `if` around the `return`
    AstStatIf* guard = node->as<AstStatIf>();
    AstStat* written = guard && guard->thenbody->body.size == 1 ? guard->thenbody->body.data[0] : node;
    if (AstStatReturn* stat = written->as<AstStatReturn>())
        stat->attributes = attributes;
    return node;
}

// attributes local function Name funcbody
// attributes function funcname funcbody
// attributes `declare function' Name`(' [parlist] `)' [`:` Type]
// declare Name '{' Name ':' attributes `(' [parlist] `)' [`:` Type] '}'
AstStat* Parser::parseAttributeStat()
{
    const Location startLocation = lexer.current().location;

    AstArray<AstAttr*> attributes;
    TempVector<CstAttrList*> cstAttrLists(scratchCstAttrList);
    attributes = parseAttributes(AstAttr::Context::Statement, FFlag::LuauCstAttr ? &cstAttrLists : nullptr);

    const Location attributeStart = FFlag::LuauCstAttr ? getAttributeStartLocation(attributes, &cstAttrLists, startLocation)
                                                       : (attributes.size > 0 ? attributes.data[0]->location : startLocation);

    Lexeme::Type type = lexer.current().type;

    switch (type)
    {
    case Lexeme::Type::ReservedFunction:
        validateAttributeContexts(attributes, AstAttr::Context::Function);
        return parseFunctionStat(attributes, FFlag::LuauCstAttr ? &cstAttrLists : nullptr);
    case Lexeme::Type::ReservedLocal:
        return parseLocal(attributeStart, lexer.current().location, attributes, false, FFlag::LuauCstAttr ? &cstAttrLists : nullptr);
    case Lexeme::Type::ReservedIf:
    case Lexeme::Type::ReservedReturn:
        if (FFlag::LuwuAttributesEverywhere)
        {
            AstStat* node = type == Lexeme::Type::ReservedIf ? parseAttributedIf(attributes) : parseAttributedReturn(attributes);
            node->location.begin = attributeStart.begin;
            return node;
        }
        return reportMissingAttributed();
    case Lexeme::Type::Name:
    {
        if (FFlag::LuwuAttributesEverywhere && (matchExpressionFollows() || matchStatementFollows()))
        {
            AstStat* node = parseAttributedMatch(attributes);
            node->location.begin = attributeStart.begin;
            return node;
        }

        if (FFlag::LuauExportValueSyntax && AstName(lexer.current().name) == "export")
        {
            Location keywordLoc = lexer.current().location;
            nextLexeme();
            return parseExportValue(attributeStart, keywordLoc, attributes, FFlag::LuauCstAttr ? &cstAttrLists : nullptr);
        }

        if (strcmp("const", lexer.current().data) == 0)
        {
            Location keywordLoc = lexer.current().location;
            nextLexeme();
            return parseLocal(attributeStart, keywordLoc, attributes, true, FFlag::LuauCstAttr ? &cstAttrLists : nullptr);
        }
        if (declarationsAllowed() && !strcmp("declare", lexer.current().data))
        {
            // A declared function has no body, so it is a function but never an inlinable one.
            validateAttributeContexts(attributes, AstAttr::Context::Function);

            AstExpr* expr = parsePrimaryExpr(/* asStatement= */ true);
            AstStat* declaration = parseDeclaration(expr->location, attributes);
            // Luwu: upstream starts a declared function at `declare`, so removing or moving the statement leaves its
            // attributes behind. It starts at the first one, as a function with a body does.
            if (AstStatDeclareFunction* declared = declaration->as<AstStatDeclareFunction>())
                declared->location.begin = attributeStart.begin;
            return declaration;
        }

        // `type`, `class` and an assignment target all begin with a Name, so they are told apart the
        // way parseStat does it: parse the primary expression and look at what it turned out to be.
        // The order matters and matches parseStat's -- `type = 5` is an assignment to a global named
        // `type`, not a malformed type alias.
        if (FFlag::LuwuAttributesEverywhere)
        {
            AstExpr* expr = parsePrimaryExpr(/* asStatement= */ true);

            if (lexer.current().type == ',' || lexer.current().type == '=')
            {
                validateAttributeContexts(attributes, AstAttr::Context::Assignment);

                AstStat* node = parseAssignment(expr);
                node->location = Location(attributeStart, node->location);
                if (AstStatAssign* assign = node->as<AstStatAssign>())
                    assign->attributes = attributes;
                return node;
            }

            AstName ident = getIdentifier(expr);

            if (ident == "type")
            {
                // A type function is not a position any attribute allows, and it has nowhere to keep
                // them, so they are refused rather than dropped.
                if (lexer.current().type == Lexeme::ReservedFunction)
                    report(Location(attributeStart, expr->location), "Attributes cannot be applied to a type function");
                else
                    validateAttributeContexts(attributes, AstAttr::Context::TypeAlias);

                return parseTypeAlias(attributeStart, /* exported= */ false, expr->location.begin, expr->location, attributes);
            }

            if (ident == "class" && FFlag::LuwuClasses)
            {
                validateAttributeContexts(attributes, AstAttr::Context::Class);
                return parseClassStat(attributeStart, /* exported= */ false, expr->location, attributes);
            }

            if (ident == "trait" && traitsEnabled())
            {
                validateAttributeContexts(attributes, AstAttr::Context::Class);
                return parseClassStat(attributeStart, /* exported= */ false, expr->location, attributes, /* declared= */ false, /* isTrait= */ true);
            }

            if (ident == "enum" && traitsEnabled() && lexer.current().type == Lexeme::Name)
            {
                validateAttributeContexts(attributes, AstAttr::Context::Class);
                return parseClassStat(
                    attributeStart, /* exported= */ false, expr->location, attributes, /* declared= */ false, /* isTrait= */ true, AstTagKind::None, nullptr, std::nullopt, true
                );
            }

            // The expression is already consumed, so name what was attributed rather than quoting a
            // token from past the end of it.
            return reportStatError(
                expr->location,
                copy({expr}),
                {},
                "Expected 'function', 'local function', 'const function', 'declare function', 'type', 'class', 'if', 'match', 'return' or an "
                "assignment after attribute"
            );
        }

        // Without LuwuAttributesEverywhere, any other name is reported by the default case.
        LUAU_FALLTHROUGH;
    }
    default:
        return reportMissingAttributed();
    }
}

AstStat* Parser::reportMissingAttributed()
{
    return reportStatError(
        lexer.current().location,
        {},
        {},
        FFlag::LuwuAttributesEverywhere
            ? "Expected 'function', 'local function', 'const function', 'declare function', 'type', 'class', 'if', 'match', 'return', an "
              "assignment or a function type declaration after attribute, but got %s instead"
            : "Expected 'function', 'local function', 'const function', 'declare function' or a function type declaration after attribute, "
              "but got %s instead",
        lexer.current().toString().c_str()
    );
}

bool isEnoughValues(TempVector<AstExpr*>& values, size_t expected)
{
    if (values.size() > 0)
    {
        AstExpr* last = values.back();
        if (last->is<AstExprCall>() || last->is<AstExprVarargs>())
            return true;
    }
    return values.size() == expected;
}

AstStat* Parser::parseLocal(
    const Location start,
    const Location& keywordLocation,
    const AstArray<AstAttr*>& attributes,
    bool isConst,
    TempVector<CstAttrList*>* cstAttrLists
)
{
    LUAU_ASSERT(cstAttrLists != nullptr ? FFlag::LuauCstAttr : true);

    const Position keywordPosition = keywordLocation.begin;

    // `start` is the start of the whole statement, which with attributes is the first `@` rather
    // than the keyword. The caller has already consumed a `const` keyword, but not a `local` one.
    const Location localKeywordLocation = isConst ? keywordLocation : lexer.current().location;

    if (!isConst)
        nextLexeme(); // local

    if (lexer.current().type == Lexeme::ReservedFunction)
    {
        // A local or const function is resolved at its call sites, so it is one the compiler can inline.
        validateAttributeContexts(attributes, AstAttr::Context::InlinableFunction);

        Lexeme matchFunction = lexer.current();
        nextLexeme();

        Position functionKeywordPosition = matchFunction.location.begin;
        Location functionKeywordLocation = matchFunction.location;

        // The closing 'end' indentation-mismatch diagnostic matches against the column where
        // 'local'/'const' starts rather than 'function', so it gets a patched copy of the token.
        // Luwu: upstream patches `matchFunction` itself, which parseFunctionBody also takes the
        // AstExprFunction's start from, so upstream's function expression starts at 'local'/'const'.
        // Luwu's starts at 'function', so keyword hovers can tell the tokens apart by location.
        Lexeme endMatchLexeme = matchFunction;
        if (endMatchLexeme.location.begin.line == start.begin.line)
            endMatchLexeme.location.begin.column = start.begin.column;

        Name name = parseName("variable name");

        matchRecoveryStopOnToken[Lexeme::ReservedEnd]++;

        auto [body, var] = parseFunctionBody(false, matchFunction, name.name, &name, attributes, isConst, nullptr, &endMatchLexeme);

        matchRecoveryStopOnToken[Lexeme::ReservedEnd]--;

        Location location{start.begin, body->location.end};

        AstStatLocalFunction* node = allocator.alloc<AstStatLocalFunction>(
            location,
            var,
            body,
            isConst,
            isConst ? keywordPosition : Position::missing(),
            start,
            functionKeywordLocation
        );
        if (options.storeCstData)
        {
            cstNodeMap[node] = FFlag::LuauCstAttr && cstAttrLists != nullptr
                                   ? allocator.alloc<CstStatLocalFunction>(copy(*cstAttrLists), keywordPosition, functionKeywordPosition)
                                   : allocator.alloc<CstStatLocalFunction>(keywordPosition, functionKeywordPosition);
        }
        return node;
    }
    else
    {
        // The attributes were parsed before we knew this was a plain binding rather than a local
        // function, so this is where they get checked against the position they landed on.
        if (destructuringFollows())
        {
            if (attributes.size != 0)
                report(attributes.data[0]->location, "Attributes can't be applied to a destructuring declaration");

            return parseDestructuring(start, start, isConst);
        }

        if (attributes.size != 0)
        {
            if (!FFlag::LuwuAttributesEverywhere)
            {
                return reportStatError(
                    lexer.current().location,
                    {},
                    {},
                    "Expected 'function' after local declaration with attribute, but got %s instead",
                    lexer.current().toString().c_str()
                );
            }

            validateAttributeContexts(attributes, AstAttr::Context::Local);
        }

        matchRecoveryStopOnToken['=']++;

        TempVector<Binding> names(scratchBinding);
        AstArray<Position> varsCommaPositions;
        size_t errorsBeforeNames = parseErrors.size();
        if (options.storeCstData)
            parseBindingList(names, false, false, &varsCommaPositions, nullptr, nullptr, isConst);
        else
            parseBindingList(names, false, false, nullptr, nullptr, nullptr, isConst);
        bool namesReportedError = parseErrors.size() > errorsBeforeNames;

        matchRecoveryStopOnToken['=']--;

        TempVector<AstLocal*> vars(scratchLocal);

        TempVector<AstExpr*> values(scratchExpr);
        TempVector<Position> valuesCommaPositions(scratchPosition);

        std::optional<Location> equalsSignLocation;

        if (lexer.current().type == '=')
        {
            equalsSignLocation = lexer.current().location;

            nextLexeme();

            parseExprList(values, options.storeCstData ? &valuesCommaPositions : nullptr);
        }

        for (size_t i = 0; i < names.size(); ++i)
            vars.push_back(pushLocal(names[i]));

        Location end = values.empty() ? lexer.previousLocation() : values.back()->location;

        AstStatLocal* node = allocator.alloc<AstStatLocal>(Location(start, end), copy(vars), copy(values), equalsSignLocation, isConst);
        // Only when attributes are present do `start` and the keyword differ; every other path
        // passes the keyword's own location as `start`, so this keeps those byte-identical.
        node->keywordLocation = attributes.size > 0 ? localKeywordLocation : start;
        node->attributes = attributes;
        if (options.storeCstData)
        {
            cstNodeMap[node] = allocator.alloc<CstStatLocal>(extractAnnotationColonPositions(names), varsCommaPositions, copy(valuesCommaPositions));
        }

        // It is a syntax error when a const declaration *definitely* does
        // not have enough values, for example:
        //
        //  const foo
        //  const bar, baz = 42
        //
        // Both error as there's probably user error (`foo` and `baz` can
        // only ever be `nil`). We report an error but return the
        // declaration as-is, as it's still reasonable syntactically.
        // Luwu: a name that's still being typed (`const` alone) already reported that, so the missing value isn't
        // reported too. Upstream reports both.
        bool missingValue = isConst && !isEnoughValues(values, vars.size()) && !namesReportedError;
        if (missingValue && parsingExport)
            valuelessExports.push_back({node->location, node, /* writtenAsLocal= */ false});
        else if (missingValue)
            report(node->location, "Missing initializer in const declaration");

        return node;
    }
}

// Luwu Destructuring (rfcs/destructuring.md): `.{` or `name.{` right after `local`/`const`. Neither `name.` nor
// `{` can start anything else there, so both are parsed as a (malformed) destructuring for a useful error. So is a `.`
// with no `{` yet, while the pattern is being typed.
bool Parser::destructuringFollows()
{
    if (lexer.current().type == '{')
        return true;

    if (lexer.current().type == '.')
        return destructurePatternFollows() || dotTableMissingBraceFollows();

    return lexer.current().type == Lexeme::Name && lexer.lookahead().type == '.' && !nextLineStartsUnpatternedStatement();
}

// Luwu Destructuring (rfcs/destructuring.md): `name.` on the next line, which starts a statement of its own (`local`
// above `total.x = 1`), not a pattern. A `.{` after the name is still a pattern however it's indented.
bool Parser::nextLineStartsUnpatternedStatement()
{
    Lexeme::Type afterDot = lexer.lookaheadSecond().type;
    return afterDot != '{' && afterDot != '(' && afterDot != '[' && nextLineStartsStatement(cantFollowBindingName);
}

// Luwu Destructuring (rfcs/destructuring.md): `.{`, `.(` or `.[`, which start a pattern where a binding goes
bool Parser::destructurePatternFollows()
{
    return dotTableFollows() || positionalPatternFollows() || arrayPatternFollows();
}

// Luwu Destructuring (rfcs/destructuring.md): `.(`, a positional pattern where a binding goes
bool Parser::positionalPatternFollows()
{
    return lexer.current().type == '.' && lexer.lookahead().type == '(';
}

// Luwu Destructuring (rfcs/destructuring.md): `.[`, an array pattern where a binding goes
bool Parser::arrayPatternFollows()
{
    return lexer.current().type == '.' && lexer.lookahead().type == '[';
}

// Luwu Destructuring (rfcs/destructuring.md): `.{`, which starts a pattern where a binding goes and a `.{x}` table
// (parseDotTableConstructor) where an expression goes.
bool Parser::dotTableFollows()
{
    return lexer.current().type == '.' && lexer.lookahead().type == '{';
}

// Luwu Destructuring (rfcs/destructuring.md): a `.` where an expression goes, with no `{` after it yet. Only in Luwu
// code with destructuring on; anywhere else it's the stray `.` it always was.
bool Parser::dotTableMissingBraceFollows()
{
    return destructuringAvailable() && lexer.current().type == '.' && lexer.lookahead().type != '{';
}

// Luwu Destructuring (rfcs/destructuring.md): whether this code can use destructuring, so that a `.` with no `{` after
// it can be read as a pattern or table still being typed
bool Parser::destructuringAvailable()
{
    return FFlag::LuwuDestructuring && options.language == Language::Luwu;
}

// Luwu Destructuring (rfcs/destructuring.md): whether the `.{...}` at the current token is followed by `=`, `:` or `,`,
// i.e. `name.{x} = t` is a declaration missing its keyword rather than the call `name.{x}`. Only a statement that starts
// with `name.{` asks, and it scans a copy of the lexer, so the parser itself never backtracks.
bool Parser::destructuringAssignmentFollows()
{
    Lexer scan = lexer;
    scan.next(); // .

    int depth = 0;
    for (Lexeme::Type type = scan.current().type; type != Lexeme::Eof; type = scan.next().type)
    {
        if (type == '{')
            depth++;
        else if (type == '}')
            depth--;

        if (depth == 0)
            break;
    }

    Lexeme::Type after = scan.next().type;
    return after == '=' || after == ':' || after == ',';
}

// Luwu Destructuring (rfcs/destructuring.md): the declaration desugars to one `local`/`const` per binding, in
// source order. The value goes to the named local, or to a hidden one, and each field is read from there:
//
//   const fs.{readfile as rf, path} = require("@std/fs")
//
//   const fs = require("@std/fs")
//   const rf = fs.readfile
//   const path = fs.path
//
// The first statement is returned; the rest are left in pendingStatements for parseBlockNoScope.
AstStat* Parser::parseDestructuring(const Location& start, const Location& keywordLocation, bool isConst, std::optional<Name> name)
{
    DestructureTarget target;
    target.name = name;

    Location equalsLocation;
    AstExpr* value = parseDestructuringDeclaration(start, target, equalsLocation);
    Location location(start, value->location);

    std::vector<AstStat*> statements = declareDestructured(target, value, location, keywordLocation, equalsLocation, isConst);
    pendingStatements.insert(pendingStatements.end(), statements.begin() + 1, statements.end());

    return statements.front();
}

// Luwu Destructuring (rfcs/destructuring.md): the declarations that bind `target` to `value`, the first with the pattern.
// Errors about a glob in the pattern name `source` as what it reads from, or `value` when `source` is NULL.
std::vector<AstStat*> Parser::declareDestructured(
    const DestructureTarget& target,
    AstExpr* value,
    const Location& location,
    const Location& keywordLocation,
    const Location& equalsLocation,
    bool isConst,
    AstExpr* source
)
{
    std::vector<AstStat*> statements;
    size_t globsBefore = globs.size();
    AstDestructurePattern pattern = desugarDestructuring(target, value, location, equalsLocation, isConst, statements);
    if (globs.size() > globsBefore)
        describeDeclaredGlobs(pattern, source ? source : value, location);

    AstStatLocal* first = statements.front()->as<AstStatLocal>();
    LUAU_ASSERT(first);
    first->keywordLocation = keywordLocation;
    if (target.patternLocation)
        first->destructure = allocator.alloc<AstDestructurePattern>(pattern);

    // Upstream's destructuring RFC (luau-lang/rfcs#260) is still open, so none of this is Luau syntax yet.
    for (AstStat* statement : statements)
    {
        statement->luwuOnly = true;

        if (statement != first)
            statement->as<AstStatLocal>()->destructuredFrom = first;
    }
    return statements;
}

// Parses everything after the `local`/`const` keyword of a destructuring binding: the optional name (unless the
// caller already parsed it into `target`), the pattern, an optional annotation, `=` and the value. Returns the
// value. `start` is where the declaration starts. Shared by destructuring declarations and `if local` clauses.
AstExpr* Parser::parseDestructuringDeclaration(const Location& start, DestructureTarget& target, Location& equalsLocation)
{
    size_t errorsBeforePattern = parseErrors.size();
    if (!target.name && lexer.current().type == Lexeme::Name)
        target.name = parseName("variable name");

    // JavaScript's `local {x, y} = t`
    if (lexer.current().type == '{')
    {
        Location brace = lexer.current().location;
        report(brace, "Destructuring needs a '.' before '{': 'local .{x, y} = t'");
        addEditToReported(brace, Location(brace.begin, brace.begin), ".");
    }

    parseDestructurePattern(target);

    if (lexer.current().type == ':')
    {
        nextLexeme();
        target.annotation = parseType();
    }

    equalsLocation = lexer.current().location;
    AstExpr* value = nullptr;

    // A pattern still being typed already reported what's wrong with it; the missing value isn't reported on top
    bool patternReportedError = parseErrors.size() > errorsBeforePattern;

    if (lexer.current().type == '=')
    {
        nextLexeme();
        value = parseExpr();
    }
    else if (patternReportedError)
    {
        value = allocator.alloc<AstExprError>(Location(lexer.previousLocation().end, 0), copy<AstExpr*>({}), unsigned(parseErrors.size() - 1));
    }
    else
    {
        value = reportExprError(lexer.current().location, {}, "Expected '=' and a value after the destructuring pattern");
    }

    if (lexer.current().type == ',')
    {
        Location extra = lexer.current().location;
        TempVector<AstExpr*> rest(scratchExpr);
        nextLexeme();
        parseExprList(rest);
        report(Location(extra, lexer.previousLocation()), "A destructuring declaration takes exactly one value");
    }

    checkLuwuFeature(Location(start, value->location), kDestructuringFeature, FFlag::LuwuDestructuring);

    return value;
}

static bool isClosingBracket(Lexeme::Type type)
{
    return type == '}' || type == ')' || type == ']';
}

// Parses `.{ fieldlist }` into `target`, starting at the `.` (or at the `{`, when the caller already reported
// the missing `.`). A malformed field gets one error that names the form that works, and parsing resumes at the
// next field so the rest of the pattern still binds.
void Parser::parseDestructurePattern(DestructureTarget& target)
{
    unsigned int oldRecursionCount = recursionCounter;
    incrementRecursionCounter("destructuring");

    Location begin = lexer.current().location;
    if (lexer.current().type == '.')
        nextLexeme();

    const char* kind = target.table ? "key" : "field";

    if (lexer.current().type == '(' || lexer.current().type == '[')
    {
        parseDestructureElements(target);
        target.patternLocation = Location(begin, *target.patternLocation);
        recursionCounter = oldRecursionCount;
        return;
    }

    Lexeme open = lexer.current();
    size_t errorsBefore = parseErrors.size();

    // `name.` with no `{` yet: the fields aren't parsed from the code after it, which is usually the next line
    if (!consumeExpected(Lexeme::Type('{'), "destructuring"))
    {
        target.patternLocation = Location(begin, lexer.previousLocation());
        target.closed = false;
        recursionCounter = oldRecursionCount;
        return;
    }

    if (lexer.current().type == '}' && target.table)
        reportEmptyTablePattern(Location(begin, lexer.current().location));
    else if (lexer.current().type == '}')
        report(Location(begin, lexer.current().location), "A destructuring pattern needs at least one field");

    while (lexer.current().type != '}' && lexer.current().type != Lexeme::Eof && !blockKeywordFollows())
    {
        bool startsField = lexer.current().type == Lexeme::Name || lexer.current().type == '[' || lexer.current().type == Lexeme::Number ||
                           (parsingPattern && patternBindingKeywordFollows());
        bool startsGlob = lexer.current().type == '*' && FFlag::LuwuDestructuring;
        if (startsGlob)
        {
            Location star = lexer.current().location;
            nextLexeme();

            // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md)
            if (parsingPattern)
                report(star, "Name the %ss to read: a pattern after 'is' can't use '*'", kind);
            else if (target.starLocation)
                report(star, "A pattern can have only one '*'");
            else
                target.starLocation = star;
        }
        else if (target.table && arrayElementFollows())
        {
            report(
                lexer.current().location,
                "Table patterns match keys, not array elements. Read an element by its index, like '[1] as first'"
            );
            skipArrayElements();
        }
        else if (!startsField)
        {
            reportDestructureKeyError(target.table);
            skipDestructureField();
        }
        else
        {
            // `{const}` was reported for its missing name and has no field to look up
            DestructureField field = parseDestructureField(target.table);
            if (target.table)
                requireTableKey(field);
            if (field.key.name != nameError)
                target.fields.push_back(std::move(field));
        }

        if (lexer.current().type == ',')
        {
            nextLexeme();
            continue;
        }

        // A `)` or `]` here closes something outside the pattern, which skipping a field never moves past
        bool ended = lexer.current().type == Lexeme::Eof || isClosingBracket(lexer.current().type) || blockKeywordFollows();
        if (ended)
            break;

        // Two fields with no comma between them: report it and carry on with the next field
        if (lexer.current().type == Lexeme::Name)
        {
            report(lexer.current().location, "Expected ',' between destructured %ss, got '%s'", kind, lexer.current().name);
            continue;
        }

        report(lexer.current().location, "Expected ',' or '}' after a destructured %s, got %s", kind, lexer.current().toString().c_str());
        skipDestructureField();

        if (lexer.current().type == ',')
            nextLexeme();
    }

    // an unclosed pattern that already has an error doesn't need another
    bool alreadyReported = blockKeywordFollows() && parseErrors.size() > errorsBefore;
    target.patternLocation = Location(begin, lexer.current().location);
    target.closed = !alreadyReported && expectMatchAndConsume('}', open);

    recursionCounter = oldRecursionCount;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): whether a keyword that can't be part of a pattern
// follows, like the `then` in `if x is { kind then`. It ends a pattern that isn't closed.
bool Parser::blockKeywordFollows() const
{
    if (!parsingPattern)
        return false;

    switch (lexer.current().type)
    {
    case Lexeme::ReservedThen:
    case Lexeme::ReservedDo:
    case Lexeme::ReservedEnd:
    case Lexeme::ReservedElse:
    case Lexeme::ReservedElseif:
        return true;
    default:
        return false;
    }
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `x is {}`. `location` is the braces.
void Parser::reportEmptyTablePattern(const Location& location)
{
    // prose: quick fix added
    report(location, "Did you mean 'table'? A table pattern needs at least one key, and 'is table' matches every table");
    addEditToReported(location, location, "table");
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): whether a value that names no key starts here, as in
// `x is { "a", "b" }`
bool Parser::arrayElementFollows()
{
    const Lexeme& next = lexer.lookahead();
    bool endsAfterOne = next.type == ',' || next.type == '}';
    Lexeme::Type type = lexer.current().type;
    if (type == Lexeme::QuotedString || type == Lexeme::RawString || type == Lexeme::Number)
        return endsAfterOne;

    return type == Lexeme::ReservedNil || literalPatternFollows();
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): skips the rest of a table pattern written like an array,
// up to its `}`
void Parser::skipArrayElements()
{
    LUAU_ASSERT(!parseErrors.empty());
    skipDestructureField();
    while (lexer.current().type == ',')
    {
        nextLexeme();
        skipDestructureField();
    }
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a key without a test (`{ player }`) is tested with `is
// not nil` because it only matches a table that has the key
void Parser::requireTableKey(DestructureField& field)
{
    DestructureTarget& target = field.target;
    if (target.test || !(target.name || target.placeholder))
        return;

    // nothing in the source stands for the test
    Location location(field.key.location.end, 0);
    PatternAlternative missing;
    missing.location = location;
    missing.operand = allocator.alloc<AstExprConstantNil>(location);

    Pattern present;
    present.location = location;
    present.keywordLocation = location;
    present.negated = true;
    present.implicit = true;
    present.alternatives.push_back(std::move(missing));
    target.test = std::make_shared<Pattern>(std::move(present));
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): reports a binding in a pattern named like a keyword, or
// `is` with the pattern after it left out (`Box(is)`). Returns whether it reported one.
bool Parser::reportPatternBindingName(const Name& binding)
{
    const char* name = binding.name.value;
    if (binding.name == "is")
    {
        report(
            binding.location,
            "Did you forget the type or value to test against? Binding a variable named 'is' within a pattern is likely a mistake"
        );
        return true;
    }

    if (binding.name == "continue" || binding.name == "give")
    {
        report(binding.location, "'%s' is a keyword and can't name a variable in a pattern", name);
        return true;
    }

    return false;
}

// `( elementlist )` of a positional pattern or `[ elementlist ]` of an array pattern, after its `.`. Each element is a
// binding of its own, read by position or by index.
void Parser::parseDestructureElements(DestructureTarget& target)
{
    Lexeme open = lexer.current();
    size_t errorsBefore = parseErrors.size();
    nextLexeme(); // ( or [

    bool array = open.type == '[';
    Lexeme::Type close = array ? Lexeme::Type(']') : Lexeme::Type(')');
    const char* kind = array ? "array" : "positional";
    const char* example = array ? "'local t.[x] = ...'" : "'local t.(x) = ...'";
    target.positional = !array;
    target.array = array;

    if (lexer.current().type == close)
        report(Location(open.location, lexer.current().location), "A%s %s pattern needs at least one element", array ? "n" : "", kind);

    while (lexer.current().type != close && lexer.current().type != Lexeme::Eof && !blockKeywordFollows())
    {
        bool startsPattern = parsingPattern && (patternWithoutKeywordFollows() || patternBindingKeywordFollows());
        bool startsElement = lexer.current().type == Lexeme::Name || lexer.current().type == '.' || startsPattern;
        if (startsElement && target.openEnded)
            report(lexer.current().location, "Put '..' after the last element: '.(a, b, ..)'");

        bool startsGlob = lexer.current().type == '*' && FFlag::LuwuDestructuring;
        if (lexer.current().type == Lexeme::Dot2 && target.bundle)
        {
            // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `..` lets a bundle pattern match more
            // values, and `.. as rest` binds them as a bundle
            target.openEnded = true;
            nextLexeme();
            if (lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == "as")
            {
                nextLexeme();
                target.restHasKeyword = patternBindingKeywordFollows();
                target.restIsMutable = lexer.current().type == Lexeme::ReservedLocal;
                Name rest = target.restHasKeyword ? parsePatternBindingAfterKeyword() : parseName("variable name");
                if (target.restHasKeyword || checkPatternName(rest, /* arm= */ ""))
                    target.rest = rest;
            }
        }
        else if (startsGlob)
        {
            Location star = lexer.current().location;
            nextLexeme();

            // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md)
            if (parsingPattern)
                report(star, "Name the values to read: a pattern after 'is' can't use '*'");
            else if (target.starLocation)
                report(star, "A pattern can have only one '*'");
            else
                target.starLocation = star;
        }
        else if (startsElement)
        {
            // The error of a `*` can't say which values it stands for when others come after it
            bool followsStar = target.starLocation && target.starLocation->end <= lexer.current().location.begin;
            if (followsStar)
                report(*target.starLocation, "Move '*' to the end of the pattern: it stands for the values after the ones you name");

            DestructureField element{Name(AstName(), lexer.current().location), std::nullopt, {}};
            parseDestructureTarget(element.target);
            target.fields.push_back(std::move(element));
        }
        else if (lexer.current().type == Lexeme::Dot3)
        {
            report(lexer.current().location, "Destructuring has no rest pattern; bind the value with a name to keep the rest: %s", example);
            skipDestructureField();
        }
        else
        {
            report(lexer.current().location, "Expected a name or a pattern in the %s pattern, got %s", kind, lexer.current().toString().c_str());
            skipDestructureField();
        }

        if (lexer.current().type == ',')
        {
            nextLexeme();
            continue;
        }

        // A closer that isn't this pattern's closes something outside it, which skipping an element never moves past
        if (lexer.current().type == Lexeme::Eof || isClosingBracket(lexer.current().type) || blockKeywordFollows())
            break;

        if (lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == "as")
        {
            // `.(a as b)`: an element is a binding already and has nothing to rename
            Location as = lexer.current().location;
            skipDestructureField();
            Location renaming(as, lexer.previousLocation());
            report(
                renaming,
                "Remove 'as': %s elements take the name written in their place, and 'as' only renames fields of '.{...}'",
                kind
            );
            addEditToReported(renaming, renaming, "");
        }
        else if (lexer.current().type == '=')
        {
            Location equals = lexer.current().location;
            skipDestructureField();
            report(
                Location(equals, lexer.previousLocation()),
                "Destructured elements can't have default values: a missing element is nil, or whatever the value's '__index' gives"
            );
        }
        else
        {
            report(
                lexer.current().location,
                "Expected ',' or '%c' after a%s %s element, got %s",
                char(close),
                array ? "n" : "",
                kind,
                lexer.current().toString().c_str()
            );
            skipDestructureField();
        }

        if (lexer.current().type == ',')
            nextLexeme();
    }

    // an unclosed pattern that already has an error doesn't need another
    bool alreadyReported = blockKeywordFollows() && parseErrors.size() > errorsBefore;
    target.patternLocation = Location(open.location, lexer.current().location);
    target.closed = !alreadyReported && expectMatchAndConsume(char(close), open);
}

// target ::= Name [pattern] [`:' Type] | pattern [`:' Type]
// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): in a pattern after `is`, a target can also be
// `is <pattern>` with no name (`Err(is NotFound)`), which tests the value and binds nothing as `_ is <pattern>` does. A
// lone `is` (`Err(is)`) is reported by reportPatternBindingName.
void Parser::parseDestructureTarget(DestructureTarget& target)
{
    if (parsingPattern)
        parsePatternBindingName(target);
    else if (lexer.current().type == Lexeme::Name)
        target.name = parseName("variable name");

    if (lexer.current().type == '.')
        parseDestructurePattern(target);

    parseBindingTest(target);

    if (lexer.current().type == ':')
    {
        nextLexeme();
        target.annotation = parseType();
        rejectPatternAnnotation(target);
    }
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): whether a pattern that binds no name starts here, in an
// element or after a field's `as`: `is <pattern>`, or one written without `is`. `name.{x}`, `name.(x)`, and `name.[x]`
// bind `name` and destructure it.
bool Parser::testWithoutNameFollows()
{
    if (patternFollows())
        return true;
    if (!patternWithoutKeywordFollows())
        return false;
    if (lexer.lookahead().type != '.')
        return true;

    Lexeme::Type afterDot = lexer.lookaheadSecond().type;
    return afterDot != '{' && afterDot != '(' && afterDot != '[';
}

static bool isPatternKeyword(const Lexeme& lexeme);

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): reads the `| Dog` left after a name in a pattern that has
// already been reported, to reach the element after it
void Parser::skipBindingAlternatives()
{
    LUAU_ASSERT(!parseErrors.empty());
    bool outer = std::exchange(skippingAlternatives, true);
    while (lexer.current().type == '|')
    {
        nextLexeme();
        if (isPatternKeyword(lexer.current()))
            nextLexeme();

        Pattern rest;
        parsePatternAlternatives(rest, "");
    }
    skippingAlternatives = outer;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `[const | local] name` in an element of a pattern or
// after a field's `as`. It leaves `target` without a name when a test starts here instead. A name that's reported binds
// nothing, and then the pattern doesn't also report a binding where none is allowed. A reported name before `is` still
// binds where it can. Otherwise each use of it would be another error.
void Parser::parsePatternBindingName(DestructureTarget& target)
{
    if (testWithoutNameFollows())
        return;

    if (patternBindingKeywordFollows())
    {
        target.hasKeyword = true;
        target.isMutable = lexer.current().type == Lexeme::ReservedLocal;
        target.name = parsePatternBindingAfterKeyword();
        if (lexer.current().type == '|')
        {
            reportAlternativesOfBinding(*target.name, /* hasKeyword= */ true, /* arm= */ "");
            skipBindingAlternatives();
        }
        return;
    }

    if (lexer.current().type != Lexeme::Name)
        return;

    Name name = parseName("variable name");
    bool elementEnds = lexer.current().type == ',' || isClosingBracket(lexer.current().type);
    bool reported = elementEnds && reportPatternBindingName(name);
    if (lexer.current().type == '|')
    {
        // `Some(Cat | Dog)`: a name that binds has no alternatives
        reportAlternativesOfBinding(name, /* hasKeyword= */ false, /* arm= */ "");
        skipBindingAlternatives();
    }
    else if (!reported)
    {
        bool testedBinding = patternBindings.allowed && isPatternKeyword(lexer.current());
        if (checkPatternName(name, /* arm= */ "") || testedBinding)
        {
            target.name = name;
            return;
        }
    }

    // a test after the name stands on its own, like `Some(is number)`
    if (!patternFollows())
        target.placeholder = name.location;
}

// field ::= Name [`.' `{' fieldlist `}'] | Name `as' target | `[' exp `]' `as' target | Number `as' target
Parser::DestructureField Parser::parseDestructureField(bool inTablePattern)
{
    if (lexer.current().type == '[' || lexer.current().type == Lexeme::Number)
        return parseDestructureKeyField(inTablePattern);

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `{local name}`. In `{const as name}` the field's
    // name is `const`.
    bool constField = lexer.lookahead().type == Lexeme::Name && AstName(lexer.lookahead().name) == "as";
    bool hasKeyword = parsingPattern && patternBindingKeywordFollows() && !constField;
    Lexeme keyword = lexer.current();
    DestructureField field{hasKeyword ? parsePatternBindingAfterKeyword() : parseName("field name"), std::nullopt, {}};
    field.target.hasKeyword = hasKeyword;
    field.target.isMutable = hasKeyword && keyword.type == Lexeme::ReservedLocal;
    const char* key = field.key.name.value;

    if (lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == "as")
    {
        field.asLocation = lexer.current().location;
        nextLexeme();

        if (hasKeyword)
        {
            const char* word = field.target.isMutable ? "local" : "const";
            report(keyword.location, "Write '%s' after 'as', before the name it binds: '%s as %s name'", word, key, word);
        }

        if (parsingPattern && (testWithoutNameFollows() || patternBindingKeywordFollows() || lexer.current().type == Lexeme::Name))
        {
            parsePatternBindingName(field.target);
        }
        else if (lexer.current().type == Lexeme::Name)
        {
            field.target.name = parseName("variable name");
        }
        else if (lexer.current().type != '.')
        {
            report(lexer.current().location, "Expected a name or '.{' after 'as', got %s", lexer.current().toString().c_str());
            // Bind the field under its own name so the rest of the declaration still parses, placed in the gap after
            // `as` where the name will be written, so tools see a cursor there as being on a binding name
            field.target.name = Name(field.key.name, Location(field.asLocation->end, lexer.current().location.begin));
        }
    }
    else
    {
        field.target.name = field.key;
    }

    if (lexer.current().type == '.' && lexer.lookahead().type == Lexeme::Name)
    {
        // `key.inner`: a path, which a pattern doesn't have
        const char* inner = lexer.lookahead().name;
        Location path(field.key.location, lexer.lookahead().location);
        report(
            path,
            "To take '%s' out of '%s', write '%s.{%s}' to bind both, or '%s as .{%s}' to bind only '%s'",
            inner,
            key,
            key,
            inner,
            key,
            inner,
            inner
        );

        bool renamed = field.asLocation && field.target.name;
        bool wholePath = lexer.lookaheadSecond().type != '.' && sourceAt(field.key.location) == key;
        if (wholePath && !renamed)
        {
            addEditToReported(path, path, format("%s.{%s}", key, inner));
            addEditToReported(path, path, format("%s as .{%s}", key, inner));
        }
        skipDestructureField();

        // `key as .inner` reaches here with nothing to bind the field to
        if (!field.target.name)
            field.target.name = field.key;

        return field;
    }

    if (lexer.current().type == '.')
        parseNestedPattern(field.target, field.key.location, inTablePattern);

    parseBindingTest(field.target);

    if (lexer.current().type == ':')
    {
        nextLexeme();
        field.target.annotation = parseType();
        rejectPatternAnnotation(field.target);

        // `key: T as name`: the annotation types what `as` binds, so it goes after it
        bool asAfterAnnotation = !field.asLocation && lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == "as";
        if (asAfterAnnotation)
        {
            Location as = lexer.current().location;
            nextLexeme();
            std::optional<Name> renamed = parseNameOpt("variable name");
            Location renaming(as, lexer.previousLocation());
            report(
                renaming,
                "An annotation goes after the name it types: '%s as %s: T'",
                key,
                renamed ? renamed->name.value : "name"
            );
            if (renamed)
            {
                field.target.name = renamed;

                // everything between the field and its new name is the annotation
                Location annotation(field.key.location.end, field.target.annotation->location.end);
                std::string reordered = format(" as %s", renamed->name.value) + sourceAt(annotation);
                addEditToReported(renaming, Location(field.key.location.end, renamed->location.end), std::move(reordered));
            }
        }
    }

    bool testsWithEquals = inTablePattern && (lexer.current().type == '=' || lexer.current().type == Lexeme::Equal);
    if (testsWithEquals)
    {
        parseTestWithEquals(field);
    }
    else if (lexer.current().type == '=')
    {
        // A default value, which destructuring doesn't have: parse it so it doesn't cascade into more errors
        Location equals = lexer.current().location;
        nextLexeme();
        bool inPattern = parsingPattern;
        parsingPattern = false;
        AstExpr* defaultValue = parseExpr();
        parsingPattern = inPattern;
        report(
            Location(equals, defaultValue->location),
            "Destructured fields can't have default values: a missing field is nil, or whatever the value's '__index' gives"
        );
    }

    return field;
}

// `[key] as target` or `position as target`, which bind under a name of their own since the key isn't one
Parser::DestructureField Parser::parseDestructureKeyField(bool inTablePattern)
{
    Lexeme open = lexer.current();
    DestructureField field{Name(AstName(), open.location), std::nullopt, {}};
    size_t errorsBeforeKey = parseErrors.size();

    if (open.type == '[')
    {
        nextLexeme();
        // ordinary code, where a destructuring declaration nested in it can't test its bindings
        bool inPattern = parsingPattern;
        parsingPattern = false;
        field.keyExpr = parseExpr();
        parsingPattern = inPattern;
        expectMatchAndConsume(']', open);
        field.key = Name(AstName(), Location(open.location, lexer.previousLocation()));
    }
    else
    {
        nextLexeme();
        std::string written(open.data, open.getLength());
        unsigned position = parsePositionNumber(open.location, written, "5");
        field.keyExpr = allocator.alloc<AstExprConstantNumber>(open.location, double(position == 0 ? 1 : position));
        field.keyIsPosition = true;
    }

    if (lexer.current().type != Lexeme::Name || AstName(lexer.current().name) != "as")
    {
        // a key still being written already reported what's wrong with it
        if (parseErrors.size() == errorsBeforeKey)
        {
            const char* form = field.keyIsPosition ? "a position" : "a key in brackets";
            const char* written = field.keyIsPosition ? "5 as name" : "[key] as name";
            report(field.key.location, "Bind %s to a name with 'as': '%s'", form, written);
        }
        skipDestructureField();
        return field;
    }

    field.asLocation = lexer.current().location;
    nextLexeme();

    if (parsingPattern && (testWithoutNameFollows() || patternBindingKeywordFollows() || lexer.current().type == Lexeme::Name))
        parsePatternBindingName(field.target);
    else if (lexer.current().type == Lexeme::Name)
        field.target.name = parseName("variable name");
    else if (lexer.current().type != '.')
        report(lexer.current().location, "Expected a name or '.{' after 'as', got %s", lexer.current().toString().c_str());

    if (lexer.current().type == '.')
        parseNestedPattern(field.target, field.key.location, inTablePattern);

    parseBindingTest(field.target);

    if (lexer.current().type == ':')
    {
        nextLexeme();
        field.target.annotation = parseType();
        rejectPatternAnnotation(field.target);
    }

    return field;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): an annotation on a binding in a pattern after `is`
// (`Cat(name: string)`), which would only claim a type the pattern can test. It's reported, with the test to write
// instead, and dropped.
void Parser::rejectPatternAnnotation(DestructureTarget& target)
{
    if (!parsingPattern || !target.annotation)
        return;

    const char* name = target.name ? target.name->name.value : "name";
    std::string type = "Type";
    AstTypeReference* reference = target.annotation->as<AstTypeReference>();
    if (reference && !reference->prefix && !reference->hasParameterList)
        type = reference->name.value;

    report(
        target.annotation->location,
        "Type annotations are not valid in this position, use '%s is %s' here to perform a runtime check within this pattern",
        name,
        type.c_str()
    );
    target.annotation = nullptr;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `is <pattern>` after a binding in a pattern after `is`
// (`Cat(name, age is number)`), which tests the bound value
void Parser::parseBindingTest(DestructureTarget& target)
{
    // `_` binds nothing in a pattern (`inner as _ is Some(x)`): the value goes to a hidden local that only its test reads
    if (parsingPattern && target.name && target.name->name == "_")
    {
        target.placeholder = target.name->location;
        target.name.reset();
    }

    bool unnamed = !target.name && !target.placeholder && !target.patternLocation && !target.test;
    if (parsingPattern && (isPatternKeyword(lexer.current()) || (unnamed && patternWithoutKeywordFollows())))
    {
        std::string subject = target.name ? target.name->name.value : "";
        target.test = std::make_shared<Pattern>(parsePattern(subject, /* ofExpression= */ false));
    }
}

// Luwu Destructuring (rfcs/destructuring.md): the most positions `x.1` and `.{ 1 as a }` can name, which is the most
// LOP_GETPOSITIONAL reads. Luwu Tags (rfcs/tags.md): its last operand value is `.0` (LBC_POSITION_ZERO).
static constexpr unsigned kMaxPosition = 255;

static bool isDigitChar(char c)
{
    return c >= '0' && c <= '9';
}

unsigned Parser::parsePositionNumber(const Location& location, const std::string& written, const char* example)
{
    bool digits = !written.empty() && std::all_of(written.begin(), written.end(), isDigitChar);
    if (!digits)
    {
        report(location, "A position is a whole number, like '%s'", example);
        return 0;
    }
    if (written == "0")
    {
        report(location, "Positions start at 1");
        return 0;
    }
    if (written[0] == '0')
    {
        report(location, "Write the position without leading zeros");
        size_t firstDigit = written.find_first_not_of('0');
        if (firstDigit != std::string::npos && sourceAt(location) == written)
            addEditToReported(location, location, written.substr(firstDigit));
        return 0;
    }
    if (written.size() > 3 || std::stoul(written) > kMaxPosition)
    {
        report(location, "Positions past %u can't be written this way; read a larger one from a bundle with '[%s]'", kMaxPosition, written.c_str());
        return 0;
    }
    return unsigned(std::stoul(written));
}

// Something other than a name, a key in brackets or a position where a field's key goes.
void Parser::reportDestructureKeyError(bool inTablePattern)
{
    const Lexeme& current = lexer.current();

    bool nestedWithoutField = current.type == '{' || current.type == '.';
    bool stringKey = current.type == Lexeme::QuotedString || current.type == Lexeme::RawString;

    if (current.type == Lexeme::Dot3)
        report(current.location, "Destructuring has no rest pattern; bind the value with a name to keep the rest: 'local t.{x} = ...'");
    else if (nestedWithoutField && inTablePattern)
        report(current.location, "A nested pattern needs the key it's for: 'key.{...}' or 'key as .{...}'");
    else if (nestedWithoutField)
        report(current.location, "A nested pattern needs the field it destructures: 'field.{...}' or 'field as .{...}'");
    else if (stringKey)
    {
        report(current.location, "A string key goes in brackets: '[\"key\"] as name'");
        const Lexeme& next = lexer.lookahead();
        if (next.type == Lexeme::Name && AstName(next.name) == "as")
            addEditToReported(current.location, current.location, "[" + sourceAt(current.location) + "]");
    }
    else
    {
        const char* expected = inTablePattern ? "a key in the table pattern" : "a field name in the destructuring pattern";
        report(current.location, "Expected %s, got %s", expected, current.toString().c_str());
    }
}

// Skips to the `,`, `}`, `)` or `]` that ends the current field or element, stepping over anything bracketed inside it.
// It stops at a closer without consuming it, so the loops that call it end at any closer.
void Parser::skipDestructureField()
{
    int depth = 0;

    while (lexer.current().type != Lexeme::Eof)
    {
        Lexeme::Type type = lexer.current().type;

        if (depth == 0 && (type == ',' || type == '}' || type == ')' || type == ']' || blockKeywordFollows()))
            return;

        if (type == '{' || type == '(' || type == '[')
            depth++;
        else if (type == '}' || type == ')' || type == ']')
            depth--;

        nextLexeme();
    }
}

AstDestructurePattern Parser::desugarDestructuring(
    const DestructureTarget& target,
    AstExpr* value,
    const Location& location,
    const Location& equalsLocation,
    bool isConst,
    std::vector<AstStat*>& out,
    bool tested
)
{
    AstLocal* local = nullptr;
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `local name` in a pattern, whose other names are const
    bool constBinding = isConst && !target.isMutable;

    if (target.name)
    {
        local = pushLocal(Binding(*target.name, target.annotation, Position{0, 0}, constBinding));
        local->hasPatternKeyword = target.hasKeyword;
    }
    else
    {
        // Code can't name the hidden local, so it never enters the scope: nothing can shadow it or be
        // shadowed by it, and the linter has nothing to report about it.
        local = allocator.alloc<AstLocal>(
            nameDestructured,
            target.patternLocation.value_or(location),
            /* shadow= */ nullptr,
            functionStack.size() - 1,
            functionStack.back().loopDepth,
            target.annotation,
            isConst
        );
    }

    out.push_back(allocator.alloc<AstStatLocal>(location, copy({local}), copy({value}), equalsLocation, constBinding));

    AstDestructurePattern pattern = desugarDestructureFields(target, local, isConst, out);
    if (target.test)
        pattern.test = appendPatternTest(*target.test, local, out, local->location, tested);
    return pattern;
}

// The fields of `target`'s pattern, read from `local` (already declared): one `local`/`const` per binding, appended
// to `out`. Returns the pattern's source form.
AstDestructurePattern Parser::desugarDestructureFields(const DestructureTarget& target, AstLocal* local, bool isConst, std::vector<AstStat*>& out)
{
    AstDestructurePattern pattern;
    pattern.local = local;
    pattern.location = target.patternLocation;
    pattern.closed = target.closed;
    pattern.positional = target.positional;
    pattern.array = target.array;
    pattern.placeholder = target.placeholder;

    // Read before the fields: its error says more than one a field raises
    if (target.starLocation)
    {
        Location patternLocation = target.patternLocation.value_or(*target.starLocation);
        AstExpr* object = allocator.alloc<AstExprLocal>(patternLocation, local, local->functionDepth != functionStack.size() - 1);
        pattern.glob =
            allocator.alloc<AstExprGlobDestructure>(patternLocation, *target.starLocation, object, copy(encodeGlobSource(GlobSource{})));
        globs.push_back(pattern.glob);

        AstLocal* unused = allocator.alloc<AstLocal>(
            nameDestructured,
            patternLocation,
            /* shadow= */ nullptr,
            functionStack.size() - 1,
            functionStack.back().loopDepth,
            /* annotation= */ nullptr,
            isConst
        );
        out.push_back(allocator.alloc<AstStatLocal>(
            patternLocation, copy({unused}), copy<AstExpr*>({pattern.glob}), /* equalsSignLocation= */ std::nullopt, isConst
        ));
    }

    TempVector<AstDestructureField> fields(scratchDestructureField);

    for (size_t i = 0; i < target.fields.size(); ++i)
    {
        const DestructureField& field = target.fields[i];
        Location keyLocation = field.key.location;
        // `local` is an upvalue when a pattern tests a local of an enclosing function
        AstExpr* object = allocator.alloc<AstExprLocal>(keyLocation, local, local->functionDepth != functionStack.size() - 1);
        AstExpr* read = nullptr;
        const bool tested = testedByTable(target, field);

        if (canRefineKey(target, field))
        {
            read = readTableKey(object, field);
        }
        else if (target.positional || target.array)
        {
            // The position or index isn't written in the source, so its location is empty
            AstExpr* position = allocator.alloc<AstExprConstantNumber>(Location(keyLocation.end, 0), double(i + 1));
            AstExprIndexExpr* element = allocator.alloc<AstExprIndexExpr>(keyLocation, object, position);
            element->positional = target.positional;
            read = element;
        }
        else if (field.keyExpr)
        {
            AstExprIndexExpr* element = allocator.alloc<AstExprIndexExpr>(keyLocation, object, field.keyExpr);
            element->positional = field.keyIsPosition;
            read = target.table ? markKeyRead(element, field) : element;
        }
        else
        {
            read = allocator.alloc<AstExprIndexName>(keyLocation, object, field.key.name, keyLocation, keyLocation.begin, '.');
        }

        Position end = keyLocation.end;
        if (field.target.annotation)
            end = field.target.annotation->location.end;
        else if (field.target.patternLocation)
            end = field.target.patternLocation->end;
        else if (field.target.name)
            end = field.target.name->location.end;

        AstDestructurePattern fieldTarget =
            desugarDestructuring(field.target, read, Location(keyLocation.begin, end), keyLocation, isConst, out, tested);
        fields.push_back(AstDestructureField{field.key.name, keyLocation, field.asLocation, fieldTarget, field.keyExpr, field.keyIsPosition});
    }

    pattern.fields = copy(fields);

    return pattern;
}

// The code at `location`, or nothing when it's too long to quote in an error or is written over several lines
std::string Parser::quotableSource(const Location& location, size_t limit) const
{
    if (location.begin.line != location.end.line)
        return "";

    std::string source = sourceAt(location);
    bool quotable = source.size() <= limit && source.find('\0') == std::string::npos;
    return quotable ? source : "";
}

// Whether the code at `location` writes out a table. An error that quotes one is hard to read.
bool Parser::writesTable(const Location& location) const
{
    return sourceAt(location).find('{') != std::string::npos;
}

// The destructured value as written. `readFurther` puts parentheses around one that `.key` can't follow, like a table.
std::string Parser::subjectSource(AstExpr* value, bool readFurther) const
{
    std::string source = quotableSource(value->location, kGlobSubjectLimit);
    bool canBeRead = value->is<AstExprLocal>() || value->is<AstExprGlobal>() || value->is<AstExprGroup>() || value->is<AstExprCall>() ||
                     value->is<AstExprIndexName>() || value->is<AstExprIndexExpr>();
    if (source.empty() || !readFurther || canBeRead)
        return source;
    return "(" + source + ")";
}

// The name of what `value` is read from: `chimera` for `chimera`, `libs.chimera`, and `require("@pkg/chimera")`
std::string Parser::prefixFromValue(AstExpr* value) const
{
    if (AstExprGroup* group = value->as<AstExprGroup>())
        value = group->expr;

    if (AstExprLocal* local = value->as<AstExprLocal>())
        return local->local->name.value;
    if (AstExprGlobal* global = value->as<AstExprGlobal>())
        return global->name.value;
    if (AstExprIndexName* index = value->as<AstExprIndexName>())
        return index->index.value;

    AstExpr* named = nullptr;
    if (AstExprIndexExpr* index = value->as<AstExprIndexExpr>())
        named = index->index;

    AstExprCall* call = value->as<AstExprCall>();
    AstExprGlobal* called = call ? call->func->as<AstExprGlobal>() : nullptr;
    if (called && called->name == "require" && call->args.size == 1)
        named = call->args.data[0];

    // `require(script.Parent.chimera)`
    if (AstExprIndexName* path = named ? named->as<AstExprIndexName>() : nullptr)
        return path->index.value;

    AstExprConstantString* text = named ? named->as<AstExprConstantString>() : nullptr;
    if (!text)
        return "value";

    std::string path(text->value.data, text->value.size);
    std::string segment = path.substr(path.find_last_of('/') + 1);
    bool nameable = !segment.empty() && segment.find('\0') == std::string::npos;
    return nameable ? segment : "value";
}

// Records what the fields written next to a `*` read and bind, so its error leaves them out
void Parser::addWrittenFields(const AstDestructurePattern& pattern, GlobSource& source) const
{
    if (pattern.positional || pattern.array)
        source.writtenElements = pattern.fields.size;

    for (const AstDestructureField& field : pattern.fields)
    {
        source.hasFields = true;
        AstExpr* keyExpr = field.keyIsPosition ? nullptr : field.keyExpr;

        if (field.key.value)
            source.writtenKeys.insert(field.key.value);
        else if (AstExprConstantString* text = keyExpr ? keyExpr->as<AstExprConstantString>() : nullptr)
            source.writtenKeys.emplace(text->value.data, text->value.size);
        else if (AstExprConstantNumber* number = keyExpr ? keyExpr->as<AstExprConstantNumber>() : nullptr)
            source.writtenIndices.insert(number->value);

        addBoundNames(field.target, source.writtenNames);
    }
}

void Parser::addBoundNames(const AstDestructurePattern& pattern, std::set<std::string>& names) const
{
    if (pattern.local->name != nameDestructured)
        names.insert(pattern.local->name.value);
    for (const AstDestructureField& field : pattern.fields)
        addBoundNames(field.target, names);
}

// describeGlobs for a pattern that a `local` or `const` declaration, or an `if const` clause, destructures `value` with
void Parser::describeDeclaredGlobs(const AstDestructurePattern& pattern, AstExpr* value, const Location& declaration)
{
    GlobSource source;
    bool hasTable = writesTable(value->location);
    if (!hasTable)
        source.subject = subjectSource(value, /* readFurther= */ pattern.fields.size != 0);
    source.prefix = prefixFromValue(value);
    describeGlobs(pattern, source, hasTable ? std::nullopt : std::optional<Location>(declaration));
}

// Fills in what the error of every `.{ * }` in `pattern` quotes. `source` describes the value `pattern` destructures.
// `declaration` is the code the error writes again with the pattern filled in. Without one, the error writes only the pattern.
void Parser::describeGlobs(const AstDestructurePattern& pattern, const GlobSource& source, std::optional<Location> declaration)
{
    GlobSource place = source;
    if (pattern.local->name != nameDestructured)
        place.prefix = pattern.local->name.value;

    if (pattern.glob)
    {
        GlobSource globSource = place;
        globSource.form = pattern.positional ? GlobForm::Positional : pattern.array ? GlobForm::Array : GlobForm::Fields;
        addWrittenFields(pattern, globSource);
        // Next to other fields, only the `*` is replaced
        Location replaced = globSource.hasFields ? pattern.glob->starLocation : *pattern.location;
        if (declaration && !quotableSource(*declaration, kGlobDeclarationLimit).empty())
        {
            globSource.before = sourceAt(Location(declaration->begin, replaced.begin));
            globSource.after = sourceAt(Location(replaced.end, declaration->end));
        }
        pattern.glob->source = copy(encodeGlobSource(globSource));
    }

    for (size_t i = 0; i < pattern.fields.size; ++i)
    {
        const AstDestructureField& field = pattern.fields.data[i];
        GlobSource inner = place;
        std::string key;

        if (field.key.value)
        {
            key = std::string(".") + field.key.value;
            inner.prefix = field.key.value;
        }
        else if (pattern.positional || pattern.array)
        {
            key = format(pattern.positional ? ".%zu" : "[%zu]", i + 1);
        }
        else if (field.keyIsPosition)
        {
            key = "." + quotableSource(field.keyLocation, kGlobSubjectLimit);
        }
        else
        {
            key = quotableSource(field.keyLocation, kGlobSubjectLimit);
        }

        // A loop's items have no name to start the path with: it reads `address.city in the first item of people`
        bool startsPath = source.inLoop && place.subject.empty();
        if (startsPath && key[0] == '.')
            key.erase(0, 1);

        bool quotable = !key.empty() && (startsPath || !place.subject.empty()) && place.subject.size() + key.size() <= kGlobSubjectLimit;
        inner.subject = quotable ? place.subject + key : "";
        describeGlobs(field.target, inner, declaration);
    }
}

// Makes the errors' made up names camelCase when most of the file's locals with several words are
void Parser::useCamelCaseInGlobs(AstStatBlock* root)
{
    struct LocalStyles : AstVisitor
    {
        size_t camelCase = 0;
        size_t snakeCase = 0;

        void count(const AstLocal* local)
        {
            std::string_view name = local->name.value;
            bool hasUpper = false;
            for (char c : name)
                hasUpper = hasUpper || (c >= 'A' && c <= 'Z');

            bool startsLower = !name.empty() && name[0] >= 'a' && name[0] <= 'z';
            if (local->name != kDestructuredLocalName && name.find('_', 1) != std::string_view::npos)
                snakeCase++;
            else if (startsLower && hasUpper)
                camelCase++;
        }

        bool visit(AstStatLocal* node) override
        {
            for (const AstLocal* local : node->vars)
                count(local);
            return true;
        }

        bool visit(AstStatLocalFunction* node) override
        {
            count(node->name);
            return true;
        }
    };

    LocalStyles styles;
    root->visit(&styles);
    if (styles.camelCase <= styles.snakeCase)
        return;

    for (AstExprGlobDestructure* glob : globs)
    {
        GlobSource source = decodeGlobSource(glob->source.data, glob->source.size);
        source.camelCase = true;
        glob->source = copy(encodeGlobSource(source));
    }
}

// return [explist]
AstStat* Parser::parseReturn()
{
    Location start = lexer.current().location;

    nextLexeme();

    TempVector<AstExpr*> list(scratchExpr);
    TempVector<Position> commaPositions(scratchPosition);

    if (lexer.current().type == '(')
        returnValueParen = lexer.current().location.begin;

    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): `(do return)` has no values; the `)` belongs to the expression
    bool endsDoExpr = functionStack.back().doExprDepth > 0 && doExprBodyFollow(lexer.current());

    // Luwu Guards (rfcs/control-flow/guards.md): `return if c` returns nothing when `c` holds. With a `then` after the
    // condition it returns an if-else expression, as in Luau.
    if (lexer.current().type == Lexeme::ReservedIf && lexer.current().location.begin.line == start.begin.line)
    {
        Location ifLocation = lexer.current().location;
        AstExpr* guardCondition = nullptr;
        AstExpr* first = parseIfElseExpr(&guardCondition);

        if (guardCondition)
            return makeLeaveGuard(finishReturn(start, list, commaPositions), ifLocation, guardCondition);

        list.push_back(first);
        parseExprListTail(list, options.storeCstData ? &commaPositions : nullptr);
    }
    else if (!blockFollow(lexer.current()) && lexer.current().type != ';' && !endsDoExpr)
    {
        parseExprList(list, options.storeCstData ? &commaPositions : nullptr);
    }

    return finishReturn(start, list, commaPositions);
}

// Builds a `return` statement from its parsed values, for parseReturn and the `or return` shorthand.
AstStatReturn* Parser::finishReturn(const Location& start, TempVector<AstExpr*>& list, TempVector<Position>& commaPositions)
{
    Location end = list.empty() ? start : list.back()->location;

    AstStatReturn* node = allocator.alloc<AstStatReturn>(Location(start, end), copy(list), start);
    if (options.storeCstData)
        cstNodeMap[node] = allocator.alloc<CstStatReturn>(copy(commaPositions));

    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): only a `do` expression (or `or return`) can put a `return` in a
    // default value
    if (functionStack.back().defaultValue)
        report(node->location, "A default value can't 'return': it runs before the function's body does");

    if (FFlag::LuauExportValueSyntax && functionStack.size() == 1)
    {
        if (!declaredExportBindings.empty())
            report(node->location, "Exporting values is not compatible with top-level return (export/return conflict)");

        hasModuleReturn = true;
    }

    return node;
}

// type Name [`<' varlist `>'] `=' Type
AstStat* Parser::parseTypeAlias(
    const Location& start,
    bool exported,
    Position typeKeywordPosition,
    const Location& typeKeywordLocation,
    const AstArray<AstAttr*>& attributes
)
{
    // parsing a type function
    if (lexer.current().type == Lexeme::ReservedFunction)
        return parseTypeFunction(start, exported, typeKeywordPosition);

    // Luwu Destructuring (rfcs/destructuring.md): `type .{A, B} = module`
    if (dotTableFollows())
        return parseTypeDestructuring(start, exported, typeKeywordLocation);

    bool namedTypeDestructuring = lexer.current().type == Lexeme::Name && lexer.lookahead().type == '.' && lexer.lookaheadSecond().type == '{';
    if (namedTypeDestructuring)
    {
        Lexeme name = lexer.current();
        report(name.location, "A type destructuring declares only the types; drop '%s' before '.{'", name.name);
        addEditToReported(name.location, name.location, "");
        nextLexeme();
        return parseTypeDestructuring(start, exported, typeKeywordLocation);
    }

    // parsing a type alias

    // note: `type` token is already parsed for us, so we just need to parse the rest

    std::optional<Name> name = parseNameOpt("type name");
    bool hasName = name.has_value();

    // Luwu Nested Declarations (rfcs/nested-declarations.md): `type Response.Success = T` declares `Success` in `Response`
    TempVector<AstQualifierName> qualifiers(scratchQualifierNames);
    while (hasName && lexer.current().type == '.')
    {
        qualifiers.push_back(AstQualifierName{name->name, name->location, lexer.current().location.begin});
        nextLexeme();
        name = parseNameOpt("type name");

        // `type Response.` with the name still to be typed reports only the name
        hasName = name.has_value();
    }

    // Use error name if the name is missing
    if (!name)
        name = Name(nameError, lexer.current().location);
    else
        checkTypeName(*name, /* declared= */ false);

    if (!qualifiers.empty())
        checkLuwuFeature(Location(qualifiers[0].location, qualifiers.back().location), kNestedDeclarationsFeature, FFlag::DebugLuwuNestedDeclarations);

    Position genericsOpenPosition = Position::missing();
    AstArray<Position> genericsCommaPositions;
    Position genericsClosePosition = Position::missing();
    auto [generics, genericPacks] = options.storeCstData
                                        ? parseGenericTypeList(
                                              /* withDefaultValues= */ true, &genericsOpenPosition, &genericsCommaPositions, &genericsClosePosition
                                          )
                                        : parseGenericTypeList(/* withDefaultValues= */ true);

    // Luwu: `type` with no name yet reports only the name, and `type T` with no `=` yet only the `=`. Unless the line goes
    // on (`type T number`), the missing type isn't reported too, and it sits where the alias stops, not on the next line's
    // code. Upstream parses the next line's code as the type, reporting a second error and spanning the alias into the
    // next statement.
    bool equalsFound = false;
    if (hasName || lexer.current().type == '=')
        equalsFound = consumeExpected(Lexeme::Type('='), "type alias");
    Position equalsPosition = equalsFound ? lexer.previousLocation().begin : Position::missing();

    // Luwu Nested Declarations (rfcs/nested-declarations.md): a table type's `type T` entry is followed by what ends the entry
    Lexeme::Type next = lexer.current().type;
    bool entryEnds = next == '}' || next == ',' || next == ';';
    bool typeFollows = equalsFound || (continuesOnSameLine() && !entryEnds);
    AstType* type = typeFollows ? parseType() : missingTypeHere();

    // Luwu try expressions: `type Result<T> = T ! IoError`
    Position errorHintPosition = Position::missing();
    AstType* errorHint = parseOptionalErrorHint(&errorHintPosition);
    // A hint still being typed ends at the next token, often on the next line, so it doesn't extend the alias
    Location end = errorHint && !errorHint->is<AstTypeError>() ? errorHint->location : type->location;

    AstStatTypeAlias* node = allocator.alloc<AstStatTypeAlias>(
        Location(start, end), name->name, name->location, generics, genericPacks, type, exported, typeKeywordLocation
    );
    node->attributes = attributes;
    node->errorHint = errorHint;
    node->qualifiers = copy(qualifiers);
    if (options.storeCstData)
    {
        CstStatTypeAlias* cst = allocator.alloc<CstStatTypeAlias>(
            typeKeywordPosition, genericsOpenPosition, genericsCommaPositions, genericsClosePosition, equalsPosition
        );
        cst->errorHintPosition = errorHintPosition;
        cstNodeMap[node] = cst;
    }
    return node;
}

// Luwu Destructuring (rfcs/destructuring.md): the module a type destructuring reads from, parsed as a type so a mistake
// is one error: a required module's name, or a dotted path to a module it exports (`hub.t`), read as one name.
// Nothing when the type isn't one.
std::optional<Parser::Name> Parser::parseModulePath()
{
    // a path to a module isn't a nested type, so it needs no feature flag
    bool outerModulePath = parsingModulePath;
    parsingModulePath = true;
    AstType* value = parseType();
    parsingModulePath = outerModulePath;

    AstTypeReference* reference = value->as<AstTypeReference>();
    if (!reference || reference->hasParameterList)
    {
        report(value->location, "A type destructuring reads types from a required module: 'type .{A, B} = module'");
        return std::nullopt;
    }

    if (!reference->prefix)
        return Name(reference->name, reference->location);

    // Luwu Nested Declarations (rfcs/nested-declarations.md): a longer path (`hub.a.b`) is a reference's qualifiers
    std::string path;
    for (const AstTypeReferenceQualifier& qualifier : reference->qualifiers)
    {
        path += qualifier.name.value;
        path += ".";
    }
    if (reference->qualifiers.size == 0)
        path = std::string(reference->prefix->value) + ".";
    path += reference->name.value;
    Location location = reference->location;

    // No code can spell a name with a dot in it, so the path names nothing but the module
    return Name(AstName(copy(path).data), location);
}

// Luwu Destructuring (rfcs/destructuring.md): `type .{A, B as C} = module` desugars to one alias per field, each reading
// the module's exported type of that name:
//
//   type .{FsMetadata, FileEntry as Entry} = fs
//
//   type FsMetadata = fs.FsMetadata
//   type Entry = fs.FileEntry
//
// A generic type still has its generics: ConstraintGenerator binds the alias to the imported type function itself. The
// first alias is returned; the rest are left in pendingStatements for parseBlockNoScope.
//
// The module can be a field of one, `type .{Age} = hub.t`. Its aliases read from a prefix spelled `hub.t`, which
// ConstraintGenerator registers for every module a required module exports.
AstStat* Parser::parseTypeDestructuring(const Location& start, bool exported, const Location& typeKeywordLocation)
{
    DestructureTarget target;
    parseDestructurePattern(target);

    if (target.starLocation)
        report(*target.starLocation, "A type destructuring needs the names of the types to read: 'type .{A, B} = module'");

    Name module(nameError, lexer.current().location);
    std::optional<Location> equalsLocation;

    if (lexer.current().type == '=')
    {
        equalsLocation = lexer.current().location;
        nextLexeme();

        if (std::optional<Name> path = parseModulePath())
            module = *path;
    }
    else
    {
        report(lexer.current().location, "Expected '=' and a module after the destructuring pattern: 'type .{A, B} = module'");
    }

    Location location(start, lexer.previousLocation());

    checkLuwuFeature(location, kDestructuringFeature, FFlag::LuwuDestructuring);

    // A module path (`hub.t`) is no local's name, so it finds none
    AstLocal* const* found = localMap.find(module.name);
    AstLocal* moduleLocal = (found && *found) ? *found : nullptr;

    std::vector<AstStatTypeAlias*> aliases;
    TempVector<AstTypeDestructureField> fields(scratchTypeDestructureField);

    for (const DestructureField& field : target.fields)
    {
        if (field.target.patternLocation)
            report(*field.target.patternLocation, "A type destructuring can't nest; list the module's types directly: 'type .{A, B} = module'");

        if (field.target.annotation)
            report(field.target.annotation->location, "A destructured type takes no annotation: 'type .{A, B} = module'");

        // A position (`5`), a computed key (`[k]`) or an element of `.(A)` or `.[A]` names no type to read
        if (!field.key.name.value)
        {
            report(field.key.location, "A type destructuring reads each type by its name: 'type .{A, B} = module'");
            continue;
        }

        // `key as .{...}` has no name of its own; the key names the type
        Name name = field.target.name ? *field.target.name : field.key;
        Location keyLocation = field.key.location;

        AstTypeReference* reference = allocator.alloc<AstTypeReference>(
            keyLocation,
            module.name,
            field.key.name,
            module.location,
            keyLocation,
            /* hasParameterList= */ false,
            AstArray<AstTypeOrPack>{},
            moduleLocal
        );
        AstStatTypeAlias* alias = allocator.alloc<AstStatTypeAlias>(
            Location(keyLocation.begin, name.location.end),
            name.name,
            name.location,
            AstArray<AstGenericType*>{},
            AstArray<AstGenericTypePack*>{},
            reference,
            exported,
            typeKeywordLocation
        );

        aliases.push_back(alias);
        fields.push_back(AstTypeDestructureField{alias, field.asLocation});
    }

    // A pattern with no fields still needs a statement to hold it; an alias with the error name is skipped by
    // everything that checks aliases
    if (aliases.empty())
    {
        AstTypeReference* reference = allocator.alloc<AstTypeReference>(location, module.name, nameError, module.location, location);
        aliases.push_back(allocator.alloc<AstStatTypeAlias>(
            location, nameError, location, AstArray<AstGenericType*>{}, AstArray<AstGenericTypePack*>{}, reference, exported, typeKeywordLocation
        ));
    }

    AstStatTypeAlias* first = aliases.front();
    first->location = location;

    AstTypeDestructure* destructure = allocator.alloc<AstTypeDestructure>();
    destructure->location = target.patternLocation.value_or(location);
    destructure->closed = target.closed;
    destructure->equalsLocation = equalsLocation;
    destructure->module = module.name;
    destructure->moduleLocation = module.location;
    destructure->fields = copy(fields);
    first->destructure = destructure;

    // Upstream's destructuring RFC (luau-lang/rfcs#260) is still open, so none of this is Luau syntax yet.
    for (AstStatTypeAlias* alias : aliases)
    {
        alias->luwuOnly = true;

        if (alias != first)
            alias->destructuredFrom = first;
    }

    pendingStatements.insert(pendingStatements.end(), aliases.begin() + 1, aliases.end());

    return first;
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

LUAU_NOINLINE AstClassPrimaryConstructor* Parser::parseClassPrimaryConstructor(
    const std::optional<Location>& qualifierLocation,
    AstClassMemberVisibility visibility,
    bool declared,
    bool isTrait
)
{
    LUAU_ASSERT(FFlag::LuwuClasses);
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
                bool placementFollows = (classMemberPlacementOf(word) || word == "scoped") && after.type == Lexeme::Name;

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
                    report(modifierLocation, "'%s' is a parameter, so it's a field of each object and can't be '%s'", paramName, text.c_str());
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
                TypeDeclarationSiteGuard site(*this, TypeDeclarationSite::ConstructorParameter);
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
        if (wordWritten && !saysWhich && !variant->continuesTagList)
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


        AstExpr* trait = nullptr;
        size_t partStart = 0;
        while (partStart <= path.size())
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

void Parser::reportSealedTraitRefs(AstStatClass* root)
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
            std::optional<std::string> named = ref.isVariantOf ? std::nullopt : classRefName(ref.trait);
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
                    return named == candidate->name->name.value && candidate->isSealed();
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
    if (!classBody || classBody->listsTraits)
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
    uint8_t bits = 0;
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
        std::optional<AstClassInheritWord> word = current.type == Lexeme::Name ? classInheritWordOf(AstName(current.name)) : std::nullopt;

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
                const char* listKeyword = isTrait ? "needs" : "implements";
                const char* declarationName = classBody ? classBody->name.value : (isTrait ? "Trait" : "Class");
                // prose: user's wording
                // prose: quick fix added
                std::string message = format(
                    "Did you mean '%s %s %s'? The 'inherit' modifier %s one or more placement words %s separated by '&'",
                    declarationName,
                    listKeyword,
                    current.name,
                    isTrait ? "only accepts" : "is mostly for traits and enums and accepts",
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
                     isTrait ? "A trait names the traits it needs after 'needs' in its header"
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

        if (bits & *word)
        {
            report(current.location, "Remove the second '%s'", toString(*word));
            addEditToReported(current.location, Location(words.back().location.end, current.location.end), "");
        }

        bits |= *word;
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
        bool wordAfter = lexer.lookahead().type == Lexeme::Name && classInheritWordOf(AstName(lexer.lookahead().name));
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
        std::optional<AstClassInheritWord> next;
        if (separator.type == Lexeme::Name && onLine)
            next = classInheritWordOf(AstName(separator.name));

        if (next)
        {
            if (!(bits & *next))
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
    pattern->bits = bits;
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
// tagstat ::= `tag' Name {`,' Name} [`implements' traitRefList]
//           | `tag' Name [genericTypeList] `(' parameter `)' [`implements' traitRefList]
//           | `tag' `class' classbody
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

    AstStat* first = parseClassStat(start, exported, tagLocation, attributes, false, false, parseTagKind());
    markExported(first);

    std::vector<AstStatClass*> tags;
    if (AstStatClass* cls = first->as<AstStatClass>())
        tags.push_back(cls);

    // `tag Cats, Dogs` declares each name. parseBlockNoScope appends the later ones after the first.
    while (lexer.current().type == ',')
    {
        // each later declaration starts at its comma, where a printer writes it
        Location comma = lexer.current().location;
        nextLexeme();
        AstStat* next = parseClassStat(comma, exported, tagLocation, {nullptr, 0}, false, false, parseTagKind());
        if (AstStatClass* cls = next->as<AstStatClass>())
        {
            cls->continuesTagList = true;
            tags.push_back(cls);
        }
        markExported(next);
        pendingStatements.push_back(next);
    }
    reportFieldInTagList(tags);
    shareTagListTraits(tags);

    return first;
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
    {
        std::vector<AstClassTraitRef> refs(written.begin(), written.end());
        for (AstClassTraitRef& ref : refs)
            ref.trait = copyTraitPath(ref.trait);
        tags[i]->implements = copy(refs.data(), refs.size());
    }
}

// Consumes the `class` of `tag class Name`. Parentheses, generics, or a constructor's access specifier after the name make
// it a tag that holds a value. The access specifier has to be on the name's line. On the next line
// `public` starts another member of the enclosing class.
AstTagKind Parser::parseTagKind()
{
    const Lexeme& current = lexer.current();
    if (current.type == Lexeme::Name && AstName(current.name) == "class" && lexer.lookahead().type == Lexeme::Name)
    {
        nextLexeme(); // `class`
        return AstTagKind::Class;
    }

    Lexeme next = lexer.lookahead();
    bool sameLine = next.location.begin.line == current.location.end.line;
    bool accessSpecifier = next.type == Lexeme::Name && (AstName(next.name) == "public" || AstName(next.name) == "private");
    bool parameters = next.type == '(' || next.type == '<' || (accessSpecifier && sameLine);
    if (!parameters)
    {
        // `tag class` with its name still to write, rather than a tag named `class`
        if (current.type == Lexeme::Name && AstName(current.name) == "class")
            report(current.location, "Expected a name after 'tag class'");

        return AstTagKind::Bodyless;
    }

    return AstTagKind::OneValue;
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

// Whether a line starting with `first` and `next` can declare a member of a tag class
static bool startsTagClassMember(const Lexeme& first, const Lexeme& next)
{
    if (first.type == Lexeme::ReservedFunction)
        return true;

    if (first.type != Lexeme::Name || next.location.begin.line != first.location.end.line)
        return false;

    AstName word(first.name);
    bool modifier = word == "public" || word == "private" || word == "shared" || word == "static" || word == "own";
    return modifier && (next.type == Lexeme::Name || next.type == Lexeme::ReservedFunction);
}

// Code after `tag Name(value: T)` always parses as the enclosing body's. This only finds code laid out like a tag class that has
// one `end` too many for that.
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
    bool memberFollows = first.location.begin.line > headerLine && memberColumn > tagColumn && startsTagClassMember(first, second);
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
    bool isEnum
)
{
    LUAU_ASSERT(FFlag::LuwuClasses);
    LUAU_ASSERT(!isTrait || FFlag::LuwuTraits);
    LUAU_ASSERT(!isEnum || isTrait);
    size_t errorsBeforeClass = parseErrors.size();
    // an error already covers the declaration being in a function or block
    bool misplacementReported = false;
    // what the declaration is called in messages
    const char* kind = isEnum ? "enum" : isTrait ? "trait" : tagKind == AstTagKind::None ? "class" : "tag";
    bool bodyless = tagKind == AstTagKind::Bodyless;

    // Upstream Luau has classes too, so with class compat they aren't a Luwu-only feature in a Luau module
    if (!isTrait && !luauClassModule())
        checkLuwuFeature(classKeywordLocation, kClassesFeature, /* enabled= */ true);
    else if (isEnum)
        checkLuwuFeature(classKeywordLocation, kEnumsFeature, FFlag::DebugLuwuNestedDeclarations);

    std::optional<Name> name = parseNameOpt("type name");

    // Use error name if the name is missing
    if (!name)
        name = Name(nameError, lexer.current().location);
    else
        checkTypeName(*name, declared);

    if (isTrait && CLASS_AND_TRAIT_KEYWORDS.count(name->name.value) > 0)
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

    // Luwu Traits (rfcs/classes/traits.md): `Self` refers to this class or trait until its declaration ends. Classes and
    // traits are only declared at the top level, but a misplaced one is still parsed.
    std::optional<SelfClassContext> enclosingSelfClass = selfClass;
    if (FFlag::LuwuTraits && !declared)
        selfClass = SelfClassContext{localName, isTrait, functionStack.size() - 1};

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
    if (FFlag::LuwuGenericNominals)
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
        std::optional<std::string> baseName = classRefName(extendsBase);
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
        tagLocal = pushLocal(Binding(Name(localName, name->location), nullptr, {0, 0}, /* isConst= */ true));

    if (lexer.current().type == '(')
    {
        SelfClassContext::NoClass enclosingNoClass = setNoClass(SelfClassContext::NoClass::TraitParameters);
        primaryConstructor = parseClassPrimaryConstructor(ctorQualifierLocation, ctorVisibility, declared, isTrait);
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
    AstArray<AstClassTraitRef> needs{nullptr, 0};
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

        if (tagKind == AstTagKind::OneValue)
            report(implements.data[i].location, "Tags can't pass trait arguments: a tag holds one field and has no room to store the arguments");
        else if (bodyless)
            report(implements.data[i].location, "Tags can't pass trait arguments: they'd be stored in each value, and a tag without a class has no field");
        else
            report(implements.data[i].location, "Tag classes can't pass trait arguments: they'd be stored in each value, and a tag holds one field");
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
    classBody = ClassBody{name->name, lexer.previousLocation().end, implements.size > 0 || needs.size > 0};

    // Not pushed as a local: this is what makes hoisted classes work.
    AstLocal* nameLocal =
        allocator.alloc<AstLocal>(localName, name->location, nullptr, functionStack.size() - 1, functionStack.back().loopDepth, nullptr, true);

    // Luwu Nested Declarations (rfcs/nested-declarations.md): the types, classes and traits declared in the body
    TempVector<AstClassNestedDeclaration> nestedDeclarations(scratchNestedDeclarations);
    std::vector<Location> variantWordLocations;
    // Member types don't share names with runtime members, except a nested class or trait, which is both.
    DenseHashSet<AstName> memberTypeNames{{}};

    TempVector<AstClassMember> declarations(scratchClassDeclarations);
    // Luwu Traits (rfcs/classes/traits.md): AstStatClass::inheritPatterns
    std::vector<AstClassInheritPattern*> inheritPatternsWritten;

    // Builds the declaration once it's parsed, and checks where it is and that its name is new
    auto finishClass = [&](const Location& location, bool hasEnd) -> AstStat*
    {
        // We only allow classes at the top level: we can make use of the
        // recursion counter to check this, though it's a little clowny.
        // Luwu Declare Statements (rfcs/declare-statements.md): a declared class follows the rules for declarations instead.
        // Luwu Tags (rfcs/tags.md): a tag without a class can be declared anywhere. In a function or block its name is a
        // local, and each run of the statement declares a new tag.
        bool localTag = (bodyless || tagKind == AstTagKind::OneValue) && recursionCounter > 1 && !declared && !outerClassLocal;
        if (recursionCounter > 1 && !declared && !localTag && !misplacementReported)
            report(nameLocal->location, "Cannot declare %s '%s' inside another statement or expression", kind, nameLocal->name.value);

        if (localTag && !tagLocal)
            tagLocal = pushLocal(Binding(Name(nameLocal->name, nameLocal->location), nullptr, {0, 0}, /* isConst= */ true));

        AstLocal* boundName = localTag ? tagLocal : nameLocal;
        AstStatClass* cls = allocator.alloc<AstStatClass>(
            location, boundName, copy(declarations), exported, classKeywordLocation, generics, genericPacks, primaryConstructor
        );
        cls->isLocalTag = localTag;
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
        for (const AstClassNestedDeclaration& nested : cls->nestedDeclarations)
        {
            if (nested.classDecl)
                nested.classDecl->outerClass = cls;
        }
        markVariants(cls);
        if (!outerClassLocal && !declared)
            reportSealedTraitRefs(cls);

        // Luwu Tags (rfcs/tags.md): a tag's field is const. Set once the body is parsed, so a body line restating
        // the parameter doesn't have to say `const`.
        for (size_t i = 0; tagKind != AstTagKind::None && primaryConstructor && i < primaryConstructor->argsQualifiers.size; i++)
            primaryConstructor->argsQualifiers.data[i].isConst = true;

        for (size_t i = 0; tagKind == AstTagKind::Class && i < cls->members.size; i++)
        {
            AstClassProperty* prop = cls->members.data[i].get_if<AstClassProperty>();
            if (prop && prop->placement == AstClassMemberPlacement::Default && !prop->inheritPattern)
                prop->isConst = true;
        }

        reportClassPositions(*cls);

        // A declared class has no value, so its name is not a class name for assignment and lookup; a clash with a
        // class's type name is reported by the type checker. Luwu Tags (rfcs/tags.md): a local tag's name is a local,
        // which may shadow.
        if (declared || localTag)
            return cls;

        if (AstStatClass** previous = classesWithinModule.find(nameLocal->name))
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
        return cls;
    };

    // Luwu Tags (rfcs/tags.md)
    bool inFunctionOrBlock = recursionCounter > 1 && !outerClassLocal && !declared;
    if (tagKind == AstTagKind::OneValue)
    {
        OneValueTagTail tail = oneValueTagTail(start);
        bool headerReported = parseErrors.size() > errorsBeforeClass;
        Location beforeName(name->location.begin, name->location.begin);
        // a tag class needs an `end`
        bool endWritten = tail == OneValueTagTail::Body || tail == OneValueTagTail::ExtraEnd;

        if (headerReported)
        {
            // the header is still being written, or its error comes first
        }
        else if (ctorQualifierLocation)
        {
            report(
                name->location,
                "Write 'tag class %s' here: only a tag class can have '%s' before its parameters",
                name->name.value,
                toString(ctorVisibility).c_str()
            );
            if (endWritten)
                addEditToReported(name->location, beforeName, "class ");
        }
        else if (!primaryConstructor || primaryConstructor->args.size == 0)
        {
            report(name->location, "Write 'tag %s' without parentheses: a tag that holds no field is a single value", name->name.value);
            if (primaryConstructor)
                addEditToReported(name->location, primaryConstructor->argLocation, "");
        }
        else if (primaryConstructor->argsQualifiers.data[0].visibility == AstClassMemberVisibility::Private)
        {
            report(
                name->location,
                "Write 'tag class %s' here to give the tag a body: only code in the body can read a private field",
                name->name.value
            );
            if (endWritten)
                addEditToReported(name->location, beforeName, "class ");
        }
        else if (tail == OneValueTagTail::Body && inFunctionOrBlock)
        {
            report(
                name->location,
                "Move tag '%s' to the top level of the file and write 'tag class %s(...)' to give the tag a body: a tag in a function or block can't "
                "have one",
                name->name.value,
                name->name.value
            );
        }
        else if (tail == OneValueTagTail::Body)
        {
            report(
                beforeName,
                "Write 'tag class %s(...)' here to give the tag a body: 'tag %s(...)' ends at its ')'",
                name->name.value,
                name->name.value
            );
            addEditToReported(beforeName, beforeName, "class ");
        }
        else if (tail == OneValueTagTail::ExtraEnd)
        {
            report(lexer.current().location, "Remove this 'end': 'tag %s(...)' has no body and ends at its ')'", name->name.value);
            addEditToReported(lexer.current().location, lexer.current().location, "");
        }

        if (tail == OneValueTagTail::Body)
        {
            // the body is parsed as a tag class's
            tagKind = AstTagKind::Class;
            misplacementReported = true;
        }
        else if (tail == OneValueTagTail::ExtraEnd)
        {
            nextLexeme(); // `end`
        }

    }

    // Luwu Tags (rfcs/tags.md): a tag without a body ends at its name, its parameter list or its traits, and has no `end`
    if (bodyless || tagKind == AstTagKind::OneValue)
    {
        // implementing a trait creates the functions the tag gets from it, which happens once, at the top level
        if (implementsKeywordLocation && inFunctionOrBlock)
            report(
                *implementsKeywordLocation,
                "Move tag '%s' to the top level of the file to implement traits: a tag declared in a function or block can't",
                name->name.value
            );

        return finishClass(Location(start, lexer.previousLocation()), /* hasEnd= */ true);
    }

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
        // the AstClassInheritWord bits of its placement
        uint8_t bits = 0;
        bool isObjectField = false;
        // a method (`self`) written without a placement, which is shared
        bool isImplicitMethod = false;
        bool isWrittenShared = false;
    };

    // the members of one name: the one the class or trait value reads, and the one objects read. A shared member is both.
    struct ClaimedName
    {
        std::optional<ClaimedMember> onValue;
        std::optional<ClaimedMember> onObjects;
    };

    DenseHashMap<AstName, ClaimedName> claimedMemberNames{{}};

    auto readByValue = [](uint8_t bits)
    {
        return (bits & (AstClassInherit_Own | AstClassInherit_Classes | AstClassInherit_Traits)) != 0;
    };

    auto readByBoth = [&](uint8_t bits)
    {
        return readByValue(bits) && (bits & AstClassInherit_Objects) != 0;
    };

    // Reserves a member's name, or reports it when a member some reader also reads has it already
    auto claimMemberName = [&](const Name& name, const ClaimedMember& member)
    {
        ClaimedName& claimed = claimedMemberNames[name.name];

        // An `inherit()` without words was reported and names no reader. It clashes with every member of the same name, and
        // the second of the two is left out without another error.
        bool namesNoReader = member.bits == 0;
        bool clashesWithNoReader = claimed.onValue && claimed.onValue->bits == 0;
        if (clashesWithNoReader || (namesNoReader && (claimed.onValue || claimed.onObjects)))
            return false;

        bool onValue = readByValue(member.bits) || namesNoReader;
        bool onObjects = (member.bits & AstClassInherit_Objects) != 0 || namesNoReader;

        const ClaimedMember* other = nullptr;
        if (onValue && claimed.onValue)
            other = &*claimed.onValue;
        else if (onObjects && claimed.onObjects)
            other = &*claimed.onObjects;

        if (!other)
        {
            if (onValue)
                claimed.onValue = member;
            if (onObjects)
                claimed.onObjects = member;

            return true;
        }

        // the shared one of the two, when the other has a single reader: the fix is to take a reader away from it
        const ClaimedMember* shared = nullptr;
        if (readByBoth(member.bits) && !readByBoth(other->bits))
            shared = &member;
        else if (readByBoth(other->bits) && !readByBoth(member.bits))
            shared = other;

        bool sameValue = onValue && claimed.onValue;
        bool fieldAndShared = shared && !sameValue && (member.isObjectField || other->isObjectField);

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

    // Luwu Traits (rfcs/classes/traits.md): whether the class body continues with `Animal.species = value`, a listed trait's
    // name and a `.`, which would otherwise read as an assignment statement after a missing `end`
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

        return false;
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
    // allows (ClassMemberName::access). `body` is the function's, or null for a field.
    auto checkSpecialNameAccess = [&](const ClassMemberName& special,
                                      const AstName& name,
                                      const Location& nameLocation,
                                      AstClassMemberVisibility visibility,
                                      const std::optional<Location>& qualifierLocation,
                                      AstClassMemberPlacement placement,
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
            bool onClassValue = placement != AstClassMemberPlacement::Default;
            const char* modifier = onClassValue ? toString(placement) : "";
            const char* space = onClassValue ? " " : "";
            const char* changes = onClassValue ? "your class changes" : "objects of your class change";

            Location where = qualifierLocation ? *qualifierLocation : nameLocation;
            report(
                where,
                "The '%s' field or function must be 'private'; consider 'private %s%sconst %s = false' unless %s ok-status over time",
                name.value,
                modifier,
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

    while (!classBodyEnds())
    {
        // A class body and a statement list overlap: `const x = f()` is valid as either. So a class
        // missing its `end` swallows the statements after it, and the error shows up at whichever token
        // finally isn't a member, often many lines away. When the current token reads as a statement,
        // report the missing `end` here and hand the rest of the file back to the enclosing block.
        if (!isLocalMember() && !startsQualifiedField() && classBodyLooksLikeStatement(start))
        {
            if (!reportDedentedClassEnd(start, kind, classKeywordLocation))
                report(
                lexer.current().location,
                "Expected 'end' (to close '%s' at line %d), got %s",
                kind,
                classKeywordLocation.begin.line + 1,
                lexer.current().toString().c_str()
            );
            unterminated = true;
            break;
        }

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
        AstClassMemberPlacement placement = AstClassMemberPlacement::Default;
        std::optional<Location> placementLocation;
        AstClassInheritPattern* inheritPattern = nullptr;
        // a pattern with `traits`, which a class has no traits to give
        bool traitsPattern = false;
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
            return inheritPattern ? classInheritPatternText(*inheritPattern) : toString(placement);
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

            std::optional<AstClassMemberPlacement> placementWord = FFlag::LuwuTraits ? classMemberPlacementOf(word) : std::nullopt;

            // Luwu Traits (rfcs/classes/traits.md): `own` is spelled `own`
            bool writtenTraitOnly = FFlag::LuwuTraits && word == "traitonly" && memberFollows;
            if (writtenTraitOnly)
            {
                report(location, "Write 'own' here: 'traitonly' isn't a modifier");
                addEditToReported(location, location, "own");
                placementWord = AstClassMemberPlacement::TraitOnly;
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
                const char* text = target == AstClassExpectTarget::Class ? "class to implement" : "trait to implement";
                written.push_back({WrittenClassModifier::Target, text, phrase});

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
                             (classInheritWordOf(AstName(after.name)) || isupper(static_cast<unsigned char>(after.name[0])));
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

                if (placementLocation || inheritPattern)
                    continue;

                inheritPattern = pattern;
                std::optional<AstClassMemberPlacement> spelled = classPlacementOfPattern(classInheritBits(*pattern, isTrait));

                traitsPattern = (pattern->bits & AstClassInherit_Traits) != 0;

                // A pattern a keyword spells gets that keyword's placement. `inherit(objects)` is a field's default, and
                // any other pattern keeps `Default`: classPlacementBits reads it from the pattern.
                if (spelled && spelled != AstClassMemberPlacement::Default)
                    placement = *spelled;
                if (spelled != AstClassMemberPlacement::Default)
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
            else if (placementWord)
            {
                written.push_back({WrittenClassModifier::Placement, word.value, location});
                if (!placementLocation && !inheritPattern)
                {
                    placement = *placementWord;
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
        if (traitsPattern && !isTrait)
        {
            report(inheritPattern->location, "Remove 'traits': a class has no traits that need it, only a trait does");
            if (std::string without = classInheritPatternWithout(*inheritPattern, AstClassInherit_Traits); !without.empty())
                addEditToReported(inheritPattern->location, inheritPattern->location, std::move(without));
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
            nested.placement = placement;
            nested.placementLocation = placementLocation;
            nested.inheritPattern = inheritPattern;
            // a written placement replaces the default `own const`, so only a written `const` keeps the class const
            bool placementWritten = placementLocation || inheritPattern;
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
                    placementWritten ? classPlacementBits(added.placement, added.inheritPattern, /* isField */ false) : uint8_t(AstClassInherit_Own),
                    /* isObjectField= */ false,
                    /* isImplicitMethod= */ false,
                    added.placement == AstClassMemberPlacement::Shared && !added.inheritPattern,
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

            // Luwu Tags (rfcs/tags.md): `tag Continue`, `tag A, B` or `tag class Wins(count: number) ... end`
            if (declaresTag)
            {
                nextLexeme(); // `tag`
                Location declarationStart = written.empty() ? keywordLocation : written.front().location;

                enterNestedDeclaration();

                std::optional<Position> outerEnclosingBodyStart = enclosingBodyStart;
                enclosingBodyStart = start.begin;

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
                        parseClassStat(start, /* exported= */ false, keywordLocation, {nullptr, 0}, declared, false, parseTagKind(), nameLocal);
                    nested.classDecl = stat->as<AstStatClass>();
                    if (!nested.classDecl)
                        continue;

                    nested.classDecl->continuesTagList = !first;
                    tags.push_back(nested.classDecl);
                    addNested(nested, nested.classDecl->name->location, names.getOrAdd(nested.classDecl->memberName()));
                }
                reportFieldInTagList(tags);
                shareTagListTraits(tags);
                enclosingBodyStart = outerEnclosingBodyStart;
                nestedDeclarationDepth--;
                return;
            }

            // Luwu Enums (rfcs/nested-declarations.md): a variant is always an `own const` member. Writing `own const`
            // restates it, and any other placement is an error.
            bool isVariant = takesVariantWord && (variantLocation || (isEnum && !associatedLocation));
            bool writesOwnConst = placement == AstClassMemberPlacement::TraitOnly && !inheritPattern && constLocation;
            if (isVariant && placementWritten && !writesOwnConst)
            {
                Location placedAt = inheritPattern ? inheritPattern->location : *placementLocation;
                report(placedAt, "Remove '%s': a variant is always an 'own const' member", placementText().c_str());
                addEditToReported(placedAt, placedAt, "");
            }

            Location nameLocation;
            AstName declaredName;

            if (declaresType)
            {
                nextLexeme(); // `type`
                TypeDeclarationSiteGuard site(*this, TypeDeclarationSite::Statement);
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
        else if (scopedLocation && placement == AstClassMemberPlacement::TraitOnly)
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
        else if (finalLocation && placement == AstClassMemberPlacement::TraitOnly)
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
            uint8_t writtenPlacementBits = classPlacementBits(placement, inheritPattern, /* isField */ true);
            bool onClassValue = (writtenPlacementBits & (AstClassInherit_Own | AstClassInherit_Classes)) != 0 || scopedLocation;

            // Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): a field only the class
            // value reads (`static position(1) name`) is a member of its own next to the parameter's object field
            if (paramIndex >= 0 && !scopedLocation && isClassOnlyPlacement(writtenPlacementBits))
                paramIndex = -1;

            if (onClassValue && paramIndex >= 0)
            {
                Location modifier = scopedLocation ? *scopedLocation : *placementLocation;
                std::string modifierText = scopedLocation ? "scoped" : placementText();
                report(
                    modifier,
                    "'%s' is a parameter, so it's a field of each object and can't be '%s'",
                    propName->name.value,
                    modifierText.c_str()
                );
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
            bool scopedValue = (qualifiedTrait || scopedLocation) && placement == AstClassMemberPlacement::Default;

            // Luwu Traits (rfcs/classes/traits.md): a trait provides a needed trait's scoped field for its classes as one
            // value, not a value in each object
            if (isTrait && qualifiedTrait && placement == AstClassMemberPlacement::Default)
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
                checkSpecialNameAccess(*special, propName->name, propName->location, visibility, qualifierLocation, placement, nullptr);

            // Luwu Serialization (rfcs/serialization.md): a special field the registry puts on the class value (`__tag`) is
            // written `static`, since nothing applies the registry's placement for it
            bool classField = fieldName && !qualifiedTrait && special->placement == ClassMemberNamePlacement::Static;
            if (classField && placement != AstClassMemberPlacement::Static)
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
            bool traitFieldHasNoValue = isTrait && !declared && !expectLocation && !finalLocation && !defaultValue && paramIndex < 0;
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

            uint8_t placementBits = classPlacementBits(placement, inheritPattern, /* isField */ true);
            bool perObject = (placementBits & AstClassInherit_Objects) && !(placementBits & (AstClassInherit_Own | AstClassInherit_Classes));
            bool isObjectField = perObject && !scopedLocation;
            bool claimed = false;
            if (qualifiedTrait)
                claimed = claimQualifiedName(qualifiedName, propName->location);
            else if (scopedLocation)
                claimed = claimScopedName(*propName);
            else
                claimed = claimMemberName(
                    *propName,
                    ClaimedMember{
                        placementBits,
                        isObjectField,
                        /* isImplicitMethod= */ false,
                        placement == AstClassMemberPlacement::Shared && !inheritPattern,
                    }
                );

            if (claimed)
            {
                // Either both of these are present or neither are, except for a declared class's `name = T`.
                LUAU_ASSERT((bool)propType == (bool)typeColonLocation || (declared && equalsLocation && !typeColonLocation));
                declarations.push_back(
                    AstClassProperty{
                        qualifierLocation,
                        visibility,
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
                        expectLocation,
                        finalLocation,
                        expectTarget,
                        expectTargetLocation,
                        placement,
                        placementLocation,
                        inheritPattern,
                        scopedLocation,
                        qualifiedTrait,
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
                checkSpecialNameAccess(*special, name.name, name.location, visibility, qualifierLocation, placement, body);

            // Luwu Traits (rfcs/classes/traits.md): the VM finds these where they always are, so a placement modifier can only
            // restate the one a name already has (`own function __create`)
            bool placedSpecialName =
                placementLocation && specialName && !scopedLocation && !allowsPlacement(*special, toClassMemberNamePlacement(placement));

            // Luwu Traits (rfcs/classes/traits.md): calling a class value constructs an object, and calling a trait value runs
            // its `__create`, so neither value can have its own `__call` (user, 2026-12-14)
            bool callOnValue = name.name == "__call" && !scopedOrQualified &&
                               (placement == AstClassMemberPlacement::Static || placement == AstClassMemberPlacement::TraitOnly ||
                                (body->args.size > 0 && body->args.data[0]->name == nameSelfClass));
            if (callOnValue)
            {
                // `static`, `own`, or a first parameter `Self`, whichever the member wrote
                std::string written = placementLocation ? "be '" + placementText() + "'" : "take 'Self'";
                Location at = placementLocation ? *placementLocation : body->args.data[0]->location;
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
            bool checkPlacement = !specialName && placementLocation && !inheritPattern;
            if (checkPlacement && takesSelf && placement == AstClassMemberPlacement::Static)
            {
                const AstLocal* self = body->args.data[0];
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
            else if (checkPlacement && takesClass && placement == AstClassMemberPlacement::Shared)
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
                uint8_t bits = classInheritBits(*inheritPattern, isTrait);
                bool objects = (bits & AstClassInherit_Objects) != 0;
                bool classes = (bits & AstClassInherit_Classes) != 0;
                std::string text = classInheritPatternText(*inheritPattern);

                if (!specialName && takesSelf && classes && !objects)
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
                    if (std::string without = classInheritPatternWithout(*inheritPattern, AstClassInherit_Objects); !without.empty())
                        addEditToReported(inheritPattern->location, inheritPattern->location, std::move(without));
                }
            }

            // Luwu Traits (rfcs/classes/traits.md): a class value's own metamethod takes the class as `Self`, and a trait value's
            // is passed the trait. A trait's other placements give it to every value they name. Only the names the registry
            // allows can be one (ClassMemberName::onValues).
            bool metamethod = special && special->kind == ClassMemberNameKind::Metamethod && !scopedOrQualified;
            bool placedOnValue = placement == AstClassMemberPlacement::Static || placement == AstClassMemberPlacement::TraitOnly;
            bool valueForm = metamethod && (takesClass || placedOnValue);
            bool valueMetamethod = valueForm && special->onValues;
            // every metamethod but `__call` can be a value's, which reports above (callOnValue)
            if (valueMetamethod && isTrait && placement == AstClassMemberPlacement::TraitOnly && (takesSelf || takesClass))
            {
                report(
                    body->args.data[0]->location,
                    "Rename '%s': an 'own' metamethod is passed the trait, not %s",
                    firstParam,
                    takesSelf ? "an object" : "a class"
                );
            }
            else if (valueMetamethod && !isTrait && !takesClass)
            {
                report(name.location, "A class value's '%s' takes the class as 'Self': write 'function %s(Self)'", name.name.value, name.name.value);
            }

            // Luwu Traits (rfcs/classes/traits.md): objects pass themselves first to their metamethods, `__lt(self, other)`.
            // A placement without `objects` gives a metamethod to values only, which take any name. A function still being
            // typed has no `end` yet, and its parameters may be half written.
            const uint8_t objectsOrTags = AstClassInherit_Objects | AstClassInherit_Tags;
            bool onObjects = inheritPattern ? (classInheritBits(*inheritPattern, isTrait) & objectsOrTags) != 0
                                            : placement == AstClassMemberPlacement::Shared || (placement == AstClassMemberPlacement::Default && !takesClass);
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
                uint8_t scopeHere = isTrait ? ClassMemberName_InTraits
                                    : tagKind == AstTagKind::Class ? ClassMemberName_InTags
                                                                         : ClassMemberName_InClasses;
                bool misplaced = special && special->kind != ClassMemberNameKind::Internal && (special->scopes & scopeHere) == 0;

                // Luwu Tags (rfcs/tags.md): the names classes take but tag classes don't, `__init` and `__eq`
                if (misplaced && tagKind == AstTagKind::Class && name.name == "__init")
                {
                    report(
                        name.location,
                        "Tag classes can't define '__init': define '__wrap', which takes the call's arguments and returns the value the tag holds"
                    );
                }
                else if (misplaced && tagKind == AstTagKind::Class && (special->scopes & ClassMemberName_InClasses))
                {
                    report(
                        name.location,
                        "Tag classes can't define '%s': tags are equal when they come from the same declaration and hold equal values",
                        name.name.value
                    );
                }
                else if (misplaced)
                {
                    const char* where = special->scopes == ClassMemberName_InTags ? "tag classes" : isTrait ? "classes" : "traits";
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
                    else if (primaryConstructor)
                        report(
                            name.location,
                            "A tag class with '__wrap' declares its field in its body; remove the parameter list on line %d",
                            primaryConstructor->argLocation.begin.line + 1
                        );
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

            AstClassMemberPlacement effective = effectivePlacement(placement, name.name, *body);
            bool placementWritten = placement != AstClassMemberPlacement::Default || inheritPattern;
            ClaimedMember claim{
                classPlacementBits(effective, inheritPattern, /* isField */ false),
                /* isObjectField= */ false,
                !placementWritten && effective == AstClassMemberPlacement::Shared && hasSelfParameter(*body),
                placement == AstClassMemberPlacement::Shared && !inheritPattern,
            };

            bool claimed = false;
            if (qualifiedTrait)
                claimed = claimQualifiedName(qualifiedName, name.location);
            // Luwu Traits (rfcs/classes/traits.md): the value's own metamethod can sit next to the objects' one of the same name
            else if (valueMetamethod)
                claimed = claimQualifiedName(std::string("Self.") + name.name.value, name.location);
            // a parameter's field is read through objects, so only a function the class value alone reads may share its name
            else if (primaryConstructorParams.contains(name.name) && !isClassOnlyPlacement(claim.bits))
                report(name.location, "Duplicate %s member '%s'", kind, name.name.value);
            else if (scopedLocation)
                claimed = claimScopedName(name);
            else
                claimed = claimMemberName(name, claim);

            if (claimed)
            {
                if (!qualifierLocation)
                    unqualifiedMemberLocations.push_back({name.location, "function"});

                declarations.push_back(
                    AstClassMethod{
                        qualifierLocation,
                        visibility,
                        matchFunction.location,
                        name.name,
                        name.location,
                        body,
                        hasSemicolon,
                        expectLocation,
                        isOptional,
                        finalLocation,
                        expectTarget,
                        expectTargetLocation,
                        placement,
                        placementLocation,
                        inheritPattern,
                        scopedLocation,
                        qualifiedTrait,
                    }
                );
            }
        }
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

    // Luwu Tags (rfcs/tags.md): a tag class's fields, in its parameter list or its body, are at most one. More
    // parameters were reported with the list.
    if (tagKind == AstTagKind::Class && (!primaryConstructor || primaryConstructor->args.size <= 1))
    {
        std::vector<std::pair<AstName, Location>> fields;
        if (primaryConstructor && primaryConstructor->args.size == 1)
            fields.push_back({primaryConstructor->args.data[0]->name, primaryConstructor->args.data[0]->location});

        for (const AstClassMember& member : declarations)
        {
            const AstClassProperty* prop = member.get_if<AstClassProperty>();
            bool perValue = prop && prop->placement == AstClassMemberPlacement::Default && !prop->inheritPattern;
            // A declared field without a type has been reported. It may be the start of `end`.
            if (declared && prop && !prop->ty)
                continue;
            if (perValue && findPrimaryConstructorParam(prop->name) < 0)
                fields.push_back({prop->name, prop->nameLocation});
        }

        if (fields.size() > 1)
            report(
                Location(fields[1].second, fields.back().second),
                "A tag holds at most one field; make '%s' a bundle of the values, like '%s: .(number, number)'",
                fields[0].first.value,
                fields[0].first.value
            );
        else if (fields.empty())
        {
            report(
                name->location,
                "Write 'tag %s' instead: a tag class without a field can only make one value",
                name->name.value
            );
            if (declarations.empty() && !primaryConstructor && hasEnd)
            {
                std::string header = sourceAt(Location(name->location.begin, end.begin));
                header.erase(header.find_last_not_of(" \t\r\n") + 1);
                addEditToReported(name->location, location, "tag " + header);
            }
        }
    }

    return finishClass(location, hasEnd);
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
                report(ref.argsLocation, "Traits in a 'needs' list can't take arguments; the implementing class passes them");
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

// type function Name `(' arglist `)' `=' funcbody `end'
AstStat* Parser::parseTypeFunction(const Location& start, bool exported, Position typeKeywordPosition)
{
    Lexeme matchFn = lexer.current();
    nextLexeme();

    size_t errorsAtStart = parseErrors.size();
    size_t unreportedAtStart = unreportedIncompleteStatements;

    // parse the name of the type function
    std::optional<Name> fnName = parseNameOpt("type function name");
    if (!fnName)
        fnName = Name(nameError, lexer.current().location);

    matchRecoveryStopOnToken[Lexeme::ReservedEnd]++;

    size_t oldTypeFunctionDepth = typeFunctionDepth;
    typeFunctionDepth = functionStack.size();

    AstExprFunction* body = parseFunctionBody(/* hasself */ false, matchFn, fnName->name, nullptr, AstArray<AstAttr*>({nullptr, 0})).first;

    typeFunctionDepth = oldTypeFunctionDepth;

    matchRecoveryStopOnToken[Lexeme::ReservedEnd]--;

    // Luwu: a body with an incomplete statement never compiles, even when the statement was not reported. Upstream reports
    // all of them and only counts `parseErrors`.
    bool hasErrors = parseErrors.size() > errorsAtStart || unreportedIncompleteStatements > unreportedAtStart;

    // After hasErrors: a name clash doesn't make the function body unusable
    checkTypeName(*fnName, /* declared= */ false);

    AstStatTypeFunction* node =
        allocator.alloc<AstStatTypeFunction>(Location(start, body->location), fnName->name, fnName->location, body, exported, hasErrors);
    if (options.storeCstData)
        cstNodeMap[node] = allocator.alloc<CstStatTypeFunction>(typeKeywordPosition, matchFn.location.begin);
    return node;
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
    {
        DeclaredParameters declaredParameters(*this);
        std::tie(vararg, varargLocation, varargAnnotation) = parseBindingList(args, /* allowDot3 */ true, /* allowDefault= */ false);
    }

    expectMatchAndConsume(')', matchParen);

    AstTypePack* retTypes = parseOptionalReturnType();
    if (!retTypes)
        retTypes = allocator.alloc<AstTypePackExplicit>(lexer.current().location, AstTypeList{copy<AstType*>(nullptr, 0), nullptr});
    Location end = lexer.previousLocation();

    TempVector<AstType*> vars(scratchType);
    TempVector<std::optional<AstArgumentName>> varNames(scratchOptArgName);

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

        if (args[i].annotation)
            vars.push_back(args[i].annotation);
        else
            vars.push_back(reportTypeError(Location(start, end), {}, "All declaration parameters aside from 'self' must be annotated"));
    }

    if (vararg && !varargAnnotation)
        report(start, "All declaration parameters aside from 'self' must be annotated");

    AstType* fnType = allocator.alloc<AstTypeFunction>(
        Location(start, end), attributes, generics, genericPacks, AstTypeList{copy(vars), varargAnnotation}, copy(varNames), retTypes
    );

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
        {
            DeclaredParameters declaredParameters(*this);
            std::tie(vararg, varargLocation, varargAnnotation) = parseBindingList(args, /* allowDot3= */ true, /* allowDefault= */ false);
        }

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
                    report(equals, "Extern type properties have no defaults; write 'name: T'");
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
        return reportStatError(start, {}, {}, "declare must be followed by an identifier, 'function', 'class' or 'extern type'");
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
                "declare may only be used to initialize globals; assign to '%s' on a new line to assign to the global variable",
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
        return reportStatError(start, {}, {}, "declare must be followed by an identifier, 'function', or 'extern type'");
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
            report(location, "Extern types have no access specifiers; every member is public. For a class's type, use 'class type'");
            if (keyword == "public")
                addEditToReported(location, location, "");
        }
        else if (keyword == "const")
        {
            report(location, "Extern types have no 'const'; write 'read' for a read-only property");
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

// Luwu Declare Statements (rfcs/declare-statements.md): a declared type (extern type or class) applies to the whole file,
// so no other type in the file may have its name: a second declaration, or an alias, type function or class at any
// depth. Definition files keep upstream's rules.
void Parser::checkTypeName(const Name& name, bool declared)
{
    if (options.allowDeclarationSyntax || !FFlag::LuwuDeclareStatements || name.name == nameError)
        return;

    if (const Location* previous = fileTypeDeclarations.find(name.name))
    {
        report(name.location, "Type '%s' is declared on line %d, and a declared type can't be shadowed", name.name.value, previous->begin.line + 1);
        return;
    }

    if (declared)
    {
        if (const Location* previous = fileTypeNames.find(name.name))
        {
            report(name.location, "Type '%s' is already defined on line %d, and a declared type can't shadow it", name.name.value, previous->begin.line + 1);
            return;
        }

        fileTypeDeclarations[name.name] = name.location;
    }
    else if (!fileTypeNames.contains(name.name))
        fileTypeNames[name.name] = name.location;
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

// Luwu: upstream (still at 0.738) names the const variable only under LuauExportValueSyntax, and reports
// "Assigned expression must be a variable or a field" otherwise. Luwu always calls this, so the error
// names the variable (a class method's const `self` exists whatever that flag is).
AstExprError* Parser::reportLValueError(AstExpr* expr)
{
    if (expr->is<AstExprLocal>() && expr->as<AstExprLocal>()->local->isConst)
    {
        AstExprLocal* local = expr->as<AstExprLocal>();
        return reportExprError(expr->location, copy({expr}), "Variable '%s' is constant and may not be reassigned", local->local->name.value);
    }
    // Luwu Traits (rfcs/classes/traits.md): `Self` is const like `self`
    AstExprGlobal* global = expr->as<AstExprGlobal>();
    if ((global && global->writtenAsSelf) || expr->is<AstExprSelfClass>())
        return reportExprError(expr->location, copy({expr}), "'Self' is constant and may not be reassigned");
    if (FFlag::LuwuClasses)
    {
        if (AstStatClass* classStat = getMatchingClass(expr))
        {
            return reportExprError(
                expr->location,
                copy({expr}),
                "'%s' refers to a class and cannot be used as a variable name (defined on line %d)",
                classStat->name->name.value,
                classStat->location.begin.line + 1
            );
        }
    }

    if (isTagFieldIndex(expr))
        return reportExprError(expr->location, copy({expr}), "Can't assign to '.0': a tag's field can't be changed");

    return reportExprError(expr->location, copy({expr}), "Assigned expression must be a variable or a field");
}

void Parser::recordAssignment(AstExpr* target)
{
    // Only a top-level local can be exported
    if (AstExprLocal* local = target->as<AstExprLocal>(); local && local->local->functionDepth == 0)
        localAssignments[local->local].push_back(local->location);
}

// varlist `=' explist
AstStat* Parser::parseAssignment(AstExpr* initial)
{
    if (!isExprLValue(initial))
        initial = reportLValueError(initial);
    recordAssignment(initial);

    TempVector<AstExpr*> vars(scratchExpr);
    TempVector<Position> varsCommaPositions(scratchPosition);
    vars.push_back(initial);

    while (lexer.current().type == ',')
    {
        if (options.storeCstData)
            varsCommaPositions.push_back(lexer.current().location.begin);
        nextLexeme();

        AstExpr* expr = parsePrimaryExpr(/* asStatement= */ true);

        if (!isExprLValue(expr))
            expr = reportLValueError(expr);
        recordAssignment(expr);

        vars.push_back(expr);
    }

    bool equalsFound = expectAndConsume('=', "assignment");
    Position equalsPosition = equalsFound ? lexer.previousLocation().begin : Position::missing();

    TempVector<AstExpr*> values(scratchExprAux);
    TempVector<Position> valuesCommaPositions(scratchPosition);
    parseExprList(values, options.storeCstData ? &valuesCommaPositions : nullptr);

    AstStatAssign* node = allocator.alloc<AstStatAssign>(Location(initial->location, values.back()->location), copy(vars), copy(values));
    if (options.storeCstData)
        cstNodeMap[node] = allocator.alloc<CstStatAssign>(copy(varsCommaPositions), equalsPosition, copy(valuesCommaPositions));
    return node;
}

// Luwu Export Values (rfcs/export-values.md): `local` or `const` after `export`, which every export already is. An
// exported local without a value waits for reportValuelessExports, which knows whether the module assigns it later.
void Parser::reportRedundantExportKeyword(
    const Location& keywordLocation,
    const char* keyword,
    AstStatLocal* stat,
    size_t errorsBeforeDeclaration
)
{
    // Outside a Luwu module the export itself is the error
    if (options.language != Language::Luwu)
        return;

    // A declaration that's still being typed reports that first
    if (parseErrors.size() > errorsBeforeDeclaration)
        return;

    // parseLocal already recorded a value-less export. `export local x` is how upstream forward declares an export.
    bool valueless = stat && stat->values.size == 0 && stat->vars.size > 0;
    bool writtenAsLocal = strcmp(keyword, "local") == 0;
    if (valueless && writtenAsLocal)
    {
        for (ValuelessExport& recorded : valuelessExports)
        {
            if (recorded.stat == stat)
            {
                recorded.location = keywordLocation;
                recorded.writtenAsLocal = true;
            }
        }
    }
    else if (writtenAsLocal)
        report(
            keywordLocation,
            "Luwu does not support 'export local' syntax (exported values are always const), use a local binding and export it later"
        );
    else if (!valueless)
    {
        report(keywordLocation, "Remove this 'const' keyword, exported values are always const");
        addEditToReported(keywordLocation, keywordLocation, "");
    }
}

// Luwu Export Values (rfcs/export-values.md): an export without a value usually lacks one by mistake. Written as
// `export local x`, or assigned by a later top-level statement (`function x()`, `x = ...`), it was meant as a forward
// declaration instead.
void Parser::reportValuelessExports(AstStatBlock* root)
{
    // Outside a Luwu module the export itself is the error
    if (options.language != Language::Luwu)
        return;

    for (const ValuelessExport& valueless : valuelessExports)
    {
        AstStatLocal* stat = valueless.stat;
        auto declaredHere = [stat](AstExpr* expr)
        {
            // An assignment to a const export is wrapped in the error that reports it
            if (AstExprError* error = expr->as<AstExprError>(); error && error->expressions.size > 0)
                expr = error->expressions.data[0];

            AstExprLocal* local = expr->as<AstExprLocal>();
            return local && std::find(stat->vars.begin(), stat->vars.end(), local->local) != stat->vars.end();
        };

        bool assignedLater = false;
        bool afterDeclaration = false;
        for (AstStat* later : root->body)
        {
            if (later == stat)
                afterDeclaration = true;
            else if (!afterDeclaration)
                continue;
            else if (AstStatFunction* function = later->as<AstStatFunction>(); function && declaredHere(function->name))
                assignedLater = true;
            else if (AstStatAssign* assign = later->as<AstStatAssign>())
                assignedLater = assignedLater || std::any_of(assign->vars.begin(), assign->vars.end(), declaredHere);
        }

        if (valueless.writtenAsLocal || assignedLater)
            report(
                valueless.location,
                "Forward declare a local binding to export a hoisted function: local f; ... export function f() ... end"
            );
        else
            report(valueless.location, "Exported values are const and must be initialized");
    }
}

// Luwu Export Values (rfcs/export-values.md): `export function` can't take a class's name, just as an assignment can't.
// The class may be declared below the function.
void Parser::reportExportedClassNames()
{
    for (const Name& function : exportedFunctionNames)
    {
        AstStatClass** found = classesWithinModule.find(function.name);

        // An exported class of the same name is already a duplicate export
        if (!found || (*found)->exported)
            continue;

        report(
            function.location,
            "'%s' refers to a class and cannot be used as a variable name (defined on line %d)",
            function.name.value,
            (*found)->location.begin.line + 1
        );
    }
}

AstStat* Parser::parseExportValue(
    const Location& start,
    const Location& keywordLocation,
    const AstArray<AstAttr*>& attributes,
    TempVector<CstAttrList*>* cstAttrLists
)
{
    if (functionStack.size() != 1 || recursionCounter != 1)
        report(start, "'export' may only be applied to top-level statements");

    if (hasModuleReturn)
        report(start, "Exporting values is not compatible with top-level return (export/return conflict)");

    if (startsUnexportableStatement())
        return reportStatError(start, {}, {}, "'export' must be followed by an identifier or 'function'");

    // `export class` and `export declare` report their own feature
    Lexeme next = lexer.current();
    bool exportsOwnFeature = next.type == Lexeme::Name && (AstName(next.name) == "class" || AstName(next.name) == "declare");
    if (!exportsOwnFeature)
        checkLuwuFeature(start, kExportsFeature, /* enabled= */ true);

    auto checkDuplicateExport = [&](AstName name, const Location& location) -> bool
    {
        if (declaredExportBindings.find(name))
            return false;

        declaredExportBindings[name] = location;
        return true;
    };

    auto exportLocals = [&](AstStatLocal* localStat)
    {
        for (AstLocal* local : localStat->vars)
        {
            // Luwu Destructuring (rfcs/destructuring.md): an unnamed pattern's hidden local isn't a binding to export
            if (local->name == kDestructuredLocalName)
                continue;

            if (!checkDuplicateExport(local->name, local->location))
            {
                report(local->location, "Duplicate exported identifier '%s'", local->name.value);
                continue;
            }

            local->isExported = true;
        }
    };

    auto exportLocalStat = [&](AstStat* stat, const Location& keywordLocation) -> AstStat*
    {
        if (AstStatLocal* localStat = stat->as<AstStatLocal>())
        {
            localStat->isExported = true;
            exportLocals(localStat);
            localStat->keywordLocation = keywordLocation;

            // Luwu Destructuring (rfcs/destructuring.md): `export const .{A, B} = t` exports every name it binds,
            // which the desugared statements after this one declare
            for (AstStat* desugared : pendingStatements)
            {
                if (AstStatLocal* field = desugared->as<AstStatLocal>())
                {
                    field->isExported = true;
                    exportLocals(field);
                }
            }
        }
        else
            LUAU_ASSERT(!"Expected export local/const to parse as AstStatLocal");

        return stat;
    };

    // `constKeywordLocation` is the `const` of `export const function`, if written
    auto exportFunctionStat = [&]() -> AstStat*
    {
        // Luwu Export Values (rfcs/export-values.md): only a plain name can be exported. `export function t.foo()` is an
        // error. It's parsed as `function t.foo()` and neither exports `t` nor makes it const.
        Lexer probe = lexer;
        bool named = nextToken(probe).type == Lexeme::Name;
        Lexeme::Type afterName = named ? nextToken(probe).type : Lexeme::Eof;
        if (afterName == Lexeme::Type('.') || afterName == Lexeme::Type(':'))
        {
            AstStat* parsed = parseFunctionStat(attributes, cstAttrLists);
            if (AstStatFunction* function = parsed->as<AstStatFunction>())
            {
                std::string path = functionPath(function->name, nameError);
                if (!path.empty())
                    report(function->name->location, "'export function' takes a plain name, not '%s'", path.c_str());
            }
            return parsed;
        }

        // Luwu Export Values (rfcs/export-values.md): like `function f()`, `export function f()` assigns a local `f` that's
        // already declared, so functions declared before it can call it. Upstream declares a new local, which leaves a
        // forward declaration (`local f`) nil.
        Lexeme name = lexer.lookahead();
        AstLocal** declared = name.type == Lexeme::Name ? localMap.find(AstName(name.name)) : nullptr;
        if (declared && *declared)
        {
            AstLocal* local = *declared;
            const bool wasConst = local->isConst;
            AstStat* parsed = parseFunctionStat(attributes, cstAttrLists);

            // a function with no name is an error statement (functionNameIsMissing) and exports nothing
            AstStatFunction* filled = parsed->as<AstStatFunction>();
            if (!filled)
                return parsed;

            if (!checkDuplicateExport(local->name, local->location))
                report(filled->name->location, "Duplicate exported identifier '%s'", local->name.value);

            local->isExported = true;
            local->isConst = true;

            // The assignments parsed while the local wasn't const yet. Assignments to an already const local are reported as they're parsed.
            const std::vector<Location>* assigned = localAssignments.find(local);
            if (assigned && !wasConst)
            {
                for (const Location& location : *assigned)
                {
                    // the function statement itself fills the local
                    if (location != filled->name->location)
                        report(location, "Variable '%s' is constant and may not be reassigned", local->name.value);
                }
            }

            return filled;
        }

        auto funcStat = parseLocal(start, keywordLocation, attributes, true, cstAttrLists);
        if (!funcStat->is<AstStatLocalFunction>())
            // parseLocal returned a parse error
            return funcStat;

        auto func = funcStat->as<AstStatLocalFunction>();

        if (!checkDuplicateExport(func->name->name, func->name->location))
            report(func->name->location, "Duplicate exported identifier '%s'", func->name->name.value);

        func->name->isExported = true;
        func->name->isConst = true;
        exportedFunctionNames.emplace_back(func->name->name, func->name->location);
        return func;
    };

    if (attributes.size != 0 && lexer.current().type != Lexeme::ReservedFunction)
    {
        report(
            lexer.current().location,
            "Expected 'function' after export declaration with attribute, but got %s instead",
            lexer.current().toString().c_str()
        );
    }

    if (lexer.current().type == Lexeme::ReservedLocal)
    {
        Location localKeywordLocation = lexer.current().location;

        nextLexeme();

        // Luwu: the function is parsed as `export function f()`. Upstream leaves `local` unread and parses a binding
        // list from it, which reports a second error.
        if (lexer.current().type == Lexeme::ReservedFunction)
        {
            report(start, "'export' must be followed by an identifier or 'function'; try removing 'local'");
            addEditToReported(start, localKeywordLocation, "");
            return exportFunctionStat();
        }

        // Luwu Export Values (rfcs/export-values.md): exports are always const, so `export local` is an error. Upstream
        // exports a mutable local, which raises anyway once its module returns and freezes the export table. The
        // declaration is still parsed as a const export.
        size_t errorsBeforeDeclaration = parseErrors.size();
        parsingExport = true;
        AstStat* stat = exportLocalStat(parseLocal(start, start, {nullptr, 0}, true), localKeywordLocation);
        parsingExport = false;
        if (AstStatLocal* localStat = stat->as<AstStatLocal>())
        {
            localStat->exportWrittenAsLocal = true;
            reportRedundantExportKeyword(localKeywordLocation, "local", localStat, errorsBeforeDeclaration);
        }
        return stat;
    }
    else if (lexer.current().type == Lexeme::ReservedFunction)
    {
        return exportFunctionStat();
    }
    else if (lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == "const")
    {
        // Luwu Export Values (rfcs/export-values.md): exports are always const, so `const` after `export` is an error. The
        // declaration is parsed as `export x = v`, with `keywordLocation` at the `const`.
        Location constKeywordLocation = lexer.current().location;
        nextLexeme();

        if (lexer.current().type == Lexeme::ReservedFunction)
        {
            reportRedundantExportKeyword(constKeywordLocation, "const", nullptr, parseErrors.size());
            return exportFunctionStat();
        }

        size_t errorsBeforeDeclaration = parseErrors.size();
        parsingExport = true;
        AstStat* stat = exportLocalStat(parseLocal(start, start, {nullptr, 0}, true), constKeywordLocation);
        parsingExport = false;
        if (AstStatLocal* localStat = stat->as<AstStatLocal>())
            reportRedundantExportKeyword(constKeywordLocation, "const", localStat, errorsBeforeDeclaration);
        return stat;
    }
    else if (lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == "class")
    {
        if (!FFlag::LuwuClasses)
            return reportLuwuFeatureStat(start, {}, kClassesFeature);

        Location classKeywordLocation = lexer.current().location;
        nextLexeme();
        auto stat = parseClassStat(start, /*exported*/ true, classKeywordLocation);
        if (auto classStat = stat->as<AstStatClass>())
        {
            if (!checkDuplicateExport(classStat->name->name, classStat->name->location))
                report(classStat->name->location, "Duplicate exported class '%s'", classStat->name->name.value);

            classStat->name->isExported = true;
        }
        return stat;
    }
    // Luwu Tags (rfcs/tags.md): `export tag Name`
    else if (lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == "tag" && FFlag::LuwuClasses && lexer.lookahead().type == Lexeme::Name)
    {
        Location tagLocation = lexer.current().location;
        nextLexeme();
        return parseTagStat(start, /* exported= */ true, tagLocation, {nullptr, 0});
    }
    else if (lexer.current().type == Lexeme::Name && (AstName(lexer.current().name) == "trait" || AstName(lexer.current().name) == "enum") && traitsEnabled())
    {
        Location traitKeywordLocation = lexer.current().location;
        bool isEnum = AstName(lexer.current().name) == "enum";
        nextLexeme();
        auto stat = parseClassStat(
            start, /*exported*/ true, traitKeywordLocation, {nullptr, 0}, /* declared= */ false, /* isTrait= */ true, AstTagKind::None, nullptr, std::nullopt, isEnum
        );
        if (auto traitStat = stat->as<AstStatClass>())
        {
            if (!checkDuplicateExport(traitStat->name->name, traitStat->name->location))
                report(traitStat->name->location, "Duplicate exported trait '%s'", traitStat->name->name.value);

            traitStat->name->isExported = true;
        }
        return stat;
    }
    else if (lexer.current().type == Lexeme::Name)
    {
        // Luwu: `export value = y` is `export const value = y`. It has no `const` keyword to point at.
        parsingExport = true;
        AstStat* stat = exportLocalStat(parseLocal(start, start, {nullptr, 0}, true), start);
        parsingExport = false;
        if (AstStatLocal* localStat = stat->as<AstStatLocal>())
            localStat->keywordLocation = std::nullopt;
        return stat;
    }
    else if (destructurePatternFollows())
    {
        // Luwu Destructuring (rfcs/destructuring.md): `export .{x, y} = v` is `export const .{x, y} = v`. It has no
        // `const` keyword to point at.
        AstStat* stat = exportLocalStat(parseDestructuring(start, start, /* isConst= */ true), start);
        if (AstStatLocal* localStat = stat->as<AstStatLocal>())
            localStat->keywordLocation = std::nullopt;
        return stat;
    }

    return reportStatError(start, {}, {}, "'export' must be followed by an identifier or 'function'");
}

// var [`+=' | `-=' | `*=' | `/=' | `%=' | `^=' | `..='] exp
AstStat* Parser::parseCompoundAssignment(AstExpr* initial, AstExprBinary::Op op)
{
    if (!isExprLValue(initial))
    {
        initial = reportLValueError(initial);
    }
    recordAssignment(initial);

    Position opPosition = lexer.current().location.begin;
    nextLexeme();

    AstExpr* value = parseExpr();

    AstStatCompoundAssign* node = allocator.alloc<AstStatCompoundAssign>(Location(initial->location, value->location), op, initial, value);
    if (options.storeCstData)
        cstNodeMap[node] = allocator.alloc<CstStatCompoundAssign>(opPosition);
    return node;
}

const LuwuFeature kPushFeature{"push operator '<+'", /* plural= */ false, "DebugLuwuPoperators"};
const LuwuFeature kPopFeature{"pop operator '<-'", /* plural= */ false, "DebugLuwuPoperators"};

AstStat* Parser::parsePush(AstExpr* target)
{
    checkLuwuFeature(lexer.current().location, kPushFeature, FFlag::DebugLuwuPoperators);

    // A push changes the container, not the variable holding it, so a `const` variable can be pushed to
    bool variableOrField =
        target->is<AstExprLocal>() || target->is<AstExprGlobal>() || target->is<AstExprIndexExpr>() || target->is<AstExprIndexName>();
    if (!variableOrField)
        target = reportExprError(target->location, copy({target}), "'<+' can only push to a variable or a field");

    Location opLocation = lexer.current().location;
    nextLexeme();

    TempVector<AstExpr*> values(scratchExpr);
    TempVector<Position> valuesCommaPositions(scratchPosition);
    parseExprList(values, options.storeCstData ? &valuesCommaPositions : nullptr);

    LUAU_ASSERT(values.size() > 0);
    AstStatPush* node =
        allocator.alloc<AstStatPush>(Location(target->location, values.back()->location), target, opLocation, copy(values));
    if (options.storeCstData)
        cstNodeMap[node] = allocator.alloc<CstStatPush>(opLocation.begin, copy(valuesCommaPositions));
    return node;
}

bool Parser::typeArgumentsFollow()
{
    if (lexer.current().type != '<')
        return false;

    Lexeme second = lexer.lookahead();
    if (second.type != '<')
        return false;

    // Luwu Push and Pop Operators (rfcs/push-pop-operators.md), `<-` syntax: upstream reads `<` `<` as explicit type
    // arguments even with a space between them. No type starts with `-`, so `x < <-t` is a comparison with a pop.
    Lexeme third = lexer.lookaheadSecond();
    bool popAfterSecond = third.type == '-' && third.location.begin == second.location.end;
    return !popAfterSecond;
}

AstStat* Parser::parseMistakenPushArrow(AstExpr* target)
{
    // `<` and `-`
    nextLexeme();
    nextLexeme();

    AstExpr* value = parseExpr();
    Location location(target->location, value->location);

    AstStat* node = nullptr;
    AstName targetName = getIdentifier(target);
    AstName valueName = getIdentifier(value);
    if (targetName.value && valueName.value)
    {
        node = reportStatError(
            location,
            copy({target, value}),
            {},
            "Did you mean '%s <+ %s' to push, or '%s = <-%s' to pop? A pop's '<-' goes before its container",
            targetName.value,
            valueName.value,
            targetName.value,
            valueName.value
        );
    }
    else
    {
        node = reportStatError(
            location, copy({target, value}), {}, "Did you mean '<+' to push, or '= <-' to pop? A pop's '<-' goes before its container"
        );
    }

    std::string container = sourceAt(target->location);
    std::string operand = sourceAt(value->location);
    if (isExprLValue(target))
        addEditToReported(location, location, container + " <+ " + operand);
    if (isExprLValue(target) && isExprLValue(value))
        addEditToReported(location, location, container + " = <-" + operand);
    return node;
}

bool Parser::popFollows()
{
    if (lexer.current().type != '<')
        return false;

    Lexeme next = lexer.lookahead();
    return next.type == '-' && next.location.begin == lexer.current().location.end;
}

AstExpr* Parser::parsePop(unsigned int unaryPriority)
{
    Location start = lexer.current().location;
    // `<` and `-`
    nextLexeme();
    Location op = Location(start, lexer.current().location);
    nextLexeme();

    checkLuwuFeature(op, kPopFeature, FFlag::DebugLuwuPoperators);

    AstExpr* container = parseExpr(unaryPriority);

    AstExprPop* node = allocator.alloc<AstExprPop>(Location(start, container->location), container);
    if (options.storeCstData)
        cstNodeMap[node] = allocator.alloc<CstExprOp>(start.begin);
    return node;
}

std::tuple<AstLocal*, AstArray<AstLocal*>, AstArray<AstExpr*>> Parser::prepareFunctionArguments(const Location& start, bool hasself, const TempVector<Binding>& args)
{
    AstLocal* self = nullptr;

    if (hasself)
        self = pushLocal(Binding(Name(nameSelf, start), nullptr));

    TempVector<AstLocal*> vars(scratchLocal);
    TempVector<AstExpr*> varsDefaults(scratchExpr);

    for (size_t i = 0; i < args.size(); ++i)
    {
        vars.push_back(pushLocal(args[i]));
        varsDefaults.push_back(args[i].defaultValue);
    }

    return {self, copy(vars), copy(varsDefaults)};
}

// Whether `type` ends the list, call or table an expression sits in. None of these can start a statement.
static bool closesEnclosingExpression(Lexeme::Type type)
{
    return type == '}' || type == ')' || type == ']' || type == ',' || type == ';';
}

// funcbody ::= `(' [parlist] `)' [`:' ReturnType] block end
// parlist ::= bindinglist [`,' `...'] | `...'
std::pair<AstExprFunction*, AstLocal*> Parser::parseFunctionBody(
    bool hasself,
    const Lexeme& matchFunction,
    const AstName& debugname,
    const Name* localName,
    const AstArray<AstAttr*>& attributes,
    const bool isConst,
    TempVector<CstAttrList*>* cstAttrLists,
    const Lexeme* endMatchLexeme,
    bool isClassFunction,
    bool signatureOnly
)
{
    LUAU_ASSERT(cstAttrLists != nullptr ? FFlag::LuauCstAttr : true);

    Location start = matchFunction.location;

    if (attributes.size > 0)
        start = attributes.data[0]->location;

    auto* cstNode = options.storeCstData ? allocator.alloc<CstExprFunction>() : nullptr;

    if (FFlag::LuauCstAttr && cstNode && cstAttrLists)
        cstNode->attrLists = copy(*cstAttrLists);

    auto [generics, genericPacks] =
        cstNode
            ? parseGenericTypeList(
                  /* withDefaultValues= */ false, &cstNode->openGenericsPosition, &cstNode->genericsCommaPositions, &cstNode->closeGenericsPosition
              )
            : parseGenericTypeList(/* withDefaultValues= */ false);

    MatchLexeme matchParen = lexer.current();

    // Luwu: `function` ending its line above code that isn't its parameter list (`local f = function` above
    // `total += 1`): one error, on its own line, and no parameters, instead of reading the next line as them
    bool paramsAtLineEnd = lexer.current().type != '(' && !continuesOnSameLine();
    // Luwu: a `function` right before the token that closes what holds it (`{ function }`, `f(function)`) has no
    // parameters and no body. A body parsed there would take the closing token and the rest of the file with it.
    bool bodyMissing = lexer.current().type != '(' && closesEnclosingExpression(lexer.current().type);
    bool paramsMissing = paramsAtLineEnd || bodyMissing;
    if (paramsAtLineEnd && !statementReportedError())
        report(lexer.previousLocation(), "Expected '(' when parsing function");
    else
        expectAndConsume('(', "function");

    // NOTE: This was added in conjunction with passing `searchForMissing` to
    // `expectMatchAndConsume` inside `parseTableType` so that the behavior of
    // parsing code like below (note the missing `}`):
    //
    //  function (t: { a: number  ) end
    //
    // ... will still parse as (roughly):
    //
    //  function (t: { a: number }) end
    //
    matchRecoveryStopOnToken[')']++;

    TempVector<Binding> args(scratchBinding);

    bool vararg = false;
    Location varargLocation;
    AstTypePack* varargAnnotation = nullptr;

    if (!paramsMissing && lexer.current().type != ')')
    {
        std::optional<DeclaredParameters> declaredParameters;
        if (signatureOnly)
            declaredParameters.emplace(*this);

        // Luwu Traits (rfcs/classes/traits.md): a default can't read the function's `self` or any other parameter
        SelfClassContext::NoClass enclosingNoClass = selfClass ? selfClass->noClass : SelfClassContext::NoClass::None;
        if (isClassFunction)
            setNoClass(SelfClassContext::NoClass::ParameterDefault);

        if (cstNode)
            std::tie(vararg, varargLocation, varargAnnotation) = parseBindingList(
                args,
                /* allowDot3= */ true,
                /* allowDefault= */ true,
                &cstNode->argsCommaPositions,
                nullptr,
                &cstNode->varargAnnotationColonPosition,
                /* isConst= */ false,
                /* allowAttributes= */ true
            );
        else
            std::tie(vararg, varargLocation, varargAnnotation) = parseBindingList(
                args,
                /* allowDot3= */ true,
                /* allowDefault= */ true,
                nullptr,
                nullptr,
                nullptr,
                /* isConst= */ false,
                /* allowAttributes= */ true
            );

        setNoClass(enclosingNoClass);
    }

    std::optional<Location> argLocation;

    if (matchParen.type == Lexeme::Type('(') && lexer.current().type == Lexeme::Type(')'))
        argLocation = Location(matchParen.position, lexer.current().location.end);

    if (!paramsMissing)
        expectMatchAndConsume(')', matchParen, true);

    matchRecoveryStopOnToken[')']--;

    AstTypePack* typelist = parseOptionalReturnType(cstNode ? &cstNode->returnSpecifierPosition : nullptr);
    AstType* errorHint = parseOptionalErrorHint(cstNode ? &cstNode->errorHintPosition : nullptr);

    AstLocal* funLocal = nullptr;

    if (localName)
    {
        funLocal = pushLocal(Binding(*localName, nullptr, {0, 0}, isConst));
    }

    unsigned int localsBegin = saveLocals();

    Function fun;
    fun.vararg = vararg;

    functionStack.emplace_back(fun);

    auto [self, vars, varsDefaults] = prepareFunctionArguments(start, hasself, args);

    // Luwu Classes (rfcs/classes): a method's `self` is const, so every write to it (assignment,
    // `function self()`, a write from a nested closure) is rejected like a write to any const local.
    // Field writes (`self.x = v`) and a new `local self` are unaffected.
    if (isClassFunction && vars.size > 0 && vars.data[0]->name == "self")
        vars.data[0]->isConst = true;

    // Luwu Traits (rfcs/classes/traits.md): so is a class method's `Self`
    if (FFlag::LuwuTraits && isClassFunction && vars.size > 0 && vars.data[0]->name == nameSelfClass)
        vars.data[0]->isConst = true;

    // Luwu Traits (rfcs/classes/traits.md): `Self` in this function's body depends on whether it takes `self`
    bool enclosingInFunction = selfClass && selfClass->inFunction;
    AstLocal* enclosingSelf = selfClass ? selfClass->self : nullptr;
    if (isClassFunction && selfClass)
    {
        selfClass->inFunction = true;
        selfClass->self = vars.size > 0 && vars.data[0]->name == "self" ? vars.data[0] : nullptr;
    }

    // Keeps initSelf: a function in a trait's field default can be the first code to name `Self`
    auto leaveFunction = [&]()
    {
        functionStack.pop_back();

        if (selfClass)
        {
            selfClass->inFunction = enclosingInFunction;
            selfClass->self = enclosingSelf;
        }
    };

    AstStatBlock* body = nullptr;
    Location end;
    if (signatureOnly || bodyMissing)
    {
        // Like `declare function`, a signature with no return type returns nothing.
        if (signatureOnly && !typelist)
            typelist = allocator.alloc<AstTypePackExplicit>(lexer.previousLocation(), AstTypeList{copy<AstType*>(nullptr, 0), nullptr});

        end = lexer.previousLocation();
        body = allocator.alloc<AstStatBlock>(Location(end.end, end.end), AstArray<AstStat*>{nullptr, 0});
        body->hasEnd = signatureOnly;

        leaveFunction();
        restoreLocals(localsBegin);
    }
    else
    {
        body = parseBlock();

        leaveFunction();

        restoreLocals(localsBegin);

        end = lexer.current().location;

        bool hasEnd = expectMatchEndAndConsume(Lexeme::ReservedEnd, endMatchLexeme ? *endMatchLexeme : matchFunction);
        body->hasEnd = hasEnd;
    }

    AstExprFunction* node = allocator.alloc<AstExprFunction>(
        Location(start, end),
        attributes,
        generics,
        genericPacks,
        self,
        vars,
        varsDefaults,
        vararg,
        varargLocation,
        body,
        functionStack.size(),
        debugname,
        typelist,
        varargAnnotation,
        argLocation
    );
    node->errorHint = errorHint;
    if (options.storeCstData)
    {
        cstNode->functionKeywordPosition = matchFunction.location.begin;
        cstNode->argsAnnotationColonPositions = extractAnnotationColonPositions(args);
        cstNodeMap[node] = cstNode;
    }

    return {node, funLocal};
}

// explist ::= {exp `,'} exp
void Parser::parseExprList(TempVector<AstExpr*>& result, TempVector<Position>* commaPositions)
{
    result.push_back(parseExpr());
    parseExprListTail(result, commaPositions);
}

// The rest of an expression list, from the `,` after its first expression
void Parser::parseExprListTail(TempVector<AstExpr*>& result, TempVector<Position>* commaPositions)
{
    while (lexer.current().type == ',')
    {
        if (commaPositions)
            commaPositions->push_back(lexer.current().location.begin);
        nextLexeme();

        if (lexer.current().type == ')')
        {
            report(lexer.current().location, "Expected expression after ',' but got ')' instead");
            break;
        }

        result.push_back(parseExpr());
    }
}

Parser::Binding Parser::parseBinding(bool isConst, bool allowDefault, bool allowAttributes)
{
    // A parameter's attributes come before its name: `function f(@deprecated a: number)`.
    AstArray<AstAttr*> attributes{nullptr, 0};
    if (FFlag::LuwuAttributesEverywhere && allowAttributes && attributesFollow())
        attributes = parseAttributes(AstAttr::Context::Parameter);

    std::optional<Name> name;

    // Luwu: `local` above `total += 1`, read by upstream as `local total` and a stray `+= 1`
    if (nextLineStartsStatement(cantFollowBindingName))
        report(lexer.previousLocation(), "Expected a variable name; the next line starts a new statement");
    else
        name = parseNameBeforeDeclaration("variable name");

    // Use placeholder if the name is missing
    if (!name)
        name = Name(nameError, lexer.current().location);

    return parseBindingAfterName(*name, isConst, allowDefault, attributes);
}

Parser::Binding Parser::parseBindingAfterName(const Name& name, bool isConst, bool allowDefault, const AstArray<AstAttr*>& attributes)
{
    Position colonPosition = lexer.current().type == ':' ? lexer.current().location.begin : Position::missing();
    AstType* annotation = parseOptionalType();

    AstExpr* defaultValue = nullptr;
    if (parsingDeclaredParameters && lexer.current().type == '=')
    {
        // Luwu Declare Statements (rfcs/declare-statements.md): a declared parameter's default is written as its type,
        // and only tells the caller it may leave the parameter out. `x: T = value` copied from a function is read as
        // its annotation, and the value is skipped.
        Location equalsLocation = lexer.current().location;
        nextLexeme();

        if (annotation)
        {
            report(equalsLocation, "%s", kDeclaredDefaultIsATypeError);
            parseExpr();
        }
        else
        {
            AstType* type = parseType();
            AstType* parts[] = {type, allocator.alloc<AstTypeOptional>(Location(equalsLocation))};
            annotation = allocator.alloc<AstTypeUnion>(type->location, copy(parts, 2));
        }
    }
    else if (allowDefault && lexer.current().type == '=')
    {
        checkLuwuFeature(lexer.current().location, kDefaultArgumentsFeature, FFlag::LuwuDefaultArguments);
        nextLexeme();
        // The depth of functionStack is used to determine the scoping for a local
        // The expressions for default arguments need scoped to the function body, not the parent
        // scope
        // We can't access the Function for the body, because that gets constructed during a later
        // parse step. A dummy function is safe to use here, as code only inspects .vararg and ...
        // is not legal in a default argument expression.
        static Function dummyFunction;
        functionStack.emplace_back(dummyFunction);
        functionStack.back().defaultValue = true;

        defaultValue = parseExpr();

        functionStack.pop_back();
    }

    if (options.storeCstData)
        return Binding(name, annotation, colonPosition, isConst, defaultValue, attributes);
    else
        return Binding(name, annotation, Position::missing(), isConst, defaultValue, attributes);
}

AstArray<Position> Parser::extractAnnotationColonPositions(const TempVector<Binding>& bindings)
{
    TempVector<Position> annotationColonPositions(scratchPosition);
    for (size_t i = 0; i < bindings.size(); ++i)
        annotationColonPositions.push_back(bindings[i].colonPosition);
    return copy(annotationColonPositions);
}

// bindinglist ::= (binding | `...') [`,' bindinglist]
LUAU_NOINLINE std::tuple<bool, Location, AstTypePack*> Parser::parseBindingList(
    TempVector<Binding>& result,
    bool allowDot3,
    bool allowDefault,
    AstArray<Position>* commaPositions,
    Position* initialCommaPosition,
    Position* varargAnnotationColonPosition,
    bool isConst,
    bool allowAttributes
)
{
    TempVector<Position> localCommaPositions(scratchPosition);

    if (commaPositions && initialCommaPosition)
        localCommaPositions.push_back(*initialCommaPosition);

    while (true)
    {
        if (lexer.current().type == Lexeme::Dot3 && allowDot3)
        {
            Location varargLocation = lexer.current().location;
            nextLexeme();

            AstTypePack* tailAnnotation = nullptr;
            if (lexer.current().type == ':')
            {
                if (varargAnnotationColonPosition)
                    *varargAnnotationColonPosition = lexer.current().location.begin;

                nextLexeme();
                tailAnnotation = parseVariadicArgumentTypePack();
            }

            if (commaPositions)
                *commaPositions = copy(localCommaPositions);

            return {true, varargLocation, tailAnnotation};
        }

        // Luwu Destructuring (rfcs/destructuring.md): a pattern where only names are allowed. Parsed and dropped,
        // so the error is the only one.
        if (destructurePatternFollows())
        {
            Location patternStart = lexer.current().location;
            DestructureTarget ignored;
            parseDestructurePattern(ignored);

            // Only parameter lists allow `...`
            const char* message = "A destructuring pattern has to be the only binding in its declaration";
            if (allowDot3)
                message = "Destructuring isn't supported in function parameters; destructure the parameter in the body";

            report(Location(patternStart, lexer.previousLocation()), "%s", message);
            result.push_back(Binding(Name(nameError, patternStart)));
        }
        else
        {
            result.push_back(parseBinding(isConst, allowDefault, allowAttributes));
        }

        if (lexer.current().type != ',')
            break;
        if (commaPositions)
            localCommaPositions.push_back(lexer.current().location.begin);
        nextLexeme();
    }

    if (commaPositions)
        *commaPositions = copy(localCommaPositions);

    return {false, Location(), nullptr};
}

AstType* Parser::parseOptionalType()
{
    if (lexer.current().type == ':')
    {
        nextLexeme();

        // Luwu: `local a:` above `total += 1`, read by upstream as the type `total` and a stray `+= 1`
        if (nextLineStartsStatement(cantFollowTypeName))
        {
            report(lexer.previousLocation(), "Expected a type; the next line starts a new statement");
            return missingTypeHere();
        }

        return parseType();
    }
    else
        return nullptr;
}

// TypeList ::= Type [`,' TypeList] | ...Type
AstTypePack* Parser::parseTypeList(
    TempVector<AstType*>& result,
    TempVector<std::optional<AstArgumentName>>& resultNames,
    TempVector<Position>* commaPositions,
    TempVector<Position>* nameColonPositions
)
{
    while (true)
    {
        if (shouldParseTypePack(lexer))
            return parseTypePack();

        if (lexer.current().type == Lexeme::Name && lexer.lookahead().type == ':')
        {
            // Fill in previous argument names with empty slots
            while (resultNames.size() < result.size())
                resultNames.push_back({});
            if (nameColonPositions)
            {
                while (nameColonPositions->size() < result.size())
                    nameColonPositions->push_back(Position::missing());
            }

            resultNames.push_back(AstArgumentName{AstName(lexer.current().name), lexer.current().location});
            nextLexeme();

            if (nameColonPositions)
                nameColonPositions->push_back(lexer.current().location.begin);
            expectAndConsume(':');
        }
        else if (!resultNames.empty())
        {
            // If we have a type with named arguments, provide elements for all types
            resultNames.push_back({});
            if (nameColonPositions)
                nameColonPositions->push_back(Position::missing());
        }

        result.push_back(parseType());
        if (lexer.current().type != ',')
            break;

        if (commaPositions)
            commaPositions->push_back(lexer.current().location.begin);
        nextLexeme();

        if (lexer.current().type == ')')
        {
            report(lexer.current().location, "Expected type after ',' but got ')' instead");
            break;
        }
    }

    return nullptr;
}

AstTypePack* Parser::parseOptionalReturnType(Position* returnSpecifierPosition)
{
    if (lexer.current().type == ':' || lexer.current().type == Lexeme::SkinnyArrow)
    {
        if (lexer.current().type == Lexeme::SkinnyArrow)
        {
            Location arrow = lexer.current().location;
            report(arrow, "Function return type annotations are written after ':' instead of '->'");
            addEditToReported(arrow, Location(lexer.previousLocation().end, arrow.end), ":");
        }

        if (returnSpecifierPosition)
            *returnSpecifierPosition = lexer.current().location.begin;
        nextLexeme();

        // Luwu try expressions: `function f(): ! E` infers the return type and only gives the error hint
        if (lexer.current().type == '!')
            return nullptr;

        unsigned int oldRecursionCount = recursionCounter;

        auto result = parseReturnType();
        LUAU_ASSERT(result);

        // At this point, if we find a , character, it indicates that there are multiple return types
        // in this type annotation, but the list wasn't wrapped in parentheses.
        if (lexer.current().type == ',')
        {
            report(lexer.current().location, "Expected a statement, got ','; did you forget to wrap the list of return types in parentheses?");

            nextLexeme();
        }

        recursionCounter = oldRecursionCount;

        return result;
    }

    return nullptr;
}

// Luwu try expressions: ErrorHint ::= `!' Type. `!' binds looser than `|', so `! A | B' is one union.
AstType* Parser::parseOptionalErrorHint(Position* bangPosition)
{
    if (lexer.current().type != '!')
        return nullptr;

    checkLuwuFeature(lexer.current().location, kErrorHintsFeature, FFlag::DebugLuwuTryExpressions);
    if (bangPosition)
        *bangPosition = lexer.current().location.begin;
    nextLexeme();

    return parseType();
}

// ReturnType ::= Type | `(' TypeList `)'
AstTypePack* Parser::parseReturnType()
{
    incrementRecursionCounter("type annotation");

    Lexeme begin = lexer.current();

    if (lexer.current().type != '(')
    {
        if (shouldParseTypePack(lexer))
        {
            return parseTypePack();
        }
        else
        {
            AstType* type = parseType();
            AstTypePackExplicit* node = allocator.alloc<AstTypePackExplicit>(type->location, AstTypeList{copy(&type, 1), nullptr});
            if (options.storeCstData)
                cstNodeMap[node] = allocator.alloc<CstTypePackExplicit>();
            return node;
        }
    }

    nextLexeme();

    matchRecoveryStopOnToken[Lexeme::SkinnyArrow]++;

    TempVector<AstType*> result(scratchType);
    TempVector<std::optional<AstArgumentName>> resultNames(scratchOptArgName);
    TempVector<Position> commaPositions(scratchPosition);
    TempVector<Position> nameColonPositions(scratchPosition2);
    AstTypePack* varargAnnotation = nullptr;

    // possibly () -> ReturnType
    if (lexer.current().type != ')')
    {
        if (options.storeCstData)
            varargAnnotation = parseTypeList(result, resultNames, &commaPositions, &nameColonPositions);
        else
            varargAnnotation = parseTypeList(result, resultNames);
    }

    const Location location{begin.location, lexer.current().location};
    bool closeParenFound = expectMatchAndConsume(')', begin, true);
    Position closeParenthesesPosition = closeParenFound ? lexer.previousLocation().begin : Position::missing();

    matchRecoveryStopOnToken[Lexeme::SkinnyArrow]--;

    if (lexer.current().type != Lexeme::SkinnyArrow && resultNames.empty())
    {
        // If it turns out that it's just '(A)', it's possible that there are unions/intersections to follow, so fold over it.
        if (result.size() == 1)
        {
            // TODO(CLI-140667): stop parsing type suffix when varargAnnotation != nullptr - this should be a parse error
            AstType* inner = nullptr;

            if (varargAnnotation == nullptr)
            {
                inner = allocator.alloc<AstTypeGroup>(location, result[0]);

                if (options.storeCstData)
                    cstNodeMap[inner] = allocator.alloc<CstTypeGroup>(closeParenFound ? closeParenthesesPosition : Position::missing());
            }
            else
                inner = result[0];

            AstType* returnType = parseTypeSuffix(inner, begin.location);

            if (DFFlag::DebugLuauReportReturnTypeVariadicWithTypeSuffix && varargAnnotation != nullptr &&
                (returnType->is<AstTypeUnion>() || returnType->is<AstTypeIntersection>()))
                luau_telemetry_parsed_return_type_variadic_with_type_suffix = true;

            // If parseType parses nothing, then returnType->location.end only points at the last non-type-pack
            // type to successfully parse.  We need the span of the whole annotation.
            Position endPos = result.size() == 1 ? location.end : returnType->location.end;

            AstTypePackExplicit* node =
                allocator.alloc<AstTypePackExplicit>(Location{location.begin, endPos}, AstTypeList{copy(&returnType, 1), varargAnnotation});
            if (options.storeCstData)
                cstNodeMap[node] = allocator.alloc<CstTypePackExplicit>();
            return node;
        }

        AstTypePackExplicit* node = allocator.alloc<AstTypePackExplicit>(location, AstTypeList{copy(result), varargAnnotation});
        if (options.storeCstData)
            cstNodeMap[node] = allocator.alloc<CstTypePackExplicit>(location.begin, closeParenthesesPosition, copy(commaPositions));
        return node;
    }

    Position returnArrowPosition = lexer.current().location.begin;
    Position errorHintPosition = Position::missing();
    AstType* tail = parseFunctionTypeTail(begin, {nullptr, 0}, {}, {}, copy(result), copy(resultNames), varargAnnotation, &errorHintPosition);

    if (options.storeCstData && tail->is<AstTypeFunction>())
    {
        CstTypeFunction* cst = allocator.alloc<CstTypeFunction>(
            Position::missing(),
            AstArray<Position>{},
            Position::missing(),
            location.begin,
            copy(nameColonPositions),
            copy(commaPositions),
            closeParenthesesPosition,
            returnArrowPosition
        );
        cst->errorHintPosition = errorHintPosition;
        cstNodeMap[tail] = cst;
    }

    AstTypePackExplicit* node = allocator.alloc<AstTypePackExplicit>(Location{location, tail->location}, AstTypeList{copy(&tail, 1), nullptr});
    if (options.storeCstData)
        cstNodeMap[node] = allocator.alloc<CstTypePackExplicit>();
    return node;
}

std::pair<CstExprConstantString::QuoteStyle, unsigned int> Parser::extractStringDetails()
{
    CstExprConstantString::QuoteStyle style = CstExprConstantString::QuoteStyle::QuotedDouble;
    unsigned int blockDepth = 0;

    switch (lexer.current().type)
    {
    case Lexeme::QuotedString:
        style = lexer.current().getQuoteStyle() == Lexeme::QuoteStyle::Double ? CstExprConstantString::QuoteStyle::QuotedDouble
                                                                              : CstExprConstantString::QuoteStyle::QuotedSingle;
        break;
    case Lexeme::InterpStringSimple:
        style = CstExprConstantString::QuoteStyle::QuotedInterp;
        break;
    case Lexeme::RawString:
    {
        style = CstExprConstantString::QuoteStyle::QuotedRaw;
        blockDepth = lexer.current().getBlockDepth();
        break;
    }
    default:
        LUAU_ASSERT(false && "Invalid string type");
    }

    return {style, blockDepth};
}

// TableIndexer ::= `[' Type `]' `:' Type
Parser::TableIndexerResult Parser::parseTableIndexer(AstTableAccess access, std::optional<Location> accessLocation, Lexeme begin)
{
    AstType* index = parseType();

    bool indexerCloseFound = expectMatchAndConsume(']', begin);
    Position indexerClosePosition = indexerCloseFound ? lexer.previousLocation().begin : Position::missing();

    bool colonFound = expectAndConsume(':', "table field");
    Position colonPosition = colonFound ? lexer.previousLocation().begin : Position::missing();

    AstType* result = parseType();

    return {
        allocator.alloc<AstTableIndexer>(AstTableIndexer{index, result, Location(begin.location, result->location), access, accessLocation}),
        begin.location.begin,
        indexerClosePosition,
        colonPosition,
    };
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): a table type's entries include TypeEntry.
// TableProp ::= Name `:' Type
// TypeEntry ::= [`export'] `type' Name [GenericTypeList] `=' Type
// TablePropOrIndexer ::= TableProp | TableIndexer | TypeEntry
// PropList ::= TablePropOrIndexer {fieldsep TablePropOrIndexer} [fieldsep]
// TableType ::= `{' PropList `}'

// Luwu Nested Declarations (rfcs/nested-declarations.md): whether the table type entry starting here is `type Slot = T` or
// `export type Slot = T`. A field named `type` or `export` is followed by `:`.
bool Parser::typeEntryFollows()
{
    if (lexer.current().type != Lexeme::Name)
        return false;

    AstName word(lexer.current().name);
    const Lexeme& next = lexer.lookahead();
    if (word == "type")
        return next.type == Lexeme::Name;

    return word == "export" && next.type == Lexeme::Name && AstName(next.name) == "type";
}

AstStatTypeAlias* Parser::parseTypeEntry()
{
    Location start = lexer.current().location;
    bool exported = AstName(lexer.current().name) == "export";
    if (exported)
        nextLexeme();

    Location typeKeywordLocation = lexer.current().location;
    nextLexeme(); // `type`

    checkLuwuFeature(Location(start, typeKeywordLocation), kNestedDeclarationsFeature, FFlag::DebugLuwuNestedDeclarations);

    TypeDeclarationSiteGuard site(*this, TypeDeclarationSite::Statement);
    AstStat* stat = parseTypeAlias(start, exported, typeKeywordLocation.begin, typeKeywordLocation);
    AstStatTypeAlias* entry = stat->as<AstStatTypeAlias>();
    // `export type function` reaches here: `function` only rules out the unexported form
    if (!entry)
    {
        report(stat->location, "Declare type functions in a 'type function' statement: a table type's entries can only be type aliases");
        return nullptr;
    }

    if (entry->qualifiers.size > 0)
    {
        Location path(entry->qualifiers.data[0].location, entry->nameLocation);
        report(path, "Write 'type %s' here: an entry declares a member of the type whose braces it's in", entry->name.value);
        addEditToReported(path, path, entry->name.value);
    }

    return entry;
}

bool Parser::misplacedTypeDeclarationFollows(const Location& typeKeywordLocation)
{
    const Lexeme& current = lexer.current();
    if (current.type != Lexeme::Name || current.location.begin.line != typeKeywordLocation.begin.line)
        return false;

    Lexeme::Type next = lexer.lookahead().type;
    return next == '=' || next == '<';
}

AstType* Parser::parseMisplacedTypeDeclaration(const Location& typeKeywordLocation)
{
    TypeDeclarationSite site = typeDeclarationSite;
    TypeDeclarationSiteGuard guard(*this, TypeDeclarationSite::Statement);

    size_t errorsBefore = parseErrors.size();
    AstStat* stat = parseTypeAlias(typeKeywordLocation, /* exported= */ false, typeKeywordLocation.begin, typeKeywordLocation);
    AstStatTypeAlias* alias = stat->as<AstStatTypeAlias>();
    LUAU_ASSERT(alias);

    Location where(typeKeywordLocation, alias->nameLocation);
    const char* name = alias->name.value;

    // an error inside the declaration says what's wrong already
    if (parseErrors.size() == errorsBefore)
    {
        switch (site)
        {
        case TypeDeclarationSite::TableField:
            report(where, "Declare '%s' as an entry in these braces and write '%s' here: types can't be declared at a field's type", name, name);
            break;
        case TypeDeclarationSite::ConstructorParameter:
            report(
                where, "Declare '%s' in the class body and write '%s' here: types can't be declared at a parameter's type", name, name
            );
            break;
        case TypeDeclarationSite::Statement:
            report(where, "Declare '%s' in a 'type' statement and write '%s' here: types can't be declared where a type is expected", name, name);
            break;
        }
    }

    // the declared type stands where the declaration was, so the rest of the annotation still checks
    return alias->type;
}

AstType* Parser::parseTableType(bool inDeclarationContext)
{
    incrementRecursionCounter("type annotation");

    TempVector<AstTableProp> props(scratchTableTypeProps);
    TempVector<CstTypeTable::Item> cstItems(scratchCstTableTypeProps);
    AstTableIndexer* indexer = nullptr;

    Location start = lexer.current().location;

    MatchLexeme matchBrace = lexer.current();
    expectAndConsume('{', "table type");

    bool isArray = false;
    TempVector<AstStatTypeAlias*> declarations(scratchTypeDeclarations);

    while (lexer.current().type != '}')
    {
        // Luwu Nested Declarations (rfcs/nested-declarations.md): `type Slot = T,` declares a member type, separated from
        // the next entry like a field
        if (typeEntryFollows())
        {
            AstStatTypeAlias* entry = parseTypeEntry();
            if (!entry)
            {
                if (lexer.current().type == ',' || lexer.current().type == ';')
                    nextLexeme();
                continue;
            }
            declarations.push_back(entry);

            if (options.storeCstData)
            {
                CstExprTable::Separator separator = tableSeparator();
                cstItems.push_back(
                    CstTypeTable::Item{
                        CstTypeTable::Item::Kind::Declaration,
                        Position::missing(),
                        Position::missing(),
                        Position::missing(),
                        separator,
                        separator != CstExprTable::Separator::Missing ? lexer.current().location.begin : Position::missing(),
                    }
                );
            }

            if (lexer.current().type == ',' || lexer.current().type == ';')
                nextLexeme();
            else if (lexer.current().type != '}' && lexer.current().type != Lexeme::Eof)
                report(
                    lexer.current().location,
                    "Expected ',' after 'type %s = ...', got %s",
                    entry->name.value,
                    lexer.current().toString().c_str()
                );

            continue;
        }

        AstTableAccess access = AstTableAccess::ReadWrite;
        std::optional<Location> accessLocation;

        // Attributes come before the `read`/`write` modifier, so `@deprecated read x: T` reads in
        // the order it is written. Which entry kind they belong to isn't known yet, so they are
        // checked against both and pinned down in each branch below.
        AstArray<AstAttr*> attributes{nullptr, 0};
        if (FFlag::LuwuAttributesEverywhere && attributesFollow())
            attributes = parseAttributes(AstAttr::Context::TableTypeMember);

        if (lexer.current().type == Lexeme::Name && lexer.lookahead().type != ':')
        {
            if (AstName(lexer.current().name) == "read")
            {
                accessLocation = lexer.current().location;
                access = AstTableAccess::Read;
                lexer.next();
            }
            else if (AstName(lexer.current().name) == "write")
            {
                accessLocation = lexer.current().location;
                access = AstTableAccess::Write;
                lexer.next();
            }
        }

        if (lexer.current().type == '[')
        {
            const Lexeme begin = lexer.current();
            nextLexeme(); // [

            if ((lexer.current().type == Lexeme::RawString || lexer.current().type == Lexeme::QuotedString) && lexer.lookahead().type == ']')
            {
                CstExprConstantString::QuoteStyle style = CstExprConstantString::QuoteStyle::QuotedDouble;
                unsigned int blockDepth = 0;
                if (options.storeCstData)
                    std::tie(style, blockDepth) = extractStringDetails();

                Position stringPosition = lexer.current().location.begin;
                AstArray<char> sourceString;
                std::optional<AstArray<char>> chars = parseCharArray(options.storeCstData ? &sourceString : nullptr);

                bool closingBracketFound = expectMatchAndConsume(']', begin);
                Position indexerClosePosition = closingBracketFound ? lexer.previousLocation().begin : Position::missing();
                bool colonFound = expectAndConsume(':', "table field");
                Position colonPosition = colonFound ? lexer.previousLocation().begin : Position::missing();

                AstType* type = parseType();

                // since AstName contains a char*, it can't contain null
                bool containsNull = chars && (memchr(chars->data, 0, chars->size) != nullptr);

                if (chars && !containsNull)
                {
                    validateAttributeContexts(attributes, AstAttr::Context::TableTypeField);
                    props.push_back(AstTableProp{AstName(chars->data), begin.location, type, access, accessLocation, attributes});
                    if (options.storeCstData)
                    {
                        CstExprTable::Separator separator = tableSeparator();
                        cstItems.push_back(
                            CstTypeTable::Item{
                                CstTypeTable::Item::Kind::StringProperty,
                                begin.location.begin,
                                indexerClosePosition,
                                colonPosition,
                                separator,
                                separator != CstExprTable::Separator::Missing ? lexer.current().location.begin : Position::missing(),
                                allocator.alloc<CstExprConstantString>(sourceString, style, blockDepth),
                                stringPosition
                            }
                        );
                    }
                }
                else
                    report(begin.location, "String literal contains malformed escape sequence or \\0");
            }
            else
            {
                if (indexer)
                {
                    // maybe we don't need to parse the entire badIndexer...
                    // however, we either have { or [ to lint, not the entire table type or the bad indexer.
                    AstTableIndexer* badIndexer = parseTableIndexer(access, accessLocation, begin).node;

                    // we lose all additional indexer expressions from the AST after error recovery here
                    report(badIndexer->location, "Cannot have more than one table indexer");
                }
                else
                {
                    auto tableIndexerResult = parseTableIndexer(access, accessLocation, begin);
                    indexer = tableIndexerResult.node;
                    validateAttributeContexts(attributes, AstAttr::Context::TableIndexer);
                    indexer->attributes = attributes;
                    if (options.storeCstData)
                    {
                        CstExprTable::Separator separator = tableSeparator();
                        cstItems.push_back(
                            CstTypeTable::Item{
                                CstTypeTable::Item::Kind::Indexer,
                                tableIndexerResult.indexerOpenPosition,
                                tableIndexerResult.indexerClosePosition,
                                tableIndexerResult.colonPosition,
                                separator,
                                separator != CstExprTable::Separator::Missing ? lexer.current().location.begin : Position::missing(),
                            }
                        );
                    }
                }
            }
        }
        else if (props.empty() && !indexer && declarations.empty() && !(lexer.current().type == Lexeme::Name && lexer.lookahead().type == ':'))
        {
            AstType* type = parseType();

            // array-like table type: {T} desugars into {[number]: T}
            isArray = true;
            Location nullTypeLocation = Location(start.begin, 0);
            AstType* index = allocator.alloc<AstTypeReference>(nullTypeLocation, std::nullopt, nameNumber, std::nullopt, nullTypeLocation);
            validateAttributeContexts(attributes, AstAttr::Context::TableIndexer);
            indexer = allocator.alloc<AstTableIndexer>(AstTableIndexer{index, type, type->location, access, accessLocation, attributes});
            break;
        }
        else
        {
            std::optional<Name> name = parseNameOpt("table field");

            if (!name)
                break;

            bool colonFound = expectAndConsume(':', "table field");
            Position colonPosition = colonFound ? lexer.previousLocation().begin : Position::missing();

            TypeDeclarationSiteGuard site(*this, TypeDeclarationSite::TableField);
            AstType* type = parseType(inDeclarationContext);

            validateAttributeContexts(attributes, AstAttr::Context::TableTypeField);
            props.push_back(AstTableProp{name->name, name->location, type, access, accessLocation, attributes});
            if (options.storeCstData)
            {
                CstExprTable::Separator separator = tableSeparator();
                cstItems.push_back(
                    CstTypeTable::Item{
                        CstTypeTable::Item::Kind::Property,
                        Position::missing(),
                        Position::missing(),
                        colonPosition,
                        separator,
                        separator != CstExprTable::Separator::Missing ? lexer.current().location.begin : Position::missing(),
                    }
                );
            }
        }

        if (lexer.current().type == ',' || lexer.current().type == ';')
        {
            nextLexeme();
        }
        else
        {
            if (lexer.current().type != '}')
                break;
        }
    }

    Location end = lexer.current().location;

    if (!expectMatchAndConsume('}', matchBrace, /* searchForMissing = */ true))
        end = lexer.previousLocation();

    AstTypeTable* node = allocator.alloc<AstTypeTable>(Location(start, end), copy(props), indexer);
    node->declarations = copy(declarations);
    if (options.storeCstData)
        cstNodeMap[node] = allocator.alloc<CstTypeTable>(copy(cstItems), isArray);
    return node;
}

// ReturnType ::= Type | `(' TypeList `)'
// FunctionType ::= [`<' varlist `>'] `(' [TypeList] `)' `->` ReturnType
AstTypeOrPack Parser::parseFunctionType(bool allowPack, const AstArray<AstAttr*>& attributes)
{
    incrementRecursionCounter("type annotation");

    bool forceFunctionType = lexer.current().type == '<';

    Lexeme begin = lexer.current();

    Position genericsOpenPosition = Position::missing();
    AstArray<Position> genericsCommaPositions;
    Position genericsClosePosition = Position::missing();
    auto [generics, genericPacks] = options.storeCstData
                                        ? parseGenericTypeList(
                                              /* withDefaultValues= */ false, &genericsOpenPosition, &genericsCommaPositions, &genericsClosePosition
                                          )
                                        : parseGenericTypeList(/* withDefaultValues= */ false);

    Lexeme parameterStart = lexer.current();

    bool openArgsFound = expectAndConsume('(', "function parameters");

    matchRecoveryStopOnToken[Lexeme::SkinnyArrow]++;

    TempVector<AstType*> params(scratchType);
    TempVector<std::optional<AstArgumentName>> names(scratchOptArgName);
    TempVector<Position> nameColonPositions(scratchPosition);
    TempVector<Position> argCommaPositions(scratchPosition2);
    AstTypePack* varargAnnotation = nullptr;

    if (lexer.current().type != ')')
    {
        if (options.storeCstData)
            varargAnnotation = parseTypeList(params, names, &argCommaPositions, &nameColonPositions);
        else
            varargAnnotation = parseTypeList(params, names);
    }

    Location closeArgsLocation = lexer.current().location;
    bool closeArgsFound = expectMatchAndConsume(')', parameterStart, true);

    matchRecoveryStopOnToken[Lexeme::SkinnyArrow]--;

    AstArray<AstType*> paramTypes = copy(params);

    if (!names.empty())
        forceFunctionType = true;

    bool returnTypeIntroducer = lexer.current().type == Lexeme::SkinnyArrow || lexer.current().type == ':';

    // Not a function at all. Just a parenthesized type. Or maybe a type pack with a single element
    if (params.size() == 1 && !varargAnnotation && !forceFunctionType && !returnTypeIntroducer)
    {
        if (allowPack)
        {
            AstTypePackExplicit* node = allocator.alloc<AstTypePackExplicit>(begin.location, AstTypeList{paramTypes, nullptr});
            if (options.storeCstData)
                cstNodeMap[node] = allocator.alloc<CstTypePackExplicit>(
                    openArgsFound ? parameterStart.location.begin : Position::missing(),
                    closeArgsFound ? closeArgsLocation.begin : Position::missing(),
                    copy(argCommaPositions)
                );
            return {{}, node};
        }
        else
        {
            AstTypeGroup* node = allocator.alloc<AstTypeGroup>(Location(parameterStart.location, closeArgsLocation), params[0]);

            if (options.storeCstData)
                cstNodeMap[node] = allocator.alloc<CstTypeGroup>(closeArgsFound ? closeArgsLocation.begin : Position::missing());

            return {node, {}};
        }
    }

    if (!forceFunctionType && !returnTypeIntroducer && allowPack)
    {
        AstTypePackExplicit* node = allocator.alloc<AstTypePackExplicit>(begin.location, AstTypeList{paramTypes, varargAnnotation});
        if (options.storeCstData)
            cstNodeMap[node] = allocator.alloc<CstTypePackExplicit>(
                openArgsFound ? parameterStart.location.begin : Position::missing(),
                closeArgsFound ? closeArgsLocation.begin : Position::missing(),
                copy(argCommaPositions)
            );
        return {{}, node};
    }

    AstArray<std::optional<AstArgumentName>> paramNames = copy(names);

    Position returnArrowPosition = lexer.current().location.begin;
    Position errorHintPosition = Position::missing();
    AstType* node = parseFunctionTypeTail(begin, attributes, generics, genericPacks, paramTypes, paramNames, varargAnnotation, &errorHintPosition);
    if (options.storeCstData && node->is<AstTypeFunction>())
    {
        CstTypeFunction* cst = allocator.alloc<CstTypeFunction>(
            genericsOpenPosition,
            genericsCommaPositions,
            genericsClosePosition,
            openArgsFound ? parameterStart.location.begin : Position::missing(),
            copy(nameColonPositions),
            copy(argCommaPositions),
            closeArgsFound ? closeArgsLocation.begin : Position::missing(),
            returnArrowPosition
        );
        cst->errorHintPosition = errorHintPosition;
        cstNodeMap[node] = cst;
    }
    return {node, {}};
}

AstType* Parser::parseFunctionTypeTail(
    const Lexeme& begin,
    const AstArray<AstAttr*>& attributes,
    AstArray<AstGenericType*> generics,
    AstArray<AstGenericTypePack*> genericPacks,
    AstArray<AstType*> params,
    AstArray<std::optional<AstArgumentName>> paramNames,
    AstTypePack* varargAnnotation,
    Position* errorHintPosition
)
{
    incrementRecursionCounter("type annotation");

    bool returnTypeFollows = true;
    if (lexer.current().type == ':')
    {
        Location colon = lexer.current().location;
        report(colon, "Return types in function type annotations are written after '->' instead of ':'");
        addEditToReported(colon, Location(lexer.previousLocation().end, colon.end), " ->");
        lexer.next();
    }
    else if (lexer.current().type == '-')
    {
        // Luwu: `(number) -` is an arrow half typed: report the arrow, and take the `-` so it doesn't start a statement.
        // Upstream also reports the missing return type and the stray `-`.
        expectAndConsumeFail(Lexeme::SkinnyArrow, "function type");
        nextLexeme();
        returnTypeFollows = false;
    }
    // Users occasionally write '()' as the 'unit' type when they actually want to use 'nil', here we'll try to give a more specific error
    else if (lexer.current().type != Lexeme::SkinnyArrow && generics.size == 0 && genericPacks.size == 0 && params.size == 0)
    {
        Location unit(begin.location, lexer.previousLocation());
        report(unit, "Expected '->' after '()' when parsing function type; did you mean 'nil'?");
        addEditToReported(unit, unit, "nil");

        return allocator.alloc<AstTypeReference>(begin.location, std::nullopt, nameNil, std::nullopt, begin.location);
    }
    else
    {
        // Luwu: `(number, string` with no `->` yet reports only the arrow; unless the line goes on, the return type
        // isn't parsed from the next line's code. Upstream reports a second error there and spans the type into the
        // next statement.
        returnTypeFollows = consumeExpected(Lexeme::SkinnyArrow, "function type") || continuesOnSameLine();
    }

    AstTypePack* returnType = nullptr;
    if (returnTypeFollows)
    {
        returnType = parseReturnType();
    }
    else
    {
        AstType* missing = missingTypeHere();
        returnType = allocator.alloc<AstTypePackExplicit>(missing->location, AstTypeList{copy(&missing, 1), nullptr});
        if (options.storeCstData)
            cstNodeMap[returnType] = allocator.alloc<CstTypePackExplicit>();
    }
    LUAU_ASSERT(returnType);
    AstType* errorHint = parseOptionalErrorHint(errorHintPosition);
    Location end = errorHint ? errorHint->location : returnType->location;

    AstTypeList paramTypes = AstTypeList{params, varargAnnotation};
    AstTypeFunction* node =
        allocator.alloc<AstTypeFunction>(Location(begin.location, end), attributes, generics, genericPacks, paramTypes, paramNames, returnType);
    node->errorHint = errorHint;
    return node;
}

static bool isTypeFollow(Lexeme::Type c)
{
    return c == '|' || c == '?' || c == '&';
}

// Type ::=
//      nil |
//      Name[`.' Name] [`<' namelist `>'] |
//      `{' [PropList] `}' |
//      `(' [TypeList] `)' `->` ReturnType
//      `typeof` Type
AstType* Parser::parseTypeSuffix(AstType* type, const Location& begin)
{
    TempVector<AstType*> parts(scratchType);
    TempVector<Position> separatorPositions(scratchPosition);
    Position leadingPosition = Position::missing();

    if (type != nullptr)
        parts.push_back(type);

    incrementRecursionCounter("type annotation");

    bool isUnion = false;
    bool isIntersection = false;
    unsigned int optionalCount = 0;

    Location location = begin;

    while (true)
    {
        Lexeme::Type c = lexer.current().type;
        Position separatorPosition = lexer.current().location.begin;
        if (c == '|')
        {
            nextLexeme();

            unsigned int oldRecursionCount = recursionCounter;
            parts.push_back(parseSimpleType(/* allowPack= */ false).type);
            recursionCounter = oldRecursionCount;

            isUnion = true;

            if (options.storeCstData)
            {
                if (type == nullptr && !leadingPosition.hasValue())
                    leadingPosition = separatorPosition;
                else
                    separatorPositions.push_back(separatorPosition);
            }
        }
        else if (c == '?')
        {
            LUAU_ASSERT(parts.size() >= 1);

            Location loc = lexer.current().location;
            nextLexeme();

            parts.push_back(allocator.alloc<AstTypeOptional>(Location(loc)));
            optionalCount++;

            isUnion = true;
        }
        else if (c == '&')
        {
            nextLexeme();

            unsigned int oldRecursionCount = recursionCounter;
            parts.push_back(parseSimpleType(/* allowPack= */ false).type);
            recursionCounter = oldRecursionCount;

            isIntersection = true;

            if (options.storeCstData)
            {
                if (type == nullptr && !leadingPosition.hasValue())
                    leadingPosition = separatorPosition;
                else
                    separatorPositions.push_back(separatorPosition);
            }
        }
        else if (c == Lexeme::Dot3)
        {
            report(lexer.current().location, "Unexpected '...' after type annotation");
            nextLexeme();
        }
        else
            break;

        if (parts.size() > unsigned(FInt::LuauTypeLengthLimit) + optionalCount)
            ParseError::raise(parts.back()->location, "Exceeded allowed type length; simplify your type annotation to make the code compile");
    }

    if (parts.size() == 1 && !isUnion && !isIntersection)
        return parts[0];
    if (isUnion && isIntersection)
    {
        return reportTypeError(
            Location(begin, parts.back()->location),
            copy(parts),
            "Mixing union and intersection types is not allowed; consider wrapping in parentheses."
        );
    }

    location.end = parts.back()->location.end;

    if (isUnion)
    {
        AstTypeUnion* node = allocator.alloc<AstTypeUnion>(location, copy(parts));
        if (options.storeCstData)
            cstNodeMap[node] = allocator.alloc<CstTypeUnion>(leadingPosition, copy(separatorPositions));
        return node;
    }

    if (isIntersection)
    {
        AstTypeIntersection* node = allocator.alloc<AstTypeIntersection>(location, copy(parts));
        if (options.storeCstData)
            cstNodeMap[node] = allocator.alloc<CstTypeIntersection>(leadingPosition, copy(separatorPositions));
        return node;
    }

    LUAU_ASSERT(false);
    ParseError::raise(begin, "Composite type was not an intersection or union.");
}

AstTypeOrPack Parser::parseSimpleTypeOrPack()
{
    unsigned int oldRecursionCount = recursionCounter;
    // recursion counter is incremented in parseSimpleType

    Location begin = lexer.current().location;

    auto [type, typePack] = parseSimpleType(/* allowPack= */ true);

    if (typePack)
    {
        LUAU_ASSERT(!type);
        return {{}, typePack};
    }

    recursionCounter = oldRecursionCount;

    return {parseTypeSuffix(type, begin), {}};
}

AstType* Parser::parseType(bool inDeclarationContext)
{
    unsigned int oldRecursionCount = recursionCounter;
    // recursion counter is incremented in parseSimpleType and/or parseTypeSuffix

    Location begin = lexer.current().location;

    AstType* type = nullptr;

    Lexeme::Type c = lexer.current().type;
    if (c != '|' && c != '&')
    {
        type = parseSimpleType(/* allowPack= */ false, /* in declaration context */ inDeclarationContext).type;
        recursionCounter = oldRecursionCount;
    }

    AstType* typeWithSuffix = parseTypeSuffix(type, begin);
    recursionCounter = oldRecursionCount;

    return typeWithSuffix;
}

// Type ::= nil | Name[`.' Name] [ `<' Type [`,' ...] `>' ] | `typeof' `(' expr `)' | `{' [PropList] `}'
//   | [`<' varlist `>'] `(' [TypeList] `)' `->` ReturnType
AstTypeOrPack Parser::parseSimpleType(bool allowPack, bool inDeclarationContext)
{
    incrementRecursionCounter("type annotation");

    Location start = lexer.current().location;

    AstArray<AstAttr*> attributes{nullptr, 0};

    if (lexer.current().type == Lexeme::Attribute || lexer.current().type == Lexeme::AttributeOpen)
    {
        if (!inDeclarationContext)
        {
            return {reportTypeError(start, {}, "attributes are not allowed in declaration context")};
        }
        else
        {
            attributes = Parser::parseAttributes(AstAttr::Context::Function);
            return parseFunctionType(allowPack, attributes);
        }
    }
    // Luwu Negation Types: `~` applies to the simple type right after it: `~T | U` is `(~T) | U`
    else if (lexer.current().type == '~' || (FFlag::DebugLuwuNegationTypes && lexer.current().type == Lexeme::NotEqual))
    {
        checkLuwuFeature(start, kNegationTypesFeature, FFlag::DebugLuwuNegationTypes);

        // `local x: ~= 1` is a `~` with no type after it. The `=` still starts the value.
        if (lexer.current().type == Lexeme::NotEqual)
            lexer.splitNotEqual();
        else
            nextLexeme();

        AstType* inner = parseSimpleType(/* allowPack= */ false, inDeclarationContext).type;
        return {allocator.alloc<AstTypeNegation>(Location(start, inner->location), inner), {}};
    }
    else if (lexer.current().type == Lexeme::ReservedNil)
    {
        nextLexeme();
        return {allocator.alloc<AstTypeReference>(start, std::nullopt, nameNil, std::nullopt, start), {}};
    }
    else if (lexer.current().type == Lexeme::ReservedTrue)
    {
        nextLexeme();
        return {allocator.alloc<AstTypeSingletonBool>(start, true)};
    }
    else if (lexer.current().type == Lexeme::ReservedFalse)
    {
        nextLexeme();
        return {allocator.alloc<AstTypeSingletonBool>(start, false)};
    }
    else if (lexer.current().type == Lexeme::RawString || lexer.current().type == Lexeme::QuotedString)
    {
        CstExprConstantString::QuoteStyle style = CstExprConstantString::QuoteStyle::QuotedDouble;
        unsigned int blockDepth = 0;
        if (options.storeCstData)
            std::tie(style, blockDepth) = extractStringDetails();

        AstArray<char> originalString;
        if (std::optional<AstArray<char>> value = parseCharArray(options.storeCstData ? &originalString : nullptr))
        {
            AstArray<char> svalue = *value;
            auto node = allocator.alloc<AstTypeSingletonString>(start, svalue);
            if (options.storeCstData)
                cstNodeMap[node] = allocator.alloc<CstTypeSingletonString>(originalString, style, blockDepth);
            return {node};
        }
        else
            return {reportTypeError(start, {}, "String literal contains malformed escape sequence")};
    }
    else if (lexer.current().type == Lexeme::InterpStringBegin || lexer.current().type == Lexeme::InterpStringSimple)
    {
        parseInterpString();

        return {reportTypeError(start, {}, "Interpolated string literals cannot be used as types")};
    }
    else if (lexer.current().type == Lexeme::BrokenString)
    {
        nextLexeme();
        return {reportTypeError(start, {}, "Malformed string; did you forget to finish it?")};
    }
    else if (positionalPatternFollows() && destructuringAvailable())
    {
        return {parseDotPositionalType()};
    }
    else if (lexer.current().type == '.' && destructuringAvailable())
    {
        // Luwu bundles: a bundle type still being typed (`local p: .`); taking the `.` keeps the rest of the line from
        // reporting errors of its own
        nextLexeme();
        return {reportTypeError(start, {}, "Expected '(' after '.' in a bundle type, like '.(number, string)'")};
    }
    else if (lexer.current().type == Lexeme::Name)
    {
        std::optional<AstName> prefix;
        Position prefixPointPosition = Position::missing();
        std::optional<Location> prefixLocation;
        AstLocal* prefixLocal = nullptr;
        Name name = parseName("type name");

        // Luwu Nested Declarations (rfcs/nested-declarations.md): `type Reason = T` where a type is expected
        if (name.name == "type" && misplacedTypeDeclarationFollows(name.location))
            return {parseMisplacedTypeDeclaration(name.location), {}};

        if (lexer.current().type == '.')
        {
            prefixPointPosition = lexer.current().location.begin;
            nextLexeme();

            prefix = name.name;
            prefixLocation = name.location;

            AstLocal* const* prefixLocalValue = localMap.find(name.name);
            prefixLocal = (prefixLocalValue && *prefixLocalValue) ? *prefixLocalValue : nullptr;

            name = parseIndexName("field name", prefixPointPosition);
        }
        else if (lexer.current().type == Lexeme::Dot3)
        {
            report(lexer.current().location, "Unexpected '...' after type name; type pack is not allowed in this context");
            nextLexeme();
        }
        else if (name.name == "typeof")
        {
            Lexeme typeofBegin = lexer.current();
            bool openParenFound = expectAndConsume('(', "typeof type");

            // Luwu Traits (rfcs/classes/traits.md): `typeof(Self)` names a type and never runs
            SelfClassContext::NoClass enclosingNoClass = selfClass ? selfClass->noClass : SelfClassContext::NoClass::None;
            if (enclosingNoClass != SelfClassContext::NoClass::TraitParameters)
                setNoClass(SelfClassContext::NoClass::None);

            AstExpr* expr = parseExpr();
            setNoClass(enclosingNoClass);

            Location end = lexer.current().location;

            bool closeParenFound = expectMatchAndConsume(')', typeofBegin);

            AstTypeTypeof* node = allocator.alloc<AstTypeTypeof>(Location(start, end), expr);
            if (options.storeCstData)
            {
                cstNodeMap[node] = allocator.alloc<CstTypeTypeof>(
                    openParenFound ? typeofBegin.location.begin : Position::missing(), closeParenFound ? end.begin : Position::missing()
                );
            }
            return {node, {}};
        }

        bool hasParameters = false;
        AstArray<AstTypeOrPack> parameters{};
        Position parametersOpeningPosition = Position::missing();
        AstArray<Position> parametersCommaPositions{};
        Position parametersClosingPosition = Position::missing();

        auto parseReferenceParameters = [&]()
        {
            hasParameters = false;
            parameters = {};
            parametersOpeningPosition = Position::missing();
            parametersCommaPositions = {};
            parametersClosingPosition = Position::missing();

            if (lexer.current().type != '<')
                return;

            hasParameters = true;
            if (options.storeCstData)
            {
                TempVector<Position> commaPositions(scratchPosition);
                parameters = parseTypeParams(&parametersOpeningPosition, &commaPositions, &parametersClosingPosition);
                parametersCommaPositions = copy(commaPositions);
            }
            else
                parameters = parseTypeParams();
        };

        parseReferenceParameters();

        // Luwu Nested Declarations (rfcs/nested-declarations.md): a member type of a member type, `Response.Success.Animal`, or
        // of a generic type, `Response<number>.Success`. Every qualifier goes in `qualifiers`. A `.` with no name after it
        // is a path still being typed, and `.{` and `.(` start a pattern.
        TempVector<AstTypeReferenceQualifier> qualifiers(scratchTypeReferenceQualifiers);
        while (lexer.current().type == '.' && lexer.lookahead().type != '{' && lexer.lookahead().type != '(')
        {
            if (qualifiers.empty() && prefix)
            {
                AstTypeReferenceQualifier first;
                first.name = *prefix;
                first.location = *prefixLocation;
                first.dotPosition = prefixPointPosition;
                qualifiers.push_back(first);
            }

            AstTypeReferenceQualifier qualifier;
            qualifier.name = name.name;
            qualifier.location = name.location;
            qualifier.hasParameterList = hasParameters;
            qualifier.parameters = parameters;
            qualifier.openParametersPosition = parametersOpeningPosition;
            qualifier.parametersCommaPositions = parametersCommaPositions;
            qualifier.closeParametersPosition = parametersClosingPosition;
            qualifier.dotPosition = lexer.current().location.begin;
            qualifiers.push_back(qualifier);

            nextLexeme(); // `.`
            name = parseIndexName("field name", qualifier.dotPosition);
            parseReferenceParameters();
        }

        if (!qualifiers.empty())
        {
            prefix = qualifiers[0].name;
            prefixLocation = qualifiers[0].location;
            prefixPointPosition = qualifiers[0].dotPosition;
            if (!parsingModulePath)
                checkLuwuFeature(Location(start, name.location), kNestedDeclarationsFeature, FFlag::DebugLuwuNestedDeclarations);
        }

        Location end = lexer.previousLocation();

        AstTypeReference* node =
            allocator.alloc<AstTypeReference>(Location(start, end), prefix, name.name, prefixLocation, name.location, hasParameters, parameters, prefixLocal);
        node->qualifiers = copy(qualifiers);
        recordBodyName(node, prefix ? *prefix : name.name, prefixLocal);
        if (options.storeCstData)
            cstNodeMap[node] = allocator.alloc<CstTypeReference>(
                prefixPointPosition, parametersOpeningPosition, parametersCommaPositions, parametersClosingPosition
            );
        return {node, {}};
    }
    else if (lexer.current().type == '{')
    {
        return {parseTableType(/* inDeclarationContext */ inDeclarationContext), {}};
    }
    else if (lexer.current().type == '(' || lexer.current().type == '<')
    {
        return parseFunctionType(allowPack, AstArray<AstAttr*>({nullptr, 0}));
    }
    else if (lexer.current().type == Lexeme::ReservedFunction)
    {
        nextLexeme();

        AstTypeError* error = reportTypeError(
            start, {}, "Using 'function' as a type annotation is not supported, consider replacing with a function type annotation e.g. '(...any) -> ...any'"
        );
        // `(...any) -> ...any?` would make only the results optional
        addEditToReported(start, start, "((...any) -> ...any)");
        return {error, {}};
    }
    else
    {
        // For a missing type annotation, capture 'space' between last token and the next one
        Location astErrorlocation(lexer.previousLocation().end, start.begin);
        // The parse error includes the next lexeme to make it easier to display where the error is (e.g. in an IDE or a CLI error message).
        // Including the current lexeme also makes the parse error consistent with other parse errors returned by Luau.
        Location parseErrorLocation(lexer.previousLocation().end, start.end);
        return {reportMissingTypeError(parseErrorLocation, astErrorlocation, "Expected type, got %s", lexer.current().toString().c_str()), {}};
    }
}

AstTypePack* Parser::parseVariadicArgumentTypePack()
{
    // Generic: a...
    if (lexer.current().type == Lexeme::Name && lexer.lookahead().type == Lexeme::Dot3)
    {
        Name name = parseName("generic name");
        Location end = lexer.current().location;

        // This will not fail because of the lookahead guard.
        expectAndConsume(Lexeme::Dot3, "generic type pack annotation");
        AstTypePackGeneric* node = allocator.alloc<AstTypePackGeneric>(Location(name.location, end), name.name);
        if (options.storeCstData)
            cstNodeMap[node] = allocator.alloc<CstTypePackGeneric>(end.begin);
        return node;
    }
    // Variadic: T
    else
    {
        AstType* variadicAnnotation = parseType();
        return allocator.alloc<AstTypePackVariadic>(variadicAnnotation->location, variadicAnnotation);
    }
}

AstTypePack* Parser::parseTypePack()
{
    // Variadic: ...T
    if (lexer.current().type == Lexeme::Dot3)
    {
        Location start = lexer.current().location;
        nextLexeme();
        AstType* varargTy = parseType();
        return allocator.alloc<AstTypePackVariadic>(Location(start, varargTy->location), varargTy);
    }
    // Generic: a...
    else if (lexer.current().type == Lexeme::Name && lexer.lookahead().type == Lexeme::Dot3)
    {
        Name name = parseName("generic name");
        Location end = lexer.current().location;

        // This will not fail because of the lookahead guard.
        expectAndConsume(Lexeme::Dot3, "generic type pack annotation");
        AstTypePackGeneric* node = allocator.alloc<AstTypePackGeneric>(Location(name.location, end), name.name);
        if (options.storeCstData)
            cstNodeMap[node] = allocator.alloc<CstTypePackGeneric>(end.begin);
        return node;
    }

    // TODO: shouldParseTypePack can be removed and parseTypePack can be called unconditionally instead
    LUAU_ASSERT(!"parseTypePack can't be called if shouldParseTypePack() returned false");
    return nullptr;
}

std::optional<AstExprUnary::Op> Parser::parseUnaryOp(const Lexeme& l)
{
    if (l.type == Lexeme::ReservedNot)
        return AstExprUnary::Op::Not;
    else if (l.type == '-')
        return AstExprUnary::Op::Minus;
    else if (l.type == '#')
        return AstExprUnary::Op::Len;
    else
        return std::nullopt;
}

std::optional<AstExprBinary::Op> Parser::parseBinaryOp(const Lexeme& l)
{
    if (l.type == '+')
        return AstExprBinary::Add;
    else if (l.type == '-')
        return AstExprBinary::Sub;
    else if (l.type == '*')
        return AstExprBinary::Mul;
    else if (l.type == '/')
        return AstExprBinary::Div;
    else if (l.type == Lexeme::FloorDiv)
        return AstExprBinary::FloorDiv;
    else if (l.type == '%')
        return AstExprBinary::Mod;
    else if (l.type == '^')
        return AstExprBinary::Pow;
    else if (l.type == Lexeme::Dot2)
        return AstExprBinary::Concat;
    else if (l.type == Lexeme::NotEqual)
        return AstExprBinary::CompareNe;
    else if (l.type == Lexeme::Equal)
        return AstExprBinary::CompareEq;
    else if (l.type == '<')
        return AstExprBinary::CompareLt;
    else if (l.type == Lexeme::LessEqual)
        return AstExprBinary::CompareLe;
    else if (l.type == '>')
        return AstExprBinary::CompareGt;
    else if (l.type == Lexeme::GreaterEqual)
        return AstExprBinary::CompareGe;
    else if (l.type == Lexeme::ReservedAnd)
        return AstExprBinary::And;
    else if (l.type == Lexeme::ReservedOr)
        return AstExprBinary::Or;
    else
        return std::nullopt;
}

std::optional<AstExprBinary::Op> Parser::parseCompoundOp(const Lexeme& l)
{
    if (l.type == Lexeme::AddAssign)
        return AstExprBinary::Add;
    else if (l.type == Lexeme::SubAssign)
        return AstExprBinary::Sub;
    else if (l.type == Lexeme::MulAssign)
        return AstExprBinary::Mul;
    else if (l.type == Lexeme::DivAssign)
        return AstExprBinary::Div;
    else if (l.type == Lexeme::FloorDivAssign)
        return AstExprBinary::FloorDiv;
    else if (l.type == Lexeme::ModAssign)
        return AstExprBinary::Mod;
    else if (l.type == Lexeme::PowAssign)
        return AstExprBinary::Pow;
    else if (l.type == Lexeme::ConcatAssign)
        return AstExprBinary::Concat;
    else
        return std::nullopt;
}

std::optional<AstExprUnary::Op> Parser::checkUnaryConfusables()
{
    const Lexeme& curr = lexer.current();

    // early-out: need to check if this is a possible confusable quickly
    if (curr.type != '!')
        return {};

    // slow path: possible confusable
    Location start = curr.location;

    if (curr.type == '!')
    {
        report(start, "Unexpected '!'; did you mean 'not'?");
        addEditToReported(start, start, "not");
        return AstExprUnary::Op::Not;
    }

    return {};
}

std::optional<AstExprBinary::Op> Parser::checkBinaryConfusables(const BinaryOpPriority binaryPriority[], unsigned int limit)
{
    const Lexeme& curr = lexer.current();

    // early-out: need to check if this is a possible confusable quickly
    if (curr.type != '&' && curr.type != '|' && curr.type != '!')
        return {};

    // slow path: possible confusable
    Location start = curr.location;
    Lexeme next = lexer.lookahead();

    if (curr.type == '&' && next.type == '&' && curr.location.end == next.location.begin && binaryPriority[AstExprBinary::And].left > limit)
    {
        nextLexeme();
        Location written(start, next.location);
        report(written, "Unexpected '&&'; did you mean 'and'?");
        addEditToReported(written, written, "and");
        return AstExprBinary::And;
    }
    else if (curr.type == '|' && next.type == '|' && curr.location.end == next.location.begin && binaryPriority[AstExprBinary::Or].left > limit)
    {
        nextLexeme();
        Location written(start, next.location);
        report(written, "Unexpected '||'; did you mean 'or'?");
        addEditToReported(written, written, "or");
        return AstExprBinary::Or;
    }
    else if (curr.type == '!' && next.type == '=' && curr.location.end == next.location.begin &&
             binaryPriority[AstExprBinary::CompareNe].left > limit)
    {
        nextLexeme();
        Location written(start, next.location);
        report(written, "Unexpected '!='; did you mean '~='?");
        addEditToReported(written, written, "~=");
        return AstExprBinary::CompareNe;
    }

    return std::nullopt;
}

// subexpr -> (asexp | unop subexpr) { binop subexpr }
// where `binop' is any binary operator with a priority higher than `limit'
static const Parser::BinaryOpPriority binaryPriority[] = {
        {6, 6},  // '+'
        {6, 6},  // '-'
        {7, 7},  // '*'
        {7, 7},  // '/'
        {7, 7},  // '//'
        {7, 7},  // `%'
        {10, 9}, // power (right associative)
        {5, 4},  // concat (right associative)
        {3, 3},  // inequality
        {3, 3},  // equality
        {3, 3},  // '<'
        {3, 3},  // '<='
        {3, 3},  // '>'
        {3, 3},  // '>='
        {2, 2},  // logical and
        {1, 1}   // logical or
};

static_assert(sizeof(binaryPriority) / sizeof(binaryPriority[0]) == size_t(AstExprBinary::Op__Count), "binaryPriority needs an entry per op");

Parser::BinaryOpPriority Parser::binaryOpPriority(AstExprBinary::Op op)
{
    LUAU_ASSERT(op < AstExprBinary::Op__Count);
    return binaryPriority[op];
}

static std::optional<std::string> dottedName(AstExpr* expr);

AstExpr* Parser::parseExpr(unsigned int limit)
{
    unsigned int oldRecursionCount = recursionCounter;

    // this handles recursive calls to parseSubExpr/parseExpr
    incrementRecursionCounter("expression");

    const unsigned int unaryPriority = 8;

    Location start = lexer.current().location;

    AstExpr* expr;

    std::optional<AstExprUnary::Op> uop = parseUnaryOp(lexer.current());

    if (!uop)
        uop = checkUnaryConfusables();

    if (uop)
    {
        Position opPosition = lexer.current().location.begin;
        nextLexeme();

        bool negatesNumber = *uop == AstExprUnary::Op::Minus && lexer.current().type == Lexeme::Number;
        negatedNumberStart = negatesNumber ? std::optional<Position>(opPosition) : std::nullopt;
        AstExpr* subexpr = parseExpr(unaryPriority);

        expr = allocator.alloc<AstExprUnary>(Location(start, subexpr->location), *uop, subexpr);
        if (options.storeCstData)
            cstNodeMap[expr] = allocator.alloc<CstExprOp>(opPosition);
    }
    // Luwu Push and Pop Operators (rfcs/push-pop-operators.md), `<-` syntax: no expression starts with `<`, so `<-x` here
    // is a pop. Between operands, `a<-b` is still `a < -b`.
    else if (popFollows())
    {
        expr = parsePop(unaryPriority);
    }
    else
    {
        expr = parseAssertionExpr();
    }

    expr = parseBinaryTail(expr, start, limit);

    recursionCounter = oldRecursionCount;

    return expr;
}

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): `expr` is a `break` or `continue` shorthand without parentheses
static bool endsInBareLeave(AstExpr* expr)
{
    AstExprDo* leave = expr->as<AstExprDo>();
    if (!leave || !leave->shorthand || leave->body->body.size != 1)
        return false;

    AstStat* stat = leave->body->body.data[0];
    return stat->is<AstStatBreak>() || stat->is<AstStatContinue>();
}

// The binary operators after `expr` (which starts at `start`) whose priorities are higher than `limit`.
AstExpr* Parser::parseBinaryTail(AstExpr* expr, const Location& start, unsigned int limit)
{
    unsigned int oldRecursionCount = recursionCounter;

    // Luwu Comparison Chaining (rfcs/comparison-chaining.md): `a < b <= c` compares each pair of adjacent operands,
    // where upstream Luau compares `a < b` with `c`. Luau modules keep the upstream grouping.
    const bool comparisonChaining = FFlag::LuwuComparisonChaining && options.language == Language::Luwu;

    // Luwu: the operator of the `==` or `~=` comparison that the loop below last folded into `expr`, while `expr` is it
    std::optional<Location> equalityOpLocation;

    // expand while operators have priorities higher than `limit'
    std::optional<AstExprBinary::Op> op = parseBinaryOp(lexer.current());

    if (!op)
        op = checkBinaryConfusables(binaryPriority, limit);

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `x is T` and `x implements T` bind like `==`
    const unsigned int patternPriority = binaryPriority[AstExprBinary::CompareEq].left;

    while ((op && binaryPriority[*op].left > limit) || (!op && patternPriority > limit && (patternFollows() || inheritsPatternFollows())))
    {
        // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `x inherits Animal` is reported, and the name after
        // it is consumed so the rest of the expression still parses
        if (!op && inheritsPatternFollows())
        {
            const char* subject = "x";
            if (AstExprLocal* local = expr->as<AstExprLocal>())
                subject = local->local->name.value;
            else if (AstExprGlobal* global = expr->as<AstExprGlobal>())
                subject = global->name.value;

            Location inherits = lexer.current().location;
            report(inherits, "Did you mean '%s is/implements %s'?", subject, lexer.lookahead().name);
            addEditToReported(inherits, inherits, "is");
            addEditToReported(inherits, inherits, "implements");
            nextLexeme(); // `inherits`
            parsePrimaryExpr(/* asStatement= */ false);
            op = parseBinaryOp(lexer.current());
            incrementRecursionCounter("expression");
            continue;
        }

        if (!op)
        {
            expr = parseMatchPatternExpr(expr, /* subject= */ nullptr, start, dottedName(expr).value_or(""));
            op = parseBinaryOp(lexer.current());
            incrementRecursionCounter("expression");
            continue;
        }

        // Luwu If Local (rfcs/control-flow/if-local.md): `if a and const x = f() then` means `when`; the condition parser takes the
        // binding as a `when` clause
        if (andStartsBinding())
        {
            reportAndBeforeBinding();
            break;
        }

        AstExpr* next = nullptr;

        if (comparisonChaining && isRelationalOp(*op))
        {
            expr = parseComparisonChain(start.begin, expr, *op, equalityOpLocation, binaryPriority[*op].right);
            equalityOpLocation.reset();
        }
        else
        {
            Location opLocation = lexer.current().location;
            nextLexeme();

            // read sub-expression with higher priority
            // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): `x or return v`, `x or break`, `done and continue`
            bool isAndOr = *op == AstExprBinary::Or || *op == AstExprBinary::And;
            const char* introducer = *op == AstExprBinary::And ? "and" : "or";
            bool orContinue = isAndOr && orContinueFollows();
            if (isAndOr && (orLeaveFollows() || orContinue))
                next = parseOrLeave(introducer);
            else
                next = parseExpr(binaryPriority[*op].right);

            expr = allocator.alloc<AstExprBinary>(Location(start, next->location), *op, expr, next);
            if (orContinue)
                recordOrContinue(&static_cast<AstExprBinary*>(expr)->right, introducer);
            if (options.storeCstData)
                cstNodeMap[expr] = allocator.alloc<CstExprOp>(opLocation.begin);

            if (isEqualityOp(*op))
                equalityOpLocation = opLocation;
            else
                equalityOpLocation.reset();
        }

        op = parseBinaryOp(lexer.current());

        // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): a bare `break` or `continue` has no value for arithmetic or a
        // comparison to use, so after `x or continue` a line starting `-n < 0 or break` is a new statement
        bool valueOperator = op && *op != AstExprBinary::Or && *op != AstExprBinary::And;
        if (valueOperator && next && endsInBareLeave(next))
            break;

        if (!op)
            op = checkBinaryConfusables(binaryPriority, limit);

        // note: while the parser isn't recursive here, we're generating recursive structures of unbounded depth
        incrementRecursionCounter("expression");
    }

    // Luwu ok operators: `a ? b` binds looser than every binary operator, `or` included, so `a or b ? c` is `(a or b) ? c`.
    // It groups to the right: `a ? b ? c` tests `a` once, then `b`. It's parsed before the counter is restored, so each
    // `?` in a long run counts towards the recursion limit.
    if (limit == 0 && okCoalesceFollows())
        expr = parseOkCoalesce(start, expr);

    recursionCounter = oldRecursionCount;

    return expr;
}

AstExpr* Parser::parseComparisonChain(
    const Position& start,
    AstExpr* first,
    AstExprBinary::Op firstOp,
    const std::optional<Location>& equalityOpLocation,
    unsigned int operandLimit
)
{
    TempVector<AstExpr*> operands(scratchExpr);
    TempVector<AstExprBinary::Op> ops(scratchBinaryOp);
    TempVector<Position> opPositions(scratchPosition);

    operands.push_back(first);

    // The first operator that compares in the other direction from the first one
    std::optional<Location> mismatchLocation;
    AstExprBinary::Op mismatchOp = firstOp;

    std::optional<AstExprBinary::Op> op = firstOp;

    while (op && isRelationalOp(*op))
    {
        Location opLocation = lexer.current().location;

        if (!mismatchLocation && isAscendingOp(*op) != isAscendingOp(firstOp))
        {
            mismatchLocation = opLocation;
            mismatchOp = *op;
        }

        nextLexeme();

        // `operandLimit` is the relational operators' right priority, so the operand stops at the next comparison
        operands.push_back(parseExpr(operandLimit));
        ops.push_back(*op);
        opPositions.push_back(opLocation.begin);

        op = parseBinaryOp(lexer.current());

        incrementRecursionCounter("expression");
    }

    Location location(start, operands.back()->location.end);

    if (ops.size() == 1)
    {
        AstExpr* binary = allocator.alloc<AstExprBinary>(location, ops[0], operands[0], operands[1]);
        if (options.storeCstData)
            cstNodeMap[binary] = allocator.alloc<CstExprOp>(opPositions[0]);
        return binary;
    }

    // A chain can't be next to an `==` or `~=` comparison, on either side, without parentheses
    std::optional<Location> equalityLocation = equalityOpLocation;
    AstExprBinary::Op equalityOp = AstExprBinary::CompareEq;

    if (equalityLocation)
    {
        if (AstExprBinary* binary = first->as<AstExprBinary>())
            equalityOp = binary->op;
    }
    else if (op && isEqualityOp(*op))
    {
        equalityLocation = lexer.current().location;
        equalityOp = *op;
    }

    if (mismatchLocation || equalityLocation)
    {
        if (mismatchLocation)
            report(
                *mismatchLocation,
                "Comparison chains must compare in one direction; '%s' cannot be chained with '%s'",
                toString(mismatchOp).c_str(),
                toString(firstOp).c_str()
            );
        else
            report(*equalityLocation, "Comparison chains cannot be combined with '%s' without parentheses", toString(equalityOp).c_str());

        return allocator.alloc<AstExprError>(location, copy(operands), unsigned(parseErrors.size() - 1));
    }

    AstExprCompareChain* chain = allocator.alloc<AstExprCompareChain>(location, copy(operands), copy(ops));
    if (options.storeCstData)
        cstNodeMap[chain] = allocator.alloc<CstExprCompareChain>(copy(opPositions));

    return chain;
}

// NAME
AstExpr* Parser::parseNameExpr(const char* context)
{
    std::optional<Name> name = parseNameOpt(context);

    if (!name)
        return allocator.alloc<AstExprError>(lexer.current().location, copy<AstExpr*>({}), unsigned(parseErrors.size() - 1));

    return nameExpr(*name);
}

AstExpr* Parser::nameExpr(const Name& name)
{
    checkDoExprKeywordAsName(name);

    if (name.name == "continue")
        continueNameUses++;

    AstLocal* const* value = localMap.find(name.name);

    // Luwu Traits (rfcs/classes/traits.md): `Self` in a class or trait body, unless a local the body declares shadows it
    if (selfClass && name.name == nameSelfClass)
    {
        bool shadowed = value && *value && (*value)->functionDepth > selfClass->functionDepth;
        if (!shadowed)
            return selfClassExpr(name.location);
    }

    if (value && *value)
    {
        AstLocal* local = *value;

        if (local->functionDepth < typeFunctionDepth)
            return reportExprError(lexer.current().location, {}, "Type function cannot reference outer local '%s'", local->name.value);

        bool upvalue = local->functionDepth != functionStack.size() - 1;
        if (bodyLocals.empty())
            return allocator.alloc<AstExprLocal>(name.location, local, upvalue);

        // resolveBodyNames may replace this node with an AstExprGlobal
        static_assert(sizeof(AstExprGlobal) >= sizeof(AstExprLocal) && alignof(AstExprGlobal) == alignof(AstExprLocal), "reused in place");
        AstExprLocal* expr = new (allocator.allocate(sizeof(AstExprGlobal))) AstExprLocal(name.location, local, upvalue);
        recordBodyName(expr, name.name, local);
        return expr;
    }

    AstExprGlobal* expr = allocator.alloc<AstExprGlobal>(name.location, name.name);
    recordBodyName(expr, name.name, nullptr);
    return expr;
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): recordBodyName needs the index of a local declared in a body.
// A constructor parameter enters the scope several times, and its latest index counts.
void Parser::pushLocalInScope(AstLocal* local)
{
    if (!bodyLocals.empty())
        bodyLocalIndices[local] = localStack.size();

    localStack.push_back(local);
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): `local` is the local the name means without nested declarations
void Parser::recordBodyName(AstNode* node, AstName name, AstLocal* local)
{
    // a type function runs without the module's values and types
    if (bodyLocals.empty() || typeFunctionDepth > 0)
        return;

    size_t minDepth = 1;
    // a local missing from bodyLocalIndices is declared outside every body
    if (const size_t* index = local ? bodyLocalIndices.find(local) : nullptr)
        minDepth += size_t(std::upper_bound(bodyLocals.begin(), bodyLocals.end(), *index) - bodyLocals.begin());

    size_t maxDepth = bodyLocals.size() - (inTraitList ? 1 : 0);
    if (minDepth <= maxDepth)
        bodyNames.push_back({node, name, minDepth, maxDepth});
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): matches the names written in the body that is ending, at
// `namesBegin` and after in `bodyNames`, to the body's declarations. The names left are the enclosing body's to match.
void Parser::resolveBodyNames(const AstArray<AstClassNestedDeclaration>& declarations, AstName outerName, size_t namesBegin)
{
    size_t depth = bodyLocals.size();

    DenseHashMap<AstName, AstName> qualifiedNames{AstName()};
    for (const AstClassNestedDeclaration& nested : declarations)
    {
        AstName name = nested.classDecl ? names.getOrAdd(nested.classDecl->memberName()) : nested.typeAlias->name;
        qualifiedNames[name] = names.getOrAdd((std::string(outerName.value) + "." + name.value).c_str());
    }

    DenseHashSet<AstName> classNames{AstName()};
    for (const AstClassNestedDeclaration& nested : declarations)
    {
        if (nested.classDecl)
            classNames.insert(names.getOrAdd(nested.classDecl->memberName()));
    }

    size_t kept = namesBegin;
    for (size_t i = namesBegin; i < bodyNames.size(); ++i)
    {
        BodyName use = bodyNames[i];
        bool inReach = use.minDepth <= depth && depth <= use.maxDepth;
        AstTypeReference* type = use.node->as<AstTypeReference>();
        // a member type isn't a value
        const AstName* qualified = inReach && (type || classNames.contains(use.name)) ? qualifiedNames.find(use.name) : nullptr;

        if (!qualified)
        {
            if (use.minDepth < depth)
                bodyNames[kept++] = use;
            continue;
        }

        if (type)
        {
            type->nestedName = *qualified;
            type->prefixLocal = nullptr;
            continue;
        }

        AstExprGlobal* global = use.node->as<AstExprGlobal>();
        if (!global)
            global = new (use.node) AstExprGlobal(use.node->location, use.name);
        global->name = *qualified;
        global->writtenName = use.name;

        if (use.isAssigned)
        {
            auto nested = std::find_if(
                declarations.begin(),
                declarations.end(),
                [&](const AstClassNestedDeclaration& candidate)
                {
                    return candidate.classDecl && use.name == candidate.classDecl->memberName();
                }
            );
            report(
                global->location,
                "'%s' refers to a class and cannot be used as a variable name (defined on line %d)",
                use.name.value,
                nested->classDecl->location.begin.line + 1
            );
        }
    }
    bodyNames.resize(kept);
}

// Luwu Traits (rfcs/classes/traits.md): `Self`, the class the running code was reached through. In a class it's the
// class. In a trait method it's `class.of(self)`, the class the method is called on, and in a trait's field defaults it's
// the class of the object they initialize. A trait function without `self` has no class to give. Neither do the trait's
// parameters, the parameter defaults of a trait function, or the value of a class-level field.
AstExpr* Parser::selfClassExpr(const Location& location)
{
    LUAU_ASSERT(selfClass);

    if (selfClass->isTrait)
    {
        switch (selfClass->noClass)
        {
        case SelfClassContext::NoClass::None:
            break;
        case SelfClassContext::NoClass::TraitParameters:
            return reportExprError(location, {}, "'Self' can't be used in a trait's parameters");
        case SelfClassContext::NoClass::ParameterDefault:
            return reportExprError(location, {}, "'Self' can't be used in a trait function's parameter defaults");
        case SelfClassContext::NoClass::ClassLevelField:
            return reportExprError(
                location,
                {},
                "'Self' has no class here: '%s' is set when trait '%s' is declared, before any class implements '%s'",
                selfClass->classLevelField.value,
                selfClass->name.value,
                selfClass->name.value
            );
        }
    }

    if (selfClass->isTrait && selfClass->inFunction && !selfClass->self)
    {
        AstExprError* error = reportExprError(
            location,
            {},
            "Write '%s' here: 'Self' is the class of 'self', and this trait function doesn't take 'self'",
            selfClass->name.value
        );
        addEditToReported(location, location, selfClass->name.value);
        return error;
    }

    // A trait's field defaults initialize an object, which isn't a parameter of anything the parser sees
    if (selfClass->isTrait && !selfClass->inFunction && !selfClass->initSelf)
        selfClass->initSelf = allocator.alloc<AstLocal>(
            nameSelf, location, nullptr, selfClass->functionDepth + 1, /* loopDepth= */ 0, /* annotation= */ nullptr, /* isConst= */ true
        );

    AstLocal* self = selfClass->inFunction ? selfClass->self : selfClass->initSelf;
    if (selfClass->isTrait && self)
    {
        AstExpr* classLibrary = allocator.alloc<AstExprGlobal>(location, nameClass);
        AstExpr* of = allocator.alloc<AstExprIndexName>(location, classLibrary, nameOf, location, location.begin, '.');
        AstExpr* selfArg = allocator.alloc<AstExprLocal>(location, self, self->functionDepth != functionStack.size() - 1);
        AstExprCall* classOf = allocator.alloc<AstExprCall>(location, of, copy({selfArg}), false, AstArray<AstTypeOrPack>{}, location);
        return allocator.alloc<AstExprSelfClass>(location, classOf);
    }

    AstExprGlobal* expr = allocator.alloc<AstExprGlobal>(location, selfClass->name);
    expr->writtenAsSelf = true;
    return expr;
}

// Luwu Traits (rfcs/classes/traits.md): marks the code parsed next as a part where a trait has no concrete class, and
// returns the enclosing part, to set again after it
Parser::SelfClassContext::NoClass Parser::setNoClass(SelfClassContext::NoClass part)
{
    if (!selfClass)
        return SelfClassContext::NoClass::None;

    SelfClassContext::NoClass enclosing = selfClass->noClass;
    selfClass->noClass = part;
    return enclosing;
}

// Luwu Traits (rfcs/classes/traits.md): a qualifier as written, `Json` or `mod.Json`, for messages
std::string Parser::printedQualifier(AstExpr* qualifier)
{
    if (AstExprIndexName* index = qualifier->as<AstExprIndexName>())
        return printedQualifier(index->expr) + "." + index->index.value;
    if (AstExprLocal* local = qualifier->as<AstExprLocal>())
        return local->local->name.value;
    if (AstExprGlobal* global = qualifier->as<AstExprGlobal>())
        return global->name.value;

    return "?";
}

// prefixexp -> NAME | '(' expr ')' | '.(' explist ')'
AstExpr* Parser::parsePrefixExpr()
{
    // Luwu bundles: `.(a, b)` is delimited like a parenthesized expression, so it takes suffixes too: `.(a, b):sub(1)`
    if (positionalPatternFollows() && destructuringAvailable())
        return parseDotPositional();

    if (lexer.current().type == '(')
    {
        Position start = lexer.current().location.begin;

        MatchLexeme matchParen = lexer.current();
        nextLexeme();
        OpenBracket openBracket{openBracketDepth};

        std::optional<Position> outerParenthesizedExprStart = parenthesizedExprStart;
        parenthesizedExprStart = lexer.current().location.begin;

        AstExpr* expr = parseExpr();

        parenthesizedExprStart = outerParenthesizedExprStart;

        if (lexer.current().type == ',')
            return parseParenthesizedValueList(start, expr);

        Position end = lexer.current().location.end;

        bool closeParenFound = false;

        if (lexer.current().type != ')')
        {
            const char* suggestion = (lexer.current().type == '=') ? "; did you mean to use '{' when defining a table?" : nullptr;

            expectMatchAndConsumeFail(static_cast<Lexeme::Type>(')'), matchParen, suggestion);

            end = lexer.previousLocation().end;
        }
        else
        {
            closeParenFound = true;

            nextLexeme();
        }

        AstExpr* exprGroup = allocator.alloc<AstExprGroup>(Location(start, end), expr);

        if (options.storeCstData)
            cstNodeMap[exprGroup] = allocator.alloc<CstExprGroup>(closeParenFound ? lexer.previousLocation().begin : Position::missing());

        return exprGroup;
    }
    else if (patternWithoutValueFollows())
    {
        return parsePatternWithoutValue();
    }
    else
    {
        return parseNameExpr("expression");
    }
}

// Luwu: `(a, b)`, a value list in parentheses, which only hold one value. Upstream stops at the comma with "Expected ')'"
// and reports the rest of the list as more errors. Here the whole list up to the ')' becomes one error expression, so
// neither the parser nor the type checker reports anything else about it.
AstExpr* Parser::parseParenthesizedValueList(Position start, AstExpr* first)
{
    TempVector<AstExpr*> values(scratchExpr);
    values.push_back(first);
    while (lexer.current().type == ',')
    {
        nextLexeme();

        // `(a, )` while the next value is still being typed
        if (lexer.current().type == ')')
            break;

        values.push_back(parseExpr());
    }

    bool closed = lexer.current().type == ')';
    if (closed)
        nextLexeme();

    Location location(start, lexer.previousLocation().end);
    std::string list = closed ? sourceAt(Location(Position(start.line, start.column + 1), lexer.previousLocation().begin)) : "";

    if (start == returnValueParen)
    {
        AstExpr* node = reportExprError(location, copy(values), "Remove the parentheses to return several values");
        if (closed)
            addEditToReported(location, location, list);
        return node;
    }

    // Luwu bundles: `.(a, b)` is one value that holds several, which a list in parentheses outside a return usually wants
    if (destructuringAvailable() && FFlag::DebugLuwuBundles)
    {
        AstExpr* node =
            reportExprError(location, copy(values), "Put a '.' before the parentheses to make a bundle, or remove them to use several values");
        if (closed)
        {
            addEditToReported(location, Location(start, start), ".");
            addEditToReported(location, location, list);
        }
        return node;
    }

    AstExpr* node = reportExprError(location, copy(values), "Remove the parentheses to use several values, or write '{ ... }' to make a table");
    if (closed)
    {
        addEditToReported(location, location, list);
        addEditToReported(location, location, "{" + list + "}");
    }
    return node;
}

// primaryexp -> prefixexp { `.' NAME | `[' exp `]' | `:' NAME funcargs | funcargs }
AstExpr* Parser::parsePrimaryExpr(bool asStatement)
{
    Position start = lexer.current().location.begin;

    AstExpr* expr = parsePrefixExpr();
    bool hasOkSteps = false;

    unsigned int oldRecursionCount = recursionCounter;

    while (true)
    {
        if (dotTableFollows())
        {
            // Luwu Destructuring (rfcs/destructuring.md): `f.{x}` calls `f` with a `.{x}` table, like `f{x = x}`. At the
            // start of a statement, `const .{` starts a destructuring declaration, and `name.{x} = t` is one missing
            // its keyword.
            AstName name = getIdentifier(expr);
            bool bareName = expr->is<AstExprGlobal>() || expr->is<AstExprLocal>();
            bool declarationKeyword = name == "const" || name == "type";
            bool startsDestructuring = asStatement && bareName && (declarationKeyword || destructuringAssignmentFollows());
            if (startsDestructuring)
                break;

            expr = parseFunctionArgs(expr, false);
        }
        else if ((positionalPatternFollows() || arrayPatternFollows()) && asStatement && (expr->is<AstExprGlobal>() || expr->is<AstExprLocal>()))
        {
            // Luwu Destructuring (rfcs/destructuring.md): `name.(` and `name.[` can't continue an expression, so at the
            // start of a statement it's `const .(a, b)` or a destructuring missing its keyword
            break;
        }
        else if (positionIndexFollows())
        {
            expr = parsePositionIndex(start, expr);
        }
        else if (lexer.current().type == '.')
        {
            Position opPosition = lexer.current().location.begin;
            nextLexeme();

            Name index = parseIndexName(nullptr, opPosition);

            expr = allocator.alloc<AstExprIndexName>(Location(start, index.location.end), expr, index.name, index.location, opPosition, '.');
        }
        else if (lexer.current().type == '[')
        {
            expr = parseIndexExpr(start, expr);
        }
        // Luwu ok operators: the `?` of `x?.y`, `x?:m()` and `x?[k]`. The next iteration parses the step itself.
        else if (okStepFollows())
        {
            expr = parseOkStep(start, expr);
            hasOkSteps = true;
        }
        else if (spacedOkStepFollows())
        {
            const Lexeme& step = lexer.lookahead();
            Location spaced(lexer.current().location, step.location);
            report(spaced, "Remove the space after '?': a chain step is written 'x?%c'", char(step.type));
            addEditToReported(spaced, spaced, format("?%c", char(step.type)));
            expr = parseOkStep(start, expr);
            hasOkSteps = true;
        }
        // Luwu ok operators: `x?` written against x, the test for a value that is ok. A chain before it ends there, so `a?.b?` tests what
        // the whole chain gives.
        else if (okTestFollows())
        {
            if (hasOkSteps)
                expr = allocator.alloc<AstExprOkChain>(Location(start, expr->location.end), expr);
            hasOkSteps = false;
            expr = parseOkTest(start, expr);
        }
        else if (lexer.current().type == ':')
        {
            expr = parseMethodCall(start, expr);
        }
        else if (lexer.current().type == '(')
        {
            // This error is handled inside 'parseFunctionArgs' as well, but for better error recovery we need to break out the current loop here
            if (!asStatement && expr->location.end.line != lexer.current().location.begin.line)
            {
                reportAmbiguousCallError();
                break;
            }

            expr = parseFunctionArgs(expr, false);
        }
        else if (lexer.current().type == '{' || lexer.current().type == Lexeme::RawString || lexer.current().type == Lexeme::QuotedString)
        {
            expr = parseFunctionArgs(expr, false);
        }
        else if (typeArgumentsFollow())
        {
            expr = parseExplicitTypeInstantiationExpr(start, *expr);
        }
        else
        {
            break;
        }

        // note: while the parser isn't recursive here, we're generating recursive structures of unbounded depth
        incrementRecursionCounter("expression");
    }

    recursionCounter = oldRecursionCount;

    if (hasOkSteps)
        return allocator.alloc<AstExprOkChain>(Location(start, expr->location.end), expr);

    return expr;
}

// Luwu ok operators: spacing decides what a `?` is. Written against the value before it, `x?` is postfix: the ok test, or
// with `.`, `:` or `[` against it a chain step (`x?.y`). With a space before it, `x ? y` is the fallback.
bool Parser::okQuestionTouchesValue()
{
    return lexer.current().type == '?' && lexer.current().location.begin == lexer.previousLocation().end;
}

// Luwu ok operators: the `.`, `:` or `[` of a chain step after the `?`, written against it (`touching`) or after a space.
// `.5` is one number token, so `x?.5` isn't a step.
bool Parser::okStepTokenFollows(bool touching)
{
    const Lexeme& next = lexer.lookahead();
    bool stepToken = next.type == '.' || next.type == ':' || next.type == '[';
    bool touches = next.location.begin == lexer.current().location.end;
    return stepToken && touches == touching;
}

bool Parser::okStepFollows()
{
    return okQuestionTouchesValue() && okStepTokenFollows(/* touching= */ true);
}

// Luwu ok operators: `x? .y`, a chain step with a space in it
bool Parser::spacedOkStepFollows()
{
    return okQuestionTouchesValue() && okStepTokenFollows(/* touching= */ false);
}

// Luwu ok operators: `x?` as the ok test. `x?= v` is the ok assignment, like `x ?= v`.
bool Parser::okTestFollows()
{
    // Checked first because every expression asks, and few are followed by a `?`
    if (!okQuestionTouchesValue())
        return false;

    Lexeme next = lexer.lookahead();
    bool assignment = next.type == '=' && next.location.begin == lexer.current().location.end;
    return !assignment;
}

// Luwu ok operators: whether `l` starts a value, so `x?y` was meant as the fallback `x ? y`
static bool startsOkFallback(const Lexeme& l)
{
    switch (int(l.type))
    {
    case Lexeme::Name:
    case Lexeme::Number:
    case Lexeme::QuotedString:
    case Lexeme::RawString:
    case Lexeme::InterpStringBegin:
    case Lexeme::InterpStringSimple:
    case Lexeme::ReservedNil:
    case Lexeme::ReservedTrue:
    case Lexeme::ReservedFalse:
    case Lexeme::ReservedNot:
    case Lexeme::ReservedFunction:
    case Lexeme::Dot3:
    case '(':
    case '{':
    case '-':
    case '#':
        return true;
    default:
        return false;
    }
}

bool Parser::okCoalesceFollows()
{
    return lexer.current().type == '?';
}

// Luwu ok operators: `?=` is two tokens: in a type, `number?=` is an optional type and then `=`
bool Parser::okAssignFollows()
{
    if (lexer.current().type != '?')
        return false;

    const Lexeme& next = lexer.lookahead();
    return next.type == '=' && next.location.begin == lexer.current().location.end;
}

AstExpr* Parser::parseOkStep(Position start, AstExpr* expr)
{
    Location question = lexer.current().location;
    checkLuwuFeature(question, kOkOperatorsFeature, FFlag::DebugLuwuOkOperators);
    nextLexeme();

    return allocator.alloc<AstExprOkStep>(Location(start, question.end), expr);
}

// Luwu ok operators: `x?` is true when x is ok
AstExpr* Parser::parseOkTest(Position start, AstExpr* expr)
{
    Location question = lexer.current().location;
    checkLuwuFeature(question, kOkOperatorsFeature, FFlag::DebugLuwuOkOperators);
    nextLexeme();

    // `x?y`: the fallback has spaces on both sides of its `?`, as `x or y` does
    const Lexeme& next = lexer.current();
    if (next.location.begin == question.end && startsOkFallback(next))
    {
        report(question, "Put spaces around '?' to give a fallback: 'x ? y'");
        addEditToReported(question, question, " ? ");
        AstExpr* right = parseExpr();
        return allocator.alloc<AstExprOkCoalesce>(Location(start, right->location.end), expr, right, question.begin);
    }

    // `x?` and then `case` arms: the arms follow the fallback `?`, written with a space before it
    if (okArmFollows())
    {
        report(question, "Put a space before '?' to match on a value that isn't ok: 'x ? case ...'");
        addEditToReported(question, question, " ?");
        return parseMatchExpr(/* tried= */ nullptr, expr, question.begin);
    }

    return allocator.alloc<AstExprOkTest>(Location(start, question.end), expr);
}

// Luwu ok operators: reports what follows the fallback `?` at `question` when it's written like a postfix one: a chain
// step after it (`x ?.y`, `x ? .y`), which it skips, or a value against it (`x ?y`)
void Parser::reportOkFallbackSpacing(const Location& question)
{
    const Lexeme& next = lexer.current();
    bool touches = next.location.begin == question.end;

    // `x ? .(a, b)` is a fallback with a bundle
    bool stepToken = next.type == '.' || next.type == ':' || next.type == '[';
    bool bundleFollows = next.type == '.' && (lexer.lookahead().type == '(' || lexer.lookahead().type == '{');
    if (stepToken && !bundleFollows)
    {
        Location step(question, next.location);
        report(
            step,
            "%s: a chain step is written 'x?%c'",
            touches ? "Remove the space before '?'" : "Remove the spaces around '?'",
            char(next.type)
        );

        std::string before = sourceAt(Location(Position(question.begin.line, 0), question.begin));
        size_t valueEnd = before.find_last_not_of(" \t");
        if (valueEnd != std::string::npos)
        {
            Position afterValue(question.begin.line, unsigned(valueEnd + 1));
            addEditToReported(step, Location(afterValue, next.location.end), format("?%c", char(next.type)));
        }
        nextLexeme();
        return;
    }

    if (touches && startsOkFallback(next))
    {
        report(question, "Put a space after '?' to give a fallback: 'x ? y'");
        addEditToReported(question, question, "? ");
    }
}

AstExpr* Parser::parseOkCoalesce(const Location& start, AstExpr* left)
{
    Location question = lexer.current().location;
    Position opPosition = question.begin;
    checkLuwuFeature(question, kOkOperatorsFeature, FFlag::DebugLuwuOkOperators);
    nextLexeme();
    reportOkFallbackSpacing(question);

    return parseOkRight(start, left, opPosition);
}

// Luwu ok operators: the right side of `?` takes every leave form the right side of `or` takes (parseOrLeave)
bool Parser::okLeaveFollows()
{
    return orLeaveFollows() || orContinueFollows();
}

// Luwu ok operators: `x ? case e then ...` and `x ? when c then ...` match on a value that isn't ok, as `try e case ...`
// matches on a result
bool Parser::okArmFollows()
{
    return matchExpressionsAvailable() && !inMatchSubject() && matchArmFollows();
}

// Luwu ok operators: everything after the `?` at `opPosition`
//
//   x ? v                  x when it's ok, v otherwise
//   x ? return v           returns v when x isn't ok (also `? break`, `? continue`, `? (return a, b)`)
//   x ? case e then v      a match on x when it isn't ok (also `x ? when c then v else w`)
AstExpr* Parser::parseOkRight(const Location& start, AstExpr* left, Position opPosition)
{
    if (okArmFollows())
        return parseMatchExpr(/* tried= */ nullptr, left, opPosition);

    // `x ? else v` reads like a match's last arm, but `?` takes the value directly
    if (lexer.current().type == Lexeme::ReservedElse)
    {
        Location elseLocation = lexer.current().location;
        report(elseLocation, "Remove this 'else': 'x ? v' already gives v when x isn't ok");
        addEditToReported(elseLocation, elseLocation, "");
        nextLexeme();
    }

    bool orContinue = orContinueFollows();
    AstExpr* right = okLeaveFollows() ? parseOrLeave("?") : parseExpr();

    AstExprOkCoalesce* node = allocator.alloc<AstExprOkCoalesce>(Location(start, right->location), left, right, opPosition);
    if (orContinue)
        recordOrContinue(&node->right, "?");
    return node;
}

AstStat* Parser::parseOkAssign(AstExpr* initial)
{
    if (!isExprLValue(initial))
        initial = reportLValueError(initial);
    recordAssignment(initial);

    Position opPosition = lexer.current().location.begin;
    checkLuwuFeature(Location(opPosition, lexer.lookahead().location.end), kOkOperatorsFeature, FFlag::DebugLuwuOkOperators);
    nextLexeme(); // `?`
    nextLexeme(); // `=`

    AstExpr* value = parseExpr();

    // the read of the old value, a copy of the target's node that shares its children
    AstExpr* read = initial;
    if (AstExprLocal* local = initial->as<AstExprLocal>())
        read = allocator.alloc<AstExprLocal>(*local);
    else if (AstExprGlobal* global = initial->as<AstExprGlobal>())
        read = allocator.alloc<AstExprGlobal>(*global);
    else if (AstExprIndexName* index = initial->as<AstExprIndexName>())
        read = allocator.alloc<AstExprIndexName>(*index);
    else if (AstExprIndexExpr* index = initial->as<AstExprIndexExpr>())
        read = allocator.alloc<AstExprIndexExpr>(*index);

    return allocator.alloc<AstStatOkAssign>(Location(initial->location, value->location), initial, read, value, opPosition);
}

LUAU_NOINLINE AstExpr* Parser::parseIndexExpr(Position start, AstExpr* expr)
{
    MatchLexeme matchBracket = lexer.current();
    nextLexeme();

    AstExpr* index = parseExpr();

    Position closeBracketPosition = lexer.current().location.begin;
    Position end = lexer.current().location.end;

    bool closingBracketFound = expectMatchAndConsume(']', matchBracket);

    expr = allocator.alloc<AstExprIndexExpr>(Location(start, end), expr, index);
    if (options.storeCstData)
        cstNodeMap[expr] = allocator.alloc<CstExprIndexExpr>(matchBracket.position, closingBracketFound ? closeBracketPosition : Position::missing());

    return expr;
}

AstExpr* Parser::parseMethodCall(Position start, AstExpr* expr)
{
    Position opPosition = lexer.current().location.begin;
    nextLexeme();

    // Luwu Traits (rfcs/classes/traits.md): `obj:Trait:name(...)` calls the class's version of a trait's method, and
    // `Class:Trait.name` reads the class's version of a trait's static. `obj:[expr]:name(...)` qualifies with whatever
    // trait `expr` holds.
    AstExpr* trait = nullptr;
    bool dynamicTrait = FFlag::LuwuTraits && lexer.current().type == '[';
    // `Trait:Self.name`: the receiver names the trait
    bool selfQualified = false;
    Name index(nameError, lexer.current().location);

    if (dynamicTrait)
    {
        MatchLexeme matchBracket = lexer.current();
        nextLexeme();
        size_t errorsBeforeTrait = parseErrors.size();
        trait = parseExpr();
        expectMatchAndConsume(']', matchBracket);

        // a trait expression still being typed has reported that already
        Lexeme::Type afterTrait = lexer.current().type;
        bool memberFollows = afterTrait == ':' || afterTrait == '.';
        if (!memberFollows && parseErrors.size() == errorsBeforeTrait)
            report(lexer.current().location, "Expected '.' or ':' after the trait in brackets, got %s", lexer.current().toString().c_str());

        if (!memberFollows)
        {
            Location location(start, lexer.current().location.begin);
            return allocator.alloc<AstExprError>(location, copy<AstExpr*>({expr, trait}), unsigned(parseErrors.size() - 1));
        }
    }
    else
    {
        index = parseIndexName("method name", opPosition);

        Lexeme::Type afterName = lexer.current().type;
        // Luwu Destructuring (rfcs/destructuring.md): `obj:method.{...}` and `obj:method.(...)` pass a dot table or bundle
        Lexeme::Type afterDot = lexer.lookahead().type;
        bool dotArguments = afterName == '.' && (afterDot == '{' || afterDot == '(');
        if (FFlag::LuwuTraits && index.name != nameError && (afterName == ':' || afterName == '.') && !dotArguments)
        {
            // `Trait:Self.name`'s `Self` isn't the class of `self`, so it's kept as written, even in a trait function without
            // `self` where `Self` alone is an error
            selfQualified = index.name == nameSelfClass;
            trait = selfQualified ? allocator.alloc<AstExprGlobal>(index.location, index.name) : nameExpr(index);
        }

        if (trait && afterName == '.')
        {
            if (AstExpr* staticRead = parseQualifiedTraitPath(start, expr, trait, selfQualified))
                return staticRead;
        }
    }

    AstExprIndexName* func = nullptr;
    if (trait)
    {
        char op = char(lexer.current().type);
        opPosition = lexer.current().location.begin;
        nextLexeme();

        index = parseIndexName("method name", opPosition);
        func = allocator.alloc<AstExprIndexName>(Location(start, index.location.end), expr, index.name, index.location, opPosition, op);
        func->qualifiedTrait = trait;
        func->dynamicTrait = dynamicTrait;
        func->selfQualified = selfQualified;

        // `Class:Trait.` with no name yet reported that, and reads as an error node like `obj:` below
        if (op == '.' && index.name == nameError)
        {
            Location location(func->location.begin, lexer.current().location.begin);
            return allocator.alloc<AstExprError>(location, copy<AstExpr*>({func}), unsigned(parseErrors.size() - 1));
        }

        if (op == '.')
            return func;
    }
    else
    {
        func = allocator.alloc<AstExprIndexName>(Location(start, index.location.end), expr, index.name, index.location, opPosition, ':');
    }

    AstArray<AstTypeOrPack> typeArguments;
    CstTypeInstantiation* cstTypeArguments = options.storeCstData ? allocator.alloc<CstTypeInstantiation>() : nullptr;

    if (typeArgumentsFollow())
    {
        typeArguments = parseTypeInstantiationExpr(cstTypeArguments);
    }

    // Luwu: `obj:` with no method name yet already reported that, so it doesn't also report the missing arguments.
    // The error node is the one parseFunctionArgs would build, so autocomplete still sees `obj:` as a method call.
    // Upstream reports both, at the same token.
    Lexeme::Type next = lexer.current().type;
    bool argumentsFollow = next == '(' || next == '{' || next == Lexeme::RawString || next == Lexeme::QuotedString;
    if (index.name == nameError && !argumentsFollow)
    {
        Location location(func->location.begin, lexer.current().location.begin);
        return allocator.alloc<AstExprError>(location, copy<AstExpr*>({func}), unsigned(parseErrors.size() - 1));
    }

    expr = parseFunctionArgs(func, true);

    if (options.storeCstData)
    {
        CstNode** cstNode = cstNodeMap.find(expr);
        if (cstNode)
        {
            CstExprCall* exprCall = (*cstNode)->as<CstExprCall>();
            LUAU_ASSERT(exprCall);
            exprCall->explicitTypes = cstTypeArguments;
        }
    }

    // If we have an AstExprCall, fill in the type arguments
    if (auto call = expr->as<AstExprCall>(); call && typeArguments.size > 0)
        call->typeArguments = typeArguments;

    return expr;
}

// Luwu Traits (rfcs/classes/traits.md): `obj:mod.Trait:name(...)` qualifies with a dotted path, written like a class after
// `is`. Without a `:` after the path, the first name is the trait and the next one its static: `Class:Trait.name.field`
// indexes the static `name`. Returns that static read, or null once `trait` holds the whole path and a `:` follows.
AstExpr* Parser::parseQualifiedTraitPath(Position start, AstExpr* object, AstExpr*& trait, bool& selfQualified)
{
    struct PathName
    {
        Name name;
        Position dot;
    };
    std::vector<PathName> names;

    while (lexer.current().type == '.' && lexer.lookahead().type == Lexeme::Name)
    {
        Position dot = lexer.current().location.begin;
        nextLexeme();
        names.push_back({parseIndexName("method name", dot), dot});
    }

    // `Class:Trait.` with no name yet is the caller's to report
    if (names.empty())
        return nullptr;

    if (lexer.current().type == ':')
    {
        // `Self.path` is a path through `Self`, not the receiver
        selfQualified = false;
        for (const PathName& part : names)
            trait = allocator.alloc<AstExprIndexName>(
                Location(trait->location.begin, part.name.location.end), trait, part.name.name, part.name.location, part.dot, '.'
            );
        return nullptr;
    }

    const PathName& member = names[0];
    AstExprIndexName* read =
        allocator.alloc<AstExprIndexName>(Location(start, member.name.location.end), object, member.name.name, member.name.location, member.dot, '.');
    read->qualifiedTrait = trait;
    read->selfQualified = selfQualified;

    AstExpr* result = read;
    for (size_t i = 1; i < names.size(); ++i)
        result = allocator.alloc<AstExprIndexName>(
            Location(start, names[i].name.location.end), result, names[i].name.name, names[i].name.location, names[i].dot, '.'
        );
    return result;
}

// asexp -> simpleexp [`::' Type]
AstExpr* Parser::parseAssertionExpr()
{
    Location start = lexer.current().location;
    AstExpr* expr = parseSimpleExpr();

    // Luwu ok operators: the ok test of a literal or a function (`nil?`), which parsePrimaryExpr's suffixes don't see
    if (okTestFollows())
        expr = parseOkTest(start.begin, expr);

    if (lexer.current().type == Lexeme::DoubleColon)
    {
        Position opPosition = lexer.current().location.begin;
        nextLexeme();
        AstType* annotation = parseType();
        AstExprTypeAssertion* node = allocator.alloc<AstExprTypeAssertion>(Location(start, annotation->location), expr, annotation);
        if (options.storeCstData)
            cstNodeMap[node] = allocator.alloc<CstExprTypeAssertion>(opPosition);
        return node;
    }
    else
        return expr;
}

// Luwu Octal Literals (rfcs/octal-literals.md): `0o` or `0O` followed by at least one more character
static bool hasOctalPrefix(const char* data)
{
    return data[0] == '0' && (data[1] == 'o' || data[1] == 'O') && data[2];
}

// Luwu Octal Literals (rfcs/octal-literals.md): the result for a literal in `base` past 2^64
static ConstantNumberParseResult integerOverflow(int base)
{
    switch (base)
    {
    case 2:
        return ConstantNumberParseResult::BinOverflow;
    case 8:
        return ConstantNumberParseResult::OctOverflow;
    default:
        return ConstantNumberParseResult::HexOverflow;
    }
}

static ConstantNumberParseResult parseInteger(double& result, const char* data, int base)
{
    LUAU_ASSERT(base == 2 || base == 8 || base == 16);

    // Some libc implementations accept an optional 0b prefix for base-2 parsing.
    // Binary literals have already had their leading 0b stripped by us.
    if (base == 2 && data[0] == '0' && (data[1] == 'b' || data[1] == 'B'))
        return ConstantNumberParseResult::Malformed;

    char* end = nullptr;
    unsigned long long value = strtoull(data, &end, base);

    if (*end != 0)
        return ConstantNumberParseResult::Malformed;

    result = double(value);

    if (value == ULLONG_MAX && errno == ERANGE)
    {
        // 'errno' might have been set before we called 'strtoull', but we don't want the overhead of resetting a TLS variable on each call
        // so we only reset it when we get a result that might be an out-of-range error and parse again to make sure
        errno = 0;
        value = strtoull(data, &end, base);

        if (errno == ERANGE)
            return integerOverflow(base);
    }

    // Converting double(value) back is undefined when it rounds up to 2^64 (from 2^64 - 2^10 up)
    if (value >= (1ull << 53) && (result >= 18446744073709551616.0 || static_cast<unsigned long long>(result) != value))
        return ConstantNumberParseResult::Imprecise;

    return ConstantNumberParseResult::Ok;
}

static ConstantNumberParseResult parseDouble(double& result, const char* data)
{
    // binary literal
    if (data[0] == '0' && (data[1] == 'b' || data[1] == 'B') && data[2])
        return parseInteger(result, data + 2, 2);

    // Luwu Octal Literals (rfcs/octal-literals.md): octal literal
    if (FFlag::LuwuOctalLiterals && hasOctalPrefix(data))
        return parseInteger(result, data + 2, 8);

    // hexadecimal literal
    if (data[0] == '0' && (data[1] == 'x' || data[1] == 'X') && data[2])
        return parseInteger(result, data, 16); // pass in '0x' prefix, it's handled by 'strtoull'

    char* end = nullptr;
    double value = strtod(data, &end);

    // trailing non-numeric characters
    if (*end != 0)
        return ConstantNumberParseResult::Malformed;

    result = value;

    // for linting, we detect integer constants that are parsed imprecisely
    // since the check is expensive we only perform it when the number is larger than the precise integer range
    if (value >= double(1ull << 53) && strspn(data, "0123456789") == strlen(data))
    {
        char repr[512];
        snprintf(repr, sizeof(repr), "%.0f", value);

        if (strcmp(repr, data) != 0)
            return ConstantNumberParseResult::Imprecise;
    }

    return ConstantNumberParseResult::Ok;
}

// LUAU_NOINLINE is used to limit the stack cost of parseSimpleExpr which is on the recursive expression-parsing path
LUAU_NOINLINE AstExpr* Parser::parseAttributedValue(const Location& start)
{
    AstArray<AstAttr*> attributes{nullptr, 0};
    TempVector<CstAttrList*> cstAttrLists(scratchCstAttrList);

    const bool chainsAllowed = FFlag::LuwuAttributesEverywhere;
    const AstAttr::Context context = chainsAllowed ? AstAttr::Context::Value : AstAttr::Context::InlinableFunction;
    attributes = parseAttributes(context, FFlag::LuauCstAttr ? &cstAttrLists : nullptr);

    if (chainsAllowed && lexer.current().type == Lexeme::ReservedIf)
    {
        validateAttributeContexts(attributes, AstAttr::Context::Chain);
        AstExpr* node = parseIfElseExpr();
        node->location.begin = start.begin;
        if (AstExprIfElse* chain = node->as<AstExprIfElse>())
            chain->attributes = attributes;
        return node;
    }

    if (chainsAllowed && matchExpressionFollows())
    {
        validateAttributeContexts(attributes, AstAttr::Context::Chain);
        AstExpr* node = parseMatchExpr();
        node->location.begin = start.begin;
        if (AstExprMatch* chain = node->as<AstExprMatch>())
            chain->attributes = attributes;
        return node;
    }

    if (lexer.current().type != Lexeme::ReservedFunction)
    {
        const char* expected = chainsAllowed ? "'function', 'if', or 'match'" : "'function' declaration";
        AstExprError* error = reportExprError(start, {}, "Expected %s after attribute, but got %s instead", expected, lexer.current().toString().c_str());

        // Names on the attribute's line are an `if` or a `match` being typed (`@nonexhaustive match ki`), not the next
        // statement
        const unsigned line = lexer.previousLocation().end.line;
        while (chainsAllowed && lexer.current().type == Lexeme::Name && lexer.current().location.begin.line == line)
            nextLexeme();
        return error;
    }

    if (chainsAllowed)
        validateAttributeContexts(attributes, AstAttr::Context::InlinableFunction);

    Lexeme matchFunction = lexer.current();
    nextLexeme();

    return parseFunctionBody(false, matchFunction, AstName(), nullptr, attributes, false, FFlag::LuauCstAttr ? &cstAttrLists : nullptr).first;
}

// simpleexp -> NUMBER | STRING | NIL | true | false | ... | constructor | [attributes] FUNCTION body | primaryexp
AstExpr* Parser::parseSimpleExpr()
{
    Location start = lexer.current().location;

    if (lexer.current().type == Lexeme::Attribute || lexer.current().type == Lexeme::AttributeOpen)
    {
        return parseAttributedValue(start);
    }

    if (lexer.current().type == Lexeme::ReservedNil)
    {
        nextLexeme();

        return allocator.alloc<AstExprConstantNil>(start);
    }
    else if (lexer.current().type == Lexeme::ReservedTrue)
    {
        nextLexeme();

        return allocator.alloc<AstExprConstantBool>(start, true);
    }
    else if (lexer.current().type == Lexeme::ReservedFalse)
    {
        nextLexeme();

        return allocator.alloc<AstExprConstantBool>(start, false);
    }
    else if (lexer.current().type == Lexeme::ReservedFunction)
    {
        Lexeme matchFunction = lexer.current();
        nextLexeme();

        // Luwu Attributes (rfcs/attributes-for-types-variables-fields-classes.md): a table entry that parsed
        // attributes in front of this function hands them over.
        AstArray<AstAttr*> attributes{nullptr, 0};
        TempVector<CstAttrList*>* cstAttrLists = nullptr;
        if (pendingFunctionAttributes)
        {
            attributes = pendingFunctionAttributes->attributes;
            cstAttrLists = pendingFunctionAttributes->cstAttrLists;
            pendingFunctionAttributes.reset();
        }

        return parseFunctionBody(false, matchFunction, AstName(), nullptr, attributes, false, cstAttrLists).first;
    }
    else if (lexer.current().type == Lexeme::Number)
    {
        return parseNumber();
    }
    else if (lexer.current().type == Lexeme::RawString || lexer.current().type == Lexeme::QuotedString ||
             lexer.current().type == Lexeme::InterpStringSimple)
    {
        return parseString();
    }
    else if (lexer.current().type == Lexeme::InterpStringBegin)
    {
        return parseInterpString();
    }
    else if (lexer.current().type == Lexeme::BrokenString)
    {
        nextLexeme();
        return reportExprError(start, {}, "Malformed string; did you forget to finish it?");
    }
    else if (lexer.current().type == Lexeme::BrokenInterpDoubleBrace)
    {
        return parseInterpDoubleBrace(start);
    }
    else if (lexer.current().type == Lexeme::Dot3)
    {
        if (functionStack.back().vararg)
        {
            nextLexeme();

            return allocator.alloc<AstExprVarargs>(start);
        }
        else
        {
            nextLexeme();

            return reportExprError(start, {}, "Cannot use '...' outside of a vararg function");
        }
    }
    else if (lexer.current().type == '{')
    {
        return parseTableConstructor();
    }
    else if (positionalPatternFollows() && destructuringAvailable())
    {
        return parsePrimaryExpr(/* asStatement= */ false);
    }
    else if (dotTableFollows() || dotTableMissingBraceFollows())
    {
        return parseDotTableConstructor();
    }
    else if (lexer.current().type == Lexeme::ReservedIf)
    {
        return parseIfElseExpr();
    }
    else if (lexer.current().type == Lexeme::ReservedDo)
    {
        return parseDoExpr();
    }
    else if (matchExpressionFollows())
    {
        return parseMatchExpr();
    }
    else if (tryExpressionFollows())
    {
        return parseTryExpr();
    }
    else if (startsConstDeclaration() || startsTypeAliasDeclaration())
    {
        // Luwu: the value is missing, and the next line declares a constant or a type (`local x =` above `const y = 1`
        // or `type Line = {`). Upstream reads `const` or `type` as a global and the rest of the line as a second
        // statement, which cascades into type errors and lints on code the user hasn't touched. The statement loop
        // parses the declaration.
        reportNameError("expression");
        return allocator.alloc<AstExprError>(start, copy<AstExpr*>({}), unsigned(parseErrors.size() - 1));
    }
    else if (nextLineStartsStatement(cantFollowValueName))
    {
        // Luwu: `total =` above `total += 1`, read by upstream as `total = total` and a stray `+= 1`
        Location before = lexer.previousLocation();
        report(before, "Expected a value; the next line starts a new statement");
        return allocator.alloc<AstExprError>(Location(before.end, before.end), copy<AstExpr*>({}), unsigned(parseErrors.size() - 1));
    }
    else if (const char* leave = leaveInValueFollows())
    {
        return parseLeaveInValue(leave);
    }
    else
    {
        return parsePrimaryExpr(/* asStatement= */ false);
    }
}

// Luwu try expressions: `try` is a contextual keyword, since `try` is a common function name. It starts a `try`
// expression only when the next token starts an expression and can't continue one that names `try`: `try(x)`, `try.x`
// and `try - x` stay uses of the name. In a Luwu file the tokens decide, whatever line they're on, and the
// AmbiguousContinuation lint asks for a ';' where the expression reads like a new statement. In a Luau module `try`
// before a token that can start a statement stays a name: `local f = try x()` is two statements there.
bool Parser::tryExpressionFollows()
{
    if (lexer.current().type != Lexeme::Name || AstName(lexer.current().name) != "try")
        return false;

    Lexeme next = lexer.lookahead();
    bool luwuFile = options.language == Language::Luwu;

    // An int, since '#' is a character rather than a named token
    switch (int(next.type))
    {
    case Lexeme::ReservedLocal:
        // `try local x = e then`, and not the declaration `local function f()` after a variable named `try`
        return luwuFile && lexer.lookaheadSecond().type != Lexeme::ReservedFunction;
    case Lexeme::Number:
    case Lexeme::ReservedNil:
    case Lexeme::ReservedTrue:
    case Lexeme::ReservedFalse:
    case Lexeme::ReservedNot:
    case '#':
    case Lexeme::Dot3:
    case Lexeme::InterpStringBegin:
    case Lexeme::InterpStringSimple:
        return true;
    case Lexeme::Name:
    case Lexeme::ReservedFunction:
    case Lexeme::ReservedIf:
    case Lexeme::ReservedDo:
        return luwuFile;
    case '.':
    {
        // Luwu Destructuring (rfcs/destructuring.md): `try .(a, b)` and `try .{x}`, where `try.x` reads a field
        if (!luwuFile || !destructuringAvailable())
            return false;
        Lexeme second = lexer.lookaheadSecond();
        return second.type == '(' || second.type == '{';
    }
    default:
        return false;
    }
}

static bool caseStartsArm(const Lexeme& next, const Lexeme& second);

// Luwu try expressions: consumes the `try` and returns where it was
Location Parser::parseTryKeyword()
{
    Location tryLocation = lexer.current().location;
    checkLuwuFeature(tryLocation, kTryExpressionsFeature, FFlag::DebugLuwuTryExpressions);
    nextLexeme();
    return tryLocation;
}

// Luwu try expressions: `try e`, `try e case ... then value catch ... then value`, or
// `try const x = e then value catch ... then value`
AstExpr* Parser::parseTryExpr()
{
    Location tryLocation = parseTryKeyword();
    if (ifBindingFollows())
    {
        TryBinding binding = parseTryBinding(tryLocation);
        if (leaveNextDeclaration(tryLocation, binding))
            return reportExprError(tryLocation, {}, "%s", kExpectedTriedExpression);
        if (isUnfinished(binding))
            return binding.tried;
        return parseMatchExpr(binding.tried, /* okSubject= */ nullptr, /* okPosition= */ std::nullopt, &binding);
    }

    bool writtenAsMatch = matchExpressionFollows();
    AstExprTry* tried = parseTried(tryLocation, /* startsStatement= */ false);

    // A `when` here can be the next clause of the condition around the `try`. Only a `case` or a `catch` is an arm.
    const Lexeme& next = lexer.current();
    bool caseFollows = next.type == Lexeme::Name && AstName(next.name) == "case" && caseStartsArm(lexer.lookahead(), lexer.lookaheadSecond());
    bool armFollows = matchExpressionsAvailable() && !inMatchSubject() && (caseFollows || catchArmFollows());
    if (armFollows)
        return parseMatchExpr(tried, /* okSubject= */ nullptr, /* okPosition= */ std::nullopt, /* binding= */ nullptr, writtenAsMatch);
    return tried;
}

// Luwu try expressions: `try e` after its `try`. It takes the whole expression: `try a + b` protects both operands. With
// `startsStatement`, the `try` begins a statement (parseTryStat).
AstExprTry* Parser::parseTried(const Location& tryLocation, bool startsStatement)
{
    // Luwu try expressions: `try match e case ...` protects the whole match, so its arms test `e` and not the result.
    // That's usually a `try` put in front of a `match` that already had arms. Unless the subject is named, the arms are
    // read as matching on the result, like `try e case ...`, so they don't cascade. A statement's arms are blocks,
    // which only a match statement has, so there the keywords are swapped.
    if (matchExpressionFollows())
    {
        Location keywords(tryLocation, lexer.current().location);
        if (startsStatement)
            report(keywords, "%s", kTryStatementNeedsMatch);
        else
            report(
                keywords,
                "Replace both keywords with 'try' to match against the result of a protected expression or wrap the RHS in parens to "
                "protect the entire match expression"
            );
        addEditToReported(keywords, keywords, startsStatement ? "match try" : "try");

        Lexeme afterMatch = lexer.lookahead();
        bool namedSubject = afterMatch.type == Lexeme::ReservedLocal || (afterMatch.type == Lexeme::Name && AstName(afterMatch.name) == "const");
        if (!namedSubject)
            nextLexeme(); // match
    }

    AstExpr* expr = parseExpr();
    return allocator.alloc<AstExprTry>(Location(tryLocation, expr->location), tryLocation, expr);
}

// Luwu try expressions: `catch` starts an arm only before a pattern that can't continue a use of the name. `catch(err)`
// and `catch = 1` use a variable named `catch`. Before a `then` it's an arm without its pattern.
bool Parser::catchArmFollows()
{
    if (!matchExpressionsAvailable() || lexer.current().type != Lexeme::Name || AstName(lexer.current().name) != "catch")
        return false;

    Lexeme::Type next = lexer.lookahead().type;
    return next == Lexeme::Name || next == Lexeme::ReservedLocal || next == Lexeme::ReservedThen;
}

// Luwu try expressions: `const x = e` or `local .{a, b} = e` after a `try`. The arms after `e` are left for the caller.
// On a later line than the `try` it can also be the next declaration: leaveNextDeclaration decides that after this.
Parser::TryBinding Parser::parseTryBinding(const Location& tryLocation)
{
    TryBinding binding;
    binding.isConst = lexer.current().type != Lexeme::ReservedLocal;
    binding.keywordLocation = lexer.current().location;
    bool onLaterLine = binding.keywordLocation.begin.line > tryLocation.end.line;
    const char* keyword = binding.isConst ? "const" : "local";
    nextLexeme(); // const / local

    std::optional<unsigned int> outerSubject = matchSubjectBracketDepth;
    matchSubjectBracketDepth = openBracketDepth;

    AstExpr* value = nullptr;
    if (destructuringFollows())
    {
        value = parseDestructuringDeclaration(binding.keywordLocation, binding.target, binding.equalsLocation);
    }
    else
    {
        Binding written = parseBinding(binding.isConst);
        binding.target.name = written.name;
        binding.target.annotation = written.annotation;
        binding.equalsLocation = lexer.current().location;
        const char* name = written.name.name.value;

        if (lexer.current().type == ',')
        {
            Location extra = lexer.current().location;
            TempVector<Binding> rest(scratchBinding);
            nextLexeme();
            parseBindingList(rest, false, false, nullptr, nullptr, nullptr, binding.isConst);
            binding.otherNames.assign(rest.begin(), rest.end());
            if (!onLaterLine)
                report(Location(extra, lexer.previousLocation()), "'try %s' binds one name", keyword);
        }

        if (lexer.current().type == '=')
        {
            nextLexeme();
            value = parseExpr();
            while (onLaterLine && lexer.current().type == ',')
            {
                nextLexeme();
                binding.otherValues.push_back(parseExpr());
            }
        }
        else if (!onLaterLine)
        {
            value = reportExprError(lexer.current().location, {}, "Expected '=' and a value after 'try %s %s'", keyword, name);
        }
    }

    matchSubjectBracketDepth = outerSubject;

    if (value)
        binding.tried = allocator.alloc<AstExprTry>(Location(tryLocation, value->location), tryLocation, value);
    binding.withoutValue = value && value->is<AstExprError>();
    return binding;
}

// Luwu try expressions: error recovery for `try const x =` with nothing after it. Asking for its `then` and arms on the
// next line would only add errors.
bool Parser::isUnfinished(const TryBinding& binding)
{
    bool continues = lexer.current().type == Lexeme::ReservedThen || whenFollows() || matchArmFollows() || catchArmFollows();
    return binding.withoutValue && !continues;
}

// Luwu try expressions: error recovery for a `try` whose expression isn't written yet. The parser read the declaration on
// the next line as `binding`. When no `then`, `when`, or arm follows, it goes back in pendingStatements for
// parseBlockNoScope and the caller reports the `try`.
bool Parser::leaveNextDeclaration(const Location& tryLocation, const TryBinding& binding)
{
    bool onLaterLine = binding.keywordLocation.begin.line > tryLocation.end.line;
    bool severalNames = !binding.otherNames.empty() || !binding.otherValues.empty();
    bool continues = lexer.current().type == Lexeme::ReservedThen || whenFollows() || matchArmFollows() || catchArmFollows();
    if (!onLaterLine || (binding.tried && !severalNames && continues))
        return false;

    Location location(binding.keywordLocation, lexer.previousLocation());
    if (binding.target.patternLocation)
    {
        std::vector<AstStat*> statements =
            declareDestructured(binding.target, binding.tried->expr, location, binding.keywordLocation, binding.equalsLocation, binding.isConst);
        pendingStatements.insert(pendingStatements.end(), statements.begin(), statements.end());
        return true;
    }

    TempVector<AstExpr*> values(scratchExpr);
    if (binding.tried)
        values.push_back(binding.tried->expr);
    for (AstExpr* value : binding.otherValues)
        values.push_back(value);

    TempVector<AstLocal*> vars(scratchLocal);
    vars.push_back(pushLocal(Binding(*binding.target.name, binding.target.annotation)));
    for (const Binding& other : binding.otherNames)
        vars.push_back(pushLocal(other));

    std::optional<Location> equalsLocation;
    if (binding.tried)
        equalsLocation = binding.equalsLocation;
    AstStatLocal* declaration = allocator.alloc<AstStatLocal>(location, copy(vars), copy(values), equalsLocation, binding.isConst);
    declaration->keywordLocation = binding.keywordLocation;
    pendingStatements.push_back(declaration);
    return true;
}

// Luwu try expressions: a clause that passes when `result` is a `variant` (`Ok` or `Err`), for an arm that doesn't spell
// out the test
AstIfClause Parser::testResult(AstLocal* result, AstName variant, const Location& location)
{
    PatternAlternative alternative;
    alternative.location = location;
    alternative.operand = allocator.alloc<AstExprGlobal>(location, variant);
    alternative.isClass = true;

    Pattern pattern;
    pattern.location = location;
    pattern.alternatives.push_back(alternative);

    AstIfClause clause;
    clause.expr = makeMatchPattern(/* value= */ nullptr, result, pattern, location);
    clause.fromPattern = true;
    return clause;
}

// Luwu try expressions: `result.value` or `result.error`, for an arm that doesn't spell it out
AstExpr* Parser::readResult(AstLocal* result, AstName field, const Location& location)
{
    return allocator.alloc<AstExprIndexName>(location, readLocal(location, result), field, location, location.begin, '.');
}

// Luwu try expressions: appends the clauses that bind the target of `try const target = e` to the value of `result`. An
// earlier clause has tested that it's an `Ok`. The target binds any value, including `false` and nil.
void Parser::bindTriedValue(const TryBinding& binding, AstLocal* result, std::vector<AstIfClause>& chain)
{
    // Read where it's bound: a mismatch with the target's annotation is then reported on the target
    Position end = binding.keywordLocation.end;
    if (binding.target.annotation)
        end = binding.target.annotation->location.end;
    else if (binding.target.patternLocation)
        end = binding.target.patternLocation->end;
    else if (binding.target.name)
        end = binding.target.name->location.end;
    Position begin = binding.target.name ? binding.target.name->location.begin : binding.keywordLocation.end;
    AstExpr* value = readResult(result, nameValue, Location(begin, end));

    Location location(binding.keywordLocation, binding.tried->location);
    std::vector<AstStat*> statements = declareDestructured(
        binding.target, value, location, binding.keywordLocation, binding.equalsLocation, binding.isConst, binding.tried->expr
    );
    for (AstStat* statement : statements)
    {
        AstStatLocal* declaration = statement->as<AstStatLocal>();
        LUAU_ASSERT(declaration && declaration->vars.size == 1 && declaration->values.size == 1);

        AstIfClause clause;
        clause.declaration = declaration;
        clause.local = declaration->vars.data[0];
        clause.expr = declaration->values.data[0];
        clause.tested = false;
        chain.push_back(clause);
    }
}

// Luwu try expressions: whether a pattern in the fields of `pattern` tests a value
static bool testsField(const AstDestructurePattern& pattern)
{
    for (const AstDestructureField& field : pattern.fields)
    {
        if (field.target.test || testsField(field.target))
            return true;
    }
    return false;
}

// Luwu try expressions: whether `pattern` names the class of every error object it matches. `Error.NotFound | string` does,
// and `object` and `implements Error` don't.
static bool namesErrorClass(const AstExprMatchPattern& pattern)
{
    if (pattern.negated || pattern.implements)
        return false;

    bool named = false;
    for (const AstPatternAlternative& alternative : pattern.alternatives)
    {
        bool isClass = alternative.kind == AstPatternAlternative::Class;
        bool isPrimitive = alternative.kind == AstPatternAlternative::Tag && !alternative.tagIsTypeof && alternative.tag != "object";
        if (!isClass && !isPrimitive && alternative.kind != AstPatternAlternative::Value)
            return false;
        named = named || isClass;
    }
    return named;
}

// Luwu try expressions: whether the fields of an `Err` pattern name the error's class, as in `Err(Error.NotFound)` and
// `Err {error is Error.NotFound}`
static bool namesErrorField(const AstDestructurePattern& fields, AstName nameErrorField)
{
    for (size_t i = 0; i < fields.fields.size; ++i)
    {
        const AstDestructureField& field = fields.fields.data[i];
        bool isError = fields.positional ? i == 0 : field.key == nameErrorField;
        if (isError && field.target.test && namesErrorClass(*field.target.test))
            return true;
    }
    return false;
}

// Luwu try expressions: what the pattern of a `case` arm says about the result it tests
struct ResultPattern
{
    // Where `Ok` is named, and whether some alternative takes every `Ok`
    std::optional<Location> ok;
    bool takesEveryOk = false;
    // Whether an `Err` can match, and whether an alternative it matches says nothing about the error
    bool matchesErr = false;
    bool ignoresError = false;
    // Whether every alternative that an `Err` can match names the error's class
    bool namesError = true;
    // Whether some alternative takes every `Err`
    bool takesEveryErr = false;
};

static void readResultPattern(AstExpr* pattern, AstName nameOk, AstName nameErr, AstName nameErrorField, ResultPattern& result)
{
    if (AstExprBinary* joined = pattern->as<AstExprBinary>())
    {
        readResultPattern(joined->left, nameOk, nameErr, nameErrorField, result);
        readResultPattern(joined->right, nameOk, nameErr, nameErrorField, result);
        // `and` takes what both sides take
        if (joined->op == AstExprBinary::And)
        {
            result.takesEveryOk = false;
            result.takesEveryErr = false;
        }
        return;
    }

    AstExprMatchPattern* test = pattern->as<AstExprMatchPattern>();
    if (!test || test->negated || test->implements)
    {
        result.matchesErr = true;
        result.ignoresError = true;
        result.namesError = false;
        return;
    }

    for (const AstPatternAlternative& alternative : test->alternatives)
    {
        bool tested = alternative.fields && testsField(*alternative.fields);
        AstExprGlobal* name = alternative.operand ? alternative.operand->as<AstExprGlobal>() : nullptr;
        if (name && name->name == nameOk)
        {
            result.ok = alternative.location;
            result.takesEveryOk = result.takesEveryOk || !tested;
            continue;
        }

        result.matchesErr = true;
        result.ignoresError = result.ignoresError || !tested;
        result.namesError = result.namesError && name && name->name == nameErr && alternative.fields &&
                            namesErrorField(*alternative.fields, nameErrorField);
        result.takesEveryErr = result.takesEveryErr || (name && name->name == nameErr && !tested);
    }
}

// Luwu try expressions: fills in what an arm of a `try` takes, once its head is parsed
void Parser::classifyTryArm(AstMatchArm& arm)
{
    bool guarded = arm.clauses.size > arm.headClauses;
    if (arm.kind == AstMatchArm::Catch)
    {
        AstExprMatchPattern* test = arm.pattern() ? arm.pattern()->as<AstExprMatchPattern>() : nullptr;
        arm.errors = AstMatchArm::Failures;
        if (test)
            arm.errors = namesErrorClass(*test) ? AstMatchArm::NamedErrors : AstMatchArm::TestedFailures;
        arm.takesEveryFailure = !test && !guarded;
        return;
    }

    AstExpr* pattern = arm.pattern();
    if (!pattern)
    {
        // `case other` and `when` see an `Ok` and an `Err` alike
        arm.errors = AstMatchArm::Failures;
        arm.takesEveryOk = arm.catchAll;
        arm.takesEveryFailure = arm.catchAll;
        return;
    }

    ResultPattern result;
    readResultPattern(pattern, nameOk, nameErr, nameErrorField, result);
    if (result.matchesErr && result.namesError)
        arm.errors = AstMatchArm::NamedErrors;
    else if (result.matchesErr)
        arm.errors = result.ignoresError ? AstMatchArm::Failures : AstMatchArm::TestedFailures;
    arm.takesEveryOk = result.takesEveryOk && !guarded;
    arm.takesEveryFailure = result.takesEveryErr && !guarded;
}

// Luwu try expressions: reports an arm of a `try` that can't run. `binding` is set after `try const x = e`, whose `then`
// has every `Ok`.
void Parser::checkTryArm(const AstMatchArm& arm, const std::vector<AstMatchArm>& before, const TryBinding* binding)
{
    if (AstExpr* pattern = binding && arm.kind == AstMatchArm::Case ? arm.pattern() : nullptr)
    {
        ResultPattern result;
        readResultPattern(pattern, nameOk, nameErr, nameErrorField, result);
        if (result.ok)
        {
            // `before` starts with the `then` block, and an `else` block comes right after it
            bool hasElse = before.size() > 1 && before[1].kind == AstMatchArm::TryElse;
            const char* handles = "handles every success in its 'then' block";
            if (hasElse)
                handles = "handles every success in its 'then' and 'else' blocks";
            else if (!before.empty() && !before[0].takesEveryOk)
                handles = "runs only its 'then' block for a success";

            // an arm like `case Ok(y) | Err(e)` still runs for an error
            const char* subject = result.matchesErr ? "This 'Ok'" : "This arm";
            const char* never = result.matchesErr ? "matches" : "runs";
            const char* keyword = binding->isConst ? "const" : "local";
            const char* name = binding->target.name ? binding->target.name->name.value : ".{...}";
            report(
                *result.ok,
                "%s never %s because 'try %s %s = ...' %s. Remove '%s %s =' to match the result with 'case Ok(...)'",
                subject,
                never,
                keyword,
                name,
                handles,
                keyword,
                name
            );
        }
    }

    // The arms before an arm that names the error's class leave interrupts to it
    if (arm.kind != AstMatchArm::Catch || arm.errors == AstMatchArm::NamedErrors)
        return;

    for (const AstMatchArm& earlier : before)
    {
        if (earlier.takesEveryFailure)
        {
            unsigned int line = earlier.keywordLocation.begin.line + 1;
            report(arm.keywordLocation, "This 'catch' never runs because the arm on line %d takes every failure", line);
            return;
        }
    }
}

// Luwu try expressions: parses the first arm of `try const x = e [when ...] then` through the `then`. With
// `blockMayBeMissing`, an arm can follow `e` directly.
AstMatchArm Parser::parseTryThenHead(const TryBinding& binding, AstLocal* result, bool blockMayBeMissing)
{
    AstMatchArm arm;
    arm.kind = AstMatchArm::TryThen;
    arm.keywordLocation = binding.keywordLocation;

    std::vector<AstIfClause> chain{testResult(result, nameOk, binding.tried->location)};
    bindTriedValue(binding, result, chain);
    arm.headClauses = chain.size();
    parseWhenClauses(chain);
    arm.takesEveryOk = chain.size() == arm.headClauses;
    storeArmClauses(arm, chain, /* tried= */ true);

    if (lexer.current().type == Lexeme::ReservedThen)
        arm.thenLocation = lexer.current().location;
    bool withoutBlock = blockMayBeMissing && arm.takesEveryOk && (matchArmFollows() || catchArmFollows());
    if (!withoutBlock)
        expectAndConsume(Lexeme::ReservedThen, binding.isConst ? "'try const'" : "'try local'");
    return arm;
}

// Luwu try expressions: the `else` between the `then` of `try const x = e when c then` and the arms, for a value that a
// `when` turned down. Without a `when`, an expression leaves the `else` to the code around it.
std::optional<AstMatchArm> Parser::parseTryElseHead(const AstMatchArm& then, AstLocal* result, bool isStatement)
{
    bool elseFollows = lexer.current().type == Lexeme::ReservedElse;
    if (!elseFollows || (!isStatement && then.takesEveryOk))
        return std::nullopt;

    AstMatchArm arm;
    arm.kind = AstMatchArm::TryElse;
    arm.keywordLocation = lexer.current().location;
    if (then.takesEveryOk)
        report(arm.keywordLocation, "This 'else' never runs. It needs a 'when' before the 'then'; errors go to a 'catch' arm");
    nextLexeme(); // else

    arm.headClauses = 1;
    arm.takesEveryOk = true;
    storeArmClauses(arm, {testResult(result, nameOk, arm.keywordLocation)}, /* tried= */ true);
    return arm;
}

// Luwu try expressions: the last arm of a `try` expression none of whose arms takes every `Ok`. It gives the value.
AstMatchArm Parser::makeTryOkArm(AstExprTry* tried, AstLocal* result)
{
    AstMatchArm arm;
    arm.kind = AstMatchArm::TryOk;
    arm.keywordLocation = Location(tried->location.end, 0);
    arm.headClauses = 1;
    arm.takesEveryOk = true;
    storeArmClauses(arm, {testResult(result, nameOk, arm.keywordLocation)}, /* tried= */ true);
    arm.value = readResult(result, nameValue, arm.keywordLocation);
    return arm;
}

// Luwu try expressions: an arm here belongs to the `match` or `try` statement whose subject is being parsed, outside any
// bracket the subject opened
bool Parser::inMatchSubject() const
{
    return matchSubjectBracketDepth == openBracketDepth;
}

// Luwu try expressions: a name that starts like `case`, `catch`, `when`, or `else` (`c`, `whe`) and doesn't start a
// statement. `c(x)` and `c = 1` are statements.
bool Parser::armKeywordBeingTyped()
{
    const Lexeme& next = lexer.current();
    if (next.type != Lexeme::Name)
        return false;

    Lexeme::Type after = lexer.lookahead().type;
    bool isKeyword = after >= Lexeme::Reserved_BEGIN && after < Lexeme::Reserved_END;
    bool joins = after == Lexeme::ReservedAnd || after == Lexeme::ReservedOr;
    if (after != Lexeme::Eof && after != Lexeme::Name && (!isKeyword || joins))
        return false;

    std::string_view typed = next.name;
    auto starts = [typed](std::string_view keyword)
    {
        return keyword.substr(0, typed.size()) == typed;
    };
    return starts("case") || starts("catch") || starts("when") || starts("else");
}

// Luwu try expressions: a statement that starts with a `try`. With arms after it or a binding, the arms hold blocks:
// `try e case ... then <block> catch ... then <block> end`. Anything else is a value where a statement goes, like
// `x or return v`.
AstStat* Parser::parseTryStat()
{
    size_t errorsBefore = parseErrors.size();
    Location tryLocation = parseTryKeyword();
    if (ifBindingFollows())
    {
        TryBinding binding = parseTryBinding(tryLocation);
        if (leaveNextDeclaration(tryLocation, binding))
            return reportStatError(tryLocation, {}, {}, "%s", kExpectedTriedExpression);
        if (isUnfinished(binding))
            return parseOrLeaveStatement(binding.tried, errorsBefore);
        return parseMatchStat(binding.tried, &binding);
    }

    // the arms are left for the statement, as they are for a `match` subject
    std::optional<unsigned int> outerSubject = matchSubjectBracketDepth;
    matchSubjectBracketDepth = openBracketDepth;
    bool writtenAsMatch = matchExpressionFollows();
    AstExprTry* tried = parseTried(tryLocation, /* startsStatement= */ true);
    matchSubjectBracketDepth = outerSubject;

    if (matchArmFollows() || catchArmFollows())
        return parseMatchStat(tried, /* binding= */ nullptr, writtenAsMatch);

    // an arm being typed on the next line belongs to this incomplete statement
    if (armKeywordBeingTyped())
        nextLexeme();

    return parseOrLeaveStatement(tried, errorsBefore);
}

std::tuple<AstArray<AstExpr*>, Location, Location> Parser::parseCallList(TempVector<Position>* commaPositions, Position* closeParenPosition)
{
    LUAU_ASSERT(closeParenPosition != nullptr ? FFlag::LuauCstAttr : true);
    LUAU_ASSERT(
        lexer.current().type == '(' || lexer.current().type == '{' || lexer.current().type == Lexeme::RawString ||
        lexer.current().type == Lexeme::QuotedString
    );
    if (lexer.current().type == '(')
    {
        Position argStart = lexer.current().location.end;

        MatchLexeme matchParen = lexer.current();
        nextLexeme();
        OpenBracket openBracket{openBracketDepth};

        TempVector<AstExpr*> args(scratchExpr);

        if (lexer.current().type != ')')
            parseExprList(args, commaPositions);

        Location end = lexer.current().location;
        Position argEnd = end.end;

        bool closeParenFound = expectMatchAndConsume(')', matchParen);
        if (FFlag::LuauCstAttr && closeParenPosition && closeParenFound)
            *closeParenPosition = end.begin;

        return {copy(args), Location(argStart, argEnd), Location(matchParen.position, lexer.previousLocation().begin)};
    }
    else if (lexer.current().type == '{')
    {
        Position argStart = lexer.current().location.end;
        AstExpr* expr = parseTableConstructor();
        Position argEnd = lexer.previousLocation().end;

        return {copy(&expr, 1), Location(argStart, argEnd), expr->location};
    }
    else
    {
        Location argLocation = lexer.current().location;
        AstExpr* expr = parseString();
        return {copy(&expr, 1), argLocation, expr->location};
    }
}

// args ::=  `(' [explist] `)' | tableconstructor | String
AstExpr* Parser::parseFunctionArgs(AstExpr* func, bool self)
{
    if (lexer.current().type == '(')
    {
        Position argStart = lexer.current().location.end;
        if (func->location.end.line != lexer.current().location.begin.line)
            reportAmbiguousCallError();

        MatchLexeme matchParen = lexer.current();
        nextLexeme();
        OpenBracket openBracket{openBracketDepth};

        TempVector<AstExpr*> args(scratchExpr);
        TempVector<Position> commaPositions(scratchPosition);

        if (lexer.current().type != ')')
            parseExprList(args, options.storeCstData ? &commaPositions : nullptr);

        Location end = lexer.current().location;
        Position argEnd = end.end;

        bool closingParenFound = expectMatchAndConsume(')', matchParen);

        AstExprCall* node = allocator.alloc<AstExprCall>(
            Location(func->location, end), func, copy(args), self, AstArray<AstTypeOrPack>{}, Location(argStart, argEnd)
        );
        if (options.storeCstData)
            cstNodeMap[node] = allocator.alloc<CstExprCall>(
                matchParen.position, closingParenFound ? lexer.previousLocation().begin : Position::missing(), copy(commaPositions)
            );
        return node;
    }
    else if (lexer.current().type == '{' || dotTableFollows())
    {
        Position argStart = lexer.current().location.end;
        AstExpr* expr = lexer.current().type == '{' ? parseTableConstructor() : parseDotTableConstructor();
        Position argEnd = lexer.previousLocation().end;

        AstExprCall* node = allocator.alloc<AstExprCall>(
            Location(func->location, expr->location), func, copy(&expr, 1), self, AstArray<AstTypeOrPack>{}, Location(argStart, argEnd)
        );
        if (options.storeCstData)
            cstNodeMap[node] = allocator.alloc<CstExprCall>(Position::missing(), Position::missing(), AstArray<Position>{nullptr, 0});
        return node;
    }
    else if (lexer.current().type == Lexeme::RawString || lexer.current().type == Lexeme::QuotedString)
    {
        Location argLocation = lexer.current().location;
        AstExpr* expr = parseString();

        AstExprCall* node = allocator.alloc<AstExprCall>(
            Location(func->location, expr->location), func, copy(&expr, 1), self, AstArray<AstTypeOrPack>{}, argLocation
        );
        if (options.storeCstData)
            cstNodeMap[node] = allocator.alloc<CstExprCall>(Position::missing(), Position::missing(), AstArray<Position>{nullptr, 0});
        return node;
    }
    else
    {
        return reportFunctionArgsError(func, self);
    }
}

LUAU_NOINLINE AstExpr* Parser::reportFunctionArgsError(AstExpr* func, bool self)
{
    if (self && lexer.current().location.begin.line != func->location.end.line)
    {
        return reportExprError(func->location, copy({func}), "Expected function call arguments after '('");
    }
    else
    {
        return reportExprError(
            Location(func->location.begin, lexer.current().location.begin),
            copy({func}),
            "Expected '(', '{' or <string> when parsing function call, got %s",
            lexer.current().toString().c_str()
        );
    }
}

LUAU_NOINLINE void Parser::reportAmbiguousCallError()
{
    Location paren = lexer.current().location;
    report(
        paren,
        "Ambiguous syntax: this looks like an argument list for a function call, but could also be a start of "
        "new statement; use ';' to separate statements"
    );
    addEditToReported(paren, Location(paren.begin, paren.begin), ";");
}

CstExprTable::Separator Parser::tableSeparator()
{
    if (lexer.current().type == ',')
        return CstExprTable::Separator::Comma;
    else if (lexer.current().type == ';')
        return CstExprTable::Separator::Semicolon;
    else
        return CstExprTable::Separator::Missing;
}

const LuwuFeature kTableFunctionFieldsFeature{"named functions in table literals", /* plural= */ true, "LuwuTableFunctionFields"};

// tableconstructor ::= `{' [fieldlist] `}'
// fieldlist ::= field {fieldsep field} [fieldsep]
// field ::= `[' exp `]' `=' exp | Name `=' exp | exp
// fieldsep ::= `,' | `;'
AstExpr* Parser::parseTableConstructor()
{
    TempVector<AstExprTable::Item> items(scratchItem);
    TempVector<CstExprTable::Item> cstItems(scratchCstItem);

    Location start = lexer.current().location;

    MatchLexeme matchBrace = lexer.current();
    expectAndConsume('{', "table literal");
    OpenBracket openBracket{openBracketDepth};

    // Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): `for` can't start an expression, so a table that
    // starts with it is a comprehension.
    if (lexer.current().type == Lexeme::ReservedFor)
        return parseTableComprehension(start, matchBrace);

    while (lexer.current().type != '}')
    {

        if (lexer.current().type == Lexeme::ReservedFor)
        {
            report(lexer.current().location, "A table comprehension must be the only item in its table");
            AstExpr* comprehension = parseTableComprehension(lexer.current().location, lexer.current());
            items.push_back({AstExprTable::Item::Kind::List, nullptr, comprehension});
            break;
        }

        AstArray<AstAttr*> attributes{nullptr, 0};
        TempVector<CstAttrList*> cstAttrLists(scratchCstAttrList);
        if (FFlag::LuwuAttributesEverywhere && attributesFollow())
        {
            attributes = parseAttributes(AstAttr::Context::TableEntry, FFlag::LuauCstAttr ? &cstAttrLists : nullptr);

            // In a list entry, attributes directly in front of `function` belong to the function, as
            // they do wherever else a function expression is written.
            if (lexer.current().type == Lexeme::ReservedFunction)
            {
                validateAttributeContexts(attributes, AstAttr::Context::InlinableFunction);
                pendingFunctionAttributes = PendingFunctionAttributes{attributes, FFlag::LuauCstAttr ? &cstAttrLists : nullptr};
                attributes = {nullptr, 0};
            }
            else
                validateAttributeContexts(attributes, AstAttr::Context::TableField);
        }

        if (lexer.current().type == '[')
        {
            Position indexerOpenPosition = lexer.current().location.begin;
            MatchLexeme matchLocationBracket = lexer.current();
            nextLexeme();

            AstExpr* key = parseExpr();

            bool closingBracketFound = expectMatchAndConsume(']', matchLocationBracket);
            Position indexerClosePosition = closingBracketFound ? lexer.previousLocation().begin : Position::missing();

            bool equalsFound = expectAndConsume('=', "table field");
            Position equalsPosition = equalsFound ? lexer.previousLocation().begin : Position::missing();

            AstExpr* value = parseExpr();

            items.push_back({AstExprTable::Item::Kind::General, key, value, attributes});
            if (options.storeCstData)
            {
                CstExprTable::Separator separator = tableSeparator();
                cstItems.push_back(
                    {indexerOpenPosition,
                     indexerClosePosition,
                     equalsPosition,
                     separator,
                     separator == CstExprTable::Separator::Missing ? Position::missing() : lexer.current().location.begin}
                );
            }
        }
        else if (lexer.current().type == Lexeme::Name && lexer.lookahead().type == '=')
        {
            Name name = parseName("table field");

            Position equalsPosition = lexer.current().location.begin;
            expectAndConsume('=', "table field");

            AstArray<char> nameString;
            nameString.data = const_cast<char*>(name.name.value);
            nameString.size = strlen(name.name.value);

            AstExpr* key = allocator.alloc<AstExprConstantString>(name.location, nameString, AstExprConstantString::QuoteStyle::Unquoted);
            AstExpr* value = parseExpr();

            if (AstExprFunction* func = value->as<AstExprFunction>())
                func->debugname = name.name;

            items.push_back({AstExprTable::Item::Kind::Record, key, value, attributes});
            if (options.storeCstData)
            {
                CstExprTable::Separator separator = tableSeparator();
                cstItems.push_back(
                    {Position::missing(),
                     Position::missing(),
                     equalsPosition,
                     separator,
                     separator == CstExprTable::Separator::Missing ? Position::missing() : lexer.current().location.begin}
                );
            }
        }
        else if (lexer.current().type == Lexeme::ReservedFunction && lexer.lookahead().type == Lexeme::Name)
        {
            // Luwu: `function foo() end` is `foo = function() end`, the way `function t.foo() end` is a statement
            // assigning `t.foo`. An anonymous function (`function() end`) stays a list item.
            Lexeme matchFunction = lexer.current();
            nextLexeme();

            Name name = parseName("function name");

            checkLuwuFeature(Location(matchFunction.location, name.location), kTableFunctionFieldsFeature, FFlag::LuwuTableFunctionFields);

            AstArray<AstAttr*> functionAttributes{nullptr, 0};
            TempVector<CstAttrList*>* functionCstAttrLists = nullptr;
            if (pendingFunctionAttributes)
            {
                functionAttributes = pendingFunctionAttributes->attributes;
                functionCstAttrLists = pendingFunctionAttributes->cstAttrLists;
                pendingFunctionAttributes.reset();
            }

            AstArray<char> nameString;
            nameString.data = const_cast<char*>(name.name.value);
            nameString.size = strlen(name.name.value);

            AstExpr* key = allocator.alloc<AstExprConstantString>(name.location, nameString, AstExprConstantString::QuoteStyle::Unquoted);
            AstExprFunction* value =
                parseFunctionBody(false, matchFunction, name.name, nullptr, functionAttributes, false, functionCstAttrLists).first;

            items.push_back({AstExprTable::Item::Kind::Record, key, value, attributes});
            if (options.storeCstData)
            {
                CstExprTable::Separator separator = tableSeparator();
                CstExprTable::Item cstItem{
                    Position::missing(),
                    Position::missing(),
                    Position::missing(),
                    separator,
                    separator == CstExprTable::Separator::Missing ? Position::missing() : lexer.current().location.begin
                };
                cstItem.namedFunction = true;
                cstItems.push_back(cstItem);
            }
        }
        else
        {
            AstExpr* expr = parseExpr();
            LUAU_ASSERT(!pendingFunctionAttributes);

            items.push_back({AstExprTable::Item::Kind::List, nullptr, expr, attributes});
            if (options.storeCstData)
            {
                CstExprTable::Separator separator = tableSeparator();
                cstItems.push_back(
                    {Position::missing(),
                     Position::missing(),
                     Position::missing(),
                     separator,
                     separator == CstExprTable::Separator::Missing ? Position::missing() : lexer.current().location.begin}
                );
            }
        }

        // Luwu: a new line declaring a constant or a type, or updating a variable (`count += 1`), ends an unclosed table,
        // so the statement loop parses it. Read as the next element, it would loop forever: parseExpr reports it without
        // consuming it. Upstream has no such recovery and reads `const` as a global.
        bool statementFollows = startsConstDeclaration() || startsTypeAliasDeclaration() || nextLineStartsStatement(isCompoundAssignment);
        bool elementFollows = lexer.current().type == '[' || lexer.current().type == Lexeme::Name ||
                              (lexer.current().type == Lexeme::ReservedFunction && lexer.lookahead().type == Lexeme::Name);

        if (lexer.current().type == ',' || lexer.current().type == ';')
        {
            nextLexeme();
        }
        else if (elementFollows && !statementFollows)
        {
            report(lexer.current().location, "Expected ',' after table constructor element");
        }
        else if (lexer.current().type != '}')
        {
            break;
        }
    }

    Location end = lexer.current().location;

    if (!expectMatchAndConsume('}', matchBrace))
        end = lexer.previousLocation();

    AstExprTable* node = allocator.alloc<AstExprTable>(Location(start, end), copy(items));
    if (options.storeCstData)
        cstNodeMap[node] = allocator.alloc<CstExprTable>(copy(cstItems));
    return node;
}

const LuwuFeature kDotPositionalFeature{"'.(...)' bundles", /* plural= */ true, "DebugLuwuBundles"};
const char* const kDotPositionalTooManyError =
    "A '.(...)' bundle holds at most 1024 values; "
    "use a table for more";
// Luwu bundles: the most values a bundle holds (LUWU_BUNDLE_LIMIT in the VM)
static constexpr size_t kMaxBundleValues = 1024;

const char* const kDotPositionalTypeTooManyError = "A '.(...)' bundle type holds at most 1024 types";
const char* const kDotPositionalTypeRestNotLastError =
    "Move this type pack after the bundle type's other types. A type pack must come last.";

// Luwu bundles: `.(a, b)` where a value goes builds a bundle of its values, the way `local .(a, b) = t` takes one apart.
// It's the call `bundle.pack(a, b)` on the global, so a local named `bundle` doesn't change it. A last value that's a
// call or `...` adds all of its values, as in a table constructor, so `.(table.unpack(t))` works and `.((f()))` keeps
// one. `.()` is the empty bundle.
AstExpr* Parser::parseDotPositional()
{
    Location start = lexer.current().location;
    nextLexeme(); // .

    Lexeme open = lexer.current();
    nextLexeme(); // (

    size_t errorsBefore = parseErrors.size();
    TempVector<AstExpr*> args(scratchExpr);
    TempVector<Position> commaPositions(scratchPosition);
    if (lexer.current().type != ')')
        parseExprList(args, options.storeCstData ? &commaPositions : nullptr);

    Location argLocation(open.location, lexer.current().location);
    bool closed = expectMatchAndConsume(')', open);
    Location location(start, lexer.previousLocation());

    checkLuwuFeature(location, kDotPositionalFeature, FFlag::DebugLuwuBundles);

    // The values still type check with nothing built from them. A list still being typed (`.(a, `) already reported
    // what's wrong with it.
    bool multret = !args.empty() && (args[args.size() - 1]->is<AstExprCall>() || args[args.size() - 1]->is<AstExprVarargs>());
    size_t fixedValues = multret ? args.size() - 1 : args.size();
    if (fixedValues > kMaxBundleValues)
    {
        if (parseErrors.size() == errorsBefore)
            return reportExprError(location, copy(args), "%s", kDotPositionalTooManyError);
        return allocator.alloc<AstExprError>(location, copy(args), unsigned(parseErrors.size() - 1));
    }

    AstExpr* library = allocator.alloc<AstExprGlobal>(start, nameBundle);
    AstExpr* callee = allocator.alloc<AstExprIndexName>(start, library, nameBundlePack, start, start.begin, '.');

    AstExprCall* call = allocator.alloc<AstExprCall>(location, callee, copy(args), false, AstArray<AstTypeOrPack>{nullptr, 0}, argLocation);
    call->fromDotPositional = true;
    call->luwuOnly = true;
    if (options.storeCstData)
        cstNodeMap[call] = allocator.alloc<CstExprCall>(open.location.begin, closed ? lexer.previousLocation().begin : Position::missing(), copy(commaPositions));

    return call;
}

// Luwu bundles: `.(A, B)` where a type goes is the bundle type of those positions, `bundle.Bundle2<A, B>`: the class of
// its size, from `bundle.Bundle0` for `.()` to `bundle.Bundle6`, then `bundle.BigBundle<A, B, ...>`, whose type pack
// holds every position. A pack at the end (`.(A, T...)`, `.(...unknown)`) is the rest of the positions, which makes a
// `BigBundle` of any size.
AstType* Parser::parseDotPositionalType()
{
    Location start = lexer.current().location;
    nextLexeme(); // .

    Lexeme open = lexer.current();
    nextLexeme(); // (

    TempVector<AstTypeOrPack> parameters(scratchTypeOrPack);
    TempVector<Position> commaPositions(scratchPosition);
    // a pack (`T...`, `...unknown`) is the rest of the bundle, so nothing follows it. Anything after one is reported
    // once, at the pack, and left out, so the bundle type is still the one up to the pack.
    std::optional<Location> rest;
    bool reportedRest = false;
    while (lexer.current().type != ')' && lexer.current().type != Lexeme::Eof)
    {
        if (rest && !reportedRest)
        {
            report(*rest, "%s", kDotPositionalTypeRestNotLastError);
            reportedRest = true;
        }

        if (shouldParseTypePack(lexer))
        {
            AstTypePack* pack = parseTypePack();
            if (!rest)
            {
                parameters.push_back({nullptr, pack});
                rest = pack->location;
            }
        }
        else
        {
            AstType* type = parseType();
            if (!rest)
                parameters.push_back({type, nullptr});
        }

        if (lexer.current().type != ',')
            break;
        if (options.storeCstData)
            commaPositions.push_back(lexer.current().location.begin);
        nextLexeme();
    }

    Position closePosition = lexer.current().location.begin;
    bool closed = expectMatchAndConsume(')', open);
    Location location(start, lexer.previousLocation());

    checkLuwuFeature(location, kDotPositionalFeature, FFlag::DebugLuwuBundles);
    if (parameters.size() > kMaxBundleValues)
        return reportTypeError(location, {}, "%s", kDotPositionalTypeTooManyError);

    // a bundle with a rest has no size the checker knows
    bool fixed = !rest && parameters.size() < kFixedBundleSizes;
    AstName className = fixed ? nameBundleClasses[parameters.size()] : nameBigBundle;
    AstTypeReference* node =
        allocator.alloc<AstTypeReference>(location, nameBundle, className, start, start, !parameters.empty(), copy(parameters));
    node->fromDotPositional = true;
    if (options.storeCstData)
    {
        cstNodeMap[node] = allocator.alloc<CstTypeReference>(
            start.begin, open.location.begin, copy(commaPositions), closed ? closePosition : Position::missing()
        );
    }
    return node;
}

// Luwu Destructuring (rfcs/destructuring.md): `.{x, y = v}` is `{x = x, y = v}`, building a table the way
// `local .{x, y} = t` takes one apart. A bare name is a field named after it, so `.{x}` is never an array.
AstExpr* Parser::parseDotTableConstructor()
{
    Location start = lexer.current().location;
    nextLexeme(); // .

    Position openBracePosition = lexer.current().location.begin;
    checkLuwuFeature(Location(start, lexer.current().location), kDotTableFeature, FFlag::LuwuDestructuring);

    // A `.` alone where an expression goes is a `.{...}` table whose `{` isn't typed yet. It becomes an empty table at
    // the `.`, so the rest of the statement still parses and autocomplete knows not to offer expressions there.
    if (lexer.current().type != '{')
    {
        report(start, "%s", kDotTableMissingBraceError);

        AstExprTable* node = allocator.alloc<AstExprTable>(start, AstArray<AstExprTable::Item>{nullptr, 0});
        node->luwuOnly = true;
        if (options.storeCstData)
        {
            CstExprTable* cstNode = allocator.alloc<CstExprTable>(AstArray<CstExprTable::Item>{nullptr, 0});
            cstNode->dotPosition = start.begin;
            cstNodeMap[node] = cstNode;
        }
        return node;
    }

    TempVector<AstExprTable::Item> items(scratchItem);
    TempVector<CstExprTable::Item> cstItems(scratchCstItem);

    auto fieldKey = [this](AstName name, const Location& location) -> AstExpr*
    {
        AstArray<char> nameString{const_cast<char*>(name.value), strlen(name.value)};
        return allocator.alloc<AstExprConstantString>(location, nameString, AstExprConstantString::QuoteStyle::Unquoted);
    };

    MatchLexeme matchBrace = lexer.current();
    expectAndConsume('{', "table literal");

    while (lexer.current().type != '}')
    {
        Position elementStart = lexer.current().location.begin;
        bool nameFollows = lexer.current().type == Lexeme::Name;
        bool explicitValue = nameFollows && lexer.lookahead().type == '=';
        bool renaming = nameFollows && lexer.lookahead().type == Lexeme::Name && AstName(lexer.lookahead().name) == "as";
        Position equalsPosition = Position::missing();

        if (explicitValue || renaming)
        {
            Name name = parseName("table field");

            AstExpr* value = nullptr;
            if (explicitValue)
            {
                equalsPosition = lexer.current().location.begin;
                nextLexeme();
                value = parseExpr();
            }
            else
            {
                nextLexeme(); // as
                Name target = parseName("table field");
                Location renamed(name.location, target.location);
                report(
                    renamed,
                    "'as' renames only when destructuring; to build the field '%s' from '%s', write '%s = %s'",
                    target.name.value,
                    name.name.value,
                    target.name.value,
                    name.name.value
                );
                if (target.name != nameError)
                    addEditToReported(renamed, renamed, format("%s = %s", target.name.value, name.name.value));
                value = allocator.alloc<AstExprError>(name.location, AstArray<AstExpr*>{}, unsigned(parseErrors.size() - 1));
            }

            AstExpr* key = fieldKey(name.name, name.location);

            if (AstExprFunction* func = value->as<AstExprFunction>())
                func->debugname = name.name;

            items.push_back({AstExprTable::Item::Kind::Record, key, value});
        }
        else if (lexer.current().type == '[')
        {
            Position keyStart = lexer.current().location.begin;
            MatchLexeme matchBracket = lexer.current();
            nextLexeme();

            AstExpr* key = parseExpr();
            expectMatchAndConsume(']', matchBracket);
            expectAndConsume('=', "table field");
            AstExpr* value = parseExpr();

            report(Location(keyStart, value->location.end), "%s", kDotTableFieldError);
            items.push_back({AstExprTable::Item::Kind::General, key, value});
        }
        else
        {
            AstExpr* value = parseExpr();

            if (nameFollows && (value->is<AstExprLocal>() || value->is<AstExprGlobal>()))
            {
                items.push_back({AstExprTable::Item::Kind::Record, fieldKey(getIdentifier(value), value->location), value});
            }
            else
            {
                report(value->location, "%s", kDotTableFieldError);
                items.push_back({AstExprTable::Item::Kind::List, nullptr, value});
            }
        }

        if (options.storeCstData)
        {
            CstExprTable::Separator separator = tableSeparator();
            Position separatorPosition = separator == CstExprTable::Separator::Missing ? Position::missing() : lexer.current().location.begin;
            cstItems.push_back({Position::missing(), Position::missing(), equalsPosition, separator, separatorPosition});
        }

        // A new line declaring a constant ends an unclosed table, so the statement loop parses it. So does any element
        // that consumed nothing: parseExpr reports a declaration without consuming it, and reading it as the next element
        // would loop forever.
        bool consumedNothing = lexer.current().location.begin == elementStart;
        bool tableEnds = consumedNothing || startsConstDeclaration();

        if (lexer.current().type == ',' || lexer.current().type == ';')
            nextLexeme();
        else if (lexer.current().type == Lexeme::Name && !tableEnds)
            report(lexer.current().location, "Expected ',' after table constructor element");
        else if (lexer.current().type != '}')
            break;
    }

    Location end = lexer.current().location;

    if (!expectMatchAndConsume('}', matchBrace))
        end = lexer.previousLocation();

    AstExprTable* node = allocator.alloc<AstExprTable>(Location(start, end), copy(items));
    node->luwuOnly = true;

    if (options.storeCstData)
    {
        CstExprTable* cstNode = allocator.alloc<CstExprTable>(copy(cstItems));
        cstNode->dotPosition = start.begin;
        cstNode->openBracePosition = openBracePosition;
        cstNodeMap[node] = cstNode;
    }

    return node;
}

// Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md):
// comprehension ::= `{' clause {clause} (`give' item | doexp) `}'
// clause ::= `for' binding `=' exp `,' exp [`,' exp] {`when' condition}
//          | `for' bindinglist `in' explist {`when' condition}
// Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): `[key] = value` or `[key] op= value`, from the `[`
Parser::ComprehensionKeyedItem Parser::parseComprehensionKeyedItem(CstExprTable::Item& cst, size_t errorsBefore)
{
    ComprehensionKeyedItem item;

    cst.indexerOpenPosition = lexer.current().location.begin;
    MatchLexeme matchBracket = lexer.current();
    nextLexeme();
    item.key = parseExpr();

    if (expectMatchAndConsume(']', matchBracket))
        cst.indexerClosePosition = lexer.previousLocation().begin;

    // While a comprehension is being typed, an error before the editor's `}` already says what's missing
    bool endsAfterError = parseErrors.size() > errorsBefore && lexer.current().type == '}';

    // `[k] += v` accumulates into the key; only operators with a natural starting value are allowed
    if (std::optional<AstExprBinary::Op> op = parseCompoundOp(lexer.current()))
    {
        bool hasStart = *op == AstExprBinary::Add || *op == AstExprBinary::Sub || *op == AstExprBinary::Mul || *op == AstExprBinary::Concat;
        if (!hasStart)
            report(lexer.current().location, "A table comprehension can accumulate with '+=', '-=', '*=' or '..=', not '%s='", toString(*op).c_str());

        item.accumulate = op;
        cst.equalsPosition = lexer.current().location.begin;
        nextLexeme();
    }
    else if (endsAfterError)
    {
        item.value = missingValueHere();
    }
    else if (expectAndConsume('=', "table comprehension item"))
    {
        cst.equalsPosition = lexer.previousLocation().begin;
    }
    else
    {
        // `[k] +` while `+=` is being typed: the missing `=` is the one error
        if (parseBinaryOp(lexer.current()))
            nextLexeme();

        if (valueEnds(lexer.current()))
            item.value = missingValueHere();
    }

    if (!item.value)
        item.value = parseExpr();

    return item;
}

// item ::= exp | `[' exp `]' `=' exp | `[' exp `]' compoundop exp
// A `do` block after the clauses is short for `give do`, so statements don't need `give do ... give`.
// Starts at `for`; `start` and `matchBrace` are the `{`. Builds the loop the comprehension runs (see
// AstExprTableComprehension) and consumes the closing `}`.
const LuwuFeature kTableComprehensionsFeature{"table comprehensions", /* plural= */ true, "LuwuTableComprehensions"};

AstExpr* Parser::parseTableComprehension(const Location& start, const MatchLexeme& matchBrace)
{
    checkLuwuFeature(lexer.current().location, kTableComprehensionsFeature, FFlag::LuwuTableComprehensions);

    struct Clause
    {
        Location forLocation;
        // Numeric clause: `var`, `from`, `to` and `step` (step may be null).
        AstLocal* var = nullptr;
        AstExpr* from = nullptr;
        AstExpr* to = nullptr;
        AstExpr* step = nullptr;
        // Generic clause.
        AstArray<AstLocal*> vars{nullptr, 0};
        AstArray<AstExpr*> values{nullptr, 0};
        bool hasIn = false;
        Location inLocation;
        // The `when` chain: clauses and where it starts. Empty without one.
        AstArray<AstIfClause> when{nullptr, 0};
        Location whenLocation;
        // Destructured loop bindings: the fields the body starts with, and the patterns (see AstStatForIn::destructure).
        std::vector<AstStat*> fields;
        AstArray<AstDestructurePattern*> destructure{nullptr, 0};
        // The loop's CST node, when CST data is stored.
        CstNode* cst = nullptr;
    };

    std::vector<Clause> clauses;
    unsigned int localsBegin = saveLocals();
    AstLocal* table = nullptr;

    // `it` is bound right before the first clause's loop variables, after its source
    auto bindTable = [&](const Location& forLocation)
    {
        if (!clauses.empty())
            return;

        table = pushLocal(Binding(Name(nameIt, forLocation), nullptr, {0, 0}, /* isConst= */ true));
        table->isComprehensionTable = true;
    };
    unsigned int loopDepthBefore = functionStack.back().loopDepth;

    // A `give` in this comprehension never writes to an enclosing comprehension's table
    ComprehensionDoItem* enclosingDoItem = functionStack.back().comprehensionDoItem;
    functionStack.back().comprehensionDoItem = nullptr;

    // While a comprehension is being typed, an error in it is usually followed by the editor's `}`. The parts still
    // missing before that `}` aren't reported on top: `{ for _, v i }` is one error, not three.
    size_t errorsBeforeComprehension = parseErrors.size();
    auto endsAfterError = [&]()
    {
        return parseErrors.size() > errorsBeforeComprehension && lexer.current().type == '}';
    };

    while (lexer.current().type == Lexeme::ReservedFor)
    {
        Clause clause;
        clause.forLocation = lexer.current().location;
        nextLexeme(); // for

        std::vector<std::optional<DestructureTarget>> patterns;
        bool firstIsPattern = loopPatternFollows();
        Binding varname = firstIsPattern ? parseLoopPattern(patterns) : parseBinding();
        if (!firstIsPattern)
            patterns.push_back(std::nullopt);

        if (lexer.current().type == '=')
        {
            if (firstIsPattern)
                report(varname.name.location, "A numeric 'for' clause's variable is a number; only 'for ... in' bindings can be destructured");

            Position equalsPosition = lexer.current().location.begin;
            nextLexeme();
            clause.from = parseExpr();

            bool hasEndComma = expectAndConsume(',', "index range");
            Position endCommaPosition = hasEndComma ? lexer.previousLocation().begin : Position::missing();
            clause.to = parseExpr();

            Position stepCommaPosition = Position::missing();
            if (lexer.current().type == ',')
            {
                stepCommaPosition = lexer.current().location.begin;
                nextLexeme();
                clause.step = parseExpr();
            }

            bindTable(clause.forLocation);
            clause.var = pushLocal(varname);

            if (options.storeCstData)
                clause.cst = allocator.alloc<CstStatFor>(varname.colonPosition, equalsPosition, endCommaPosition, stepCommaPosition);
        }
        else
        {
            TempVector<Binding> names(scratchBinding);
            AstArray<Position> varsCommaPosition;
            names.push_back(varname);

            if (lexer.current().type == ',')
            {
                if (options.storeCstData)
                {
                    Position initialCommaPosition = lexer.current().location.begin;
                    nextLexeme();
                    parseLoopBindings(names, patterns, &varsCommaPosition, &initialCommaPosition);
                }
                else
                {
                    nextLexeme();
                    parseLoopBindings(names, patterns, nullptr, nullptr);
                }
            }

            clause.inLocation = lexer.current().location;
            clause.hasIn = expectAndConsume(Lexeme::ReservedIn, "table comprehension");

            TempVector<AstExpr*> values(scratchExpr);
            TempVector<Position> valuesCommaPositions(scratchPosition);
            parseExprList(values, options.storeCstData ? &valuesCommaPositions : nullptr);
            clause.values = copy(values);

            bindTable(clause.forLocation);
            clause.vars = pushLoopLocals(Location(clause.forLocation, lexer.previousLocation()), values, names, patterns, clause.fields, clause.destructure);

            if (options.storeCstData)
                clause.cst =
                    allocator.alloc<CstStatForIn>(extractAnnotationColonPositions(names), varsCommaPosition, copy(valuesCommaPositions));
        }

        // Everything after the iterator belongs to this clause's loop: `continue` in a `when` skips the element.
        functionStack.back().loopDepth++;

        clause.when = parseLoopWhenChain(clause.whenLocation, /* inComprehension= */ true);

        clauses.push_back(std::move(clause));
    }

    // `give` is contextual here: after an expression list or a `when` condition, a bare name can't continue it
    Location doLocation = lexer.current().location;
    bool giveFollows = lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == "give";
    bool doFollows = lexer.current().type == Lexeme::ReservedDo;
    bool headerEndsAfterError = endsAfterError();

    if (giveFollows)
        nextLexeme();
    else if (!doFollows && !headerEndsAfterError)
        report(lexer.current().location, "Expected 'give' or 'do' when parsing table comprehension, got %s", lexer.current().toString().c_str());

    AstExpr* key = nullptr;
    AstExpr* value = nullptr;
    std::optional<AstExprBinary::Op> accumulate;
    // The item starts at its `give` or `do`, as a statement starts at its keyword
    Location itemStart = giveFollows || doFollows ? doLocation : lexer.current().location;

    CstExprTable::Item cstItem{Position::missing(), Position::missing(), Position::missing(), CstExprTable::Separator::Missing, Position::missing()};

    // `do ...` or `give do ...`, whose `give`s can write keys
    ComprehensionDoItem doItem;
    bool doItemFollows = doFollows || (giveFollows && lexer.current().type == Lexeme::ReservedDo);

    if (doItemFollows)
    {
        doItem.doExprDepth = functionStack.back().doExprDepth + 1;
        functionStack.back().comprehensionDoItem = &doItem;
        value = parseDoExpr();
        functionStack.back().comprehensionDoItem = nullptr;
    }
    else if (lexer.current().type == '[')
    {
        ComprehensionKeyedItem keyed = parseComprehensionKeyedItem(cstItem, errorsBeforeComprehension);
        key = keyed.key;
        value = keyed.value;
        accumulate = keyed.accumulate;
    }
    else if (lexer.current().type == Lexeme::Name && lexer.lookahead().type == '=')
    {
        // `name = v` would write the same key on every iteration.
        report(lexer.current().location, "A table comprehension's item is a value or '[key] = value'; 'name = value' writes one key");
        nextLexeme();
        nextLexeme();
        value = parseExpr();
    }
    else
    {
        value = headerEndsAfterError ? missingValueHere() : parseExpr();
    }

    functionStack.back().loopDepth = loopDepthBefore;
    functionStack.back().comprehensionDoItem = enclosingDoItem;
    restoreLocals(localsBegin);

    Location end = lexer.current().location;

    if (lexer.current().type == ',' || lexer.current().type == ';')
        report(lexer.current().location, "A table comprehension must be the only item in its table");

    if (!expectMatchAndConsume('}', matchBrace))
        end = lexer.previousLocation();

    Location itemLocation(itemStart, value->location);
    AstStatComprehensionItem* item = allocator.alloc<AstStatComprehensionItem>(itemLocation, key, value);
    item->accumulate = accumulate;
    item->hasGive = !doFollows;
    item->givenItems = copy(doItem.givenItems.data(), doItem.givenItems.size());
    item->luwuOnly = true;

    // Build the loops from the innermost clause out.
    AstStat* inner = item;

    for (size_t i = clauses.size(); i-- > 0;)
    {
        const Clause& clause = clauses[i];
        Location loopLocation(clause.forLocation, itemLocation);

        AstStatBlock* body = allocator.alloc<AstStatBlock>(inner->location, copy(&inner, 1), false);

        AstStatIf* guard = nullptr;
        if (clause.when.size != 0)
            body = wrapInWhenGuard(clause.when, clause.whenLocation, body, guard);

        body = prependLoopFields(clause.fields, body);

        if (clause.var)
        {
            AstStatFor* loop = allocator.alloc<AstStatFor>(
                loopLocation, clause.var, clause.from, clause.to, clause.step, body, true, doLocation, clause.forLocation
            );
            loop->whenGuard = guard;
            inner = loop;
        }
        else
        {
            AstStatForIn* loop = allocator.alloc<AstStatForIn>(
                loopLocation, clause.vars, clause.values, body, clause.hasIn, clause.inLocation, true, doLocation, clause.forLocation
            );
            loop->whenGuard = guard;
            loop->destructure = clause.destructure;
            inner = loop;
        }

        inner->luwuOnly = true;

        if (clause.cst)
            cstNodeMap[inner] = clause.cst;
    }

    AstExprTableComprehension* node =
        allocator.alloc<AstExprTableComprehension>(Location(start, end), inner, item, unsigned(clauses.size()));
    node->luwuOnly = true;
    node->it = table;

    // the item's `[`, `]` and `=`, in the table constructor's own CST shape
    if (options.storeCstData)
        cstNodeMap[node] = allocator.alloc<CstExprTable>(copy(&cstItem, 1));
    return node;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the primitive types `is` tests against with `type()`.
// `function` is a keyword token, so it's matched separately (see primitiveTagAt).
static constexpr const char* kPrimitiveTags[] = {
    "string", "number", "integer", "boolean", "buffer", "vector", "table", "thread", "userdata", "object", "class", "trait",
};

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the primitive type `is` names with `name`, if it names one
static const char* primitiveTagNamed(const char* name)
{
    for (const char* tag : kPrimitiveTags)
    {
        if (strcmp(name, tag) == 0)
            return tag;
    }

    return nullptr;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the primitive type `is` names at `lexeme`, if it names one
static std::optional<std::string> primitiveTagAt(const Lexeme& lexeme)
{
    if (lexeme.type == Lexeme::ReservedFunction)
        return "function";

    if (lexeme.type != Lexeme::Name)
        return std::nullopt;

    if (const char* tag = primitiveTagNamed(lexeme.name))
        return tag;

    return std::nullopt;
}

// Luwu builtin classes: the names `typeof` gives objects of the builtin classes, which `is` tests with `typeof()`. Each is
// a tag only while its library is on, so a class value of that name is tested with `class.isinstance` otherwise.
static std::optional<std::string> builtinClassTagNamed(const char* name)
{
    if (FFlag::DebugLuwuBundles && strcmp(name, "bundle") == 0)
        return "bundle";

    static constexpr const char* kCollectionsTags[] = {"vec", "vecdeque", "orderedmap"};
    for (const char* tag : kCollectionsTags)
    {
        if (FFlag::DebugLuwuBuiltinClasses && strcmp(name, tag) == 0)
            return tag;
    }

    // Luwu Text: the collections library has `Text` only with the `u8` integers and Unicode text it's built on
    bool textClass = FFlag::DebugLuwuBuiltinClasses && FFlag::DebugLuwuIntegers && FFlag::DebugLuwuUnicodeText;
    if (textClass && strcmp(name, "text") == 0)
        return "text";

    return std::nullopt;
}

static std::optional<std::string> builtinClassTagAt(const Lexeme& lexeme)
{
    return lexeme.type == Lexeme::Name ? builtinClassTagNamed(lexeme.name) : std::nullopt;
}

// Luwu Integers (rfcs/integers.md): `int`, the type of dynamically-sized integers, which `is` tests with `typeof()` like
// `is integer.dynamic`
static std::optional<std::string> integerTagAt(const Lexeme& lexeme)
{
    if (FFlag::DebugLuwuIntegers && lexeme.type == Lexeme::Name && strcmp(lexeme.name, "int") == 0)
        return "int";

    return std::nullopt;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `is` or `implements`, the keywords that start a pattern
static bool isPatternKeyword(const Lexeme& lexeme)
{
    return lexeme.type == Lexeme::Name && (AstName(lexeme.name) == "is" || AstName(lexeme.name) == "implements");
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): only in Luwu files. In a Luau file `x is` and `match x` still parse as upstream
// (`local a = x is = 1` is two statements there). A Luwu file parses them even with the flag off, so parseMatchExpr and
// parseMatchPatternExpr can say the flag is off instead of the rest of the expression cascading into syntax errors.
bool Parser::matchExpressionsAvailable()
{
    return options.language == Language::Luwu;
}

const LuwuFeature kMatchFeature{"'match' expressions", /* plural= */ true, "DebugLuwuMatchExpressions"};
const LuwuFeature kPatternFeature{"'is' and 'implements' patterns", /* plural= */ true, "DebugLuwuMatchExpressions"};

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): whether a literal a pattern compares with starts here:
// a string, a number, `true` or `false`
bool Parser::literalPatternFollows()
{
    const Lexeme& current = lexer.current();
    return current.type == Lexeme::QuotedString || current.type == Lexeme::RawString || current.type == Lexeme::Number ||
           current.type == Lexeme::ReservedTrue || current.type == Lexeme::ReservedFalse ||
           (current.type == '-' && lexer.lookahead().type == Lexeme::Number);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): whether `next` can start a pattern after an `is` or
// `implements`
static bool startsPattern(const Lexeme& next)
{
    bool literal = next.type == Lexeme::QuotedString || next.type == Lexeme::RawString || next.type == Lexeme::Number ||
                   next.type == Lexeme::ReservedTrue || next.type == Lexeme::ReservedFalse || next.type == '-';
    return literal || next.type == Lexeme::Name || next.type == Lexeme::ReservedNot || next.type == Lexeme::ReservedFunction ||
           next.type == Lexeme::ReservedNil || next.type == '{';
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `is` or `implements` after an operand, followed by a
// name, `not`, `function`, `nil`, a literal, or `{`. Anything else after it (`is = 1`, `is(f)`, `is.x`) is a statement using
// a variable named `is`, which Luau code may have on the same line, so it's never a pattern. Only Luwu files have
// patterns, so `x is "s"` is one there even though `is "s"` would call a function named `is` in Luau.
bool Parser::patternFollows()
{
    if (!matchExpressionsAvailable() || !isPatternKeyword(lexer.current()))
        return false;

    const Lexeme& next = lexer.lookahead();
    // Luwu bundles: `x is .(a, b)` tests for a bundle. `is.(` can't be a field of a variable named `is`. Neither can `is.{`,
    // a table pattern with a `.` it shouldn't have.
    Lexeme::Type afterDot = next.type == '.' ? lexer.lookaheadSecond().type : Lexeme::Eof;
    bool bundlePattern = afterDot == '(' || afterDot == '{';
    // Luwu Integers (rfcs/integers.md): `x is in` is `is int` or `is integer` being typed
    bool typingInteger = next.type == Lexeme::ReservedIn && next.location.begin.line == lexer.current().location.begin.line;
    return bundlePattern || typingInteger || startsPattern(next);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `is` or `implements` and a pattern where a value goes,
// like `Ok(is true)`. A string, a table, or `-` after it is still a call or arithmetic on a variable named `is`.
bool Parser::patternWithoutValueFollows()
{
    if (!patternFollows())
        return false;

    Lexeme::Type next = lexer.lookahead().type;
    return next != Lexeme::QuotedString && next != Lexeme::RawString && next != '{' && next != '-';
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): reports a pattern with no value on its left, then parses
// it as a test of an error expression so the rest of the expression still parses
AstExpr* Parser::parsePatternWithoutValue()
{
    Lexeme keyword = lexer.current();
    const Lexeme& next = lexer.lookahead();
    std::string pattern =
        next.type == Lexeme::Name     ? std::string(next.name)
        : next.type == Lexeme::Number ? std::string(next.data, next.getLength())
                                      : next.toString().substr(1, next.toString().size() - 2);

    AstExpr* missing = reportExprError(
        keyword.location,
        {},
        "Did you mean 'foo %s %s'? The first '%s' operator in a pattern matching chain needs a left operand",
        keyword.name,
        pattern.c_str(),
        keyword.name
    );
    Location insertion(keyword.location.begin, keyword.location.begin);
    addFixToReported(keyword.location, {"Add a left operand", insertion, "foo "});
    return parseMatchPatternExpr(missing, /* subject= */ nullptr, keyword.location, "");
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `x inherits Animal`, written for `x is Animal` or
// `x implements Animal`. Like patternFollows, only in Luwu files and only with a name after it on the same line.
bool Parser::inheritsPatternFollows()
{
    if (!matchExpressionsAvailable() || lexer.current().type != Lexeme::Name)
        return false;

    AstName word(lexer.current().name);
    const Lexeme& next = lexer.lookahead();
    bool nameOnLine = next.type == Lexeme::Name && next.location.begin.line == lexer.current().location.begin.line;
    return nameOnLine && (word == "inherits" || word == "inherit");
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `library.function(args)` on the global `library`, never a local that shadows it
AstExprCall* Parser::makeGlobalCall(AstName library, std::optional<AstName> function, const Location& location, std::initializer_list<AstExpr*> args)
{
    AstExpr* callee = allocator.alloc<AstExprGlobal>(location, library);
    if (function)
        callee = allocator.alloc<AstExprIndexName>(location, callee, *function, location, location.begin, '.');

    AstExprCall* call = allocator.alloc<AstExprCall>(location, callee, copy(args), false, AstArray<AstTypeOrPack>{nullptr, 0}, location);
    call->fromPattern = true;
    return call;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `nil`, `none` or `None`, the values a pattern or
// pattern compares with directly, as itself. `none` is the global, never a local that shadows it. `None` is the global
// holding `none`, but a local named `None` (a user's `class None`) is a class to test against like any other.
std::optional<AstExpr*> Parser::parseNothingValue()
{
    const Lexeme& current = lexer.current();
    if (current.type == Lexeme::ReservedNil)
    {
        Location location = current.location;
        nextLexeme();
        return allocator.alloc<AstExprConstantNil>(location);
    }

    if (current.type != Lexeme::Name)
        return std::nullopt;

    AstName name(current.name);
    AstLocal* const* local = localMap.find(name);
    bool isNoneGlobal = name == nameNone || (name == nameNoneGlobal && !(local && *local));
    if (!isNoneGlobal)
        return std::nullopt;

    Location location = current.location;
    nextLexeme();
    return allocator.alloc<AstExprGlobal>(location, name);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): points `test`'s reads of `from` at `to` instead.
// `test` is one the pattern parser built, so the value is only ever an operand of a comparison, a call or a `not`.
static void retargetTestedValue(AstExpr* test, AstExpr* from, AstExpr* to)
{
    if (AstExprBinary* binary = test->as<AstExprBinary>())
    {
        if (binary->left == from)
            binary->left = to;
        else
            retargetTestedValue(binary->left, from, to);
    }
    else if (AstExprCall* call = test->as<AstExprCall>())
    {
        for (size_t i = 0; i < call->args.size; ++i)
        {
            if (call->args.data[i] == from)
                call->args.data[i] = to;
        }
    }
    else if (AstExprUnary* unary = test->as<AstExprUnary>())
    {
        retargetTestedValue(unary->expr, from, to);
    }
}

// The text of `expr` when it's a name or a chain of fields of one (`result.err`)
static std::optional<std::string> dottedName(AstExpr* expr)
{
    if (AstExprGlobal* global = expr->as<AstExprGlobal>())
        return std::string(global->name.value);
    if (AstExprLocal* local = expr->as<AstExprLocal>())
        return std::string(local->local->name.value);
    if (AstExprIndexName* index = expr->as<AstExprIndexName>(); index && index->op == '.')
    {
        if (std::optional<std::string> base = dottedName(index->expr))
            return *base + "." + index->index.value;
    }
    return std::nullopt;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the rest of `value is <pattern>`, `value is not <pattern>`
// or `value implements <traits>`, from the keyword. A `case` arm's pattern has no `value`: it matches the `match`'s
// `subject`. `written` is `value` as written before the keyword, for messages that suggest a rewrite, or empty when
// there's no value or it isn't a name.
AstExpr* Parser::parseMatchPatternExpr(AstExpr* value, AstLocal* subject, const Location& start, const std::string& written)
{
    // a `case` arm's pattern is inside a `match`, which already said when the feature is off
    if (!subject)
        checkLuwuFeature(lexer.current().location, kPatternFeature, FFlag::DebugLuwuMatchExpressions);
    Pattern pattern = parsePattern(written, /* ofExpression= */ value != nullptr);
    return buildMatchPattern(value, subject, pattern, start);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): whether a pattern written without its `is` starts at
// a place that can also bind a name. A literal, `nil`, `none`, a primitive tag, `int`, and a name with a `.`, `(`, or `{`
// after it start one. So does a `{`, and a bundle pattern after `case`. Any other name binds. A tag before `is`
// (`string is Cat`) is a name that checkPatternName reports.
bool Parser::patternWithoutKeywordFollows()
{
    const Lexeme& current = lexer.current();
    if (current.type == Lexeme::ReservedNil || current.type == '{' || literalPatternFollows())
        return true;

    const Lexeme& next = lexer.lookahead();
    if (primitiveTagAt(current) || integerTagAt(current) || (current.type == Lexeme::Name && AstName(current.name) == nameNone))
        return !isPatternKeyword(next);

    return current.type == Lexeme::Name && !isPatternKeyword(current) && (next.type == '.' || next.type == '(' || next.type == '{');
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a pattern from its `is` or `implements`, or from its
// first alternative when it has neither (patternWithoutKeywordFollows). After `is` come alternatives joined by `|`:
// `nil`, `none`, a literal, a primitive tag, a class, a table pattern, or a bundle pattern. After `implements` come traits
// joined by `|`.
// `subject` is the tested value as written, for messages that suggest a rewrite.
Parser::Pattern Parser::parsePattern(const std::string& subject, bool ofExpression)
{
    Pattern pattern;
    pattern.ofExpression = ofExpression;
    Location start = lexer.current().location;
    if (!patternFollows())
    {
        pattern.keywordLocation = Location(start.begin, start.begin);
        parsePatternAlternatives(pattern, subject);
        pattern.location = Location(start, lexer.previousLocation());
        return pattern;
    }

    pattern.keywordLocation = start;
    pattern.implements = AstName(lexer.current().name) == "implements";
    nextLexeme(); // is / implements

    if (!pattern.implements && lexer.current().type == Lexeme::ReservedNot)
    {
        pattern.negated = true;
        pattern.keywordLocation = Location(start, lexer.current().location);
        nextLexeme();
    }

    parsePatternAlternatives(pattern, subject);
    pattern.location = Location(start, lexer.previousLocation());
    return pattern;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the alternatives of `pattern`, joined by `|`
void Parser::parsePatternAlternatives(Pattern& pattern, const std::string& subject)
{
    // `is not` can't bind, so a rewrite that tests fields doesn't apply
    std::optional<std::string> rewriteSubject;
    if (!pattern.negated)
        rewriteSubject = subject;

    bool implements = pattern.implements;
    do
    {
        pattern.alternatives.push_back(implements ? parseTraitAlternative() : parsePatternAlternative(rewriteSubject));
    } while (patternAlternativeFollows(pattern, implements));
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): skips a `|` and says whether another alternative of
// `pattern` follows it. A keyword before that alternative (`is A | is B`) is reported and skipped too. So is a name
// (`is A | n is B`). Sets `implements` to whether the alternative is a trait.
bool Parser::patternAlternativeFollows(const Pattern& pattern, bool& implements)
{
    while (lexer.current().type == '|')
    {
        Location pipe = lexer.current().location;
        nextLexeme(); // |

        // each alternative nests the pattern's test one level deeper, as a binary operator does. The expression the pattern
        // is part of restores the counter
        incrementRecursionCounter("expression");

        // `n is 1 |` with nothing after it yet: the next line's statement isn't an alternative
        bool bindingFollows = patternBindingKeywordFollows() && lexer.current().location.begin.line == pipe.begin.line;
        bool patternEnds = !bindingFollows && valueEnds(lexer.current());
        if (patternEnds || nextLineStartsStatement(cantFollowValueName))
        {
            report(lexer.previousLocation(), "Expected %s after '|'", pattern.implements ? "a trait" : "a pattern");
            return false;
        }

        implements = pattern.implements;
        bool named = bindingFollows || nameBeforePatternFollows();
        if (named)
            skipNameAfterPipe(pattern, pipe);

        bool keywordFollows = patternFollows() || (isPatternKeyword(lexer.current()) && valueEnds(lexer.lookahead()));
        if (keywordFollows)
        {
            implements = AstName(lexer.current().name) == "implements";
            skipKeywordAfterPipe(pattern, /* reported= */ named);
            return !valueEnds(lexer.current());
        }

        // `| const n` has no alternative after its name, but another `|` can follow
        if (!named)
            return true;
    }
    return false;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): whether a name and then a pattern's keyword start here,
// like `n is Point`. A statement on the next line that uses a variable named `is` (`is = 1`) isn't a pattern.
bool Parser::nameBeforePatternFollows()
{
    const Lexeme& keyword = lexer.lookahead();
    if (lexer.current().type != Lexeme::Name || isPatternKeyword(lexer.current()) || !isPatternKeyword(keyword))
        return false;

    // Luwu bundles: `n is .(a, b)`. A statement on the next line can start with `is.field`.
    Lexeme second = lexer.lookaheadSecond();
    bool bundlePattern = second.type == '.' && keyword.location.begin.line == lexer.current().location.begin.line;
    return bundlePattern || startsPattern(second);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): reports and skips the name in `is A | n is B`. After an
// expression's pattern (`x is A | y is B`) the name is a value, and the `|` was meant as `or`.
void Parser::skipNameAfterPipe(const Pattern& pattern, const Location& pipe)
{
    bool hasKeyword = patternBindingKeywordFollows();
    Name name = hasKeyword ? parsePatternBindingAfterKeyword() : parseName("variable name");
    if (name.name == nameError)
        return;

    bool startsTest = pattern.ofExpression && !hasKeyword;
    if (!pattern.ofExpression && patternBindings.allowed)
        patternBindings.namesAfterPipe.push_back(name);
    if (skippingAlternatives)
        return;

    const char* text = name.name.value;
    if (startsTest)
    {
        // prose: quick fix added
        report(pipe, "Did you mean 'or'? '|' only joins the alternatives of one pattern. '%s %s' starts another test", text, lexer.current().name);
        addEditToReported(pipe, pipe, "or");
    }
    else if (pattern.ofExpression)
    {
        report(name.location, "'%s' can't bind after '|'", text);
    }
    else
    {
        report(name.location, "'%s' can't bind after '|'. Write the name before the first alternative, like '%s is A | B'", text, text);
    }
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): skips the second keyword of `is A | is B`. It's an error
// unless the name before it was `reported`. Removing it is only a fix when the pattern already tests every alternative
// that way.
void Parser::skipKeywordAfterPipe(const Pattern& pattern, bool reported)
{
    Location location = lexer.current().location;
    std::string written = lexer.current().name;
    bool implements = written == "implements";
    nextLexeme(); // is / implements

    bool negated = !implements && lexer.current().type == Lexeme::ReservedNot;
    if (negated)
    {
        written += " not";
        location = Location(location, lexer.current().location);
        nextLexeme(); // not
    }

    if (reported || skippingAlternatives)
        return;

    const char* text = written.c_str();
    bool repeatsTest = !negated && !pattern.negated && implements == pattern.implements;
    if (repeatsTest)
    {
        report(location, "Remove the '%s' after '|'. A pattern takes one '%s' at most, before its first alternative", text, text);
        addEditToReported(location, location, "");
    }
    else if (pattern.ofExpression)
    {
        const char* first = pattern.implements ? "implements" : pattern.negated ? "is not" : "is";
        report(location, "'%s' can't follow '|'. Join two tests with 'or', like 'x %s A or x %s B'", text, first, text);
    }
    else
    {
        report(location, "'%s' can't follow '|'. Write the '%s' test in a separate 'case' or condition", text, text);
    }
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): one trait after `implements`
Parser::PatternAlternative Parser::parseTraitAlternative()
{
    PatternAlternative trait;
    trait.operand = parsePatternClass(/* implements= */ true, std::nullopt);
    trait.isTrait = true;
    trait.location = trait.operand->location;
    return trait;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): parses `target`'s fields or elements, where a binding
// can be tested and a bundle pattern can end in `..`
void Parser::parsePatternFields(DestructureTarget& target)
{
    bool outer = parsingPattern;
    parsingPattern = true;
    parseDestructurePattern(target);
    parsingPattern = outer;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `.{x, y}` or `.(a, b)` after `key`. A table pattern
// tests the value (`pos is { x, y }`) and turns down one of another type. Anywhere else this reads the value's fields.
void Parser::parseNestedPattern(DestructureTarget& target, const Location& key, bool inTablePattern)
{
    if (!inTablePattern)
    {
        parseDestructurePattern(target);
        return;
    }

    if (arrayPatternFollows())
    {
        Location start = lexer.current().location;
        DestructureTarget array;
        size_t errorsBefore = parseErrors.size();
        parseDestructurePattern(array);
        if (parseErrors.size() == errorsBefore)
        {
            Location location(start, lexer.previousLocation());
            std::string name = quotableSource(key, kGlobSubjectLimit);
            report(
                location,
                "Table patterns can't have array patterns. Read an element by its index, like '%s.{ [1] as first }'",
                name.empty() ? "key" : name.c_str()
            );
        }
        return;
    }

    PatternAlternative nested;
    nested.isTable = !positionalPatternFollows();
    nested.destructure = std::make_shared<DestructureTarget>();
    nested.destructure->table = nested.isTable;
    nested.destructure->dotted = nested.isTable;
    nested.destructure->bundle = !nested.isTable;
    Location start = lexer.current().location;
    parsePatternFields(*nested.destructure);
    nested.location = Location(start, lexer.previousLocation());

    Pattern pattern;
    pattern.location = nested.location;
    pattern.keywordLocation = Location(start.begin, start.begin);
    pattern.alternatives.push_back(std::move(nested));
    target.test = std::make_shared<Pattern>(std::move(pattern));

    if (!isPatternKeyword(lexer.current()))
        return;

    // `pos.{ x } is Point`
    Location second = lexer.current().location;
    size_t errorsBefore = parseErrors.size();
    parsePattern("", /* ofExpression= */ false);
    if (parseErrors.size() == errorsBefore)
        report(Location(second, lexer.previousLocation()), "A key takes one pattern, and the '.{...}' before this is one already");
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `= value` after a key of a table pattern written like
// a table (`{ kind = "Join" }`)
void Parser::parseTestWithEquals(const DestructureField& field)
{
    Location equals = lexer.current().location;
    nextLexeme(); // = or ==
    bool inPattern = parsingPattern;
    parsingPattern = false;
    AstExpr* value = parseExpr();
    parsingPattern = inPattern;

    std::string key = quotableSource(field.key.location, kGlobSubjectLimit);
    std::string written = quotableSource(value->location, kGlobSubjectLimit);
    bool isLiteral = value->is<AstExprConstantString>() || value->is<AstExprConstantNumber>() || value->is<AstExprConstantBool>() ||
                     value->is<AstExprConstantNil>();
    bool canBePattern = isLiteral || dottedName(value);
    if (!canBePattern || key.empty() || written.empty())
    {
        report(equals, "Table patterns test a key with 'is' and a type, class, or literal, like 'kind is \"Join\"'");
        return;
    }

    Location location(field.key.location, value->location);
    // prose: quick fix added
    report(location, "Did you mean '%s is %s'? Table patterns test a key with 'is'", key.c_str(), written.c_str());
    addEditToReported(location, Location(equals.begin, value->location.begin), "is ");
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): one alternative of a pattern
Parser::PatternAlternative Parser::parsePatternAlternative(const std::optional<std::string>& subject)
{
    PatternAlternative alternative;
    Location start = lexer.current().location;

    if (dotTableFollows())
    {
        // `is .{ kind }`, destructuring's spelling
        report(start, "Remove the '.': a table pattern is written '{ key is \"value\" }'");
        addEditToReported(start, start, "");
        nextLexeme(); // .
    }
    if (lexer.current().type == '{')
    {
        alternative.isTable = true;
        alternative.destructure = std::make_shared<DestructureTarget>();
        alternative.destructure->table = true;
        parsePatternFields(*alternative.destructure);
        alternative.location = Location(start, lexer.previousLocation());
        return alternative;
    }

    // Luwu bundles: `.(a, b)` is a bundle of exactly two values
    if (positionalPatternFollows())
    {
        alternative.destructure = std::make_shared<DestructureTarget>();
        alternative.destructure->bundle = true;
        parsePatternFields(*alternative.destructure);
        alternative.location = Location(start, lexer.previousLocation());
        return alternative;
    }

    // `x is nil` and `x is none` compare with the value; type() can't tell `none` from other symbols
    if (std::optional<AstExpr*> nothing = parseNothingValue())
    {
        alternative.operand = *nothing;
        alternative.location = (*nothing)->location;
        return alternative;
    }

    if (literalPatternFollows())
    {
        alternative.operand = parseExpr(binaryPriority[AstExprBinary::CompareEq].right);
        alternative.location = alternative.operand->location;
        return alternative;
    }

    std::optional<std::string> tag = primitiveTagAt(lexer.current());
    // Luwu Integers (rfcs/integers.md): `is integer.u8` names a mode of the `integer` library, not the `integer` tag
    if (tag && *tag == "integer" && lexer.lookahead().type == '.')
        tag = std::nullopt;

    // Luwu builtin classes: `is bundle` and `is vec` test what `typeof` names an object of a builtin class, and `is int`
    // what it names a dynamically-sized integer
    std::optional<std::string> builtinClass = tag ? std::nullopt : builtinClassTagAt(lexer.current());
    if (!tag && !builtinClass)
        builtinClass = integerTagAt(lexer.current());
    if (tag || builtinClass)
    {
        alternative.tag = tag ? tag : builtinClass;
        alternative.tagIsTypeof = builtinClass.has_value();
        alternative.location = lexer.current().location;
        nextLexeme();

        // `is vector {x, y, z}`: a vector's components are fields
        if (*alternative.tag == "vector" && lexer.current().type == '{')
        {
            alternative.destructure = std::make_shared<DestructureTarget>();
            parsePatternFields(*alternative.destructure);
            alternative.location = Location(alternative.location, lexer.previousLocation());
        }
        return alternative;
    }

    alternative.operand = parsePatternClass(/* implements= */ false, subject);
    alternative.isClass = true;
    parseClassPatternFields(alternative);
    alternative.location = Location(start, lexer.previousLocation());
    return alternative;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the class or trait in a pattern, a name or a dotted
// path (`geometry.Point`). It's never an expression: in `x is Cat(name)` the `(` starts a pattern, not a call.
// `implements` says which keyword it follows, for messages. With `subject`, a mistake's message can suggest a rewrite
// that starts with it.
AstExpr* Parser::parsePatternClass(bool implements, const std::optional<std::string>& subject)
{
    if (lexer.current().type != Lexeme::Name)
    {
        Location location = lexer.current().location;
        // `in` is `int` or `integer` being typed, so it's taken with the error instead of starting another statement
        bool typingInteger = lexer.current().type == Lexeme::ReservedIn;
        if (valueEnds(lexer.current()) || typingInteger)
        {
            const char* expected = implements ? "a trait after 'implements'" : "a type, class or literal after 'is'";
            report(location, "Expected %s, got %s", expected, lexer.current().toString().c_str());
            if (typingInteger)
                nextLexeme();
            return allocator.alloc<AstExprError>(location, copy<AstExpr*>({}), unsigned(parseErrors.size() - 1));
        }

        // an expression here is still parsed, so the code after it doesn't report its leftovers
        AstExpr* written = parseExpr(binaryPriority[AstExprBinary::CompareEq].right);
        Location writtenLocation(location, written->location);
        report(
            writtenLocation,
            "Expected this to be an '%s' pattern but got a complex expression. Use %s for a dynamic check",
            implements ? "implements" : "is",
            implements ? "class.implements" : "class.isinstance"
        );
        return allocator.alloc<AstExprError>(writtenLocation, copy({written}), unsigned(parseErrors.size() - 1));
    }

    Location start = lexer.current().location;
    AstExpr* path = parseNameExpr("class name");
    unsigned int oldRecursionCount = recursionCounter;
    // a `.` with no name after it (`x is kinds.` while typing) is reported once, as in an expression
    while (lexer.current().type == '.' && lexer.lookahead().type != '(' && lexer.lookahead().type != '{')
    {
        Position opPosition = lexer.current().location.begin;
        nextLexeme();
        Name index = parseIndexName(nullptr, opPosition);
        path = allocator.alloc<AstExprIndexName>(Location(start, index.location), path, index.name, index.location, opPosition, '.');
        // each name nests the path one level deeper in the AST, as in parsePrimaryExpr
        incrementRecursionCounter("expression");
    }
    recursionCounter = oldRecursionCount;

    // `Box<string>` is reported and its arguments skipped, so the test after it is still `is Box`
    if (lexer.current().type == '<' && lexer.current().location.begin.line == path->location.end.line)
        reportPatternTypeArguments(path, subject);

    return path;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a pattern after `is` that has generic arguments
static const char* const kPatternTypeArgumentsError = "Patterns cannot have generic parameters (types are erased at runtime)";

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `<string>` after the class in `x is Box<string>`.
// Types are erased at runtime, so a pattern can't test a generic argument. With `subject`, the message suggests testing
// the fields the arguments type instead: `x is Box(inner is string)`.
void Parser::reportPatternTypeArguments(AstExpr* cls, const std::optional<std::string>& subject)
{
    Location start = lexer.current().location;
    AstArray<AstTypeOrPack> arguments = parseTypeParams();
    Location location(start, lexer.previousLocation());

    if (!subject)
    {
        report(location, "%s", kPatternTypeArgumentsError);
        return;
    }

    std::optional<std::string> fieldTests = fieldTestsForTypeArguments(cls, arguments);
    if (!fieldTests)
    {
        report(location, "%s; try an 'is' test on a binding instead", kPatternTypeArgumentsError);
        return;
    }

    std::string tested = subject->empty() ? "is" : *subject + " is";
    report(location, "%s; try an 'is' test on a binding instead: '%s %s'", kPatternTypeArgumentsError, tested.c_str(), fieldTests->c_str());
    if (patternBindings.allowed)
        addEditToReported(location, Location(cls->location, location), *fieldTests);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the class or trait declared in this module that `cls`
// names, if any
AstStatClass* Parser::patternClassDeclaration(AstExpr* cls)
{
    AstLocal* local = nullptr;
    AstName name;
    if (AstExprGlobal* global = cls->as<AstExprGlobal>())
    {
        name = global->name;
    }
    else if (AstExprLocal* expr = cls->as<AstExprLocal>())
    {
        local = expr->local;
        name = local->name;
    }

    AstStatClass** declaration = name.value ? classesWithinModule.find(name) : nullptr;
    if (!declaration || (local && (*declaration)->name != local))
        return nullptr;
    return *declaration;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the pattern that tests for the generic argument a field
// annotated `annotation` gets, when `annotation` is one of `declaration`'s generics and the argument is a type `is` can
// test (a primitive, `nil` or a class in this module)
std::optional<std::string> Parser::typeArgumentPattern(
    AstStatClass* declaration,
    const AstArray<AstTypeOrPack>& arguments,
    AstType* annotation
)
{
    AstTypeReference* generic = annotation ? annotation->as<AstTypeReference>() : nullptr;
    if (!generic || generic->prefix || generic->hasParameterList)
        return std::nullopt;

    for (size_t i = 0; i < declaration->generics.size && i < arguments.size; ++i)
    {
        if (declaration->generics.data[i]->name != generic->name)
            continue;

        AstType* argumentType = arguments.data[i].type;
        AstTypeReference* argument = argumentType ? argumentType->as<AstTypeReference>() : nullptr;
        if (!argument || argument->prefix || argument->hasParameterList)
            return std::nullopt;

        AstStatClass** argumentClass = classesWithinModule.find(argument->name);
        bool isClass = argumentClass && !(*argumentClass)->isTrait;
        bool testable = isClass || argument->name == "nil" || primitiveTagNamed(argument->name.value);
        if (!testable)
            return std::nullopt;
        return std::string(argument->name.value);
    }

    return std::nullopt;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `Box(inner is string)` for `Box<string>`, testing each
// field of a class in this module that's typed by one of its generics. A primary constructor's fields are tested by
// position, with `_` for the others, and a class without one is tested by name (`Box {inner is string}`). nullopt when
// no field's argument is a type `is` can test.
std::optional<std::string> Parser::fieldTestsForTypeArguments(AstExpr* cls, const AstArray<AstTypeOrPack>& arguments)
{
    AstStatClass* declaration = patternClassDeclaration(cls);
    std::optional<std::string> written = dottedName(cls);
    if (!declaration || declaration->isTrait || !written)
        return std::nullopt;

    std::vector<std::string> tests;
    if (AstClassPrimaryConstructor* constructor = declaration->primaryConstructor)
    {
        for (size_t i = 0; i < constructor->args.size; ++i)
        {
            AstLocal* parameter = constructor->args.data[i];
            std::optional<std::string> test = typeArgumentPattern(declaration, arguments, parameter->annotation);
            tests.push_back(test ? std::string(parameter->name.value) + " is " + *test : "_");
        }

        // `_` after the last test is left out
        while (!tests.empty() && tests.back() == "_")
            tests.pop_back();
        if (tests.empty())
            return std::nullopt;
        return *written + "(" + join(tests, ", ") + ")";
    }

    for (const AstClassMember& member : declaration->members)
    {
        const AstClassProperty* field = member.get_if<AstClassProperty>();
        if (!field)
            continue;
        if (std::optional<std::string> test = typeArgumentPattern(declaration, arguments, field->ty))
            tests.push_back(std::string(field->name.value) + " is " + *test);
    }

    if (tests.empty())
        return std::nullopt;
    return *written + " {" + join(tests, ", ") + "}";
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the fields or elements after a class in a pattern, if
// any: `Cat(name, age)` binds by position and `Pod {x, y}` by name. `Cat.(name)` is destructuring's spelling, which is
// reported and parsed as `Cat(name)`.
void Parser::parseClassPatternFields(PatternAlternative& alternative)
{
    const Lexeme& current = lexer.current();
    Lexeme::Type next = lexer.lookahead().type;
    bool dotted = current.type == '.' && (next == '(' || next == '{');
    // a `(` on the next line starts a statement, as it does after any other expression
    bool positional = current.type == '(' && current.location.begin.line == alternative.operand->location.end.line;
    if (!dotted && !positional && current.type != '{')
        return;

    if (dotted)
    {
        std::string written = dottedName(alternative.operand).value_or("Class");
        const char* form = next == '(' ? "(...)" : " {...}";
        report(current.location, "Remove the '.': a pattern after 'is' is written '%s%s'", written.c_str(), form);
        addEditToReported(current.location, current.location, "");
    }

    alternative.destructure = std::make_shared<DestructureTarget>();
    parsePatternFields(*alternative.destructure);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `.(a, b)`, `Cat(name)` or `Pod {x}`, for messages
static const char* patternForm(bool bundle, bool positional)
{
    if (bundle)
        return ".(...)";
    return positional ? "(...)" : "{...}";
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a pattern's fields or elements in a condition it isn't
// the whole of, with the pattern's form
static const char* const kMisplacedPatternBindingsError =
    "A '%s' after an 'is' pattern binds names only when the pattern is the whole condition; join other conditions with 'when'";

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a pattern's fields or elements outside any condition,
// with the pattern's form
static const char* const kPatternBindingsOutsideConditionError =
    "Can't bind names here: an 'is' pattern's '%s' binds only as the condition of an 'if', 'while', 'when' or 'case'";

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the first alternative of `pattern` that binds names, or
// nullptr when none does. `is not Cat(name)` can't bind: it's reported and gives nullptr too, and its bindings are
// ignored, so it still tests the value.
const Parser::PatternAlternative* Parser::bindingAlternative(const Pattern& pattern)
{
    const PatternAlternative* binding = nullptr;
    if (pattern.implements)
        return nullptr;

    for (const PatternAlternative& alternative : pattern.alternatives)
    {
        if (alternative.destructure && !binding)
            binding = &alternative;
    }

    if (!binding)
        return nullptr;

    if (pattern.negated)
    {
        const DestructureTarget& target = *binding->destructure;
        const char* kind = target.positional ? "elements" : "fields";
        if (target.table)
            report(binding->location, "'is not' can't bind the keys of a table pattern. Test a key without binding it with 'as _', like 'kind as _'");
        else
            report(binding->location, "'is not' has no %s to bind; remove the '%s'", kind, patternForm(target.bundle, target.positional));
        if (binding->operand)
            addEditToReported(binding->location, Location(binding->operand->location.end, binding->location.end), "");
        return nullptr;
    }

    return binding;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `value` matched against `pattern`, or in a `case` arm
// (no `value`), the match's `subject`. The node carries what the pattern means as plain code (makePatternCheck) for
// the type checker, which reads a `case` arm's subject where the arm starts. A pattern that binds (a class with fields
// or elements, or a bundle) also makes the clauses that bind its names (bindPattern).
AstExpr* Parser::buildMatchPattern(AstExpr* value, AstLocal* subject, const Pattern& pattern, const Location& start)
{
    if (testsWithoutBinding(pattern))
        return makeFieldTestPattern(value, subject, pattern, start);

    if (const PatternAlternative* binding = bindingAlternative(pattern))
        return bindPattern(value, subject, pattern, *binding, Location(start, pattern.location));

    return makeMatchPattern(value, subject, pattern, start);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `value` (or `subject`) matched against `pattern` without
// binding anything
AstExprMatchPattern* Parser::makeMatchPattern(AstExpr* value, AstLocal* subject, const Pattern& pattern, const Location& start)
{
    AstExpr* matched = value ? value : readLocal(start, subject);
    AstExpr* checked = makePatternCheck(matched, pattern, start);

    Location location(start, pattern.location);
    AstExprMatchPattern* node = allocator.alloc<AstExprMatchPattern>(
        location, value, subject, pattern.keywordLocation, pattern.negated, pattern.implements, patternAlternatives(pattern)
    );
    node->checked = checked;
    node->implicit = pattern.implicit;
    return node;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): does `pattern` have fields or elements that bind no
// names (`x is Box(is string)`, `x is .(_, _)`)? It's then a plain test, valid wherever a value is.
bool Parser::testsWithoutBinding(const Pattern& pattern)
{
    if (pattern.implements)
        return false;

    bool hasFields = false;
    std::vector<PatternBinding> names;
    for (const PatternAlternative& alternative : pattern.alternatives)
    {
        if (!alternative.destructure)
            continue;
        hasFields = true;
        collectBoundNames(*alternative.destructure, names);
    }
    return hasFields && names.empty();
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `value` (or `subject`) matched against a pattern whose
// fields bind nothing (testsWithoutBinding). The compiler tests the fields from the alternatives, reading the value
// once. The type checker reads `checked`, the same tests as plain code, which reads a value that isn't a local into a
// hidden one first.
AstExprMatchPattern* Parser::makeFieldTestPattern(AstExpr* value, AstLocal* subject, const Pattern& pattern, const Location& start)
{
    Location location(start, pattern.location);
    AstExprMatchPattern* node = allocator.alloc<AstExprMatchPattern>(
        location, value, subject, pattern.keywordLocation, pattern.negated, pattern.implements, patternAlternatives(pattern)
    );
    addSourceFields(node, pattern, {});

    unsigned int localsBegin = saveLocals();
    AstStatLocal* declaration = nullptr;
    AstLocal* tested = subject;
    if (AstExprLocal* local = value ? value->as<AstExprLocal>() : nullptr)
        tested = local->local;
    else if (value)
        tested = hideTestedValue(value, declaration);

    AstExpr* test = patternCondition(readLocal(location, tested), pattern, location);

    restoreLocals(localsBegin);
    node->checked = declareBefore(declaration, test, location);
    return node;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `pattern`'s alternatives as the AST stores them
AstArray<AstPatternAlternative> Parser::patternAlternatives(const Pattern& pattern)
{
    std::vector<AstPatternAlternative> alternatives;
    for (const PatternAlternative& parsed : pattern.alternatives)
    {
        AstPatternAlternative alternative;
        alternative.location = parsed.location;
        alternative.operand = parsed.operand;
        if (parsed.tag)
        {
            alternative.kind = AstPatternAlternative::Tag;
            alternative.tag = names.getOrAdd(parsed.tag->c_str());
            alternative.tagIsTypeof = parsed.tagIsTypeof;
        }
        else if (parsed.isTrait)
        {
            alternative.kind = AstPatternAlternative::Trait;
        }
        else if (parsed.isClass)
        {
            alternative.kind = AstPatternAlternative::Class;
        }
        else if (parsed.destructure && parsed.destructure->bundle)
        {
            alternative.kind = AstPatternAlternative::Bundle;
            alternative.openEnded = parsed.destructure->openEnded;
        }
        else if (parsed.isTable)
        {
            alternative.kind = AstPatternAlternative::Table;
            alternative.dotted = parsed.destructure->dotted;
        }
        alternatives.push_back(alternative);
    }
    return copy(alternatives.data(), alternatives.size());
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the test of `value` that `pattern` describes, without
// any bindings. `x is 1 | string | Point` is `x == 1 or type(x) == "string" or class.isinstance(x, Point)`, parsed as
// that so narrowing and the compiler's fused class checks apply as they do to the written-out tests. `is not` negates
// each alternative and joins them with `and`. `x implements A | B` is
// `class.implements(x, A) or class.implements(x, B)`.
AstExpr* Parser::makePatternCheck(AstExpr* value, const Pattern& pattern, const Location& start)
{
    LUAU_ASSERT(!pattern.alternatives.empty());

    AstExpr* test = makeAlternativeTest(value, pattern.alternatives.front(), pattern.negated, start);
    if (pattern.alternatives.size() == 1)
        return test;

    // Each alternative reads the value. Only a local, a table pattern's key, or a constant can be read again: anything
    // else is read once into a hidden local.
    bool isTableKey = isPatternRead(value);
    bool readOnce = isTableKey || value->is<AstExprLocal>() || value->is<AstExprConstantString>() || value->is<AstExprConstantNumber>() ||
                    value->is<AstExprConstantBool>() || value->is<AstExprConstantNil>();
    unsigned int localsBegin = saveLocals();
    AstStatLocal* declaration = nullptr;
    AstExpr* tested = value;
    if (!readOnce)
    {
        AstLocal* hidden = hideTestedValue(value, declaration);
        tested = allocator.alloc<AstExprLocal>(value->location, hidden, /* upvalue= */ false);
        retargetTestedValue(test, value, tested);
    }

    AstExprBinary::Op join = pattern.negated ? AstExprBinary::And : AstExprBinary::Or;
    for (size_t i = 1; i < pattern.alternatives.size(); ++i)
    {
        const PatternAlternative& alternative = pattern.alternatives[i];
        AstExpr* operand = isTableKey ? readAgain(value, value->location) : tested;
        AstExpr* next = makeAlternativeTest(operand, alternative, pattern.negated, alternative.location);
        test = allocator.alloc<AstExprBinary>(Location(test->location, next->location), join, test, next);
    }

    restoreLocals(localsBegin);
    return declareBefore(declaration, test, start);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a read of `local` that the code doesn't spell out, such as
// a `case` arm's read of the subject. A subject declared outside the function being parsed is an upvalue, which the compiler
// reads with GETUPVAL.
AstExprLocal* Parser::readLocal(const Location& location, AstLocal* local)
{
    return allocator.alloc<AstExprLocal>(location, local, local->functionDepth != functionStack.size() - 1);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a hidden local holding `value`, for a test that reads the
// value more than once. Its declaration goes to `declaration`, and the caller restores the locals.
AstLocal* Parser::hideTestedValue(AstExpr* value, AstStatLocal*& declaration)
{
    Binding binding(Name(nameMatched, value->location));
    binding.isConst = true;
    AstLocal* hidden = pushLocal(binding);
    declaration = allocator.alloc<AstStatLocal>(value->location, copy({hidden}), copy({value}), std::nullopt, true);
    return hidden;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `test` as a `do` expression that runs `declaration`
// first, or `test` itself when there's no declaration
AstExpr* Parser::declareBefore(AstStatLocal* declaration, AstExpr* test, const Location& start)
{
    if (!declaration)
        return test;

    Location location(start, test->location);
    AstStatGive* give = allocator.alloc<AstStatGive>(test->location, test);
    AstExprDo* node = allocator.alloc<AstExprDo>(location, allocator.alloc<AstStatBlock>(location, copy<AstStat*>({declaration, give})));
    node->luwuOnly = true;
    node->fromPattern = true;
    return node;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the test of one alternative, without its bindings:
// `value == 1`, `type(value) == "string"`, `class.isinstance(value, Point)`, `class.implements(value, Named)`,
// `type(value) == "table"` for a table pattern, or for a bundle pattern
// `typeof(value) == "bundle" and #value == 2`. `negated` gives the `is not` test. The type checker
// narrows `class.isinstance(value, LIMIT)` like `==` when `LIMIT` holds something other than a class. Without classes,
// a name is checked as `==`.
AstExpr* Parser::makeAlternativeTest(AstExpr* value, const PatternAlternative& alternative, bool negated, const Location& start)
{
    AstExprBinary::Op compare = negated ? AstExprBinary::CompareNe : AstExprBinary::CompareEq;
    Location location(start, alternative.location);

    if (alternative.tag || alternative.isTable)
    {
        AstName function = alternative.tagIsTypeof ? nameTypeof : nameType;
        std::string tag = alternative.tag.value_or("table");
        AstExpr* typeName = allocator.alloc<AstExprConstantString>(location, copy(tag), AstExprConstantString::QuoteStyle::Unquoted);
        AstExpr* typeOf = makeGlobalCall(function, std::nullopt, location, {value});
        AstExprBinary* test = allocator.alloc<AstExprBinary>(location, compare, typeOf, typeName);
        test->fromTablePattern = alternative.isTable;
        return test;
    }

    AstExpr* test = nullptr;
    if (alternative.isTrait)
    {
        test = makeGlobalCall(nameClass, nameImplements, location, {value, useOperand(alternative.operand)});
    }
    else if (alternative.isClass && FFlag::LuwuClasses)
    {
        test = makeGlobalCall(nameClass, nameIsinstance, location, {value, useOperand(alternative.operand)});
    }
    else if (alternative.destructure && alternative.destructure->bundle)
    {
        AstExpr* bundleName =
            allocator.alloc<AstExprConstantString>(location, copy(std::string("bundle")), AstExprConstantString::QuoteStyle::Unquoted);
        AstExpr* typeOf = makeGlobalCall(nameTypeof, std::nullopt, location, {value});
        test = allocator.alloc<AstExprBinary>(location, AstExprBinary::CompareEq, typeOf, bundleName);

        // the size reads the value again, and only a local or a table pattern's key can be read twice. Anything else
        // already reported an error.
        if (value->is<AstExprLocal>() || isPatternRead(value))
        {
            const DestructureTarget& target = *alternative.destructure;
            AstExpr* again = readAgain(value, value->location);
            AstExpr* size = allocator.alloc<AstExprUnary>(location, AstExprUnary::Op::Len, again);
            AstExpr* count = allocator.alloc<AstExprConstantNumber>(location, double(target.fields.size()));
            AstExprBinary::Op atLeast = target.openEnded ? AstExprBinary::CompareGe : AstExprBinary::CompareEq;
            AstExprBinary* sized = allocator.alloc<AstExprBinary>(location, atLeast, size, count);
            sized->fromBundlePattern = true;
            test = allocator.alloc<AstExprBinary>(location, AstExprBinary::And, test, sized);
        }
    }
    else
    {
        return allocator.alloc<AstExprBinary>(location, compare, value, useOperand(alternative.operand));
    }

    return negated ? allocator.alloc<AstExprUnary>(location, AstExprUnary::Op::Not, test) : test;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `value is Cat(name, age)`, `value is Pod {x, y}` or
// `value is .(a, b)`: matches `value` (or in a `case` arm, `subject`) and binds for the branch the pattern guards, as
// `const .{fields} = value` would after it. The bindings go to patternBindings for the condition's parser to add as
// clauses (appendConditionClauses), so they only exist where the pattern is a whole condition. Unlike an `if const`
// binding, a field binds whatever its value, `false` and `nil` included: the pattern tests the class, not the fields.
//
// The pattern's node is the condition's clause. The hidden local holding a value that isn't a local, the names and the
// patterns nested in fields are clauses the pattern makes (AstIfClause::fromPattern).
AstExpr* Parser::bindPattern(AstExpr* value, AstLocal* subject, const Pattern& pattern, const PatternAlternative& binding, const Location& location)
{
    const char* form = patternForm(binding.destructure->bundle, binding.destructure->positional);
    if (!patternBindings.allowed || patternBindings.bindings)
    {
        const char* error = patternBindings.allowed ? kMisplacedPatternBindingsError : kPatternBindingsOutsideConditionError;
        report(location, error, form);
        return makeMatchPattern(value, subject, pattern, location);
    }

    // The value is read more than once, so anything but a local is read into a hidden local first
    std::vector<AstStat*> statements;
    AstLocal* tested = subject;
    AstLocal* hidden = nullptr;
    if (AstExprLocal* local = value ? value->as<AstExprLocal>() : nullptr)
    {
        tested = local->local;
    }
    else if (value)
    {
        DestructureTarget target;
        target.patternLocation = binding.destructure->patternLocation;
        desugarDestructuring(target, value, value->location, value->location, /* isConst= */ true, statements);
        tested = hidden = statements.front()->as<AstStatLocal>()->vars.data[0];
    }

    AstExprMatchPattern* node = appendPatternTest(pattern, tested, statements, location);
    node->value = value;
    // the compiler reads a hidden local's value from it, and a local's or the subject's as usual
    node->subject = value ? hidden : subject;

    // The statements are the clauses: a pattern is an AstStatExpr, and a binding a `const`
    AstStatLocal* first = nullptr;
    std::vector<AstIfClause> clauses;
    for (AstStat* statement : statements)
    {
        AstIfClause clause;
        clause.fromPattern = true;
        if (AstStatExpr* matches = statement->as<AstStatExpr>())
        {
            clause.expr = matches->expr;
            clause.fromPattern = matches->expr != node;
            clauses.push_back(clause);
            continue;
        }

        AstStatLocal* declaration = statement->as<AstStatLocal>();
        LUAU_ASSERT(declaration && declaration->vars.size == 1 && declaration->values.size == 1);

        declaration->luwuOnly = true;
        if (!first)
            first = declaration;
        else
            declaration->destructuredFrom = first;

        clause.declaration = declaration;
        clause.local = declaration->vars.data[0];
        clause.expr = declaration->values.data[0];
        clause.tested = false;
        clauses.push_back(clause);
    }

    patternBindings.bindings = PatternBindings{node, location, form, std::move(clauses)};
    return node;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `local` matched against `pattern`, appended to `out` as an
// AstStatExpr of its node, then one `const` per name the pattern binds, with the pattern of any binding that has one
// right after it (`Box { inner is Some(value) }`). The statements stand for the clauses of a condition (bindPattern).
// `tested` says the condition of the table pattern around it has the test already (testedByTable).
AstExprMatchPattern* Parser::appendPatternTest(
    const Pattern& pattern,
    AstLocal* local,
    std::vector<AstStat*>& out,
    const Location& location,
    bool tested
)
{
    bool testsFields = pattern.negated && testsWithoutBinding(pattern);
    const PatternAlternative* binding = testsFields ? nullptr : bindingAlternative(pattern);
    if (!binding)
    {
        AstExprMatchPattern* node = testsFields ? makeFieldTestPattern(/* value= */ nullptr, local, pattern, location)
                                                : makeMatchPattern(/* value= */ nullptr, local, pattern, location);
        if (tested)
            node->checked = allocator.alloc<AstExprConstantBool>(location, true);
        out.push_back(allocator.alloc<AstStatExpr>(location, node));
        return node;
    }

    if (pattern.alternatives.size() > 1)
        return appendAlternativesTest(pattern, local, out, location);

    AstExpr* value = readLocal(location, local);
    AstExprMatchPattern* node = allocator.alloc<AstExprMatchPattern>(
        location, nullptr, local, pattern.keywordLocation, /* negated= */ false, /* implements= */ false, patternAlternatives(pattern)
    );
    node->checked = tested ? allocator.alloc<AstExprConstantBool>(location, true)
                           : alternativeCondition(value, *binding, location, FieldTests::OfTableKeys);
    node->nestedPatternsAreClauses = true;
    out.push_back(allocator.alloc<AstStatExpr>(location, node));

    const DestructureTarget& target = *binding->destructure;
    node->alternatives.data[0].fields = allocator.alloc<AstDestructurePattern>(desugarDestructureFields(target, local, /* isConst= */ true, out));

    if (target.rest)
    {
        Location restLocation = target.rest->location;
        AstExpr* read = makeBundleRest(readLocal(restLocation, local), target.fields.size(), restLocation);
        AstLocal* rest = pushLocal(Binding(*target.rest, /* annotation= */ nullptr, Position{0, 0}, !target.restIsMutable));
        rest->hasPatternKeyword = target.restHasKeyword;
        out.push_back(allocator.alloc<AstStatLocal>(restLocation, copy({rest}), copy({read}), std::nullopt, !target.restIsMutable));
        node->alternatives.data[0].rest = rest;
    }

    return node;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `.. as rest` after `count` elements, which is
// `bundle.sub(bundle, count + 1) :: .(...unknown)`: the values after the elements, as a bundle
AstExpr* Parser::makeBundleRest(AstExpr* bundle, size_t count, const Location& location)
{
    AstExpr* read = readAgain(bundle, location);
    AstExpr* after = allocator.alloc<AstExprConstantNumber>(location, double(count + 1));
    AstExpr* values = makeGlobalCall(nameBundle, nameBundleSub, location, {read, after});
    AstType* unknown = allocator.alloc<AstTypeReference>(location, std::nullopt, nameUnknown, std::nullopt, location);
    AstTypePack* positions = allocator.alloc<AstTypePackVariadic>(location, unknown);
    AstTypeReference* anyBundle =
        allocator.alloc<AstTypeReference>(location, nameBundle, nameBigBundle, location, location, true, copy<AstTypeOrPack>({{nullptr, positions}}));
    anyBundle->fromDotPositional = true;
    return allocator.alloc<AstExprTypeAssertion>(location, values, anyBundle);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a pattern's class or literal for the plain code it
// means: the node as written the first time, so the type checker types what tools see, and a copy every time after
AstExpr* Parser::useOperand(AstExpr* operand)
{
    if (usedPatternOperands.contains(operand))
        return cloneOperand(operand);

    usedPatternOperands.insert(operand);
    return operand;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a copy of a pattern's class or literal, for a pattern
// whose alternatives are tested more than once. Anything else is the expression itself.
AstExpr* Parser::cloneOperand(AstExpr* operand)
{
    // Luwu Nested Declarations (rfcs/nested-declarations.md): a copied name can be a nested declaration's too
    if (AstExprGlobal* global = operand->as<AstExprGlobal>())
    {
        AstExprGlobal* copied = allocator.alloc<AstExprGlobal>(global->location, global->name);
        if (!global->writtenAsSelf)
            recordBodyName(copied, global->name, nullptr);
        return copied;
    }
    if (AstExprLocal* local = operand->as<AstExprLocal>())
    {
        // resolveBodyNames may replace this node with an AstExprGlobal
        AstExprLocal* copied = new (allocator.allocate(sizeof(AstExprGlobal))) AstExprLocal(local->location, local->local, local->upvalue);
        recordBodyName(copied, local->local->name, local->local);
        return copied;
    }
    if (AstExprIndexName* index = operand->as<AstExprIndexName>())
    {
        AstExpr* object = cloneOperand(index->expr);
        return allocator.alloc<AstExprIndexName>(index->location, object, index->index, index->indexLocation, index->opPosition, index->op);
    }
    if (AstExprConstantString* string = operand->as<AstExprConstantString>())
        return allocator.alloc<AstExprConstantString>(string->location, string->value, string->quoteStyle);
    if (AstExprConstantNumber* number = operand->as<AstExprConstantNumber>())
        return allocator.alloc<AstExprConstantNumber>(number->location, number->value, number->parseResult);
    if (AstExprConstantBool* boolean = operand->as<AstExprConstantBool>())
        return allocator.alloc<AstExprConstantBool>(boolean->location, boolean->value);
    if (operand->is<AstExprConstantNil>())
        return allocator.alloc<AstExprConstantNil>(operand->location);
    if (AstExprUnary* unary = operand->as<AstExprUnary>())
        return allocator.alloc<AstExprUnary>(unary->location, unary->op, cloneOperand(unary->expr));
    return operand;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): whether the type checker can refine what the key of
// `field` holds through a read of it (`value.kind`). Tests of such a key read the key itself. Only a table pattern's
// key can be read that way, and only when it's a name or a string.
bool Parser::canRefineKey(const DestructureTarget& target, const DestructureField& field)
{
    return target.table && (!field.keyExpr || field.keyExpr->is<AstExprConstantString>());
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): whether the test of `field` is part of the condition
// of the table pattern `target`. That condition refines the whole table: `type(value) == "table" and value.kind ==
// "Join"`. Other tests are separate clauses after the one that declares the tested field. A test with several
// alternatives that bind is a separate clause too: its keys can need locals (appendPatternKeys).
bool Parser::testedByTable(const DestructureTarget& target, const DestructureField& field)
{
    const std::shared_ptr<Pattern>& test = field.target.test;
    if (!test || !canRefineKey(target, field))
        return false;

    bool hasOneAlternative = test->alternatives.size() == 1;
    if (hasOneAlternative || test->implements || test->negated)
        return true;

    for (const PatternAlternative& alternative : test->alternatives)
    {
        if (alternative.destructure)
            return false;
    }
    return true;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): marks `read`, a read of `field`'s key, as the First or
// Again (AstPatternRead)
template<typename IndexNode>
IndexNode* Parser::markKeyRead(IndexNode* read, const DestructureField& field)
{
    read->patternRead = field.keyRead ? AstPatternRead::Again : AstPatternRead::First;
    field.keyRead = true;
    return read;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `value.key` for a key that canRefineKey
AstExpr* Parser::readTableKey(AstExpr* value, const DestructureField& field)
{
    Location location = field.key.location;
    if (field.keyExpr)
        return markKeyRead(allocator.alloc<AstExprIndexExpr>(location, value, useOperand(field.keyExpr)), field);
    return markKeyRead(allocator.alloc<AstExprIndexName>(location, value, field.key.name, location, location.begin, '.'), field);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): whether `value` is a read built by readTableKey
bool Parser::isPatternRead(AstExpr* value)
{
    if (AstExprIndexName* index = value->as<AstExprIndexName>())
        return index->patternRead != AstPatternRead::None;
    AstExprIndexExpr* index = value->as<AstExprIndexExpr>();
    return index && index->patternRead != AstPatternRead::None;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): another read of `value`. It's a local, or a key that
// readTableKey read from one.
AstExpr* Parser::readAgain(AstExpr* value, const Location& location)
{
    if (AstExprLocal* local = value->as<AstExprLocal>())
        return readLocal(location, local->local);

    LUAU_ASSERT(isPatternRead(value));
    if (AstExprIndexName* index = value->as<AstExprIndexName>())
    {
        AstExpr* object = readAgain(index->expr, location);
        AstExprIndexName* read =
            allocator.alloc<AstExprIndexName>(index->location, object, index->index, index->indexLocation, index->opPosition, index->op);
        read->patternRead = AstPatternRead::Again;
        return read;
    }

    AstExprIndexExpr* index = value->as<AstExprIndexExpr>();
    AstExprIndexExpr* read = allocator.alloc<AstExprIndexExpr>(index->location, readAgain(index->expr, location), cloneOperand(index->index));
    read->patternRead = AstPatternRead::Again;
    return read;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `do const field = <value's field i>; give body(field)`.
// A field is read into a hidden local before it's tested, so the test narrows a local, which every test can.
AstExpr* Parser::withField(AstExpr* value, const DestructureTarget& target, size_t i, const Location& location, const FieldBody& body)
{
    const DestructureField& field = target.fields[i];
    AstExpr* object = readAgain(value, location);
    AstExpr* read = nullptr;
    if (target.positional || target.array || field.keyIsPosition)
    {
        double position = double(i + 1);
        // The location of a position that isn't written in the source is empty
        Location positionLocation{location.end, 0};
        if (AstExprConstantNumber* number = field.keyExpr ? field.keyExpr->as<AstExprConstantNumber>() : nullptr)
        {
            position = number->value;
            positionLocation = number->location;
        }
        AstExpr* index = allocator.alloc<AstExprConstantNumber>(positionLocation, position);
        AstExprIndexExpr* element = allocator.alloc<AstExprIndexExpr>(location, object, index);
        element->positional = !target.array;
        read = element;
    }
    else if (field.keyExpr)
    {
        AstLocal** key = patternKeyLocals.find(field.keyExpr);
        AstExpr* index = key ? readLocal(location, *key) : cloneOperand(field.keyExpr);
        AstExprIndexExpr* element = allocator.alloc<AstExprIndexExpr>(location, object, index);
        read = target.table ? markKeyRead(element, field) : element;
    }
    else
    {
        read = allocator.alloc<AstExprIndexName>(location, object, field.key.name, location, location.begin, '.');
    }

    AstLocal* hidden = allocator.alloc<AstLocal>(
        nameDestructured, location, /* shadow= */ nullptr, functionStack.size() - 1, functionStack.back().loopDepth, /* annotation= */ nullptr, true
    );
    AstStatLocal* declaration = allocator.alloc<AstStatLocal>(location, copy({hidden}), copy({read}), std::nullopt, true);
    declaration->luwuOnly = true;
    AstExpr* result = body(hidden);
    AstStatGive* give = allocator.alloc<AstStatGive>(result->location, result);
    AstExprDo* node = allocator.alloc<AstExprDo>(location, allocator.alloc<AstStatBlock>(location, copy<AstStat*>({declaration, give})));
    node->luwuOnly = true;
    node->fromPattern = true;
    return node;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `value` matches `pattern`, its fields' tests included.
// `value` has to be a local or a table pattern's key (readTableKey) because later tests read it again.
AstExpr* Parser::patternCondition(AstExpr* value, const Pattern& pattern, const Location& location, FieldTests tests)
{
    bool hasFields = false;
    for (const PatternAlternative& alternative : pattern.alternatives)
        hasFields = hasFields || alternative.destructure;

    if (pattern.implements || (pattern.negated && !hasFields))
        return makePatternCheck(value, pattern, location);

    AstExpr* test = nullptr;
    for (const PatternAlternative& alternative : pattern.alternatives)
    {
        AstExpr* tested = test ? readAgain(value, location) : value;
        AstExpr* next = alternativeCondition(tested, alternative, location, tests);
        test = test ? allocator.alloc<AstExprBinary>(location, AstExprBinary::Or, test, next) : next;
    }

    if (pattern.negated)
        return allocator.alloc<AstExprUnary>(location, AstExprUnary::Op::Not, allocator.alloc<AstExprGroup>(location, test));
    return test;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `value` matches `alternative`, its fields' tests included
AstExpr* Parser::alternativeCondition(AstExpr* value, const PatternAlternative& alternative, const Location& location, FieldTests tests)
{
    AstExpr* test = makeAlternativeTest(value, alternative, /* negated= */ false, location);
    if (!alternative.destructure)
        return test;

    // in parentheses, so `(A and fields) or B` isn't read as the `a and b or c` idiom
    if (AstExpr* fields = fieldsCondition(value, *alternative.destructure, location, tests))
        test = allocator.alloc<AstExprGroup>(location, allocator.alloc<AstExprBinary>(location, AstExprBinary::And, test, fields));
    return test;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the tests of `target`'s fields, read from `value`, joined
// by `and`, or nullptr when no field is tested
AstExpr* Parser::fieldsCondition(AstExpr* value, const DestructureTarget& target, const Location& location, FieldTests tests)
{
    AstExpr* test = nullptr;
    for (size_t i = 0; i < target.fields.size(); ++i)
    {
        const DestructureTarget& field = target.fields[i].target;
        bool hasTest = field.test || fieldsHaveTests(field);
        bool isClause = tests == FieldTests::OfTableKeys && !testedByTable(target, target.fields[i]);
        if (!hasTest || isClause)
            continue;

        AstExpr* next = nullptr;
        if (field.test && canRefineKey(target, target.fields[i]))
        {
            AstExpr* key = readTableKey(readAgain(value, location), target.fields[i]);
            next = patternCondition(key, *field.test, location, tests);
        }
        else
        {
            next = withField(
                value,
                target,
                i,
                location,
                [&](AstLocal* local) -> AstExpr*
                {
                    AstExpr* tested = field.test ? patternCondition(readLocal(location, local), *field.test, location) : nullptr;
                    AstExpr* inner = fieldsCondition(readLocal(location, local), field, location, FieldTests::All);
                    if (tested && inner)
                        return allocator.alloc<AstExprBinary>(location, AstExprBinary::And, tested, inner);
                    return tested ? tested : inner;
                }
            );
        }
        test = test ? allocator.alloc<AstExprBinary>(location, AstExprBinary::And, test, next) : next;
    }
    return test;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): whether a field of `target`, at any depth, is tested
bool Parser::fieldsHaveTests(const DestructureTarget& target)
{
    for (const DestructureField& field : target.fields)
    {
        if (field.target.test || fieldsHaveTests(field.target))
            return true;
    }
    return false;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): whether `target` binds `name`, at any depth
bool Parser::targetBinds(const DestructureTarget& target, AstName name)
{
    if (target.rest && target.rest->name == name)
        return true;
    for (const DestructureField& field : target.fields)
    {
        if (fieldBinds(field.target, name))
            return true;
    }
    return false;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): whether the field `field` binds `name`: as its name, in
// its fields or in its test
bool Parser::fieldBinds(const DestructureTarget& field, AstName name)
{
    return (field.name && field.name->name == name) || targetBinds(field, name) || (field.test && patternBinds(*field.test, name));
}

bool Parser::patternBinds(const Pattern& pattern, AstName name)
{
    for (const PatternAlternative& alternative : pattern.alternatives)
    {
        if (alternative.destructure && targetBinds(*alternative.destructure, name))
            return true;
    }
    return false;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `error("unreachable")`, the `else` of an if-else
// expression whose other branches cover every value that can reach it. Its type is `never`.
AstExpr* Parser::makeUnreachable(const Location& location)
{
    AstArray<char> message = copy(std::string("unreachable"));
    AstExpr* text = allocator.alloc<AstExprConstantString>(location, message, AstExprConstantString::QuoteStyle::QuotedSimple);
    return makeGlobalCall(nameErrorFunction, std::nullopt, location, {text});
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the value `pattern` binds to `name`, once `local` is
// known to match it: an if-else expression over its alternatives, in order. An alternative that matched gives the value
// it binds, or `nil` when it doesn't bind `name`. The test of each alternative is repeated so that it narrows what the
// value is read from; the last `else` can't run, and is `error(...)` so its type is `never`.
AstExpr* Parser::patternValue(AstExpr* value, const Pattern& pattern, AstName name, const Location& location)
{
    AstExpr* chain = makeUnreachable(location);

    for (size_t i = pattern.alternatives.size(); i > 0; --i)
    {
        const PatternAlternative& alternative = pattern.alternatives[i - 1];
        bool binds = alternative.destructure && targetBinds(*alternative.destructure, name);
        AstExpr* bound = binds ? targetValue(value, *alternative.destructure, name, location) : allocator.alloc<AstExprConstantNil>(location);
        AstExpr* condition = alternativeCondition(readAgain(value, location), alternative, location, FieldTests::All);
        chain = allocator.alloc<AstExprIfElse>(location, condition, true, bound, true, chain, location, location, location);
    }
    return chain;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the value `target`, read from `value`, binds to `name`
AstExpr* Parser::targetValue(AstExpr* value, const DestructureTarget& target, AstName name, const Location& location)
{
    if (target.rest && target.rest->name == name)
        return makeBundleRest(value, target.fields.size(), location);

    for (size_t i = 0; i < target.fields.size(); ++i)
    {
        const DestructureTarget& field = target.fields[i].target;
        bool direct = field.name && field.name->name == name;
        bool inTest = field.test && patternBinds(*field.test, name);
        bool binds = direct || inTest || targetBinds(field, name);
        if (!binds)
            continue;

        if (canRefineKey(target, target.fields[i]))
        {
            // the test of the alternative around it narrows the key
            AstExpr* key = readTableKey(readAgain(value, location), target.fields[i]);
            return inTest && !direct ? patternValue(key, *field.test, name, location) : key;
        }

        return withField(
            value,
            target,
            i,
            location,
            [&](AstLocal* local) -> AstExpr*
            {
                AstExpr* read = readLocal(location, local);
                if (direct && field.test)
                {
                    // the field's test narrows it: `if <test> then field else error(...)`
                    AstExpr* condition = patternCondition(readLocal(location, local), *field.test, location);
                    return allocator.alloc<AstExprIfElse>(location, condition, true, read, true, makeUnreachable(location), location, location, location);
                }
                if (direct)
                    return read;
                if (inTest)
                    return patternValue(read, *field.test, name, location);
                return targetValue(read, field, name, location);
            }
        );
    }

    LUAU_ASSERT(!"targetValue called for a name the target doesn't bind");
    return allocator.alloc<AstExprConstantNil>(location);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the clauses of a pattern whose alternatives bind
// (`Cat {name} | Dog {name}`): the test of every alternative joined by `or`, then one `const` per name, in the order the
// names are first written. A name that the alternative that matched doesn't bind is `nil`.
AstExprMatchPattern* Parser::appendAlternativesTest(const Pattern& pattern, AstLocal* local, std::vector<AstStat*>& out, const Location& location)
{
    std::vector<PatternBinding> bindings;
    for (const PatternAlternative& alternative : pattern.alternatives)
    {
        if (alternative.destructure)
            collectBoundNames(*alternative.destructure, bindings);
    }
    std::vector<Name> names;
    for (const PatternBinding& binding : bindings)
        names.push_back(binding.name);

    // The test and the value of every name read the fields again, so each key they can't copy is read once, before the test
    for (const PatternAlternative& alternative : pattern.alternatives)
    {
        if (alternative.destructure)
            appendPatternKeys(*alternative.destructure, names, out);
    }

    AstExprMatchPattern* node = allocator.alloc<AstExprMatchPattern>(
        location, nullptr, local, pattern.keywordLocation, /* negated= */ false, /* implements= */ false, patternAlternatives(pattern)
    );
    node->checked = patternCondition(readLocal(location, local), pattern, location);
    out.push_back(allocator.alloc<AstStatExpr>(location, node));

    std::vector<AstLocal*> bound;
    for (const PatternBinding& binding : bindings)
    {
        AstExpr* value = patternValue(readLocal(location, local), pattern, binding.name.name, location);
        AstLocal* name = pushLocal(Binding(binding.name, /* annotation= */ nullptr, Position{0, 0}, !binding.isMutable));
        name->hasPatternKeyword = binding.hasKeyword;
        out.push_back(allocator.alloc<AstStatLocal>(binding.name.location, copy({name}), copy({value}), std::nullopt, !binding.isMutable));
        bound.push_back(name);
    }
    node->bound = copy(bound.data(), bound.size());
    addSourceFields(node, pattern, bound);
    return node;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): sets the fields of each of `node`'s alternatives to what
// `pattern` has, as written. `bound` holds the locals of the names it binds.
void Parser::addSourceFields(AstExprMatchPattern* node, const Pattern& pattern, const std::vector<AstLocal*>& bound)
{
    for (size_t i = 0; i < pattern.alternatives.size(); ++i)
    {
        const DestructureTarget* target = pattern.alternatives[i].destructure.get();
        if (!target)
            continue;

        AstPatternAlternative& alternative = node->alternatives.data[i];
        alternative.fields = allocator.alloc<AstDestructurePattern>(sourceDestructurePattern(*target, bound));
        for (AstLocal* local : bound)
        {
            if (target->rest && local->name == target->rest->name)
                alternative.rest = local;
        }
    }
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a hidden `const` for each key of `target`'s fields, at any
// depth, that a clause reads and cloneOperand can't copy (`[f()]`, `[do ... give k]`). withField reads the field through it.
void Parser::appendPatternKeys(const DestructureTarget& target, const std::vector<Name>& names, std::vector<AstStat*>& out)
{
    bool byPosition = target.positional || target.array;
    for (const DestructureField& field : target.fields)
    {
        bool binds = false;
        for (const Name& name : names)
            binds = binds || fieldBinds(field.target, name.name);
        bool tested = field.target.test || fieldsHaveTests(field.target);
        bool copyable = canRefineKey(target, field) || !field.keyExpr || cloneOperand(field.keyExpr) != field.keyExpr;

        if ((binds || tested) && !copyable && !byPosition && !field.keyIsPosition)
        {
            Location location = field.keyExpr->location;
            AstLocal* key = allocator.alloc<AstLocal>(
                nameDestructured, location, /* shadow= */ nullptr, functionStack.size() - 1, functionStack.back().loopDepth, nullptr, true
            );
            AstStatLocal* declaration = allocator.alloc<AstStatLocal>(location, copy({key}), copy({field.keyExpr}), std::nullopt, true);
            declaration->luwuOnly = true;
            out.push_back(declaration);
            patternKeyLocals[field.keyExpr] = key;
        }

        appendPatternKeys(field.target, names, out);
        if (!field.target.test)
            continue;

        for (const PatternAlternative& alternative : field.target.test->alternatives)
        {
            if (alternative.destructure)
                appendPatternKeys(*alternative.destructure, names, out);
        }
    }
}


// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `target` as written, in a pattern whose alternatives
// each bind some of the names `bound` holds. Nothing reads its values: the alternatives' bindings come from the locals.
AstDestructurePattern Parser::sourceDestructurePattern(const DestructureTarget& target, const std::vector<AstLocal*>& bound)
{
    AstDestructurePattern pattern;
    pattern.location = target.patternLocation;
    pattern.closed = target.closed;
    pattern.positional = target.positional;
    pattern.array = target.array;
    pattern.placeholder = target.placeholder;

    for (AstLocal* local : bound)
    {
        if (target.name && local->name == target.name->name)
            pattern.local = local;
    }
    if (!pattern.local)
    {
        Location location = target.patternLocation.value_or(target.name ? target.name->location : Location());
        pattern.local = allocator.alloc<AstLocal>(
            nameDestructured, location, /* shadow= */ nullptr, functionStack.size() - 1, functionStack.back().loopDepth, nullptr, true
        );
    }

    TempVector<AstDestructureField> fields(scratchDestructureField);
    for (const DestructureField& field : target.fields)
    {
        AstDestructurePattern inner = sourceDestructurePattern(field.target, bound);
        AstDestructureField source{field.key.name, field.key.location, field.asLocation, inner, field.keyExpr, field.keyIsPosition};

        // the clauses read any other key through a copy
        if (AstLocal** key = field.keyExpr ? patternKeyLocals.find(field.keyExpr) : nullptr)
            source.keyLocal = *key;

        fields.push_back(source);
    }
    pattern.fields = copy(fields);

    if (target.test)
        pattern.test = sourcePattern(*target.test, pattern.local, bound);
    return pattern;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `pattern` nested in a field of a pattern with several
// alternatives, as written. It has no plain-code meaning of its own: the alternatives' test covers it.
AstExprMatchPattern* Parser::sourcePattern(const Pattern& pattern, AstLocal* local, const std::vector<AstLocal*>& bound)
{
    AstExprMatchPattern* node = allocator.alloc<AstExprMatchPattern>(
        pattern.location, nullptr, local, pattern.keywordLocation, pattern.negated, pattern.implements, patternAlternatives(pattern)
    );
    node->implicit = pattern.implicit;
    addSourceFields(node, pattern, bound);
    return node;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): appends each name `target` binds to `names`, once.
// Alternatives share one binding per name. It's mutable when any of them writes `local`.
void Parser::collectBoundNames(const DestructureTarget& target, std::vector<PatternBinding>& names)
{
    auto add = [&](const Name& name, bool hasKeyword, bool isMutable)
    {
        for (PatternBinding& seen : names)
        {
            if (seen.name.name == name.name)
            {
                seen.hasKeyword = seen.hasKeyword || hasKeyword;
                seen.isMutable = seen.isMutable || isMutable;
                return;
            }
        }
        names.push_back(PatternBinding{name, hasKeyword, isMutable});
    };

    for (const DestructureField& field : target.fields)
    {
        const DestructureTarget& inner = field.target;
        if (inner.name)
            add(*inner.name, inner.hasKeyword, inner.isMutable);
        collectBoundNames(inner, names);
        if (inner.test)
        {
            for (const PatternAlternative& alternative : inner.test->alternatives)
            {
                if (alternative.destructure)
                    collectBoundNames(*alternative.destructure, names);
            }
        }
    }
    if (target.rest)
        add(*target.rest, target.restHasKeyword, target.restIsMutable);
}

// Luwu try expressions: the source of a tested value or class for a message, `...` when it's more than a name or a call
// of one
static std::string describeTestOperand(AstExpr* expr)
{
    if (AstExprCall* call = expr->as<AstExprCall>())
    {
        if (std::optional<std::string> callee = dottedName(call->func))
            return *callee + "(...)";
    }
    return dottedName(expr).value_or("...");
}

// Luwu try expressions: `if try f() is Ok(x) then`, where `try` takes the whole test, so the test isn't the condition
// and can't bind. The fix is parentheses around the `try`.
void Parser::reportTryAroundPattern(AstExprTry* tryExpr, const PatternBindings& bindings)
{
    // the names the pattern binds, in order, and where the first one is written
    std::string names;
    std::optional<Location> firstName;
    for (const AstIfClause& clause : bindings.clauses)
    {
        // a hidden local holds the tested value or a field that a pattern only tests (`_`)
        bool bindsName = clause.declaration && clause.local && clause.local->name != nameDestructured;
        if (!bindsName)
            continue;

        names += (names.empty() ? "" : ", ") + std::string(clause.local->name.value);
        firstName = firstName ? firstName : clause.local->location;
    }

    // the fields as written (`(content)`, `{kind, path}`, `.(a, b)`)
    std::string_view form = bindings.form;
    bool named = form == "{...}";
    std::string fields = std::string(named ? "{" : "(") + names + (named ? "}" : ")");
    if (form == ".(...)")
        fields = "." + fields;

    // The pattern as written (`Ok(content)`, `Err {kind, path}`, `Error.NotFound(path)`, `.(a, b)`). Every alternative
    // but the one that binds is shown as `...`.
    AstExprMatchPattern* match = bindings.test->as<AstExprMatchPattern>();
    std::string pattern;
    bool bound = false;
    for (const AstPatternAlternative& alternative : match ? match->alternatives : AstArray<AstPatternAlternative>{nullptr, 0})
    {
        pattern += pattern.empty() ? "" : " | ";
        bool binds = !bound && firstName && alternative.location.encloses(*firstName);
        if (!binds)
        {
            pattern += "...";
            continue;
        }

        bound = true;
        std::string head;
        if (alternative.kind == AstPatternAlternative::Tag)
            head = alternative.tag.value;
        else if (alternative.operand)
            head = describeTestOperand(alternative.operand);
        pattern += head + (named && !head.empty() ? " " : "") + fields;
    }
    if (!bound)
        pattern = fields;

    std::string value = match && match->value ? describeTestOperand(match->value) : "...";

    report(
        tryExpr->location,
        "Put the 'try' in parentheses: '(try %s) is %s'. Without them, 'try' takes the whole test",
        value.c_str(),
        pattern.c_str()
    );
    if (match && match->value)
    {
        Location tried(tryExpr->location.begin, match->value->location.end);
        addEditToReported(tryExpr->location, tried, "(" + sourceAt(tried) + ")");
    }
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): lets the condition about to be parsed bind with a pattern after `is`. Returns the
// enclosing condition's state, for appendConditionClauses to put back.
Parser::PatternBindingsFrame Parser::allowPatternBindings()
{
    PatternBindingsFrame outer = std::move(patternBindings);
    patternBindings = PatternBindingsFrame{};
    patternBindings.allowed = true;
    return outer;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): appends `condition` to `chain`, as the clauses its pattern binds when it has
// one (see bindPattern), and puts back the enclosing condition's state
void Parser::appendConditionClauses(
    std::vector<AstIfClause>& chain,
    AstExpr* condition,
    const std::optional<Location>& whenLocation,
    PatternBindingsFrame outer
)
{
    std::optional<PatternBindings> bindings = std::move(patternBindings.bindings);
    std::vector<Name> namesAfterPipe = std::move(patternBindings.namesAfterPipe);
    patternBindings = std::move(outer);

    AstIfClause plain;
    plain.expr = condition;
    plain.whenLocation = whenLocation;

    if (!bindings)
    {
        chain.push_back(plain);
        declareNamesAfterPipe(chain, namesAfterPipe);
        return;
    }

    if (bindings->test == condition)
    {
        // the `when` goes with the pattern, the clause written in the source
        for (AstIfClause& clause : bindings->clauses)
        {
            if (clause.expr == bindings->test)
                clause.whenLocation = whenLocation;
        }
        chain.insert(chain.end(), bindings->clauses.begin(), bindings->clauses.end());
        declareNamesAfterPipe(chain, namesAfterPipe);
        return;
    }

    // The names are already in scope, so their declarations stay, ahead of the condition that holds the test
    AstExprTry* tryExpr = condition->as<AstExprTry>();
    bool tryTakesTest = tryExpr && tryExpr->expr == bindings->test;
    if (tryTakesTest)
        reportTryAroundPattern(tryExpr, *bindings);
    else
        report(bindings->location, kMisplacedPatternBindingsError, bindings->form);
    size_t firstAdded = chain.size();
    for (AstIfClause clause : bindings->clauses)
    {
        if (!clause.declaration)
            continue;

        // Luwu try expressions: the names read a value `try` wrapped, so they'd only add errors to the one above. The
        // value as written is still checked through the hidden local's declaration.
        if (tryTakesTest)
        {
            AstExpr* value = clause.declaration->values.data[0];
            bool hidden = clause.local && clause.local->name == nameDestructured;
            AstArray<AstExpr*> checked = hidden ? copy({value}) : AstArray<AstExpr*>{nullptr, 0};
            AstExpr* error = allocator.alloc<AstExprError>(value->location, checked, unsigned(parseErrors.size() - 1));
            clause.declaration->values.data[0] = error;
            clause.expr = error;
        }
        chain.push_back(clause);
    }
    plain.whenLocation.reset();
    chain.push_back(plain);
    chain[firstAdded].whenLocation = whenLocation;

    // The names were read from a value that nothing narrowed. Checking those reads would add type errors to the one above.
    AstExprMatchPattern* test = bindings->test->as<AstExprMatchPattern>();
    for (size_t i = firstAdded; i + 1 < chain.size(); i++)
    {
        AstExpr*& read = chain[i].declaration->values.data[0];
        bool isTestedValue = test && read == test->value;
        if (isTestedValue || read->is<AstExprError>())
            continue;

        read = allocator.alloc<AstExprError>(read->location, AstArray<AstExpr*>{nullptr, 0}, unsigned(parseErrors.size() - 1));
        chain[i].expr = read;
    }
    declareNamesAfterPipe(chain, namesAfterPipe);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): whether `lexeme`, a `case` after a `match` subject,
// starts an arm rather than a statement using a variable named `case` (`case = 1`, `case(x)`, `case.x`)
static bool caseStartsArm(const Lexeme& next, const Lexeme& second)
{
    // Single-character tokens are their character, which isn't a named Lexeme::Type
    switch (int(next.type))
    {
    case '.':
        // Luwu bundles: `case .(a, b)` is a bundle pattern missing its `is`; `case.(` can't be a field. `case .{` is a
        // table pattern with a `.` it shouldn't have.
        return second.type == '(' || second.type == '{';
    case '=':
    case '(':
    case '[':
    case ':':
    case ',':
        return false;
    default:
        return true;
    }
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `match` starting an expression or a statement, which is
// decided by an arm following the value it tests. Line breaks don't matter. `const which = match x or return` is valid
// Luau (a global `match`, then a statement on the same line), and so is the same code split over two lines; neither has
// an arm.
//
// The look-ahead scans to the first token at bracket depth 0 that starts a line after the subject's first token. A
// `case` there (or on the subject's lines), or a `when` there, is an arm, as is a `when` on the subject's lines after a
// subject that can't be an argument of a call to `match` (`match three when`, not `match(s) when`, which is a call and
// a `when` chain's condition). A lone `c`, `ca`, `cas`, `w`, `wh`, or `whe` on its line is also an arm: it is the first
// arm still being typed, and can't be a Luau statement.
bool Parser::matchExpressionFollows()
{
    const Lexeme& current = lexer.current();
    if (!matchExpressionsAvailable() || current.type != Lexeme::Name || AstName(current.name) != "match")
        return false;

    // a subject can't start with these; `match.find(s)` and `match:x()` stay indexing and calls
    Lexeme::Type afterMatch = lexer.lookahead().type;
    // Luwu Destructuring (rfcs/destructuring.md): `match .(a, b)` and `match .{x}` start with a `.`
    Lexeme::Type afterDot = lexer.lookaheadSecond().type;
    bool dotValue = afterMatch == '.' && (afterDot == '(' || afterDot == '{');
    if ((afterMatch == '.' && !dotValue) || afterMatch == ':' || afterMatch == '=')
        return false;

    // Whether `match` can only be followed by this as the keyword: `match x` is neither a call nor an operation on `match`.
    // `when`, `is`, and `implements` can follow a value named `match`.
    bool subjectIsNoArgument = dotValue || afterMatch == Lexeme::Number || afterMatch == Lexeme::ReservedTrue || afterMatch == Lexeme::ReservedFalse ||
                               afterMatch == Lexeme::ReservedNil || afterMatch == Lexeme::ReservedLocal || afterMatch == '#';
    if (afterMatch == Lexeme::Name)
    {
        AstName subjectName = AstName(lexer.lookahead().name);
        subjectIsNoArgument = subjectName != "when" && subjectName != "is" && subjectName != "implements";
    }

    // Lexer can't be assigned, so jumping to a recorded bracket close constructs the probe again
    std::optional<Lexer> probe(lexer);
    auto advance = [&probe]() -> const Lexeme&
    {
        const Lexeme* next = &probe->next();
        while (next->type == Lexeme::Comment || next->type == Lexeme::BlockComment)
            next = &probe->next();
        return *next;
    };

    unsigned int previousLine = current.location.end.line;
    bool subjectStarted = false;
    unsigned int depth = 0;
    // the offset after each open bracket, to record where it closes
    std::vector<unsigned int> openOffsets;
    for (const Lexeme* token = &advance(); token->type != Lexeme::Eof; token = &advance())
    {
        bool isCase = token->type == Lexeme::Name && AstName(token->name) == "case";
        if (depth == 0 && subjectStarted && isCase)
            return caseStartsArm(probe->lookahead(), probe->lookaheadSecond());

        bool isWhen = token->type == Lexeme::Name && AstName(token->name) == "when";
        if (depth == 0 && subjectStarted && isWhen && subjectIsNoArgument && token->location.begin.line == previousLine)
            return caseStartsArm(probe->lookahead(), probe->lookaheadSecond());

        if (depth == 0 && subjectStarted && token->location.begin.line > previousLine)
        {
            std::string_view name = token->type == Lexeme::Name ? token->name : "";

            // an arm with no `case`, `when <condition> then <value>`
            if (name == "when")
                return true;

            bool typingArm = std::string_view("case").substr(0, name.size()) == name || std::string_view("when").substr(0, name.size()) == name;
            if (name.empty() || name.size() >= 4 || !typingArm)
                return false;

            unsigned int line = token->location.end.line;
            const Lexeme& after = advance();
            return after.type == Lexeme::Eof || after.location.begin.line > line;
        }

        if (token->type == '(' || token->type == '[' || token->type == '{')
        {
            auto closed = probedBracketCloses.find(probe->getOffset());
            if (closed != probedBracketCloses.end())
            {
                probe.emplace(closed->second);
                token = &probe->current();
            }
            else
            {
                openOffsets.push_back(probe->getOffset());
                depth++;
            }
        }
        else if ((token->type == ')' || token->type == ']' || token->type == '}') && depth > 0)
        {
            probedBracketCloses.emplace(openOffsets.back(), *probe);
            openOffsets.pop_back();
            depth--;
        }

        subjectStarted = true;
        previousLine = token->location.end.line;
    }

    return false;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `match` starting a statement, before its arms are written.
// In valid Luau a statement starting with the name `match` assigns, indexes or calls it, so `match` followed on the same
// line by anything else (`match const n =`, `match x`) is a `match` statement being typed.
bool Parser::matchStatementFollows()
{
    const Lexeme& current = lexer.current();
    if (!matchExpressionsAvailable() || current.type != Lexeme::Name || AstName(current.name) != "match")
        return false;

    const Lexeme& next = lexer.lookahead();
    if (next.location.begin.line != current.location.end.line || next.type == Lexeme::Eof)
        return false;

    // Luwu Destructuring (rfcs/destructuring.md): `match .(a, b)` and `match .{x}` start with a `.`
    Lexeme::Type afterDot = lexer.lookaheadSecond().type;
    if (next.type == '.')
        return afterDot == '(' || afterDot == '{';

    switch (int(next.type))
    {
    case '=':
    case ':':
    case '(':
    case '[':
    case '{':
    case ',':
    case ';':
    case Lexeme::QuotedString:
    case Lexeme::RawString:
    case Lexeme::InterpStringBegin:
    case Lexeme::InterpStringSimple:
        return false;
    default:
        return true;
    }
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `case` or `when` opening an arm. Like `case`, a `when`
// followed by `=`, `.`, `:`, `[` or `,` is a name, so a statement in an arm's block can still assign to one.
bool Parser::matchArmFollows()
{
    const Lexeme& current = lexer.current();
    if (current.type != Lexeme::Name)
        return false;

    AstName keyword(current.name);
    if (keyword == "case")
        return caseStartsArm(lexer.lookahead(), lexer.lookaheadSecond());

    if (keyword != "when")
        return false;

    Lexeme::Type next = lexer.lookahead().type;
    return next != '=' && next != '.' && next != ':' && next != '[' && next != ',';
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `match [const name =] value`, after `match`. A local is
// tested as itself, so each arm narrows it. Anything else is evaluated once into the subject's local: the header's name,
// or a hidden one. The caller restores the locals after the arms.
// Luwu try expressions: `tried` is the `try` expression of `try e case ...`, already parsed, which is the subject
AstMatchSubject Parser::parseMatchSubject(const Location& start, AstExprTry* tried, AstExpr* okSubject)
{
    // `match const name = value` names the subject for every arm; otherwise it gets a name nothing can read
    bool given = tried || okSubject;
    bool named = !given && (lexer.current().type == Lexeme::ReservedLocal || ifBindingFollows());
    bool isConst = lexer.current().type != Lexeme::ReservedLocal;
    std::optional<Location> keywordLocation;
    std::optional<Location> equalsLocation;
    Binding binding(Name(nameMatched, lexer.current().location));

    if (named)
    {
        keywordLocation = lexer.current().location;
        nextLexeme(); // local / const
        binding = parseBinding(isConst);
        if (lexer.current().type == '=')
            equalsLocation = lexer.current().location;
        expectAndConsume('=', "match subject");
    }

    AstMatchSubject subject;
    subject.value = tried;
    subject.tried = tried;
    if (tried)
        tried->hasArms = true;
    if (okSubject)
        subject.value = okSubject;
    if (!subject.value)
    {
        std::optional<unsigned int> outerSubject = matchSubjectBracketDepth;
        matchSubjectBracketDepth = openBracketDepth;
        subject.value = parseExpr();
        matchSubjectBracketDepth = outerSubject;
    }

    // Luwu ok operators: the arms of `x ? case ...` test a value that isn't ok, so they get a local of their own that only
    // holds such values, even when `x` is a local
    if (AstExprLocal* local = subject.value->as<AstExprLocal>(); local && !named && !okSubject)
    {
        subject.local = local->local;
        return subject;
    }

    if (!named)
        binding.name.location = subject.value->location;
    binding.isConst = true;

    subject.local = pushLocal(binding);
    subject.declaration =
        allocator.alloc<AstStatLocal>(Location(start, subject.value->location), copy({subject.local}), copy({subject.value}), equalsLocation, true);
    subject.declaration->keywordLocation = keywordLocation;
    return subject;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): an arm up to and including its `then`:
// `case [[const | local] name] [[is] pattern] [when clause ...] then` or `when clause [when clause ...] then`
// Luwu try expressions: `catch <pattern> then` reads the error of an `Err` into a hidden local and matches that
AstMatchArm Parser::parseMatchArmHead(const AstMatchSubject& subject)
{
    AstMatchArm arm;
    arm.keywordLocation = lexer.current().location;

    std::vector<AstIfClause> chain;
    if (catchArmFollows())
    {
        Location keyword = arm.keywordLocation;
        if (!subject.tried)
            report(keyword, "A 'catch' arm needs a 'try'. In a 'match', write 'case is Err(...)'");

        arm.kind = AstMatchArm::Catch;
        nextLexeme(); // catch

        chain.push_back(testResult(subject.local, nameErr, keyword));

        AstLocal* error = allocator.alloc<AstLocal>(
            nameDestructured,
            keyword,
            /* shadow= */ nullptr,
            functionStack.size() - 1,
            functionStack.back().loopDepth,
            /* annotation= */ nullptr,
            /* isConst= */ true
        );
        AstExpr* value = readResult(subject.local, nameErrorField, keyword);
        AstIfClause read;
        read.declaration = allocator.alloc<AstStatLocal>(keyword, copy({error}), copy({value}), std::nullopt, true);
        read.declaration->luwuOnly = true;
        read.local = error;
        read.expr = value;
        read.tested = false;
        read.fromPattern = true;
        chain.push_back(read);

        parseCaseHead(error, chain, "catch");
    }
    else if (whenFollows())
    {
        arm.kind = AstMatchArm::When;
    }
    else
    {
        nextLexeme(); // case
        bool hasPattern = parseCaseHead(subject.local, chain, "case");
        arm.catchAll = !hasPattern && !whenFollows();
    }

    if (subject.tried)
        arm.headClauses = chain.size();
    parseWhenClauses(chain);
    storeArmClauses(arm, chain, subject.tried != nullptr);
    if (subject.tried)
        classifyTryArm(arm);

    if (lexer.current().type == Lexeme::ReservedThen)
        arm.thenLocation = lexer.current().location;
    expectAndConsume(Lexeme::ReservedThen, arm.kind == AstMatchArm::Catch ? "'catch' arm" : "match arm");
    return arm;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the `when` clauses of an arm
void Parser::parseWhenClauses(std::vector<AstIfClause>& chain)
{
    while (whenFollows())
    {
        Location whenLocation = lexer.current().location;
        nextLexeme(); // when

        if (ifBindingFollows())
        {
            parseIfBindingClause(chain, whenLocation);
            continue;
        }

        PatternBindingsFrame outerWhen = allowPatternBindings();
        appendConditionClauses(chain, parseExpr(), whenLocation, std::move(outerWhen));
    }
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): keeps the clauses of an arm's head in `arm`. An arm of a
// `try` always has a chain. AstMatchArm::headClauses says where the `when`s in it start.
void Parser::storeArmClauses(AstMatchArm& arm, const std::vector<AstIfClause>& chain, bool tried)
{
    LUAU_ASSERT(!chain.empty());
    arm.condition = chain.front().expr;
    // A lone plain condition is `arm.condition` alone. A binding needs its clause, which holds the local's declaration.
    // Visitors only skip a `case` head's made-up clauses in a chain (AstIfClause::fromPattern).
    if (tried || chain.size() > 1 || chain.front().fromPattern || chain.front().declaration)
        arm.clauses = copy(chain.data(), chain.size());
    for (const AstIfClause& clause : chain)
    {
        if (clause.local && clause.local->isCaseBinding)
            arm.binding = clause.local;
    }
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): an expression arm's value after `then` or `else`
// (`introducer`), which can leave instead: `then return v`, `then break`, `then continue`, as in an if-else expression.
// Sets `isContinue` when the value is the `continue` shorthand, which the caller records once the arm is stored.
AstExpr* Parser::parseMatchArmValue(const char* introducer, bool& isContinue)
{
    isContinue = orContinueFollows();
    if (orLeaveFollows() || isContinue)
        return parseOrLeave(introducer);
    return parseExpr();
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a statement arm's block, which ends at the next arm, an
// `else` or the `match`'s `end`
AstStatBlock* Parser::parseMatchArmBlock(bool isElse)
{
    nextBlockIsMatchArm = true;
    nextBlockIsElseArm = isElse;
    return parseBlock();
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a name being typed where an arm goes (`c`, `whe`, `els`)
// gets the missing arm's error and is consumed, so its line isn't also an incomplete statement. Returns whether one
// was.
bool Parser::skipArmBeingTyped(bool report, const char* message)
{
    const Lexeme& next = lexer.current();
    if (next.type != Lexeme::Name)
        return false;

    // The keyword starts a later line, or ends the line the last arm is on: `then 1 el` while `else` is typed
    bool startsLine = next.location.begin.line > lexer.previousLocation().end.line;
    const Lexeme& after = lexer.lookahead();
    bool endsLine = after.type == Lexeme::Eof || after.location.begin.line > next.location.end.line;
    if (!startsLine && !endsLine)
        return false;

    if (!armKeywordBeingTyped())
        return false;

    if (report)
        this->report(next.location, "%s", message);
    nextLexeme();
    return true;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the arms whose value is the `continue` shorthand, now
// that they're stored where the shorthand's slot can point
void Parser::recordArmContinues(AstArray<AstMatchArm>& arms, const std::vector<size_t>& continues)
{
    for (size_t i : continues)
    {
        bool afterElse = arms.data[i].kind == AstMatchArm::Else || arms.data[i].kind == AstMatchArm::TryElse;
        recordOrContinue(&arms.data[i].value, afterElse ? "else" : "then");
    }
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md):
//
//   match [const name =] value
//       case [name] [is pattern] [when clause ...] then value
//       when clause [when clause ...] then value
//       ...
//       else value
//
// The last arm is an `else`, or a `case name` with no `when`, which matches every value.
// Luwu try expressions: `tried` is the `try` expression of `try e case ...`, already parsed. The arms match on it and
// don't have to match everything: `try` raises any other error again and gives the value of any other `Ok`. With
// `binding`, the `then` of `try const x = e then` is the first arm. With `writtenAsMatch`, the code was the `try match e`
// that parseTried reported, whose `else` is read as an arm.
AstExpr* Parser::parseMatchExpr(
    AstExprTry* tried,
    AstExpr* okSubject,
    std::optional<Position> okPosition,
    const TryBinding* binding,
    bool writtenAsMatch
)
{
    Location start = lexer.current().location;
    if (tried)
        start = tried->location;
    else if (okSubject)
        start = okSubject->location;

    checkLuwuFeature(lexer.current().location, kMatchFeature, FFlag::DebugLuwuMatchExpressions);
    if (!tried && !okSubject)
        nextLexeme(); // match

    unsigned int localsBegin = saveLocals();
    size_t errorsBefore = parseErrors.size();
    AstMatchSubject subject = parseMatchSubject(start, tried, okSubject);

    std::vector<AstMatchArm> arms;
    std::vector<size_t> continues;
    auto parseValue = [&](AstMatchArm& arm, const char* introducer)
    {
        bool isContinue = false;
        arm.value = parseMatchArmValue(introducer, isContinue);
        if (isContinue)
            continues.push_back(arms.size());
        arms.push_back(arm);
    };

    if (binding)
    {
        unsigned int armLocalsBegin = saveLocals();
        AstMatchArm then = parseTryThenHead(*binding, subject.local, /* blockMayBeMissing= */ false);
        parseValue(then, "then");
        restoreLocals(armLocalsBegin);

        if (std::optional<AstMatchArm> otherwise = parseTryElseHead(then, subject.local, /* isStatement= */ false))
            parseValue(*otherwise, "else");
        else if (!then.takesEveryOk && parseErrors.size() == errorsBefore)
            report(binding->tried->tryLocation, "A 'when' needs an 'else' value before the 'catch' arms, for when it isn't true");
    }

    size_t armsBefore = arms.size();
    // a `catch` in the value of a `match` that a `try` protects belongs to that `try`
    while (matchArmFollows() || (catchArmFollows() && (tried || !inMatchSubject())))
    {
        // the arm's `case` and `when` bindings end with its value
        unsigned int armLocalsBegin = saveLocals();
        AstMatchArm arm = parseMatchArmHead(subject);
        if (tried)
            checkTryArm(arm, arms, binding);
        parseValue(arm, "then");
        restoreLocals(armLocalsBegin);
    }

    // An unfinished header or arm has already said what's missing, so it gets no second error
    bool needsArm = arms.size() == armsBefore;
    std::string missingArm = "Not all cases evaluate to a value.";
    if (binding)
        missingArm = kExpectedCatchArm;
    else if (needsArm)
        missingArm = "Expected a 'case' arm after the 'match' value";
    else
        appendMatchCatchAllHelp(missingArm, Helpifier{});
    bool endsInCatchAll = !needsArm && (tried || arms.back().catchAll);
    bool reportMissingArm = parseErrors.size() == errorsBefore && !endsInCatchAll;
    // a name after complete arms is the next statement's
    bool isUnfinished = reportMissingArm || parseErrors.size() > errorsBefore;
    if (isUnfinished && skipArmBeingTyped(reportMissingArm, missingArm.c_str()))
        reportMissingArm = false;
    // with no arms, the missing `case` goes at the end of the line being typed rather than on the next one
    if (reportMissingArm && needsArm)
        report(lexer.previousLocation(), "%s", missingArm.c_str());

    if (tried && !writtenAsMatch)
    {
        // an `else` here belongs to the code around the `try`
        bool everyOkTaken = std::any_of(
            arms.begin(),
            arms.end(),
            [](const AstMatchArm& arm)
            {
                return arm.takesEveryOk;
            }
        );
        if (!everyOkTaken)
            arms.push_back(makeTryOkArm(tried, subject.local));
    }
    else if (lexer.current().type == Lexeme::ReservedElse)
    {
        AstMatchArm arm;
        arm.kind = AstMatchArm::Else;
        arm.keywordLocation = lexer.current().location;
        nextLexeme(); // else
        parseValue(arm, "else");
    }
    else if (reportMissingArm && !needsArm)
    {
        report(start, "%s", missingArm.c_str());
    }

    restoreLocals(localsBegin);

    AstArray<AstMatchArm> stored = copy(arms.data(), arms.size());
    recordArmContinues(stored, continues);

    AstExprMatch* node = allocator.alloc<AstExprMatch>(Location(start, lexer.previousLocation()), subject, stored);
    node->matchLocation = start;
    node->luwuOnly = true;
    node->okPosition = okPosition;
    return node;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md):
//
//   match [const name =] value
//       case [name] [is pattern] [when clause ...] then block
//       when clause [when clause ...] then block
//       ...
//       [else block]
//   end
//
// The first arm that matches runs; with no `else`, a value no arm matches runs nothing. Arms indented under `match` may
// end with an `end` at their indent before the `match`'s `end`.
// Luwu try expressions: `tried` is the subject of `try e case ...` written as a statement, already parsed. With `binding`,
// the block after the `then` of `try const x = e then` is the first arm. With `writtenAsMatch`, the code was the
// `try match e` that parseTried reported, whose `else` gets no second error.
AstStat* Parser::parseMatchStat(AstExprTry* tried, const TryBinding* binding, bool writtenAsMatch)
{
    Location start = tried ? tried->location : lexer.current().location;
    // the missing `end` names the last block's `then` or `else`, like an `if`'s (see blockOpener)
    Lexeme opener = lexer.current();
    checkLuwuFeature(lexer.current().location, kMatchFeature, FFlag::DebugLuwuMatchExpressions);
    if (!tried)
        nextLexeme(); // match

    unsigned int localsBegin = saveLocals();
    size_t errorsBefore = parseErrors.size();
    AstMatchSubject subject = parseMatchSubject(start, tried);

    std::vector<AstMatchArm> arms;
    bool hasEnd = false;
    if (binding)
    {
        unsigned int armLocalsBegin = saveLocals();
        AstMatchArm then = parseTryThenHead(*binding, subject.local, /* blockMayBeMissing= */ true);
        if (then.thenLocation)
            opener = Lexeme(*then.thenLocation, Lexeme::ReservedThen);
        then.body = parseMatchArmBlock(/* isElse= */ false);
        restoreLocals(armLocalsBegin);
        arms.push_back(then);

        opener = lexer.current().type == Lexeme::ReservedElse ? lexer.current() : opener;
        if (std::optional<AstMatchArm> otherwise = parseTryElseHead(then, subject.local, /* isStatement= */ true))
        {
            otherwise->body = parseMatchArmBlock(/* isElse= */ false);
            arms.push_back(*otherwise);
        }
    }

    size_t armsBefore = arms.size();
    while (true)
    {
        while (matchArmFollows() || catchArmFollows())
        {
            // the arm's `case` and `when` bindings end with its block
            unsigned int armLocalsBegin = saveLocals();
            AstMatchArm arm = parseMatchArmHead(subject);
            if (tried)
                checkTryArm(arm, arms, binding);
            if (arm.thenLocation)
                opener = Lexeme(*arm.thenLocation, Lexeme::ReservedThen);
            arm.body = parseMatchArmBlock(/* isElse= */ false);
            restoreLocals(armLocalsBegin);
            arms.push_back(arm);
        }

        const char* missingArm = binding ? kExpectedCatchArm : "Expected a 'case' arm after the 'match' value";
        bool reportMissingArm = parseErrors.size() == errorsBefore && arms.size() == armsBefore;
        if (skipArmBeingTyped(reportMissingArm, missingArm))
            reportMissingArm = false;
        if (reportMissingArm)
            report(lexer.previousLocation(), "%s", missingArm);

        // A `match` with no arm written yet has said so, and gets no missing `end` too
        bool expectsEnd = !arms.empty() || lexer.current().type == Lexeme::ReservedElse || lexer.current().type == Lexeme::ReservedEnd;

        if (lexer.current().type == Lexeme::ReservedElse)
        {
            AstMatchArm arm;
            arm.kind = AstMatchArm::Else;
            arm.keywordLocation = lexer.current().location;
            opener = lexer.current();
            if (tried && !writtenAsMatch)
                report(arm.keywordLocation, "The arms of a 'try' don't end in an 'else'. Write 'catch err then' for the failures that are left");
            nextLexeme(); // else
            arm.body = parseMatchArmBlock(/* isElse= */ true);
            arms.push_back(arm);
        }

        hasEnd = expectsEnd && expectMatchEndAndConsume(Lexeme::ReservedEnd, opener);

        // An arm on the line after the `end` was meant to be before it. Parsing it as an arm of this match after the error
        // keeps it from failing as a statement and closing the blocks around the match early. When this match is in an arm of
        // another one, the arm is the other match's.
        bool armOnNextLine = lexer.current().location.begin.line > lexer.previousLocation().end.line;
        bool armAfterEnd = hasEnd && !inArmBeforeAnother && armOnNextLine && (matchArmFollows() || catchArmFollows());
        if (!armAfterEnd)
            break;

        // Later passes stop at an `else` arm. One with arms after it becomes `when true` to keep them reading the rest.
        // A `match` with no arms before its `end` has none to change.
        if (!arms.empty() && arms.back().kind == AstMatchArm::Else)
        {
            AstMatchArm& last = arms.back();
            last.kind = AstMatchArm::When;
            last.condition = allocator.alloc<AstExprConstantBool>(last.keywordLocation, true);
        }

        report(
            lexer.current().location,
            "Put this '%s' before the preceding 'end'; only one 'end' ends all the cases",
            AstName(lexer.current().name).value
        );
    }

    restoreLocals(localsBegin);

    // Arms indented under `match` can close with an `end` at their indent before the match's `end` at the column `match`
    // starts at, the way a Rust `match` closes its braces. An enclosing block's `end` is further left and never counts.
    std::optional<Location> armsEndLocation;
    const Lexeme& next = lexer.current();
    Location firstEnd = lexer.previousLocation();
    bool endsIndentedArms = hasEnd && firstEnd.begin.column > start.begin.column && next.type == Lexeme::ReservedEnd &&
                            next.location.begin.line > firstEnd.end.line && next.location.begin.column == start.begin.column;
    if (endsIndentedArms)
    {
        armsEndLocation = firstEnd;
        nextLexeme(); // end
    }

    AstStatMatch* node = allocator.alloc<AstStatMatch>(Location(start, lexer.previousLocation()), subject, copy(arms.data(), arms.size()), hasEnd);
    node->matchLocation = start;
    node->armsEndLocation = armsEndLocation;
    node->luwuOnly = true;
    return node;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `case <pattern>` or
// `case [const | local] name [is <pattern>]`. The pattern's test is the arm's first clause, `true` without one. A name
// binds the subject's value for the rest of the arm, whatever that value is, as a second clause with no truthiness test.
// Returns whether the arm has a pattern. `arm` is the keyword before it: `case` or `catch`.
bool Parser::parseCaseHead(AstLocal* subject, std::vector<AstIfClause>& chain, const char* arm)
{
    std::optional<Name> name;
    bool hasKeyword = patternBindingKeywordFollows();
    bool isConst = lexer.current().type != Lexeme::ReservedLocal;

    const Lexeme& next = lexer.current();
    Lexeme::Type after = lexer.lookahead().type;
    bool expression = after == '[' || after == ':';
    if (hasKeyword)
    {
        name = parsePatternBindingAfterKeyword();
    }
    else if (next.type == Lexeme::Name && !isPatternKeyword(next) && !patternWithoutKeywordFollows() && !expression)
    {
        Name written(AstName(next.name), next.location);
        nextLexeme();

        // a name meant as a test binds nothing, so nothing after it reports the binding too
        if (!checkPatternName(written, arm) && !isPatternKeyword(lexer.current()))
        {
            AstIfClause rejected;
            rejected.expr = allocator.alloc<AstExprConstantBool>(written.location, true);
            rejected.fromPattern = true;
            chain.push_back(rejected);
            appendSkippedAlternatives(chain, subject);
            return true;
        }

        name = written;
    }

    std::vector<AstIfClause> skipped;
    if (name && lexer.current().type == '|')
    {
        reportAlternativesOfBinding(*name, hasKeyword, arm);
        appendSkippedAlternatives(skipped, subject);
    }

    bool hasPattern = !name || isPatternKeyword(lexer.current());
    if (hasPattern)
    {
        // Luwu Destructuring (rfcs/destructuring.md): a pattern's bindings (`case is Cat {name}`) are clauses after its test
        PatternBindingsFrame outer = allowPatternBindings();
        AstExpr* pattern = parseCasePattern(subject, arm);
        appendConditionClauses(chain, pattern, std::nullopt, std::move(outer));
    }
    else
    {
        AstIfClause test;
        test.expr = allocator.alloc<AstExprConstantBool>(name->location, true);
        test.fromPattern = true;
        chain.push_back(test);
    }

    if (name)
        chain.push_back(makeCaseBinding(*name, readLocal(name->location, subject), isConst, hasKeyword));
    chain.insert(chain.end(), skipped.begin(), skipped.end());
    return hasPattern;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): skips the alternatives after the reported name of a
// `case` (skipCaseAlternatives). Adding the names they bind to `chain` lets the arm use them without more errors.
void Parser::appendSkippedAlternatives(std::vector<AstIfClause>& chain, AstLocal* subject)
{
    PatternBindingsFrame outer = allowPatternBindings();
    skipCaseAlternatives(subject);
    PatternBindingsFrame skipped = std::move(patternBindings);
    patternBindings = std::move(outer);

    if (skipped.bindings)
        chain.insert(chain.end(), skipped.bindings->clauses.begin(), skipped.bindings->clauses.end());
    declareNamesAfterPipe(chain, skipped.namesAfterPipe);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the clause that binds `name` to `value` for the rest of
// a `case` arm
AstIfClause Parser::makeCaseBinding(
    const Name& name,
    AstExpr* value,
    bool isConst,
    bool hasKeyword
)
{
    AstLocal* local = pushLocal(Binding(name, /* annotation= */ nullptr, Position{0, 0}, isConst));
    local->isCaseBinding = true;
    local->hasPatternKeyword = hasKeyword;

    AstStatLocal* declaration = allocator.alloc<AstStatLocal>(name.location, copy({local}), copy({value}), std::nullopt, isConst);
    declaration->luwuOnly = true;

    AstIfClause clause;
    clause.declaration = declaration;
    clause.local = local;
    clause.expr = value;
    clause.tested = false;
    clause.fromPattern = true;
    return clause;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): declares `names` with no value.
// Without a declaration, each use of one would be another error.
void Parser::declareNamesAfterPipe(std::vector<AstIfClause>& chain, const std::vector<Name>& names)
{
    for (const Name& name : names)
    {
        AstExpr* missing = allocator.alloc<AstExprError>(name.location, copy<AstExpr*>({}), unsigned(parseErrors.size() - 1));
        chain.push_back(makeCaseBinding(name, missing, /* isConst= */ false, /* hasKeyword= */ false));
    }
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `const` or `local` where a pattern binds, even when the
// name after it is missing. `const` is a value's name in an expression like `const.field` or `const(x)`.
bool Parser::patternBindingKeywordFollows()
{
    if (lexer.current().type == Lexeme::ReservedLocal)
        return true;
    if (lexer.current().type != Lexeme::Name || AstName(lexer.current().name) != "const")
        return false;

    Lexeme::Type next = lexer.lookahead().type;
    return next != '.' && next != '(' && next != '{' && next != '[' && next != ':';
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): reads the name a pattern binds after its `const` or
// `local`. A missing name is reported on the keyword, and the pattern goes on without it.
Parser::Name Parser::parsePatternBindingAfterKeyword()
{
    Location keyword = lexer.current().location;
    const char* written = lexer.current().type == Lexeme::ReservedLocal ? "local" : "const";
    nextLexeme(); // const / local

    const Lexeme& next = lexer.current();
    bool nameFollows = next.type == Lexeme::Name && !isPatternKeyword(next) && AstName(next.name) != "when";
    if (nameFollows)
        return parseName("variable name");

    report(keyword, "Did you forget the variable name after '%s'?", written);
    return Name(nameError, Location(keyword.end, keyword.end));
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `case cat | dog`, at the `|`. A name that binds can't
// have alternatives. Without `const` or `local` it was probably meant as a test. A missing name was already reported.
void Parser::reportAlternativesOfBinding(const Name& name, bool hasKeyword, const char* arm)
{
    if (name.name == nameError)
        return;

    const char* text = name.name.value;
    if (hasKeyword)
    {
        report(lexer.current().location, "'%s' binds every value and can't have alternatives", text);
        return;
    }

    // prose: quick fix added
    report(name.location, "Did you mean '%s is %s | ...'? Without 'is', '%s' is a new variable that matches any value", arm, text, text);
    addEditToReported(name.location, Location(name.location.begin, name.location.begin), "is ");
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): reads the `| Dog` left after the name of a `case` that has
// already been reported, to reach the arm after it. An alternative without `is` isn't reported again.
void Parser::skipCaseAlternatives(AstLocal* subject)
{
    LUAU_ASSERT(!parseErrors.empty());
    bool outer = std::exchange(skippingAlternatives, true);
    while (lexer.current().type == '|')
    {
        nextLexeme();
        parseCaseAlternative(subject, /* reportMissingIs= */ false);
    }
    skippingAlternatives = outer;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): describes what `name` already is when a pattern has to
// write `const` or `local` to bind it. Returns nothing for a name that is free. Primitive tags and the names in
// ParseOptions::reservedPatternNames are always taken. A local is taken while it's in scope. A class or trait is taken in
// the whole module, but one declared after the pattern is only found at the end (reportPatternNamesOfLaterClasses).
std::optional<std::string> Parser::nameTakenInPattern(AstName name)
{
    bool builtin = name == nameNone;
    for (const char* tag : kPrimitiveTags)
        builtin = builtin || name == tag;
    for (const std::string& reserved : options.reservedPatternNames)
        builtin = builtin || name == reserved.c_str();
    builtin = builtin || (FFlag::DebugLuwuIntegers && name == "int");
    if (builtin)
        return "a builtin";

    if (AstStatClass* const* cls = classesWithinModule.find(name))
        return (*cls)->isTrait ? "a trait" : "a class";

    AstLocal* const* existing = localMap.find(name);
    if (!existing || !*existing)
        return std::nullopt;
    return format("already a %s declared at line %d", (*existing)->isConst ? "const" : "local", (*existing)->location.begin.line + 1);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a name a pattern binds without `const` or `local`, after
// it was parsed. One that's taken is an error because it was probably meant as a test. Returns whether the name can bind.
bool Parser::checkPatternName(const Name& name, const char* arm)
{
    if (name.name == "_")
        return true;

    PatternName written{name, arm, isPatternKeyword(lexer.current())};
    if (std::optional<std::string> kind = nameTakenInPattern(name.name))
    {
        reportTakenPatternName(written, *kind);
        return false;
    }

    patternNames.push_back(written);
    return true;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `written` binds a name that's `kind`. Each way to write
// what was meant is a fix.
void Parser::reportTakenPatternName(const PatternName& written, const std::string& kind)
{
    const Location& location = written.name.location;
    const char* name = written.name.name.value;
    std::string arm = *written.arm ? format("%s ", written.arm) : "";
    const char* before = arm.c_str();
    const char* keyword = kind == "a trait" ? "implements" : "is";
    Location insertion(location.begin, location.begin);

    if (written.tested)
    {
        report(
            location,
            "'%s' is %s. Write '%sconst %s' to bind a new '%s' before 'is'",
            name,
            kind.c_str(),
            before,
            name,
            name
        );
    }
    else
    {
        report(
            location,
            // prose: quick fix added
            "Did you mean '%s%s %s'? '%s' is %s. Write '%sconst %s' to bind a new '%s' anyway",
            before,
            keyword,
            name,
            name,
            kind.c_str(),
            before,
            name,
            name
        );
        addEditToReported(location, insertion, format("%s ", keyword));
    }
    addEditToReported(location, insertion, "const ");
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the names patterns bound before the class or trait of
// that name was declared. Only classes are new here: no local is in scope at the end of the module.
void Parser::reportPatternNamesOfLaterClasses()
{
    for (const PatternName& written : patternNames)
    {
        if (std::optional<std::string> kind = nameTakenInPattern(written.name.name))
            reportTakenPatternName(written, *kind);
    }
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a `case` pattern, alternatives joined by `|`, as a test of
// the subject
AstExpr* Parser::parseCasePattern(AstLocal* subject, const char* arm)
{
    unsigned int oldRecursionCount = recursionCounter;
    AstExpr* test = parseCaseAlternative(subject, /* reportMissingIs= */ true, arm);
    recursionCounter = oldRecursionCount;

    // parsePattern reads every alternative of a pattern. Any left here follow an expression that was reported.
    if (lexer.current().type == '|')
        skipCaseAlternatives(subject);
    return test;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): one alternative of a `case` pattern. Anything that can't
// start a pattern is reported and parsed as an expression.
AstExpr* Parser::parseCaseAlternative(AstLocal* subject, bool reportMissingIs, const char* arm)
{
    Location start = lexer.current().location;
    // parsePatternAlternative reports the `.` of `case .{ key }`
    bool startsPattern =
        isPatternKeyword(lexer.current()) || patternWithoutKeywordFollows() || positionalPatternFollows() || dotTableFollows();
    if (startsPattern)
        return parseMatchPatternExpr(/* value= */ nullptr, subject, start, "");

    // still parsed, so the arm after it is too
    AstExpr* bad = parseExpr(binaryPriority[AstExprBinary::CompareEq].right);
    Location location(start, bad->location);
    if (!reportMissingIs)
        return allocator.alloc<AstExprError>(location, copy({bad}), unsigned(parseErrors.size() - 1));

    AstExpr* node = reportExprError(location, copy({bad}), "Write 'is' before a '%s' pattern: '%s is <pattern>'", arm, arm);
    addEditToReported(location, Location(start.begin, start.begin), "is ");
    return node;
}

AstExpr* Parser::parseIfElseExpr(AstExpr** guardCondition)
{
    bool hasElse = false;
    Location start = lexer.current().location;

    nextLexeme(); // skip if / elseif

    unsigned int localsBegin = saveLocals();
    AstArray<AstIfClause> clauses{nullptr, 0};
    AstExpr* condition = parseIfCondition(clauses);

    // Luwu Guards (rfcs/control-flow/guards.md): without a `then`, `return if c` is a guard (see parseReturn)
    bool thenFollows = lexer.current().type == Lexeme::ReservedThen || lexer.lookahead().type == Lexeme::ReservedThen;
    if (guardCondition && clauses.size == 0 && !thenFollows)
    {
        restoreLocals(localsBegin);
        *guardCondition = condition;
        return condition;
    }

    // Luwu: a missing `then` or `else` is reported on the `if`/`elseif` keyword, and the arm it would start isn't parsed.
    // Upstream reports it on whatever token follows and parses that token onwards as the arm, which, while the
    // expression is still being written, swallows the next statement and paints it as an error.
    IfElseKeyword thenKeyword = expectIfElseKeyword(Lexeme::ReservedThen, start);
    bool hasThen = thenKeyword == IfElseKeyword::Found;
    std::optional<Location> thenLocation = hasThen ? std::optional<Location>(lexer.previousLocation()) : std::nullopt;
    Position thenPosition = hasThen ? lexer.previousLocation().begin : Position::missing();

    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): `then break`, `then return v`, `then continue`
    bool thenContinue = thenKeyword != IfElseKeyword::Missing && orContinueFollows();
    bool thenLeaves = thenKeyword != IfElseKeyword::Missing && (orLeaveFollows() || thenContinue);

    // Luwu: `if a then` with nothing after it yet, the next line starting a statement, gets one error on `then`, and the
    // expression ends there. Upstream reports the next line's code as a missing value, then the missing `else` too.
    bool nextLineIsStatement = valueEnds(lexer.current()) || nextLineStartsStatement(cantFollowValueName);
    bool thenArmMissing = thenKeyword != IfElseKeyword::Missing && !thenLeaves && nextLineIsStatement;

    AstExpr* trueExpr = nullptr;
    if (thenKeyword == IfElseKeyword::Missing)
        trueExpr = missingIfElseArm();
    else if (thenLeaves)
        trueExpr = parseOrLeave("then");
    else if (thenArmMissing)
        trueExpr = missingValueAfter("then");
    else
        trueExpr = parseExpr();

    // Luwu If Local (rfcs/control-flow/if-local.md): the chain's bindings end with the branch they guard
    restoreLocals(localsBegin);
    AstExpr* falseExpr = nullptr;


    Position elsePosition = lexer.current().location.begin;
    // An `elseif` clause parses into a nested AstExprIfElse whose own ifLocation is the `elseif`
    // token, so this node has no `else` keyword of its own to record.
    std::optional<Location> elseLocation = std::nullopt;
    bool isElseIf = false;
    bool elseContinue = false;
    if (thenKeyword == IfElseKeyword::Missing || thenArmMissing)
    {
        falseExpr = missingIfElseArm();
    }
    else if (lexer.current().type == Lexeme::ReservedElseif)
    {
        unsigned int oldRecursionCount = recursionCounter;
        incrementRecursionCounter("expression");
        hasElse = true;
        falseExpr = parseIfElseExpr();
        recursionCounter = oldRecursionCount;
        isElseIf = true;
    }
    else
    {
        IfElseKeyword elseKeyword = expectIfElseKeyword(Lexeme::ReservedElse, start);
        hasElse = elseKeyword == IfElseKeyword::Found;
        if (hasElse)
            elseLocation = lexer.previousLocation();

        // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): `else break`, `else return v`, `else continue`
        elseContinue = elseKeyword != IfElseKeyword::Missing && orContinueFollows();
        bool elseLeaves = elseKeyword != IfElseKeyword::Missing && (orLeaveFollows() || elseContinue);

        if (elseKeyword == IfElseKeyword::Missing)
            falseExpr = missingIfElseArm();
        else if (elseLeaves)
            falseExpr = parseOrLeave("else");
        else if (valueEnds(lexer.current()))
            falseExpr = missingValueAfter("else");
        else
            falseExpr = parseExpr();
    }

    Location end = falseExpr->location;

    if (!isElseIf)
        noteStrayEnd(kStrayEndAfterIfElseExpr, /* reported= */ false);

    AstExprIfElse* node =
        allocator.alloc<AstExprIfElse>(Location(start, end), condition, hasThen, trueExpr, hasElse, falseExpr, start, thenLocation, elseLocation);
    if (thenContinue)
        recordOrContinue(&node->trueExpr, "then");
    if (elseContinue)
        recordOrContinue(&node->falseExpr, "else");
    node->clauses = clauses;
    node->luwuOnly = clauses.size != 0;
    if (options.storeCstData)
        cstNodeMap[node] = allocator.alloc<CstExprIfElse>(thenPosition, elsePosition, isElseIf);
    return node;
}

// Luwu: `then` or `else` in an if-else expression. Present, it is consumed. One stray token before it is skipped, as
// upstream's expectAndConsume does. Missing, the error goes on `keyword` (the `if` or `elseif`), and what follows is
// parsed as the arm only when it is a value on the same line (`if a 1 else 2`, a typo). Anything else, such as the
// next line while the expression is still being written, is left alone.
Parser::IfElseKeyword Parser::expectIfElseKeyword(Lexeme::Type type, const Location& keyword)
{
    if (lexer.current().type == type)
    {
        nextLexeme();
        return IfElseKeyword::Found;
    }

    if (lexer.lookahead().type == type)
    {
        expectAndConsumeFailWithLookahead(type, "if then else expression");
        return IfElseKeyword::Recovered;
    }

    if (lexer.current().type == Lexeme::ReservedEnd)
    {
        std::string typeString = Lexeme(Location(Position(0, 0), 0), type).toString();
        report(keyword, "Expected %s when parsing if then else expression, got 'end'; an if-else expression doesn't end with 'end'", typeString.c_str());
        noteStrayEnd(kStrayEndAfterIfElseExpr, /* reported= */ true);
        return IfElseKeyword::Missing;
    }

    reportExpected(keyword, type, "if then else expression");

    bool armOnSameLine = lexer.current().location.begin.line == lexer.previousLocation().end.line && !valueEnds(lexer.current());
    return armOnSameLine ? IfElseKeyword::Recovered : IfElseKeyword::Missing;
}

// Luwu: an `end` right after an if-else or `do` expression, which takes none. It may still close an enclosing block
// legitimately (`return if a then 1 else 2` and then the function's `end`), so it is only noted here, and blamed when
// the file turns out to have an `end` left over (see parseChunk). `reported` means an error already explains it.
// Parsing again after that, the blamed `end` is reported with `message` and skipped.
void Parser::noteStrayEnd(const char* message, bool reported)
{
    if (lexer.current().type != Lexeme::ReservedEnd)
        return;

    const Location& end = lexer.current().location;

    if (skippedStrayEnd && end == *skippedStrayEnd)
    {
        report(end, "%s", message);
        addEditToReported(end, end, "");
        nextLexeme();
        return;
    }

    // An `end` on a later line that is dedented past the statement holding the expression closes a block around that
    // statement. An `end` left over further down the file isn't its fault.
    bool closesEnclosingBlock = end.begin.line > lexer.previousLocation().end.line && end.begin.column < statementStart.column;
    if (closesEnclosingBlock)
        return;

    strayEnds.push_back({end, message, reported});
}

// Luwu: the arm of an if-else expression whose `then` or `else` is missing: empty, at the current token
AstExpr* Parser::missingIfElseArm()
{
    Position at = lexer.current().location.begin;
    return allocator.alloc<AstExprError>(Location(at, at), copy<AstExpr*>({}), unsigned(parseErrors.size() - 1));
}

// Luwu: the arm of an if-else expression whose `then` or `else` (just consumed) has no value after it: the error goes
// on the keyword, so the next line's code isn't painted as the problem
AstExpr* Parser::missingValueAfter(const char* keyword)
{
    report(lexer.previousLocation(), "Expected a value after '%s'", keyword);
    return missingValueHere();
}

// Luwu: a value the user hasn't written yet, for an error already reported. It sits where the code so far stops.
AstExprError* Parser::missingValueHere()
{
    Position at = lexer.previousLocation().end;
    return allocator.alloc<AstExprError>(Location(at, at), copy<AstExpr*>({}), unsigned(parseErrors.size() - 1));
}

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): `do block`, where the block ends in `give exp`, `return`, `break` or
// `continue`. That last statement is how the parser knows where the expression ends, since there is no `end`.
AstExpr* Parser::parseDoExpr()
{
    Location start = lexer.current().location;
    bool directlyParenthesized = parenthesizedExprStart == start.begin;

    nextLexeme(); // do

    // `do 1`, `do "x"`, `do {}`: a value can't start a statement, so it was meant as the result. Report it once and
    // parse it as that `give`, so nothing after it cascades.
    Lexeme::Type next = lexer.current().type;
    bool valueStarts = next == Lexeme::Number || next == Lexeme::QuotedString || next == Lexeme::RawString || next == Lexeme::InterpStringBegin ||
                       next == Lexeme::InterpStringSimple || next == '{' || next == '-' || next == '#' || next == Lexeme::ReservedNot ||
                       next == Lexeme::ReservedTrue || next == Lexeme::ReservedFalse || next == Lexeme::ReservedNil || next == Lexeme::Dot3;

    if (valueStarts)
    {
        report(lexer.current().location, "A 'do' expression's block holds statements; to give a value, write 'do give <value>'");

        AstExpr* value = parseExpr();
        AstStatGive* give = allocator.alloc<AstStatGive>(value->location, value);
        AstStatBlock* body = allocator.alloc<AstStatBlock>(value->location, copy<AstStat*>({give}));
        AstExprDo* node = allocator.alloc<AstExprDo>(Location(start, value->location), body);
        node->luwuOnly = true;
        return node;
    }

    // Nothing inside the `do` is parenthesized by the `(` around it
    std::optional<Position> outerParenthesizedExprStart = parenthesizedExprStart;
    parenthesizedExprStart.reset();

    functionStack.back().doExprDepth++;
    unsigned int localsBegin = saveLocals();
    size_t errorsBefore = parseErrors.size();

    AstStatBlock* body = parseBlockNoScope(/* doExprBody= */ true);

    restoreLocals(localsBegin);
    functionStack.back().doExprDepth--;
    parenthesizedExprStart = outerParenthesizedExprStart;

    AstStat* last = body->body.size != 0 ? body->body.data[body->body.size - 1] : nullptr;
    Location location(start, last ? last->location : start);

    // A `break` or `continue` outside a loop has already been reported, and is wrapped in an error statement
    AstStatError* lastError = last ? last->as<AstStatError>() : nullptr;
    bool reportedTerminator = lastError && lastError->statements.size != 0 && isStatLast(lastError->statements.data[lastError->statements.size - 1]);
    bool terminated = last && (isStatLast(last) || reportedTerminator);

    // An error inside the block already explains it; the missing terminator is usually a consequence
    bool bodyReportedErrors = parseErrors.size() > errorsBefore;

    if (!terminated)
    {
        if (!bodyReportedErrors && lexer.current().type == Lexeme::ReservedEnd)
        {
            report(start, "A 'do' expression doesn't end with 'end'; end it with 'give <value>', 'return', 'break' or 'continue'");
            noteStrayEnd(kStrayEndAfterDoExpr, /* reported= */ true);
        }
        else if (!bodyReportedErrors)
        {
            // `error(...)` doesn't return, but the parser can't know that (`error` can be shadowed)
            AstStatExpr* lastExpr = last ? last->as<AstStatExpr>() : nullptr;
            AstExprCall* lastCall = lastExpr ? lastExpr->expr->as<AstExprCall>() : nullptr;
            bool endsInError = lastCall && getIdentifier(lastCall->func) == "error";

            // On the `do` alone: the rest of the expression is still being written, and isn't wrong
            report(
                start,
                "A 'do' expression must end with 'give <value>', 'return', 'break' or 'continue'%s",
                endsInError ? "; to raise an error there, write 'give error(...)'" : ""
            );
            if (endsInError)
                addEditToReported(start, Location(lastExpr->location.begin, lastExpr->location.begin), "give ");
        }

        // It is still being written: it reaches to where its block stopped, which is where the cursor is
        location = Location(start.begin, lexer.current().location.begin);
    }
    else if (AstStatReturn* ret = last->as<AstStatReturn>(); ret && ret->list.size == 0)
    {
        bool parenthesized = directlyParenthesized && lexer.current().type == ')';

        if (!parenthesized)
        {
            Location written(start, ret->location);
            report(
                ret->location,
                "A 'do' expression that ends in a bare 'return' must be parenthesized, '(do return)', so a value on the next line "
                "isn't read as the value to return"
            );
            addEditToReported(ret->location, written, "(" + sourceAt(written) + ")");
        }
    }

    if (terminated)
        noteStrayEnd(kStrayEndAfterDoExpr, /* reported= */ false);

    // On the `do` alone, like every error about the expression as a whole
    checkLuwuFeature(start, LuwuFeature{"'do' expressions", /* plural= */ true, "LuwuDoExpr"}, FFlag::LuwuDoExpr);

    AstExprDo* node = allocator.alloc<AstExprDo>(location, body);
    node->luwuOnly = true;
    return node;
}

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): `return` or `break` right after `or`, bare or in parentheses, and `give`
// inside a `do` expression, where it's a keyword
bool Parser::orLeaveFollows()
{
    bool inDoExpr = functionStack.back().doExprDepth > 0;

    auto isLeave = [inDoExpr](const Lexeme& l)
    {
        bool give = inDoExpr && l.type == Lexeme::Name && AstName(l.name) == "give";
        return l.type == Lexeme::ReservedReturn || l.type == Lexeme::ReservedBreak || give;
    };

    if (isLeave(lexer.current()))
        return true;

    return lexer.current().type == '(' && isLeave(lexer.lookahead());
}

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): a name followed by `next` is part of a call or an index
static bool continuesAsExpression(Lexeme::Type next)
{
    return next == '(' || next == '.' || next == ':' || next == '[' || next == '{' || next == Lexeme::QuotedString || next == Lexeme::RawString ||
           next == Lexeme::InterpStringBegin || next == Lexeme::InterpStringSimple;
}

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): `continue` or `(continue)` right after `or` or `and` is the shorthand
// for `do continue`, inside a loop, unless `continue` is a variable there: a local in scope, a name followed by a call
// or an index, or, decided at the end of the module (resolveOrContinues), a name the module uses anywhere. In valid
// Luau, `x or continue` reads a variable named `continue`, which a module that never names it can't be relying on.
bool Parser::orContinueFollows()
{
    if (!FFlag::LuwuDoExpr || functionStack.back().loopDepth == 0)
        return false;

    bool parenthesized = lexer.current().type == '(';
    Lexeme name = parenthesized ? lexer.lookahead() : lexer.current();

    if (name.type != Lexeme::Name || AstName(name.name) != "continue")
        return false;

    if (AstLocal* const* local = localMap.find(AstName(name.name)); local && *local)
        return false;

    if (parenthesized)
        return lexer.lookaheadSecond().type == ')' && !continuesAsExpression(lexer.lookaheadThird().type);

    return !continuesAsExpression(lexer.lookahead().type);
}

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): a module that uses `continue` as a name anywhere keeps Luau's meaning for
// `x or continue`, a read of that variable. No local was in scope at any of them (orContinueFollows checked), so each is
// a global read. In any other module each one is the shorthand, a Luwu-only feature.
void Parser::resolveOrContinues()
{
    for (const OrContinue& orContinue : orContinues)
    {
        Location location = (*orContinue.slot)->location;

        if (continueNameUses == 0)
            checkLeaveShorthandFeature(location, orContinue.introducer);
        else
            *orContinue.slot = allocator.alloc<AstExprGlobal>(location, nameContinue);
    }
}

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): the `continue` shorthand stored in `slot` (see orContinueFollows)
void Parser::recordOrContinue(AstExpr** slot, const char* introducer)
{
    orContinues.push_back(OrContinue{slot, introducer});
}

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): the shorthand in `slot`, if it is the `continue` one, stays the keyword
// even in a module that uses `continue` as a name
void Parser::keepOrContinueKeyword(AstExpr** slot)
{
    auto found = std::find_if(
        orContinues.begin(),
        orContinues.end(),
        [slot](const OrContinue& orContinue)
        {
            return orContinue.slot == slot;
        }
    );

    if (found == orContinues.end())
        return;

    checkLeaveShorthandFeature((*slot)->location, found->introducer);
    orContinues.erase(found);
}

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): the leave shorthand after `introducer` is a Luwu-only feature
void Parser::checkLeaveShorthandFeature(const Location& keyword, const char* introducer)
{
    std::string leaveName = format("'%s return', '%s break' and '%s continue'", introducer, introducer, introducer);
    checkLuwuFeature(keyword, LuwuFeature{leaveName.c_str(), /* plural= */ true, "LuwuDoExpr"}, FFlag::LuwuDoExpr);
}

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): the shorthand after `or` and `and`, and after the `then` and `else` of an
// if-else expression (`introducer`, for the error messages):
//
//   x or return v      x or (do return v)
//   x or break         x or (do break)
//   x or continue      x or (do continue)       (see orContinueFollows)
//   x or (return a, b) x or (do return a, b)
//   x and break        x and (do break)
//   x or give v        (inside a `do` expression) gives v from it
//
// Unparenthesized, `return` takes exactly one value: in `local a, b = x or return y, z` the `, z` belongs to the
// `local`. More values, or none, need the parentheses (`x or (return)`), for the same reason `(do return)` does.
AstExpr* Parser::parseOrLeave(const char* introducer)
{
    std::optional<MatchLexeme> matchParen;
    Position parenStart = lexer.current().location.begin;

    if (lexer.current().type == '(')
    {
        matchParen = MatchLexeme(lexer.current());
        nextLexeme();
    }

    AstStat* leave = nullptr;
    Location keyword = lexer.current().location;

    if (lexer.current().type == Lexeme::ReservedBreak)
    {
        leave = parseBreak();
    }
    else if (lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == "give")
    {
        // a `give` gives exactly one value, parenthesized or not, so `local a, b = x or give y, z` is unambiguous
        nextLexeme();

        // `x or give [k] = v` in a comprehension's `do` item writes a key, like `give [k] = v`
        if (functionStack.back().comprehensionDoItem && lexer.current().type == '[')
        {
            leave = parseComprehensionGive(keyword);
        }
        else
        {
            AstExpr* value = parseGiveValue();

            if (matchParen && lexer.current().type == ',')
                reportExtraGiveValues();

            AstStatGive* give = allocator.alloc<AstStatGive>(Location(keyword, value->location), value);
            give->luwuOnly = true;
            leave = give;
            noteComprehensionGive(give);
        }
    }
    else if (lexer.current().type == Lexeme::Name)
    {
        // `continue`, see orContinueFollows
        nextLexeme();
        leave = parseContinue(keyword);
    }
    else
    {
        Location start = lexer.current().location;
        nextLexeme(); // return

        TempVector<AstExpr*> list(scratchExpr);
        TempVector<Position> commaPositions(scratchPosition);

        if (matchParen)
        {
            if (lexer.current().type != ')')
                parseExprList(list, options.storeCstData ? &commaPositions : nullptr);
        }
        else if (valueEnds(lexer.current()))
        {
            // `then return else x`: the arm ends at `else`, so no value on the next line can be mistaken for its value
            bool endsThenArm = strcmp(introducer, "then") == 0 &&
                               (lexer.current().type == Lexeme::ReservedElse || lexer.current().type == Lexeme::ReservedElseif);
            // `x or return;`: the `;` ends the statement, the way it settles Luau's ambiguous-call case
            bool endsWithSemicolon = lexer.current().type == ';';
            // `print(x or return)`: a closing bracket or a `,` inside brackets ends the value list
            bool endsInBrackets = closesOpenBracket(lexer.current()) || (openBracketDepth > 0 && lexer.current().type == ',');
            if (!endsThenArm && !endsWithSemicolon && !endsInBrackets)
            {
                report(
                    start,
                    "Write '%s (return)' or end the statement with ';': otherwise the next line is read as the value to return",
                    introducer
                );
                addEditToReported(start, start, "(return)");
                addEditToReported(start, Location(start.end, start.end), ";");
            }
        }
        else
        {
            list.push_back(parseExpr());
        }

        leave = finishReturn(start, list, commaPositions);
    }

    AstStatBlock* body = allocator.alloc<AstStatBlock>(leave->location, copy({leave}));
    AstExprDo* expr = allocator.alloc<AstExprDo>(leave->location, body);
    expr->shorthand = true;
    expr->luwuOnly = true;

    // A `continue` shorthand is checked once the module is parsed (resolveOrContinues), and a `give` one with the `do`
    // expression it's in
    if (!leave->is<AstStatContinue>() && !leave->is<AstStatGive>())
        checkLeaveShorthandFeature(keyword, introducer);

    if (!matchParen)
        return expr;

    Position end = lexer.current().location.end;
    bool closeParenFound = lexer.current().type == ')';

    if (closeParenFound)
        nextLexeme();
    else
        expectMatchAndConsumeFail(static_cast<Lexeme::Type>(')'), *matchParen);

    AstExpr* group = allocator.alloc<AstExprGroup>(Location(parenStart, closeParenFound ? end : lexer.previousLocation().end), expr);
    if (options.storeCstData)
        cstNodeMap[group] = allocator.alloc<CstExprGroup>(closeParenFound ? lexer.previousLocation().begin : Position::missing());

    return group;
}

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): the keyword of a `return`, `break`, `continue` or `give`
// written where a value goes, outside the places parseOrLeave reads one, or null. A leave there always leaves before
// the expression around it can finish. A keyword on a later line is the next statement after a missing value
// (`local x =` above `return x`), and the missing value is reported as usual. A `break` or `continue` outside a loop
// can't leave anything and gets the usual errors too.
const char* Parser::leaveInValueFollows()
{
    if (options.language != Language::Luwu || !FFlag::LuwuDoExpr)
        return nullptr;

    const Lexeme& current = lexer.current();
    if (current.location.begin.line != lexer.previousLocation().end.line)
        return nullptr;

    if (current.type == Lexeme::ReservedReturn)
        return "return";
    bool inLoop = functionStack.back().loopDepth > 0;
    if (current.type == Lexeme::ReservedBreak)
        return inLoop ? "break" : nullptr;

    // `give` and `continue` are keywords only inside a `do` expression (see checkDoExprKeywordAsName)
    bool inDoExpr = functionStack.back().doExprDepth > 0;
    if (!inDoExpr || current.type != Lexeme::Name)
        return nullptr;

    AstName name(current.name);
    if (name == "give")
        return "give";
    if (name == "continue" && inLoop)
        return "continue";
    return nullptr;
}

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): reports the leave leaveInValueFollows found and reads the
// leave and its values into an error node. The code after it then parses as usual.
AstExpr* Parser::parseLeaveInValue(const char* keyword)
{
    Location start = lexer.current().location;
    bool isReturn = strcmp(keyword, "return") == 0;
    bool isGive = strcmp(keyword, "give") == 0;

    nextLexeme();

    const Lexeme& next = lexer.current();
    bool valueFollows = (isReturn || isGive) && next.location.begin.line == start.end.line && !valueEnds(next) &&
                        !closesOpenBracket(next) && next.type != ',' && next.type != Lexeme::ReservedThen;

    // `do give v` would give from the new `do` expression, not leave the one the `give` is in
    if (isGive)
        report(start, "Use 'give' as a value only after 'or', after 'and', or in an 'if' or 'match' arm");
    else
    {
        report(start, "Did you mean 'do %s%s'? A bare '%s' can't be used as a value here.", keyword, valueFollows ? " ..." : "", keyword);
        addFixToReported(start, {format("Write 'do %s'", keyword), Location(start.begin, start.begin), "do "});
    }
    unsigned errorIndex = unsigned(parseErrors.size() - 1);

    TempVector<AstExpr*> values(scratchExpr);
    if (valueFollows && isReturn)
        parseExprList(values);
    else if (valueFollows)
        values.push_back(parseExpr());

    Location location(start, lexer.previousLocation());
    return allocator.alloc<AstExprError>(location, copy(values), errorIndex);
}

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): no statement starts with `l`, only a value: a unary operator or a literal
bool Parser::onlyStartsValue(const Lexeme& l)
{
    bool unaryOperator = l.type == Lexeme::ReservedNot || l.type == '-' || l.type == '#';
    bool literal = l.type == Lexeme::Number || l.type == Lexeme::QuotedString || l.type == Lexeme::RawString ||
                   l.type == Lexeme::InterpStringBegin || l.type == Lexeme::InterpStringSimple || l.type == Lexeme::ReservedNil ||
                   l.type == Lexeme::ReservedTrue || l.type == Lexeme::ReservedFalse || l.type == Lexeme::Dot3;
    return unaryOperator || literal;
}

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): a statement that is an expression ending in a leave form after `or` or
// `and` (isLeaveStatement): `x or return v`, `ok and valid or break`, `#t > 0 or continue`, `done and break`,
// `x or y and continue`, or `x or do ... return`.
AstStat* Parser::parseOrLeaveStatement(AstExpr* expr, size_t errorsBeforeStatement)
{
    if (isLeaveStatement(expr))
    {
        // There is no value for `continue` to be a variable read in, so it is the keyword even in a module that uses
        // `continue` as a name (see resolveOrContinues)
        AstExprOkCoalesce* okLeave = asOkLeave(expr);
        if (okLeave)
            keepOrContinueKeyword(&okLeave->right);
        for (AstExprBinary* binary = expr->as<AstExprBinary>(); binary; binary = withoutGroups(binary->right)->as<AstExprBinary>())
            keepOrContinueKeyword(&binary->right);

        // Nothing around a statement can take a second value: `x or return a, b` meant to return both
        if (lexer.current().type == ',')
        {
            // the operator before the leave: `and` in `x or y and return a, b`, or the `?` of `x ? return a, b`
            AstExpr* leave = okLeave ? okLeave->right : nullptr;
            const char* introducer = "?";
            if (!okLeave)
            {
                AstExprBinary* guard = expr->as<AstExprBinary>();
                while (!asLeave(guard->right))
                    guard = withoutGroups(guard->right)->as<AstExprBinary>();
                leave = guard->right;
                introducer = guard->op == AstExprBinary::And ? "and" : "or";
            }

            // the shorthand's body is its one statement (a `do` still being typed has none)
            if (asLeave(leave)->body->body.size == 0 || asLeave(leave)->body->body.data[0]->is<AstStatGive>())
            {
                reportExtraGiveValues();
            }
            else
            {
                Location comma = lexer.current().location;
                nextLexeme();
                TempVector<AstExpr*> rest(scratchExpr);
                parseExprList(rest);
                report(
                    Location(comma, lexer.previousLocation()),
                    "'%s return' returns one value unless parenthesized: 'x %s (return a, b)'",
                    introducer,
                    introducer
                );
            }
        }

        AstStatExpr* node = allocator.alloc<AstStatExpr>(expr->location, expr);
        node->luwuOnly = true;
        return node;
    }

    // `v > 2 or v =` and `n ~` while `==` or `~=` is being typed: the `=` or `~`, and a value after it on its line, belong
    // to this incomplete statement instead of starting the next one
    if (lexer.current().type == '=' || lexer.current().type == '~')
    {
        unsigned int line = lexer.current().location.begin.line;
        nextLexeme();

        if (lexer.current().location.begin.line == line && !valueEnds(lexer.current()))
            parseExpr();
    }

    // in a `do` expression, a value where a statement goes was usually meant as the result
    if (functionStack.back().doExprDepth > 0)
        return reportIncompleteStatement(expr, errorsBeforeStatement, kGiveIncompleteStatement);

    if (FFlag::LuwuDoExpr)
        return reportIncompleteStatement(expr, errorsBeforeStatement, kOrLeaveIncompleteStatement);

    return reportIncompleteStatement(expr, errorsBeforeStatement, kIncompleteStatement);
}

// Luwu Guards (rfcs/control-flow/guards.md): `stat` is a leave, and an `if` starts on the line it ends on
bool Parser::leaveGuardFollows(AstStat* stat)
{
    // A `break` or `continue` outside a loop is wrapped in an error statement
    AstStatError* error = stat->as<AstStatError>();
    bool reportedLeave = error && error->statements.size != 0 && isStatLast(error->statements.data[error->statements.size - 1]);

    const Lexeme& next = lexer.current();
    bool ifOnSameLine = next.type == Lexeme::ReservedIf && next.location.begin.line == lexer.previousLocation().end.line;

    return (isStatLast(stat) || reportedLeave) && ifOnSameLine;
}

// Luwu Guards (rfcs/control-flow/guards.md): `<leave> if <condition>`, from the `if`
AstStat* Parser::parseLeaveGuard(AstStat* leave)
{
    Location ifLocation = lexer.current().location;
    nextLexeme(); // if

    AstExpr* condition = nullptr;
    if (valueEnds(lexer.current()))
        condition = reportExprError(lexer.current().location, {}, "Expected a condition after 'if'");
    else
        condition = parseExpr();

    // `continue if n =` while `==` or `~=` is being typed: one error, and the rest of the line belongs to the condition
    // instead of starting the next statement
    const Lexeme& next = lexer.current();
    bool comparisonTyped = (next.type == '=' || next.type == '~') && next.location.begin.line == condition->location.end.line;
    if (comparisonTyped)
    {
        unsigned int line = next.location.begin.line;
        report(next.location, "Expected '==' or '~=' to compare, got '%c'", char(next.type));
        nextLexeme();

        if (lexer.current().location.begin.line == line && !valueEnds(lexer.current()))
            parseExpr();
    }

    return makeLeaveGuard(leave, ifLocation, condition);
}

const LuwuFeature kLeaveGuardsFeature{"leave-first guards", /* plural= */ true, "LuwuDoExpr"};

// Luwu Guards (rfcs/control-flow/guards.md): the `if` statement a guard means, `if <condition> then <leave> end`
AstStatIf* Parser::makeLeaveGuard(AstStat* leave, const Location& ifLocation, AstExpr* condition)
{
    checkLuwuFeature(ifLocation, kLeaveGuardsFeature, FFlag::LuwuDoExpr);

    AstStatBlock* body = allocator.alloc<AstStatBlock>(leave->location, copy(&leave, 1), false);
    AstStatIf* node = allocator.alloc<AstStatIf>(
        Location(leave->location, condition->location), condition, body, nullptr, std::nullopt, std::nullopt, ifLocation
    );
    node->isLeaveGuard = true;
    node->luwuOnly = true;
    return node;
}

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): give exp
AstStat* Parser::parseGive()
{
    Location start = lexer.current().location;
    Name keyword(AstName(lexer.current().name), start);
    nextLexeme(); // give

    if (functionStack.back().comprehensionDoItem && lexer.current().type == '[')
        return parseComprehensionGive(start);

    // `give.x = 1`, `give = 1`, `give, a = ...`: code using a variable named `give`, which a `do` expression can't.
    // `give .{x}` gives a dot table.
    Lexeme::Type next = lexer.current().type;
    bool givesDotTable = destructurePatternFollows();
    bool usedAsName = (next == '.' && !givesDotTable) || next == ':' || next == '[' || next == '=' || next == ',';

    AstExpr* value = nullptr;

    if (usedAsName)
    {
        checkDoExprKeywordAsName(keyword);
        value = reportExprError(lexer.current().location, {}, "Expected a value after 'give'");
    }
    else
    {
        value = parseGiveValue();
    }

    // At the top of the block, the `give` ends the expression, and the `,` belongs to the list around it:
    // `f(a, do give b, c)`. Nested deeper, nothing else can own it.
    if (lexer.current().type == ',' && !doExprTopLevel)
        reportExtraGiveValues();

    AstStatGive* node = allocator.alloc<AstStatGive>(Location(start, value->location), value);
    node->luwuOnly = true;
    noteComprehensionGive(node);

    return node;
}

// Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): `give [key] = value` in a comprehension's `do` item, from the `[`
AstStat* Parser::parseComprehensionGive(const Location& start)
{
    CstExprTable::Item cst{Position::missing(), Position::missing(), Position::missing(), CstExprTable::Separator::Missing, Position::missing()};
    ComprehensionKeyedItem keyed = parseComprehensionKeyedItem(cst, parseErrors.size());

    Location location(start, keyed.value->location);
    AstStatComprehensionItem* item = allocator.alloc<AstStatComprehensionItem>(location, keyed.key, keyed.value);
    item->accumulate = keyed.accumulate;
    item->luwuOnly = true;

    // The item's brackets and `=`, the way a comprehension stores its item's
    if (options.storeCstData)
        cstNodeMap[item] = allocator.alloc<CstExprTable>(copy(&cst, 1));

    AstStatGive* give = allocator.alloc<AstStatGive>(location, keyed.value);
    give->item = item;
    give->luwuOnly = true;

    if (!givesFromComprehensionItem())
        report(location, "Only a table comprehension's 'do' item can 'give [key] = value', not a 'do' expression inside it");

    noteComprehensionGive(give);
    return give;
}

// Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): a `give` directly in a comprehension's `do` item must write a
// key exactly when the item's first `give` did. Other `give`s aren't the item's, and one still being typed (no value
// yet) decides nothing.
void Parser::noteComprehensionGive(AstStatGive* give)
{
    if (!givesFromComprehensionItem() || give->value->is<AstExprError>())
        return;

    ComprehensionDoItem& doItem = *functionStack.back().comprehensionDoItem;
    bool keyed = give->item != nullptr;

    if (!doItem.keyed)
        doItem.keyed = keyed;
    else if (*doItem.keyed != keyed)
        report(give->location, "A table comprehension's 'give's either all write '[key] = value' or all give values");

    if (keyed)
        doItem.givenItems.push_back(give->item);
}

// Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): is a `give` here directly in a comprehension's `do` item?
bool Parser::givesFromComprehensionItem()
{
    const Function& function = functionStack.back();
    return function.comprehensionDoItem && function.comprehensionDoItem->doExprDepth == function.doExprDepth;
}

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): the value after `give`, or an error where none can start
AstExpr* Parser::parseGiveValue()
{
    if (valueEnds(lexer.current()))
        return reportExprError(lexer.current().location, {}, "Expected a value after 'give'");

    return parseExpr();
}

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): the `, b, c` after a `give`'s value, which nothing can own
void Parser::reportExtraGiveValues()
{
    Location extra = lexer.current().location;
    TempVector<AstExpr*> rest(scratchExpr);
    nextLexeme();
    parseExprList(rest);
    report(Location(extra, lexer.previousLocation()), "'give' gives exactly one value");
}

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): tokens that end the expression a `do` expression is part of, so its
// block can't continue past them. Reaching one before the block's last statement is an error.
// Luwu: no statement starts with a closing bracket, so inside a table, call or parentheses one belongs to them. A block
// missing its `end` stops there instead of reading the rest of the file.
bool Parser::closesOpenBracket(const Lexeme& l)
{
    bool closingBracket = l.type == ')' || l.type == ']' || l.type == '}';
    return openBracketDepth > 0 && closingBracket;
}

bool Parser::doExprBodyFollow(const Lexeme& l)
{
    return l.type == ')' || l.type == ']' || l.type == '}' || l.type == ',' || l.type == Lexeme::ReservedThen;
}

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): no value can start at `l`, so a `give` or `or return` there has none
bool Parser::valueEnds(const Lexeme& l)
{
    // a statement keyword that can't start an expression (`if`, `function` and `do` can)
    bool startsStatement = l.type == Lexeme::ReservedLocal || l.type == Lexeme::ReservedReturn || l.type == Lexeme::ReservedBreak ||
                           l.type == Lexeme::ReservedWhile || l.type == Lexeme::ReservedFor || l.type == Lexeme::ReservedRepeat;

    // inside a `do` expression, `give` and `continue` are statement keywords too (see checkDoExprKeywordAsName)
    bool doExprKeyword = functionStack.back().doExprDepth > 0 && l.type == Lexeme::Name &&
                         (AstName(l.name) == "give" || AstName(l.name) == "continue");

    return blockFollow(l) || doExprBodyFollow(l) || l.type == ';' || startsStatement || doExprKeyword;
}

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): inside a `do` expression, `give` and `continue` can't name a
// variable. A name after `.` or `:`, a table key and a member name aren't variables and stay allowed.
void Parser::checkDoExprKeywordAsName(const Name& name)
{
    if (functionStack.back().doExprDepth == 0)
        return;

    if (name.name == "give" || name.name == "continue")
        report(
            name.location,
            "'%s' is a keyword inside a 'do' expression and can't name a variable there",
            name.name.value
        );
}

// Name
std::optional<Parser::Name> Parser::parseNameOpt(const char* context)
{
    if (lexer.current().type != Lexeme::Name)
    {
        reportNameError(context);

        return {};
    }

    Name result(AstName(lexer.current().name), lexer.current().location);

    nextLexeme();

    return result;
}

Parser::Name Parser::parseName(const char* context)
{
    if (std::optional<Name> name = parseNameOpt(context))
        return *name;

    Location location = lexer.current().location;
    location.end = location.begin;

    return Name(nameError, location);
}

// Luwu: parseNameOpt for a name that may not be typed yet. A new line starting with `const name` or a type alias is the
// next declaration, so the name is reported missing instead of read as `const` or `type` (`t.` or `local` above
// `const y = 1`).
std::optional<Parser::Name> Parser::parseNameBeforeDeclaration(const char* context)
{
    if (startsConstDeclaration() || startsTypeAliasDeclaration())
    {
        reportNameError(context);
        return {};
    }

    return parseNameOpt(context);
}

Parser::Name Parser::parseIndexName(const char* context, const Position& previous)
{
    if (std::optional<Name> name = parseNameBeforeDeclaration(context))
        return *name;

    // If we have a reserved keyword next at the same line, assume it's an incomplete name
    if (lexer.current().type >= Lexeme::Reserved_BEGIN && lexer.current().type < Lexeme::Reserved_END &&
        lexer.current().location.begin.line == previous.line)
    {
        Name result(AstName(lexer.current().name), lexer.current().location);

        nextLexeme();

        return result;
    }

    Location location = lexer.current().location;
    location.end = location.begin;

    return Name(nameError, location);
}

std::pair<AstArray<AstGenericType*>, AstArray<AstGenericTypePack*>> Parser::parseGenericTypeList(
    bool withDefaultValues,
    Position* openPosition,
    AstArray<Position>* commaPositions,
    Position* closePosition
)
{
    TempVector<AstGenericType*> names{scratchGenericTypes};
    TempVector<AstGenericTypePack*> namePacks{scratchGenericTypePacks};
    TempVector<Position> localCommaPositions{scratchPosition};

    if (lexer.current().type == '<')
    {
        Lexeme begin = lexer.current();
        if (openPosition)
            *openPosition = begin.location.begin;
        nextLexeme();

        bool seenPack = false;
        bool seenDefault = false;

        while (true)
        {
            Location nameLocation = lexer.current().location;
            AstName name = parseName().name;
            if (lexer.current().type == Lexeme::Dot3 || seenPack)
            {
                seenPack = true;

                Position ellipsisPosition = Position::missing();
                if (lexer.current().type != Lexeme::Dot3)
                    report(lexer.current().location, "Generic types come before generic type packs");
                else
                {
                    ellipsisPosition = lexer.current().location.begin;
                    nextLexeme();
                }

                if (withDefaultValues && lexer.current().type == '=')
                {
                    seenDefault = true;
                    Position equalsPosition = lexer.current().location.begin;
                    nextLexeme();

                    if (shouldParseTypePack(lexer))
                    {
                        AstTypePack* typePack = parseTypePack();

                        AstGenericTypePack* node = allocator.alloc<AstGenericTypePack>(nameLocation, name, typePack);
                        if (options.storeCstData)
                            cstNodeMap[node] = allocator.alloc<CstGenericTypePack>(ellipsisPosition, equalsPosition);
                        namePacks.push_back(node);
                    }
                    else
                    {
                        auto [type, typePack] = parseSimpleTypeOrPack();

                        if (type)
                            report(type->location, "Expected type pack after '=', got type");

                        AstGenericTypePack* node = allocator.alloc<AstGenericTypePack>(nameLocation, name, typePack);
                        if (options.storeCstData)
                            cstNodeMap[node] = allocator.alloc<CstGenericTypePack>(ellipsisPosition, equalsPosition);
                        namePacks.push_back(node);
                    }
                }
                else
                {
                    if (seenDefault)
                        report(lexer.current().location, "Expected default type pack after type pack name");

                    AstGenericTypePack* node = allocator.alloc<AstGenericTypePack>(nameLocation, name, nullptr);
                    if (options.storeCstData)
                        cstNodeMap[node] = allocator.alloc<CstGenericTypePack>(ellipsisPosition, Position::missing());
                    namePacks.push_back(node);
                }
            }
            else
            {
                if (withDefaultValues && lexer.current().type == '=')
                {
                    seenDefault = true;
                    Position equalsPosition = lexer.current().location.begin;
                    nextLexeme();

                    AstType* defaultType = parseType();

                    AstGenericType* node = allocator.alloc<AstGenericType>(nameLocation, name, defaultType);
                    if (options.storeCstData)
                        cstNodeMap[node] = allocator.alloc<CstGenericType>(equalsPosition);
                    names.push_back(node);
                }
                else
                {
                    if (seenDefault)
                        report(lexer.current().location, "Expected default type after type name");

                    AstGenericType* node = allocator.alloc<AstGenericType>(nameLocation, name, nullptr);
                    if (options.storeCstData)
                        cstNodeMap[node] = allocator.alloc<CstGenericType>(Position::missing());
                    names.push_back(node);
                }
            }

            if (lexer.current().type == ',')
            {
                if (commaPositions)
                    localCommaPositions.push_back(lexer.current().location.begin);
                nextLexeme();

                if (lexer.current().type == '>')
                {
                    report(lexer.current().location, "Expected type after ',' but got '>' instead");
                    break;
                }
            }
            else
                break;
        }

        bool closingBracketFound = expectMatchAndConsume('>', begin);
        if (closePosition && closingBracketFound)
            *closePosition = lexer.previousLocation().begin;
    }

    if (commaPositions)
        *commaPositions = copy(localCommaPositions);

    AstArray<AstGenericType*> generics = copy(names);
    AstArray<AstGenericTypePack*> genericPacks = copy(namePacks);
    return {generics, genericPacks};
}

AstArray<AstTypeOrPack> Parser::parseTypeParams(Position* openingPosition, TempVector<Position>* commaPositions, Position* closingPosition)
{
    TempVector<AstTypeOrPack> parameters{scratchTypeOrPack};

    if (lexer.current().type == '<')
    {
        Lexeme begin = lexer.current();
        if (openingPosition)
            *openingPosition = begin.location.begin;
        nextLexeme();

        while (true)
        {
            if (shouldParseTypePack(lexer))
            {
                AstTypePack* typePack = parseTypePack();
                parameters.push_back({{}, typePack});
            }
            else if (lexer.current().type == '(')
            {
                Location begin = lexer.current().location;
                AstType* type = nullptr;
                AstTypePack* typePack = nullptr;
                Lexeme::Type c = lexer.current().type;

                if (c != '|' && c != '&')
                {
                    auto typeOrTypePack = parseSimpleType(/* allowPack */ true, /* inDeclarationContext */ false);
                    type = typeOrTypePack.type;
                    typePack = typeOrTypePack.typePack;
                }

                // Consider the following type:
                //
                //  X<(T)>
                //
                // Is this a type pack or a parenthesized type? The
                // assumption will be a type pack, as that's what allows one
                // to express either a singular type pack or a potential
                // complex type.

                if (typePack)
                {
                    auto explicitTypePack = typePack->as<AstTypePackExplicit>();
                    if (explicitTypePack && explicitTypePack->typeList.tailType == nullptr && explicitTypePack->typeList.types.size == 1 &&
                        isTypeFollow(lexer.current().type))
                    {
                        // If we parsed an explicit type pack with a single
                        // type in it (something of the form `(T)`), and
                        // the next lexeme is one that follows a type
                        // (&, |, ?), then assume that this was actually a
                        // parenthesized type.
                        auto parenthesizedType = explicitTypePack->typeList.types.data[0];

                        AstTypeGroup* typeGroup = allocator.alloc<AstTypeGroup>(parenthesizedType->location, parenthesizedType);

                        if (options.storeCstData)
                        {
                            CstNode** cstNode = cstNodeMap.find(explicitTypePack);

                            LUAU_ASSERT(cstNode && *cstNode);
                            if (cstNode && *cstNode)
                            {
                                CstTypePackExplicit* cstExplicitTypePack = (*cstNode)->as<CstTypePackExplicit>();
                                LUAU_ASSERT(cstExplicitTypePack);

                                if (cstExplicitTypePack)
                                    cstNodeMap[typeGroup] = allocator.alloc<CstTypeGroup>(cstExplicitTypePack->closeParenthesesPosition);
                            }
                        }

                        parameters.push_back({parseTypeSuffix(typeGroup, begin), {}});
                    }
                    else
                    {
                        // Otherwise, it's a type pack.
                        parameters.push_back({{}, typePack});
                    }
                }
                else
                {
                    // There's two cases in which `typePack` will be null:
                    // - We try to parse a simple type or a type pack, and
                    //   we get a simple type: there's no ambiguity and
                    //   we attempt to parse a complex type.
                    // - The next lexeme was a `|` or `&` indicating a
                    //   union or intersection type with a leading
                    //   separator. We just fall right into
                    //   `parseTypeSuffix`, which allows its first
                    //   argument to be `nullptr`
                    parameters.push_back({parseTypeSuffix(type, begin), {}});
                }
            }
            else if (lexer.current().type == '>' && parameters.empty())
            {
                break;
            }
            else
            {
                parameters.push_back({parseType(), {}});
            }

            if (lexer.current().type == ',')
            {
                if (commaPositions)
                    commaPositions->push_back(lexer.current().location.begin);
                nextLexeme();
            }
            else
                break;
        }

        bool closingBracketFound = expectMatchAndConsume('>', begin);
        if (closingPosition && closingBracketFound)
            *closingPosition = lexer.previousLocation().begin;
    }

    return copy(parameters);
}

std::optional<AstArray<char>> Parser::parseCharArray(AstArray<char>* originalString)
{
    LUAU_ASSERT(
        lexer.current().type == Lexeme::QuotedString || lexer.current().type == Lexeme::RawString ||
        lexer.current().type == Lexeme::InterpStringSimple
    );

    scratchData.assign(lexer.current().data, lexer.current().getLength());
    if (originalString)
        *originalString = copy(scratchData);

    if (lexer.current().type == Lexeme::QuotedString || lexer.current().type == Lexeme::InterpStringSimple)
    {
        if (!Lexer::fixupQuotedString(scratchData))
        {
            nextLexeme();
            return std::nullopt;
        }
    }
    else
    {
        Lexer::fixupMultilineString(scratchData);
    }

    AstArray<char> value = copy(scratchData);
    nextLexeme();
    return value;
}

AstExpr* Parser::parseString()
{
    Location location = lexer.current().location;

    AstExprConstantString::QuoteStyle style = AstExprConstantString::QuoteStyle::QuotedSimple;
    switch (lexer.current().type)
    {
    case Lexeme::QuotedString:
    case Lexeme::InterpStringSimple:
        style = AstExprConstantString::QuoteStyle::QuotedSimple;
        break;
    case Lexeme::RawString:
        style = AstExprConstantString::QuoteStyle::QuotedRaw;
        break;
    default:
        LUAU_ASSERT(false && "Invalid string type");
    }

    CstExprConstantString::QuoteStyle fullStyle = CstExprConstantString::QuoteStyle::QuotedDouble;
    unsigned int blockDepth = 0;
    if (options.storeCstData)
        std::tie(fullStyle, blockDepth) = extractStringDetails();

    AstArray<char> originalString;
    if (std::optional<AstArray<char>> value = parseCharArray(options.storeCstData ? &originalString : nullptr))
    {
        AstExprConstantString* node = allocator.alloc<AstExprConstantString>(location, *value, style);
        if (options.storeCstData)
            cstNodeMap[node] = allocator.alloc<CstExprConstantString>(originalString, fullStyle, blockDepth);
        return node;
    }
    else
        return reportExprError(location, {}, "String literal contains malformed escape sequence");
}

// Luwu: reports `{{` in an interpolated string. The lexer's token ends right before the braces.
AstExpr* Parser::parseInterpDoubleBrace(const Location& location)
{
    Position braces = lexer.current().location.end;
    nextLexeme();

    AstExprError* error =
        reportExprError(location, {}, "Double braces are not permitted within interpolated strings; did you mean '\\{'?");
    addEditToReported(location, Location(braces, 2), "\\{");
    return error;
}

AstExpr* Parser::parseInterpString()
{
    TempVector<AstArray<char>> strings(scratchString);
    TempVector<AstArray<char>> sourceStrings(scratchString2);
    TempVector<Position> stringPositions(scratchPosition);
    TempVector<AstExpr*> expressions(scratchExpr);

    Location startLocation = lexer.current().location;
    Location endLocation;

    do
    {
        Lexeme currentLexeme = lexer.current();
        LUAU_ASSERT(
            currentLexeme.type == Lexeme::InterpStringBegin || currentLexeme.type == Lexeme::InterpStringMid ||
            currentLexeme.type == Lexeme::InterpStringEnd || currentLexeme.type == Lexeme::InterpStringSimple
        );

        endLocation = currentLexeme.location;

        scratchData.assign(currentLexeme.data, currentLexeme.getLength());

        if (options.storeCstData)
        {
            sourceStrings.push_back(copy(scratchData));
            stringPositions.push_back(currentLexeme.location.begin);
        }

        if (!Lexer::fixupQuotedString(scratchData))
        {
            nextLexeme();
            return reportExprError(Location{startLocation, endLocation}, {}, "Interpolated string literal contains malformed escape sequence");
        }

        AstArray<char> chars = copy(scratchData);

        nextLexeme();

        strings.push_back(chars);

        if (currentLexeme.type == Lexeme::InterpStringEnd || currentLexeme.type == Lexeme::InterpStringSimple)
        {
            break;
        }

        bool errorWhileChecking = false;

        switch (lexer.current().type)
        {
        case Lexeme::InterpStringMid:
        case Lexeme::InterpStringEnd:
        {
            errorWhileChecking = true;
            nextLexeme();
            expressions.push_back(reportExprError(endLocation, {}, "Malformed interpolated string, expected expression inside '{}'"));
            break;
        }
        case Lexeme::BrokenString:
        {
            errorWhileChecking = true;
            nextLexeme();
            expressions.push_back(reportExprError(endLocation, {}, "Malformed interpolated string; did you forget to add a '`'?"));
            break;
        }
        default:
            expressions.push_back(parseExpr());
        }

        if (errorWhileChecking)
        {
            break;
        }

        switch (lexer.current().type)
        {
        case Lexeme::InterpStringBegin:
        case Lexeme::InterpStringMid:
        case Lexeme::InterpStringEnd:
            break;
        case Lexeme::BrokenInterpDoubleBrace:
            return parseInterpDoubleBrace(endLocation);
        case Lexeme::BrokenString:
            nextLexeme();
            LUAU_FALLTHROUGH;
        case Lexeme::Eof:
        {
            AstArray<AstArray<char>> stringsArray = copy(strings);
            AstArray<AstExpr*> exprs = copy(expressions);
            AstExprInterpString* node = allocator.alloc<AstExprInterpString>(Location{startLocation, lexer.previousLocation()}, stringsArray, exprs);
            if (options.storeCstData)
                cstNodeMap[node] = allocator.alloc<CstExprInterpString>(copy(sourceStrings), copy(stringPositions));
            if (auto top = lexer.peekBraceStackTop())
            {
                // We are in a broken interpolated string, the top of the stack is non empty, we are missing '}'
                if (*top == Lexer::BraceType::InterpolatedString)
                    report(lexer.previousLocation(), "Malformed interpolated string; did you forget to add a '}'?");
            }
            else
            {
                // We are in a broken interpolated string, the top of the stack is empty, we are missing '`'.
                report(lexer.previousLocation(), "Malformed interpolated string; did you forget to add a '`'?");
            }
            return node;
        }
        default:
            return reportExprError(endLocation, {}, "Malformed interpolated string, got %s", lexer.current().toString().c_str());
        }
    } while (true);

    AstArray<AstArray<char>> stringsArray = copy(strings);
    AstArray<AstExpr*> expressionsArray = copy(expressions);
    AstExprInterpString* node = allocator.alloc<AstExprInterpString>(Location{startLocation, endLocation}, stringsArray, expressionsArray);
    if (options.storeCstData)
        cstNodeMap[node] = allocator.alloc<CstExprInterpString>(copy(sourceStrings), copy(stringPositions));
    return node;
}

LUAU_NOINLINE AstExpr* Parser::parseExplicitTypeInstantiationExpr(Position start, AstExpr& basedOnExpr)
{
    CstExprExplicitTypeInstantiation* cstNode = nullptr;
    if (options.storeCstData)
    {
        cstNode = allocator.alloc<CstExprExplicitTypeInstantiation>(CstTypeInstantiation{});
    }

    Location endLocation;
    AstArray<AstTypeOrPack> typesOrPacks = parseTypeInstantiationExpr(cstNode ? &cstNode->instantiation : nullptr, &endLocation);

    AstExpr* expr = allocator.alloc<AstExprInstantiate>(Location(start, endLocation.end), &basedOnExpr, typesOrPacks);

    if (options.storeCstData)
    {
        cstNodeMap[expr] = cstNode;
    }

    return expr;
}

AstArray<AstTypeOrPack> Parser::parseTypeInstantiationExpr(CstTypeInstantiation* cstNodeOut, Location* endLocationOut)
{
    LUAU_ASSERT(lexer.current().type == '<' && lexer.lookahead().type == '<');

    if (cstNodeOut)
    {
        cstNodeOut->leftArrow1Position = lexer.current().location.begin;
    }

    Lexeme begin = lexer.current();
    lexer.next();

    TempVector<Position> commaPositions = TempVector{scratchPosition};

    AstArray<AstTypeOrPack> typeOrPacks = parseTypeParams(
        cstNodeOut ? &cstNodeOut->leftArrow2Position : nullptr,
        cstNodeOut ? &commaPositions : nullptr,
        cstNodeOut ? &cstNodeOut->rightArrow1Position : nullptr
    );

    if (cstNodeOut)
    {
        cstNodeOut->commaPositions = copy(commaPositions);

        if (lexer.current().type == '>')
        {
            cstNodeOut->rightArrow2Position = lexer.current().location.begin;
        }
    }

    if (endLocationOut)
    {
        *endLocationOut = lexer.current().location;
    }

    expectMatchAndConsume('>', begin);
    return typeOrPacks;
}


// Luwu Destructuring (rfcs/destructuring.md): `.1` right after an expression, with no space. The lexer reads `.1` as a
// number, and `x.1.2` as the one malformed number `.1.2`.
bool Parser::positionIndexFollows()
{
    const Lexeme& current = lexer.current();
    bool dotNumber = current.type == Lexeme::Number && current.getLength() > 0 && current.data[0] == '.';
    return dotNumber && destructuringAvailable() && current.location.begin == lexer.previousLocation().end;
}

// `expr.1.2`: a positional read for each `.N`
AstExpr* Parser::parsePositionIndex(Position start, AstExpr* expr)
{
    Lexeme number = lexer.current();
    std::string written(number.data, number.getLength());

    // The lexer reads the whole chain as one number, so each `.N` after the first counts toward the recursion limit here,
    // as a suffix does in parsePrimaryExpr
    for (size_t i = 1; i < written.size(); i++)
    {
        if (written[i] == '.')
            incrementRecursionCounter("expression");
    }

    nextLexeme();

    // each `.N` covers its dot and digits, which sit on one line
    size_t dot = 0;
    while (dot < written.size())
    {
        size_t next = written.find('.', dot + 1);
        if (next == std::string::npos)
            next = written.size();

        Position segmentBegin{number.location.begin.line, number.location.begin.column + unsigned(dot)};
        Position segmentEnd{number.location.begin.line, number.location.begin.column + unsigned(next)};
        Location digits{Position{segmentBegin.line, segmentBegin.column + 1}, segmentEnd};

        // Luwu Tags (rfcs/tags.md): `.0` reads a tag's field
        std::string segment = written.substr(dot + 1, next - dot - 1);
        bool zero = FFlag::DebugLuwuTags && segment == "0";
        unsigned position = zero ? 0 : parsePositionNumber(Location(segmentBegin, segmentEnd), segment, "x.1");
        if (position == 0 && !zero)
            return allocator.alloc<AstExprError>(Location(start, number.location.end), copy({expr}), unsigned(parseErrors.size() - 1));

        AstExpr* index = allocator.alloc<AstExprConstantNumber>(digits, double(position));
        AstExprIndexExpr* read = allocator.alloc<AstExprIndexExpr>(Location(start, segmentEnd), expr, index);
        read->positional = true;
        expr = read;
        dot = next;
    }

    return expr;
}

namespace
{

// Luwu Integers (rfcs/integers.md): a suffix that makes a number literal an integer
struct IntegerSuffix
{
    const char* text;
    IntegerMode mode;
    // Upstream Luau's `i`. It's a parse error, recovered as `int` so the rest of the expression still checks.
    bool upstream;
};

// Longer suffixes come before the shorter ones they end with: `i16` before `i`
constexpr IntegerSuffix kIntegerSuffixes[] = {
    {"int", IntegerMode_Dynamic, false},
    {"i8", IntegerMode_I8, false},
    {"u8", IntegerMode_U8, false},
    {"i16", IntegerMode_I16, false},
    {"u16", IntegerMode_U16, false},
    {"i32", IntegerMode_I32, false},
    {"u32", IntegerMode_U32, false},
    {"i64", IntegerMode_I64, false},
    {"u64", IntegerMode_U64, false},
    {"i", IntegerMode_Dynamic, true},
};

// The integer suffix `literal` ends with, if any. Underscores are already removed, so `7_u64` is `7u64` here.
const IntegerSuffix* findIntegerSuffix(const std::string& literal)
{
    for (const IntegerSuffix& suffix : kIntegerSuffixes)
    {
        size_t length = strlen(suffix.text);
        bool endsWithSuffix = literal.size() > length && literal.compare(literal.size() - length, length, suffix.text) == 0;
        if (endsWithSuffix)
            return &suffix;
    }

    return nullptr;
}

// The largest magnitude a literal of a sized `mode` can be written with. A negated signed literal gets one more, for
// the smallest value (`-128i8`).
uint64_t largestIntegerLiteral(IntegerMode mode, bool negated)
{
    int bits = 64;
    bool isSigned = false;
    switch (mode)
    {
    case IntegerMode_I8:
        bits = 8;
        isSigned = true;
        break;
    case IntegerMode_U8:
        bits = 8;
        break;
    case IntegerMode_I16:
        bits = 16;
        isSigned = true;
        break;
    case IntegerMode_U16:
        bits = 16;
        break;
    case IntegerMode_I32:
        bits = 32;
        isSigned = true;
        break;
    case IntegerMode_U32:
        bits = 32;
        break;
    case IntegerMode_I64:
        isSigned = true;
        break;
    default:
        break;
    }

    if (isSigned)
        return (uint64_t(1) << (bits - 1)) - (negated ? 0 : 1);

    return bits == 64 ? UINT64_MAX : (uint64_t(1) << bits) - 1;
}

// The suffix written for `mode`: `u8`, `int`, ...
const char* integerSuffixText(IntegerMode mode)
{
    for (const IntegerSuffix& suffix : kIntegerSuffixes)
    {
        if (suffix.mode == mode && !suffix.upstream)
            return suffix.text;
    }

    LUAU_UNREACHABLE();
}

// The mode to suggest for a negated unsigned literal: the narrowest signed mode at least as wide as `mode` that holds
// `-magnitude`, or `int` when none does
IntegerMode signedModeForNegated(IntegerMode mode, uint64_t magnitude)
{
    constexpr IntegerMode kSignedModes[] = {IntegerMode_I8, IntegerMode_I16, IntegerMode_I32, IntegerMode_I64};

    for (IntegerMode candidate : kSignedModes)
    {
        // A signed mode is as wide as an unsigned one when its largest value is half of the unsigned one's
        bool wideEnough = largestIntegerLiteral(candidate, false) >= largestIntegerLiteral(mode, false) / 2;
        if (wideEnough && magnitude <= largestIntegerLiteral(candidate, true))
            return candidate;
    }

    return IntegerMode_Dynamic;
}

// The range of a sized `mode` as written in an error, like `-128 to 127`
std::string integerModeRange(IntegerMode mode)
{
    uint64_t largest = largestIntegerLiteral(mode, false);
    bool isSigned = largestIntegerLiteral(mode, true) != largest;
    if (isSigned)
        return "-" + std::to_string((unsigned long long)largest + 1) + " to " + std::to_string((unsigned long long)largest);

    return "0 to " + std::to_string((unsigned long long)largest);
}

} // namespace

AstExpr* Parser::parseNumber()
{
    Location start = lexer.current().location;

    std::optional<Position> minus = negatedNumberStart;
    negatedNumberStart.reset();
    bool negated = minus.has_value();

    scratchData.assign(lexer.current().data, lexer.current().getLength());
    AstArray<char> sourceData;
    if (options.storeCstData)
        sourceData = copy(scratchData);

    // Luwu: report `.5` in a Luwu file and keep its value for the rest of the parse.
    bool needsLeadingZero = FFlag::LuwuDecimalsNeedLeadingZero && options.language == Language::Luwu && scratchData[0] == '.';
    if (needsLeadingZero)
    {
        report(start, "Write '0%s' instead of '%s'; numbers in Luwu files start with a digit", scratchData.c_str(), scratchData.c_str());
        addEditToReported(start, start, "0" + scratchData);
    }

    // Remove all internal _ - they don't hold any meaning and this allows parsing code to just pass the string pointer to strtod et al
    if (scratchData.find('_') != std::string::npos)
    {
        scratchData.erase(std::remove(scratchData.begin(), scratchData.end(), '_'), scratchData.end());
    }

    const IntegerSuffix* suffix = findIntegerSuffix(scratchData);

    if (suffix)
    {
        std::string written(lexer.current().data, lexer.current().getLength());

        // Luwu Integers (rfcs/integers.md): upstream Luau's `7i` isn't kept for Luau modules (see the RFC's Compatibility
        // section). The literal still parses when the feature is off, so nothing after it cascades.
        bool luauInteger = suffix->upstream && options.language != Language::Luwu;
        if (luauInteger && options.language == Language::Lua)
            report(
                start, "Integers such as '%s' aren't supported in Lua modules. Consider migrating this module to Luwu to use Luwu's integers", written.c_str()
            );
        else if (luauInteger)
            report(
                start,
                "Luau integers such as '%s' are no longer supported by the Luwu VM nor by Luau. Consider migrating this module to "
                "Luwu to use Luwu's integers",
                written.c_str()
            );
        else
            checkLuwuFeature(start, kIntegersFeature, FFlag::DebugLuwuIntegers);

        scratchData.erase(scratchData.size() - strlen(suffix->text));
        IntegerMode mode = suffix->mode;
        nextLexeme();

        // Luwu Integers (rfcs/integers.md): in a Luwu module, upstream Luau's `7i` is recovered as `7int`
        if (suffix->upstream && !luauInteger)
        {
            std::string digits = written.substr(0, written.size() - 1);
            report(
                start,
                "Write '%sint' or '%si64' instead of '%s': Luwu sizes integers with 'u8' and 'i8' up to 'u64' and 'i64', or 'int' "
                "for integers of dynamic size",
                digits.c_str(),
                digits.c_str(),
                written.c_str()
            );
        }

        int base = 10;
        size_t prefixLength = 0;
        if (scratchData.size() > 2 && scratchData[0] == '0' && (scratchData[1] == 'x' || scratchData[1] == 'X'))
        {
            base = 16;
            prefixLength = 2;
        }
        else if (scratchData.size() > 2 && scratchData[0] == '0' && (scratchData[1] == 'b' || scratchData[1] == 'B'))
        {
            base = 2;
            prefixLength = 2;
        }

        uint64_t magnitude = 0;
        ParseIntResult parsed = parseIntegerMagnitude(scratchData.c_str() + prefixLength, base, magnitude);

        if (parsed == ParseIntResult::Malformed)
            return reportExprError(start, {}, "Malformed integer");

        AstExprConstantInteger* node = nullptr;
        if (mode == IntegerMode_Dynamic)
        {
            bool fitsInline = parsed == ParseIntResult::Ok && magnitude <= uint64_t(INT64_MAX);
            if (fitsInline)
                node = allocator.alloc<AstExprConstantInteger>(start, int64_t(magnitude), ConstantNumberParseResult::Ok);
            else if (base == 10)
                node = allocator.alloc<AstExprConstantInteger>(start, copy(scratchData).data, ConstantNumberParseResult::HeapInteger);
            else if (parsed == ParseIntResult::Ok)
                node = allocator.alloc<AstExprConstantInteger>(
                    start, copy(std::to_string((unsigned long long)magnitude)).data, ConstantNumberParseResult::HeapInteger
                );
            else
                return reportExprError(start, {}, "Write '%s' in decimal: only decimal integer literals can be larger than 64 bits", written.c_str());
        }
        else
        {
            // Luwu Integers (rfcs/integers.md): an unsigned literal can't be negated. The literal still parses, and
            // the error suggests a signed mode that holds the value.
            bool negatedUnsigned = negated && isUnsignedIntegerMode(mode) && parsed == ParseIntResult::Ok;
            if (negatedUnsigned)
            {
                // `-0u8` only needs its minus removed
                std::string replacement = written;
                if (magnitude != 0)
                {
                    std::string digits = written.substr(0, written.size() - strlen(suffix->text));
                    replacement = "-" + digits + integerSuffixText(signedModeForNegated(mode, magnitude));
                }

                Location literal(*minus, start.end);
                report(
                    literal,
                    "Write '%s' instead of '-%s': unsigned integers can't be negative",
                    replacement.c_str(),
                    written.c_str()
                );
                addEditToReported(literal, literal, std::move(replacement));
            }

            // Out of range is reported but still gives a literal, so the rest of the expression checks
            bool fits = parsed == ParseIntResult::Ok && magnitude <= largestIntegerLiteral(mode, negated);
            if (!fits && !negatedUnsigned)
                report(start, "'%s' is out of range for %s (%s)", written.c_str(), suffix->text, integerModeRange(mode).c_str());

            node = allocator.alloc<AstExprConstantInteger>(start, wrapIntegerToMode(int64_t(magnitude), mode), ConstantNumberParseResult::Ok);
        }

        node->mode = mode;

        if (options.storeCstData)
            cstNodeMap[node] = allocator.alloc<CstExprConstantInteger>(sourceData);
        return node;
    }
    else
    {
        double value = 0;
        ConstantNumberParseResult result = parseDouble(value, scratchData.c_str());
        nextLexeme();

        if (result == ConstantNumberParseResult::Malformed)
            return reportExprError(start, {}, "Malformed number");

        if (FFlag::LuwuOctalLiterals && hasOctalPrefix(scratchData.c_str()))
            checkLuwuFeature(start, kOctalLiteralsFeature, /* enabled= */ true);

        AstExprConstantNumber* node = allocator.alloc<AstExprConstantNumber>(start, value, result);
        if (options.storeCstData)
            cstNodeMap[node] = allocator.alloc<CstExprConstantNumber>(sourceData);
        return node;
    }
}

AstLocal* Parser::pushLocal(const Binding& binding)
{
    const Name& name = binding.name;
    checkDoExprKeywordAsName(name);

    if (name.name == "continue")
        continueNameUses++;
    AstLocal*& local = localMap[name.name];

    local = allocator.alloc<AstLocal>(
        name.name, name.location, /* shadow= */ local, functionStack.size() - 1, functionStack.back().loopDepth, binding.annotation, binding.isConst
    );
    local->attributes = binding.attributes;

    pushLocalInScope(local);

    return local;
}

// Luwu Classes (rfcs/classes): bring a class's primary constructor parameters into scope for a
// field initializer expression, the only place they are visible. Their AstLocals were created once,
// at the depth of the synthesized `__init`, by parseClassPrimaryConstructor; this re-enters them into
// the scope chain, and the caller's restoreLocals takes them back out.
void Parser::pushClassPrimaryConstructorParams(AstClassPrimaryConstructor* primaryConstructor)
{
    for (AstLocal* arg : primaryConstructor->args)
    {
        AstLocal*& local = localMap[arg->name];
        arg->shadow = local;
        local = arg;

        pushLocalInScope(arg);
    }
}

unsigned int Parser::saveLocals()
{
    return unsigned(localStack.size());
}

void Parser::restoreLocals(unsigned int offset)
{
    for (size_t i = localStack.size(); i > offset; --i)
    {
        AstLocal* l = localStack[i - 1];

        localMap[l->name] = l->shadow;
    }

    localStack.resize(offset);
}

bool Parser::expectAndConsume(char value, const char* context)
{
    return expectAndConsume(static_cast<Lexeme::Type>(static_cast<unsigned char>(value)), context);
}

bool Parser::expectAndConsume(Lexeme::Type type, const char* context)
{
    if (lexer.current().type != type)
        return expectAndConsumeFailWithLookahead(type, context);

    nextLexeme();
    return true;
}

// Luwu: a type the user hasn't written yet, for an error already reported. It sits where the code so far stops, so the
// node doesn't reach into the next line's code.
AstTypeError* Parser::missingTypeHere()
{
    Position stop = lexer.previousLocation().end;
    return allocator.alloc<AstTypeError>(Location(stop, stop), AstArray<AstType*>{}, /* isMissing= */ true, unsigned(parseErrors.size() - 1));
}

// Luwu: whether the next token is on the line where the code so far stops
bool Parser::continuesOnSameLine()
{
    return lexer.current().location.begin.line == lexer.previousLocation().end.line;
}

// Luwu: whether a new line starts with `const name` where a value or name was expected. Valid Luau <= 0.730 could read
// that as a global named `const` followed by a statement on its line; Luwu reads it as a declaration, as KeywordShadow
// already warns it will.
bool Parser::startsConstDeclaration()
{
    // called for every name the parser meets, so it only looks ahead past a `const`
    Lexeme current = lexer.current();
    bool isConst = current.type == Lexeme::Name && AstName(current.name) == "const";
    if (!isConst)
        return false;

    Lexeme next = lexer.lookahead();
    bool nameFollows = next.type == Lexeme::Name && next.location.begin.line == current.location.end.line;

    return nameFollows && !continuesOnSameLine();
}

// Luwu Traits (rfcs/classes/traits.md): whether a class or trait member starts where a trait's name was expected.
// The name isn't typed yet then (`needs Status.` above `associated tag Manager`).
bool Parser::startsClassMember()
{
    if (lexer.current().type != Lexeme::Name)
        return false;

    Lexeme next = lexer.lookahead();

    // `name: string` or `name = 1`: neither can follow a trait's name
    if (next.type == ':' || next.type == '=')
        return true;

    // `tag` can also name a trait. A line that starts a member has a name or `function` after the word.
    AstName word(lexer.current().name);
    bool isMemberWord =
        CLASS_AND_TRAIT_KEYWORDS.count(word.value) > 0 || word == "variant" || word == "associated" || word == "enum" || word == "tag";
    bool declaresOnThisLine = (next.type == Lexeme::Name || next.type == Lexeme::ReservedFunction) &&
                              next.location.begin.line == lexer.current().location.end.line;

    return isMemberWord && declaresOnThisLine && !continuesOnSameLine();
}

// Luwu: whether a new line starts a type alias (`type Name =`, `type Name<`, `type function`, `export type`) where a
// value or name was expected. Valid Luau <= 0.730 could read `type` there as the global function followed by a
// statement on its line (`Name = {}`); Luwu reads it as the declaration it looks like, as for `const`.
bool Parser::startsTypeAliasDeclaration()
{
    // called for every name the parser meets, so it only looks ahead past a `type` or `export`
    const Lexeme& current = lexer.current();
    if (current.type != Lexeme::Name)
        return false;

    AstName word(current.name);
    if ((word != "type" && word != "export") || continuesOnSameLine())
        return false;

    Lexer probe = lexer;
    unsigned int line = current.location.begin.line;
    const Lexeme* next = &nextToken(probe);
    if (word == "export")
    {
        if (next->type != Lexeme::Name || AstName(next->name) != "type" || next->location.begin.line != line)
            return false;
        next = &nextToken(probe);
    }

    if (next->location.begin.line != line)
        return false;
    if (next->type == Lexeme::ReservedFunction)
        return true;
    if (next->type != Lexeme::Name)
        return false;

    Lexeme::Type after = nextToken(probe).type;
    return after == '=' || after == '<';
}

// Luwu Export Values (rfcs/export-values.md): whether the token after `export` is on a new line and starts a statement
// that can't be exported, as when `export` is typed above `set()`. `export` followed by any of these is a parse error
// either way. Stopping here only decides where the error goes.
bool Parser::startsUnexportableStatement()
{
    if (continuesOnSameLine())
        return false;

    if (lexer.current().type == Lexeme::ReservedLocal || startsConstDeclaration())
        return true;

    if (nextLineStartsStatement(cantFollowBindingName))
        return true;

    // without this check, `obj:method()` reads as the name `obj` annotated with the type `method`
    if (!nextLineStartsStatement([](const Lexeme& afterName) { return afterName.type == ':'; }))
        return false;

    Lexer probe = lexer;
    nextToken(probe); // `:`
    const Lexeme& method = nextToken(probe);
    bool named = method.type == Lexeme::Name && AstName(method.name) != "typeof";
    if (!named)
        return false;

    Lexeme::Type call = nextToken(probe).type;
    return call == '(' || call == '{' || call == Lexeme::QuotedString || call == Lexeme::RawString;
}

// Luwu: the statement being parsed already reported an error (`local function` with no name yet), so what follows
// from it isn't reported again
bool Parser::statementReportedError()
{
    return !parseErrors.empty() && statementStart <= parseErrors.back().getLocation().begin;
}

// Luwu: the next line is a statement of its own, though the one being parsed still needs a value or name. It starts
// with a name, isn't indented past the statement being parsed, and the token after the name can't continue this
// statement. Code like that fails to parse either way: this only decides where the error goes, so the next line parses
// on its own instead of being read into the unfinished one. Valid code parses the same however it's indented.
bool Parser::nextLineStartsStatement(bool (*cantContinue)(const Lexeme& afterName))
{
    const Lexeme& current = lexer.current();
    if (current.type != Lexeme::Name || continuesOnSameLine())
        return false;

    bool indentedPastStatement = current.location.begin.column > statementStart.column;
    if (indentedPastStatement)
        return false;

    Lexeme afterName = lexer.lookahead();
    bool sameLine = afterName.location.begin.line == current.location.end.line;
    return sameLine && cantContinue(afterName);
}

// Luwu: expectAndConsume, returning whether the token was consumed: true also when it came after one stray token, which
// expectAndConsume skips but reports as false. A caller that stops parsing at a missing token uses this to tell whether
// what follows the token is there to parse.
bool Parser::consumeExpected(Lexeme::Type type, const char* context)
{
    bool present = lexer.current().type == type || lexer.lookahead().type == type;
    expectAndConsume(type, context);
    return present;
}

// LUAU_NOINLINE is used to limit the stack cost due to std::string objects, and to increase caller performance since this code is cold
LUAU_NOINLINE bool Parser::expectAndConsumeFailWithLookahead(Lexeme::Type type, const char* context)
{
    expectAndConsumeFail(type, context);

    // check if this is an extra token and the expected token is next
    if (lexer.lookahead().type == type)
    {
        // skip invalid and consume expected
        nextLexeme();
        nextLexeme();
    }

    return false;
}

// LUAU_NOINLINE is used to limit the stack cost due to std::string objects, and to increase caller performance since this code is cold
LUAU_NOINLINE void Parser::expectAndConsumeFail(Lexeme::Type type, const char* context)
{
    reportExpected(lexer.current().location, type, context);
}

// Luwu: expectAndConsumeFail's error, reported at `location` instead of at the current token
LUAU_NOINLINE void Parser::reportExpected(const Location& location, Lexeme::Type type, const char* context)
{
    std::string typeString = Lexeme(Location(Position(0, 0), 0), type).toString();
    std::string currLexemeString = lexer.current().toString();

    if (context)
        report(location, "Expected %s when parsing %s, got %s", typeString.c_str(), context, currLexemeString.c_str());
    else
        report(location, "Expected %s, got %s", typeString.c_str(), currLexemeString.c_str());
}

bool Parser::expectMatchAndConsume(char value, const MatchLexeme& begin, bool searchForMissing)
{
    Lexeme::Type type = static_cast<Lexeme::Type>(static_cast<unsigned char>(value));

    if (lexer.current().type != type)
    {
        expectMatchAndConsumeFail(type, begin);

        return expectMatchAndConsumeRecover(value, begin, searchForMissing);
    }
    else
    {
        nextLexeme();

        return true;
    }
}

// LUAU_NOINLINE is used to limit the stack cost due to std::string objects, and to increase caller performance since this code is cold
LUAU_NOINLINE bool Parser::expectMatchAndConsumeRecover(char value, const MatchLexeme& begin, bool searchForMissing)
{
    Lexeme::Type type = static_cast<Lexeme::Type>(static_cast<unsigned char>(value));

    if (searchForMissing)
    {
        // previous location is taken because 'current' lexeme is already the next token
        unsigned currentLine = lexer.previousLocation().end.line;

        // search to the end of the line for expected token
        // we will also stop if we hit a token that can be handled by parsing function above the current one
        Lexeme::Type lexemeType = lexer.current().type;

        while (currentLine == lexer.current().location.begin.line && lexemeType != type && matchRecoveryStopOnToken[lexemeType] == 0)
        {
            nextLexeme();
            lexemeType = lexer.current().type;
        }

        if (lexemeType == type)
        {
            nextLexeme();

            return true;
        }
    }
    else
    {
        // check if this is an extra token and the expected token is next
        if (lexer.lookahead().type == type)
        {
            // skip invalid and consume expected
            nextLexeme();
            nextLexeme();

            return true;
        }
    }

    return false;
}

// LUAU_NOINLINE is used to limit the stack cost due to std::string objects, and to increase caller performance since this code is cold
LUAU_NOINLINE void Parser::expectMatchAndConsumeFail(Lexeme::Type type, const MatchLexeme& begin, const char* extra)
{
    std::string typeString = Lexeme(Location(Position(0, 0), 0), type).toString();
    std::string matchString = Lexeme(Location(Position(0, 0), 0), begin.type).toString();

    if (lexer.current().location.begin.line == begin.position.line)
        report(
            lexer.current().location,
            "Expected %s (to close %s at column %d), got %s%s",
            typeString.c_str(),
            matchString.c_str(),
            begin.position.column + 1,
            lexer.current().toString().c_str(),
            extra ? extra : ""
        );
    else
        report(
            lexer.current().location,
            "Expected %s (to close %s at line %d), got %s%s",
            typeString.c_str(),
            matchString.c_str(),
            begin.position.line + 1,
            lexer.current().toString().c_str(),
            extra ? extra : ""
        );
}

// LUAU_NOINLINE is used to limit the stack cost of callers inlining it
LUAU_NOINLINE bool Parser::expectMatchEndAndConsume(Lexeme::Type type, const MatchLexeme& begin)
{
    if (lexer.current().type != type)
        return expectMatchEndAndConsumeFailWithLookahead(type, begin);

    if (type == Lexeme::ReservedEnd)
        noteEndClosing(begin.position);

    // If the token matches on a different line and a different column, it suggests misleading indentation
    // This can be used to pinpoint the problem location for a possible future *actual* mismatch
    if (lexer.current().location.begin.line != begin.position.line && lexer.current().location.begin.column != begin.position.column &&
        endMismatchSuspect.position.line < begin.position.line) // Only replace the previous suspect with more recent suspects
    {
        endMismatchSuspect = begin;
    }

    nextLexeme();

    return true;
}

// LUAU_NOINLINE is used to limit the stack cost due to std::string objects, and to increase caller performance since this code is cold
LUAU_NOINLINE bool Parser::expectMatchEndAndConsumeFailWithLookahead(Lexeme::Type type, const MatchLexeme& begin)
{
    if (endMismatchSuspect.type != Lexeme::Eof && endMismatchSuspect.position.line > begin.position.line)
    {
        std::string matchString = Lexeme(Location(Position(0, 0), 0), endMismatchSuspect.type).toString();
        std::string suggestion = format("; did you forget to close %s at line %d?", matchString.c_str(), endMismatchSuspect.position.line + 1);

        expectMatchAndConsumeFail(type, begin, suggestion.c_str());
    }
    else
    {
        expectMatchAndConsumeFail(type, begin);
    }

    // check if this is an extra token and the expected token is next
    if (lexer.lookahead().type == type)
    {
        // skip invalid and consume expected
        nextLexeme();
        nextLexeme();

        return true;
    }

    return false;
}

template<typename T>
AstArray<T> Parser::copy(const T* data, size_t size)
{
    AstArray<T> result;

    result.data = size ? static_cast<T*>(allocator.allocate(sizeof(T) * size)) : nullptr;
    result.size = size;

    // This is equivalent to std::uninitialized_copy, but without the exception guarantee
    // since our types don't have destructors
    for (size_t i = 0; i < size; ++i)
        new (result.data + i) T(data[i]);

    return result;
}

template<typename T>
AstArray<T> Parser::copy(const TempVector<T>& data)
{
    return copy(data.empty() ? nullptr : &data[0], data.size());
}

template<typename T>
AstArray<T> Parser::copy(std::initializer_list<T> data)
{
    return copy(data.size() == 0 ? nullptr : data.begin(), data.size());
}

AstArray<char> Parser::copy(const std::string& data)
{
    AstArray<char> result = copy(data.c_str(), data.size() + 1);

    result.size = data.size();

    return result;
}

void Parser::incrementRecursionCounter(const char* context)
{
    recursionCounter++;

    if (recursionCounter > unsigned(FInt::LuauRecursionLimit))
    {
        ParseError::raise(lexer.current().location, "Exceeded allowed recursion depth; simplify your %s to make the code compile", context);
    }
}

void Parser::report(const Location& location, const char* format, va_list args)
{
    // To reduce number of errors reported to user for incomplete statements, we skip multiple errors at the same location
    // For example, consider 'local a = (((b + ' where multiple tokens haven't been written yet
    skippedReport = !parseErrors.empty() && location == parseErrors.back().getLocation();
    if (skippedReport)
        return;

    std::string message = vformat(format, args);

    // when limited to a single error, behave as if the error recovery is disabled
    if (FInt::LuauParseErrorLimit == 1)
        throw ParseError(location, message);

    parseErrors.emplace_back(location, message);
    if (lexer.current().type == Lexeme::BrokenUnicode && location == lexer.current().location)
        addConfusableFix();

    if (parseErrors.size() >= unsigned(FInt::LuauParseErrorLimit) && !options.noErrorLimit)
        ParseError::raise(location, "Reached error limit (%d)", int(FInt::LuauParseErrorLimit));
}

void Parser::report(const Location& location, const char* format, ...)
{
    va_list args;
    va_start(args, format);
    report(location, format, args);
    va_end(args);
}

void Parser::reportWithNote(const Location& location, const Location& noteLocation, const std::string& noteMessage, const char* format, ...)
{
    size_t reported = parseErrors.size();

    va_list args;
    va_start(args, format);
    report(location, format, args);
    va_end(args);

    // an error at the same location as the last one isn't reported again (see report)
    if (parseErrors.size() > reported)
        parseErrors.back().setNote(noteLocation, noteMessage);
}

// Luwu: attaches `fix` to the error just reported at `location`. An error at the same location as the one before it isn't
// reported (see report), and then the fix belongs to nothing.
void Parser::addFixToReported(const Location& location, ParseError::Fix fix)
{
    if (!skippedReport && !parseErrors.empty() && parseErrors.back().getLocation() == location)
        parseErrors.back().addFix(std::move(fix));
}

// Luwu: the fix for the error just reported at a character that looks like one Luwu uses (`–` for `-`). Curly quotes are
// replaced in pairs.
void Parser::addConfusableFix()
{
    const char* intended = lexer.current().codepoint ? findConfusable(lexer.current().codepoint) : nullptr;
    if (!intended)
        return;

    Location location = lexer.current().location;
    std::string written = sourceAt(location);
    const char* closing = nullptr;
    if (written == "\xE2\x80\x9C") // left double quote
        closing = "\xE2\x80\x9D";
    else if (written == "\xE2\x80\x98") // left single quote
        closing = "\xE2\x80\x99";
    else if (written == "\xE2\x80\x9D" || written == "\xE2\x80\x99") // the opening quote's fix replaces both
        return;

    size_t begin = lexer.offsetOf(location.end);
    size_t end = begin;
    while (closing && !lexer.source(end, end + 1).empty() && lexer.source(end, end + 1) != "\n" && lexer.source(end, end + 3) != closing)
        end++;

    if (closing && lexer.source(end, end + 3) == closing)
    {
        std::string inside(lexer.source(begin, end));
        Location quoted(location.begin, Position(location.end.line, location.end.column + unsigned(end - begin) + 3));
        addEditToReported(location, quoted, intended + inside + intended);
        return;
    }

    addEditToReported(location, location, intended);
}

// Luwu Destructuring (rfcs/destructuring.md): reports a destructuring statement that starts at `location` with no `local` or `const`
void Parser::reportDestructuringNeedsKeyword(const Location& location)
{
    Location before(location.begin, location.begin);
    report(location, "%s", kDestructuringNeedsKeywordError);
    addEditToReported(location, before, "local ");
    addEditToReported(location, before, "const ");
}

static std::string_view trimmedCode(std::string_view code)
{
    size_t first = code.find_first_not_of(" \t\r\n");
    size_t last = code.find_last_not_of(" \t\r\n");
    return first == std::string_view::npos ? std::string_view() : code.substr(first, last - first + 1);
}

// Luwu: `code` in quotes for a fix's title, cut after its first line or 40 bytes
static std::string quotedCode(std::string_view code)
{
    code = trimmedCode(code);

    constexpr size_t kMaxLength = 40;
    size_t length = std::min(code.find_first_of("\r\n"), kMaxLength);
    if (length >= code.size())
        return "'" + std::string(code) + "'";

    // a cut inside a UTF-8 character moves to its start
    while (length > 0 && (static_cast<unsigned char>(code[length]) & 0xC0) == 0x80)
        length--;
    return "'" + std::string(code.substr(0, length)) + "...'";
}

void Parser::addEditToReported(const Location& location, const Location& range, std::string replacement)
{
    auto isWord = [](std::string_view text)
    {
        return !text.empty() && (isalnum(static_cast<unsigned char>(text[0])) || text[0] == '_');
    };
    auto isBlank = [](std::string_view text)
    {
        return text == " " || text == "\t";
    };

    size_t begin = lexer.offsetOf(range.begin);
    size_t end = lexer.offsetOf(range.end);
    auto charAt = [&](size_t offset)
    {
        return lexer.source(offset, offset + 1);
    };
    auto charBefore = [&](size_t offset)
    {
        return offset > 0 ? charAt(offset - 1) : std::string_view();
    };

    std::string_view replaced = lexer.source(begin, end);
    std::string title;
    Location edited = range;

    if (replacement.empty())
    {
        title = "Remove " + quotedCode(replaced);

        while (isBlank(charAt(end)))
        {
            end++;
            edited.end.column++;
        }

        std::string_view next = charAt(end);
        bool endsPhrase = next.empty() || next == "\n" || next == "\r" || next == "," || next == ")";
        while (endsPhrase && isBlank(charBefore(begin)) && edited.begin.column > 0)
        {
            begin--;
            edited.begin.column--;
        }

        // nothing else is on the line, so the line goes too
        if (charAt(end) == "\n" && edited.begin.column == 0)
            edited.end = Position(edited.end.line + 1, 0);
        else if (isWord(charBefore(begin)) && isWord(charAt(end)))
            replacement = " ";
    }
    else
    {
        if (replaced.empty())
            title = "Insert " + quotedCode(replacement);
        else if (trimmedCode(replaced) == trimmedCode(replacement))
            title = "Fix the spaces around " + quotedCode(replaced);
        else if (replacement == "(" + std::string(replaced) + ")")
            title = "Put " + quotedCode(replaced) + " in parentheses";
        else
            title = "Replace " + quotedCode(replaced) + " with " + quotedCode(replacement);

        if (isWord(charBefore(begin)) && isWord(replacement))
            replacement.insert(0, " ");
        if (isWord(std::string_view(replacement).substr(replacement.size() - 1)) && isWord(charAt(end)))
            replacement += " ";
    }

    addFixToReported(location, {std::move(title), edited, std::move(replacement)});
}

std::string Parser::sourceAt(const Location& location) const
{
    return std::string(lexer.source(lexer.offsetOf(location.begin), lexer.offsetOf(location.end)));
}

LUAU_NOINLINE void Parser::reportNameError(const char* context)
{
    // Luwu Unicode Identifiers (rfcs/unicode-identifiers.md): a letter the lexer didn't read as a name needs the flag
    // or a .luwu file
    const Lexeme& current = lexer.current();
    bool unicodeName = current.type == Lexeme::BrokenUnicode && Unicode::isIdentifierStart(int32_t(current.codepoint));
    if (unicodeName)
    {
        checkLuwuFeature(current.location, kUnicodeNamesFeature, FFlag::DebugLuwuUnicodeIdentifiers);
        return;
    }

    if (context)
        report(lexer.current().location, "Expected identifier when parsing %s, got %s", context, lexer.current().toString().c_str());
    else
        report(lexer.current().location, "Expected identifier, got %s", lexer.current().toString().c_str());
}

AstStatError* Parser::reportStatError(
    const Location& location,
    const AstArray<AstExpr*>& expressions,
    const AstArray<AstStat*>& statements,
    const char* format,
    ...
)
{
    va_list args;
    va_start(args, format);
    report(location, format, args);
    va_end(args);

    return allocator.alloc<AstStatError>(location, expressions, statements, unsigned(parseErrors.size() - 1));
}

// Luwu: "Classes", from a feature name that starts a sentence.
static std::string capitalized(const char* name)
{
    std::string result = name;
    if (!result.empty() && result[0] >= 'a' && result[0] <= 'z')
        result[0] = char(result[0] - 'a' + 'A');
    return result;
}

// Luwu: what to say about a Luwu-only feature in a Luau module. A runtime gets one line; static analysis gets the
// ways out as a Help section.
static std::string luwuOnlyFeatureMessage(const LuwuFeature& feature, bool analysis)
{
    if (!analysis)
        return format("attempt to use a Luwu-only feature in a Luau module: %s", feature.name);

    return format(
        "%s %s a Luwu-only feature.\n"
        "\n"
        "Help (Luwu-only feature):\n"
        "  • Consider migrating to a .luwu module if this environment supports Luwu\n"
        "  • Alternatively, you may transpile Luwu code to Luau code via the 'ast' library; see Luwu documentation on "
        "existing transpilers and usage",
        capitalized(feature.name).c_str(),
        feature.plural ? "are" : "is"
    );
}

// Luwu: what to say about a Luwu feature whose FFlag is off.
static std::string disabledFeatureMessage(const LuwuFeature& feature, bool analysis)
{
    if (!analysis)
        return format("attempt to use disabled Luwu feature %s; enable via FFlag '%s'", feature.name, feature.flag);

    return format(
        "%s %s currently disabled.\n"
        "\n"
        "Help (Disabled Luwu feature):\n"
        "  • If this environment supports %s at runtime, enable the '%s' FFlag in your editor's configuration options",
        capitalized(feature.name).c_str(),
        feature.plural ? "are" : "is",
        feature.name,
        feature.flag
    );
}

bool Parser::checkLuwuFeature(const Location& location, const LuwuFeature& feature, bool enabled)
{
    // A Luau module can't use the feature at all, so turning the flag on wouldn't help
    if (options.language != Language::Luwu)
    {
        report(location, "%s", luwuOnlyFeatureMessage(feature, options.analysisErrors).c_str());
        return false;
    }

    if (!enabled)
    {
        report(location, "%s", disabledFeatureMessage(feature, options.analysisErrors).c_str());
        return false;
    }

    return true;
}

bool Parser::luauClassModule() const
{
    return options.language != Language::Luwu && luauClassCompat();
}

AstStatError* Parser::reportLuwuFeatureStat(const Location& location, const AstArray<AstExpr*>& expressions, const LuwuFeature& feature)
{
    checkLuwuFeature(location, feature, /* enabled= */ false);
    return allocator.alloc<AstStatError>(location, expressions, AstArray<AstStat*>{}, unsigned(parseErrors.size() - 1));
}

AstExprError* Parser::reportExprError(const Location& location, const AstArray<AstExpr*>& expressions, const char* format, ...)
{
    va_list args;
    va_start(args, format);
    report(location, format, args);
    va_end(args);

    return allocator.alloc<AstExprError>(location, expressions, unsigned(parseErrors.size() - 1));
}

AstTypeError* Parser::reportTypeError(const Location& location, const AstArray<AstType*>& types, const char* format, ...)
{
    va_list args;
    va_start(args, format);
    report(location, format, args);
    va_end(args);

    return allocator.alloc<AstTypeError>(location, types, false, unsigned(parseErrors.size() - 1));
}

AstTypeError* Parser::reportMissingTypeError(const Location& parseErrorLocation, const Location& astErrorLocation, const char* format, ...)
{
    va_list args;
    va_start(args, format);
    report(parseErrorLocation, format, args);
    va_end(args);

    return allocator.alloc<AstTypeError>(astErrorLocation, AstArray<AstType*>{}, true, unsigned(parseErrors.size() - 1));
}

// Luwu: a `--@[nolint...]` or `--@[lint...]` comment
static bool isLintScopeComment(const Lexeme& comment)
{
    const std::string_view text(comment.data, comment.getLength());
    for (std::string_view name : {"@[nolint", "@[lint"})
    {
        if (text.substr(0, name.size()) != name)
            continue;

        if (text.size() == name.size() || !(isalnum(static_cast<unsigned char>(text[name.size()])) || text[name.size()] == '_'))
            return true;
    }
    return false;
}

static bool hasNonAsciiByte(const char* text)
{
    for (; *text; text++)
    {
        if (static_cast<unsigned char>(*text) >= 0x80)
            return true;
    }
    return false;
}

// Luwu: a line pasted from elsewhere that can't be code (Lexer::pastedLineType)
static bool isPastedLine(Lexeme::Type type)
{
    return type == Lexeme::PastedCodeFence || type == Lexeme::ConflictMarkerStart || type == Lexeme::ConflictMarker ||
           type == Lexeme::ConflictMarkerEnd;
}

void Parser::nextLexeme()
{
    pendingCommentAttributes.clear();

    Lexeme::Type type = lexer.next(/* skipComments= */ false, true).type;

    while (type == Lexeme::BrokenComment || type == Lexeme::Comment || type == Lexeme::BlockComment || isPastedLine(type))
    {
        const Lexeme& lexeme = lexer.current();

        // Luwu: a pasted line is reported once and skipped, so the code around it parses as if it weren't there. A conflict
        // is reported at its `<<<<<<<`, and the lexer skips its other side, so only the first side is parsed. A marker
        // with no `<<<<<<<` before it is reported where it is.
        if (isPastedLine(type))
        {
            if (type == Lexeme::PastedCodeFence)
                report(
                    lexeme.location,
                    "Got unexpected markdown codeblock or malformed interpolated string; did you mean to remove this code fence or put it "
                    "in a doc comment (--[=[)?"
                );
            else if (type == Lexeme::ConflictMarkerStart || !insideMergeConflict)
                report(
                    lexeme.location,
                    "Unresolved merge conflict: keep the code you want from each side, then remove the '<<<<<<<', '|||||||', '=======' "
                    "and '>>>>>>>' lines"
                );

            if (type == Lexeme::ConflictMarkerStart)
                insideMergeConflict = true;
            else if (type == Lexeme::ConflictMarkerEnd)
                insideMergeConflict = false;

            type = lexer.next(/* skipComments= */ false, /* updatePrevLocation= */ false).type;
            continue;
        }

        if (options.captureComments)
            commentLocations.push_back(Comment{lexeme.type, lexeme.location});

        // Subtlety: Broken comments are weird because we record them as comments AND pass them to the parser as a lexeme.
        // The parser will turn this into a proper syntax error.
        if (lexeme.type == Lexeme::BrokenComment)
            return;

        // Comments starting with ! are called "hot comments" and contain directives for type checking / linting / compiling
        // Luwu: so are `--@[nolint(...)]` and `--@[lint(...)]`, the attributes written as comments. Upstream can't parse
        // `@[nolint]`, so a comment is the only way a Luau or Lua file can turn a lint off for one statement.
        const bool directive = lexeme.type == Lexeme::Comment && lexeme.getLength() && lexeme.data[0] == '!';
        const bool attribute = lexeme.type == Lexeme::Comment && lexeme.getLength() >= 2 && lexeme.data[0] == '@' && lexeme.data[1] == '[';
        if (directive || attribute)
        {
            const char* text = lexeme.data;

            unsigned int end = lexeme.getLength();
            while (end > 0 && isSpace(text[end - 1]))
                --end;

            // A directive's content starts after its '!'; an attribute's includes its '@'
            const unsigned int start = directive ? 1 : 0;
            hotcomments.push_back({hotcommentHeader, lexeme.location, std::string(text + start, text + end), attribute});
        }

        // Luwu Attributes (rfcs/attributes-for-types-variables-fields-classes.md): `--@[...]` is an attribute written
        // as a comment. Luau and Lua files need it outside functions, where upstream can't parse attributes. The linter
        // applies `--@[nolint(...)]` and `--@[lint(...)]` to the next statement itself, whatever statement it is.
        if (FFlag::LuwuAttributesEverywhere && attribute && !isLintScopeComment(lexeme))
            pendingCommentAttributes.push_back(lexeme);

        type = lexer.next(/* skipComments= */ false, /* updatePrevLocation= */ false).type;
    }

    // Luwu Unicode Identifiers (rfcs/unicode-identifiers.md): the lexer reads Unicode names in every module, so a Luau
    // module gets the Luwu-only error instead of an unexpected character
    bool unicodeNameInLuau = type == Lexeme::Name && options.language != Language::Luwu && FFlag::DebugLuwuUnicodeIdentifiers;
    if (unicodeNameInLuau && hasNonAsciiByte(lexer.current().name))
        checkLuwuFeature(lexer.current().location, kUnicodeNamesFeature, true);
}

} // namespace Luau
