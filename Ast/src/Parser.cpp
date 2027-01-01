// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/Parser.h"

#include "ParserInternal.h"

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
LUAU_FASTFLAG(DebugLuwuClassesInFunctions)
LUAU_FASTFLAGVARIABLE(DebugLuwuFinalBindings)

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

namespace
{

const LuwuFeature kDefaultArgumentsFeature{"default arguments", /* plural= */ true, "LuwuDefaultArguments"};
// Luwu Export Values (rfcs/export-values.md): exporting values (`export x = v`, `export function`). Upstream only has
// them behind LuauExportValueSyntax, which its library and Roblox leave off, so they're Luwu's. `export type` is ordinary
// Luau.
const LuwuFeature kExportsFeature{"exported values", /* plural= */ true, "LuauExportValueSyntax"};
const LuwuFeature kOkOperatorsFeature{"'?' operators", /* plural= */ true, "DebugLuwuOkOperators"};
const LuwuFeature kTryExpressionsFeature{"'try' expressions", /* plural= */ true, "DebugLuwuTryExpressions"};
const LuwuFeature kErrorHintsFeature{"error hints", /* plural= */ true, "DebugLuwuTryExpressions"};
const LuwuFeature kIntegersFeature{"integers", /* plural= */ true, "DebugLuwuIntegers"};
const char* const kIncompleteStatement = "Incomplete statement: expected assignment or a function call";
// Luwu try expressions: `try e` with arms that hold statements, see parseTryStat
const char* const kTryBeforeMatchStatement = "Replace both keywords with 'try' to match against the result of a protected expression";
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

// Luwu Destructuring (rfcs/destructuring.md): destructuring always declares new locals, never assigns existing ones.
const char* const kDestructuringNeedsKeywordError = "Destructuring declares new locals; start it with 'local' or 'const'";
const LuwuFeature kDestructuringFeature{"destructuring", /* plural= */ false, "LuwuDestructuring"};
const LuwuFeature kDotTableFeature{"'.{...}' table constructors", /* plural= */ true, "LuwuDestructuring"};
const char* const kDotTableMissingBraceError = "Expected '{' after '.': '.{x, y}' builds a table from the locals 'x' and 'y'";
const char* const kDotTableFieldError = "Fields in '.{...}' are names or 'key = value'; use '{...}' for list items and '[key]' fields";
const LuwuFeature kOctalLiteralsFeature{"octal number literals", /* plural= */ true, "LuwuOctalLiterals"};
const LuwuFeature kUnicodeNamesFeature{"Unicode names", /* plural= */ true, "DebugLuwuUnicodeIdentifiers"};
const LuwuFeature kNegationTypesFeature{"negation types", /* plural= */ true, "DebugLuwuNegationTypes"};

const LuwuFeature kFinalBindingsFeature{"final bindings", /* plural= */ true, "DebugLuwuFinalBindings"};

const char* const kOuterLocalInTypeFunction = "Type function cannot reference outer local '%s'";
const char* const kAssignedFinal = "'%s' is final and can't be reassigned (declared on line %d)";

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
    // True for an attribute that changes how a function compiles. Written as a comment (`--@[native]`) it's off: people
    // comment such an attribute out to turn it off.
    bool changesCompilation = false;
    // True for an attribute that upstream Luau has too. Upstream can't parse any other attribute.
    bool inLuau = false;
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
    case AstAttr::Context::TypeFunction:
        return "a type function";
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
    {"checked", AstAttr::Type::Checked, AstAttr::Context::AnyFunction, "functions", nullptr, {}, nullptr, /* changesCompilation */ false, /* inLuau */ true},
    {"native", AstAttr::Type::Native, AstAttr::Context::AnyFunction, "functions", nullptr, {}, nullptr, /* changesCompilation */ true, /* inLuau */ true},
    {"deprecated",
     AstAttr::Type::Deprecated,
     AstAttr::Context::Any,
     nullptr,
     kDeprecatedArgumentFields,
     deprecatedArgsValidator,
     nullptr,
     /* changesCompilation */ false,
     /* inLuau */ true},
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
      {},
      nullptr,
      /* changesCompilation */ true},
     &FFlag::LuwuNoinlineAttribute},
    // Luwu user-defined refinements: parsed by parseTruthyAttribute, since its second argument is a type
    {{"truthy", AstAttr::Type::Truthy, AstAttr::Context::AnyFunction, "functions", nullptr, {}}, &FFlag::DebugLuwuUserDefinedRefinements},
    {{"inline",
      AstAttr::Type::Inline,
      AstAttr::Context::InlinableFunction,
      "a local function, a const function, a class method or a function expression",
      nullptr,
      inlineArgsValidator,
      "(\"why this function should be inlined\")",
      /* changesCompilation */ true},
     &FFlag::DebugLuwuEncourageInline},
};

static AttributeInfo attributeInfo(const AttributeEntry& entry)
{
    return AttributeInfo{
        entry.name,
        entry.type,
        entry.allowedContexts,
        entry.argumentFields,
        entry.requiredArguments,
        entry.changesCompilation,
        entry.inLuau,
    };
}

std::vector<AttributeInfo> getKnownAttributes()
{
    std::vector<AttributeInfo> result;

    for (int i = 0; kAttributeEntries[i].name; ++i)
        result.push_back(attributeInfo(kAttributeEntries[i]));

    for (const auto& entry : kFlaggedAttributeEntries)
    {
        if (*entry.flag)
            result.push_back(attributeInfo(entry.entry));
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

// Whether `text`, a comment that starts with `@[`, names an attribute that works as a comment.
static bool startsWithCommentAttribute(std::string_view text)
{
    size_t start = 2;
    while (start < text.size() && isSpace(text[start]))
        start++;

    size_t end = std::min(text.find_first_of(" \t,(){}[]\"'", start), text.size());

    const AttributeEntry* entry = findAttributeEntry(std::string(text.substr(start, end - start)).c_str());
    return entry && !entry->changesCompilation;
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

        return ParseResult{nullptr, 0, {}, p.parseErrors, {}, std::move(p.cstNodeMap), {}};
    }
}

ParseResult Parser::finishParse(Parser& p, AstStatBlock* root, const char* buffer, size_t bufferSize)
{
    if (p.options.luwon)
        checkLuwonSyntax(root, p.parseErrors);

    if (!p.globs.empty())
        p.useCamelCaseInGlobs(root);

    size_t lines = p.lexer.current().location.end.line + (bufferSize > 0 && buffer[bufferSize - 1] != '\n');

    return ParseResult{root, lines, std::move(p.hotcomments), std::move(p.parseErrors), std::move(p.commentLocations), std::move(p.cstNodeMap), std::move(p.blockClasses.blocks)};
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
    // classes and tags in a block hoist with any of these flags. Only DebugLuwuFinalBindings reports the code that breaks the
    // rules of a final binding.
    , nameUses{
          (FFlag::DebugLuwuFinalBindings || FFlag::DebugLuwuClassesInFunctions || FFlag::DebugLuwuTags) && options.language == Language::Luwu
      }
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
        bool hasNoBody = tag && tag->isTag();
        if (!hasNoBody)
            return false;

        const char* name = tag->name->name.value;
        if (functions == 0)
        {
            report(lexer.current().location, "Remove this 'end': tag '%s' has no body to end", name);
            addEditToReported(lexer.current().location, lexer.current().location, "");
        }
        else
        {
            Location afterHeader(tag->location.end, tag->location.end);
            report(afterHeader, "Write 'with' here to give tag '%s' a body for its functions", name);
            addEditToReported(afterHeader, afterHeader, " with");
        }

        nextLexeme();
        return true;
    }

    return false;
}

// Luwu Traits (rfcs/classes/traits.md): a class statement reads the traits it implements when it runs. A trait declared
// further down the block is nil there. The same goes for the traits those traits need: implementing the class resolves their
// `needs`.
void Parser::checkTraitsDeclaredBeforeUse(AstStatBlock* block)
{
    // Luwu Nested Declarations (rfcs/nested-declarations.md): nested classes and traits run in the order they're written too
    std::vector<const AstStatClass*> declarations;
    for (AstStat* stat : block->body)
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

    // The trait of the block that a reference names
    auto blockTrait = [&](AstExpr* expr) -> const AstStatClass*
    {
        std::optional<std::string> name = spellMemberChain(expr);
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
        std::string note = format("Move '%s' below this %s", cls->name->name.value, trait->kindName());
        unsigned line = trait->location.begin.line + 1;

        if (neededBy)
            reportWithNote(
                header(cls),
                header(trait),
                note,
                "Move this %s below %s '%s' (line %u): '%s' relies on '%s' (needed by trait '%s') being fully initialized "
                "before its declaration",
                cls->kindName(),
                trait->kindName(),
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
                "Move this %s below %s '%s' (line %u): '%s' relies on '%s' being fully initialized before its declaration",
                cls->kindName(),
                trait->kindName(),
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
            const AstStatClass* listed = blockTrait(ref.trait);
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
                    const AstStatClass* neededTrait = blockTrait(needed.trait);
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

    // Luwu try expressions: a `try` in a block takes its own arms, even when the block is in a condition or a `match` subject
    BracketDepthScope subjectScope{matchSubjectBracketDepth, std::nullopt};
    BracketDepthScope whenScope{whenClauseBracketDepth, std::nullopt};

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
    inArmBeforeAnother = outerInArmBeforeAnother;
    enclosingBodyStart = outerEnclosingBodyStart;

    const Location location = Location(prevPosition, lexer.current().location.begin);

    AstStatBlock* block = allocator.alloc<AstStatBlock>(location, copy(body));
    bool declaresClass = std::any_of(
        block->body.begin(),
        block->body.end(),
        [](AstStat* stat)
        {
            AstStatClass* cls = stat->as<AstStatClass>();
            return cls && cls->isBlockScoped();
        }
    );
    if (declaresClass)
    {
        blockClasses.blocks.push_back(block);
        if (FFlag::DebugLuwuFinalBindings)
            checkTraitsDeclaredBeforeUse(block);
    }
    return block;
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

    bool startsFinal = FFlag::DebugLuwuFinalBindings && leading == "final";
    bool destructuringWithoutKeyword = destructurePatternFollows() && leading != "const" && leading != "type" && !startsFinal;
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

    if (!nameUses.uses.empty() && nameUses.uses.back().expr == expr)
        nameUses.uses.back().expr = nullptr;

    if (ident == "type")
    {
        validateTypeAttributes(commentAttributes);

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

    // Luwu Tags (rfcs/tags.md): `tag Name` and `tag Name with ... end`. `tag` is only a keyword where a declaration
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
                return parseExportedType(expr->location, expr->location, commentAttributes);
            }
            // Luwu: `export value = y` is `export const value = y`
            else if (current.type == Lexeme::Name)
            {
                return parseExportValue(expr->location, expr->location, commentAttributes);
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

    // Luwu Final Bindings (rfcs/final-bindings.md): `final` is a variable's name unless a name, `function`, or a pattern follows it
    if (FFlag::DebugLuwuFinalBindings && ident == "final" &&
        (lexer.current().type == Lexeme::Name || lexer.current().type == Lexeme::ReservedFunction || destructurePatternFollows()))
    {
        checkLuwuFeature(expr->location, kFinalBindingsFeature, /* enabled= */ true);
        // allow(parser-recursion): the next statement is a class, trait, enum, or tag declaration and can't start with `final` too
        if (reportFinalBeforeClass(expr->location))
            return parseStat();

        return parseLocal(expr->location, expr->location, commentAttributes, true, nullptr, /* isFinal= */ true);
    }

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
    BracketDepthScope whenScope{whenClauseBracketDepth, openBracketDepth};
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

    BracketDepthScope whenScope{whenClauseBracketDepth, openBracketDepth};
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
    size_t firstContinue = nameUses.continues.size();

    functionStack.back().loopDepth++;

    AstStatBlock* body = parseBlockNoScope();

    functionStack.back().loopDepth--;

    Lexeme matchUntil = lexer.current();
    bool hasUntil = expectMatchEndAndConsume(Lexeme::ReservedUntil, matchRepeat);
    body->hasEnd = hasUntil;
    Position untilPosition = hasUntil ? lexer.previousLocation().begin : Position::missing();

    size_t firstUseInCondition = nameUses.uses.size();
    AstExpr* cond = parseExpr();

    reportSkippedFinalLocals(firstContinue, firstUseInCondition);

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

    if (nameUses.enabled)
        nameUses.continues.push_back({start.begin, functionStack.size(), functionStack.back().loopDepth});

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

        BracketDepthScope whenScope{whenClauseBracketDepth, openBracketDepth};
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
            BracketDepthScope whenScope{whenClauseBracketDepth, openBracketDepth};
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

AstExpr* Parser::checkLValue(AstExpr* expr)
{
    if (!isExprLValue(expr))
        return reportLValueError(expr);

    // The name that was just parsed is the last use
    if (nameUses.enabled && (expr->is<AstExprLocal>() || expr->is<AstExprGlobal>()))
    {
        LUAU_ASSERT(!nameUses.uses.empty() && nameUses.uses.back().expr == expr);
        nameUses.uses.back().isAssigned = true;
    }

    return expr;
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
    AstExpr* expr = checkLValue(parseFunctionName(hasself, debugname));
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
        if (parsingCommentAttributes && entry->changesCompilation)
            return entry->type;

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
            if (attr->type == *type)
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

    if (options.language != Language::Luwu)
    {
        for (size_t i = commentAttributes.size; i < attributes.size(); ++i)
        {
            if (std::optional<ParseError::Fix> fix = commentAttributeFix(attributes[i]->location))
                attributes[i]->commentFix = allocator.alloc<AstAttr::CommentFix>(AstAttr::CommentFix{copy(fix->title), fix->range, copy(fix->replacement)});
        }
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

        const AttributeEntry* entry = findAttributeEntry(attr->name.value);
        if (entry && !AstAttr::contextAllows(entry->allowedContexts, context))
            reportAttributeNotAllowed(attr->location, attr->name.value, entry->allowedPositionsHint, context);
        else if (!attr->comment)
            checkAttributeLanguage(attr->location, attr->name.value, attr->args.size != 0, context);
    }
}

void Parser::reportStatementAttributes(const AstArray<AstAttr*>& attributes)
{
    for (const AstAttr* attr : attributes)
    {
        // An unknown attribute was already reported when it was parsed
        if (attr->type != AstAttr::Type::Unknown)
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
    // A compiler skips these comments. Only static analysis reads an attribute written as a comment.
    if (pendingCommentAttributes.empty() || !options.analysisErrors)
        return {nullptr, 0};

    TempVector<AstAttr*> attributes(scratchAttr);
    for (const Lexeme& comment : pendingCommentAttributes)
    {
        if (!startsWithCommentAttribute(std::string_view(comment.data, comment.getLength())))
            continue;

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

        for (AstAttr* attribute : parsed)
        {
            const AttributeEntry* entry = findAttributeEntry(attribute->name.value);
            if (entry && entry->changesCompilation)
                continue;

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
    if (std::optional<ParseError::Fix> fix = commentAttributeFix(location))
        addFixToReported(location, std::move(*fix));
}

// Luwu Attributes (rfcs/attributes-for-types-variables-fields-classes.md): the fix that writes the attribute just reported
// at `location` as a comment. It needs an attribute that starts its line, alone in its brackets.
std::optional<ParseError::Fix> Parser::commentAttributeFix(const Location& location) const
{
    // A `--@[...]` comment ends with its line.
    if (location.begin.line != location.end.line)
        return std::nullopt;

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
            return std::nullopt;
        written.begin.column -= 2;
        written.end.column += 1;
        end++;
    }

    std::string indent = sourceAt(Location(Position(written.begin.line, 0), written.begin));
    if (indent.find_first_not_of(" \t") != std::string::npos)
        return std::nullopt;

    std::string comment = "--@[" + attribute + "]";
    std::string title = "Replace '" + sourceAt(written) + "' with '" + comment + "'";
    while (lexer.source(end, end + 1) == " " || lexer.source(end, end + 1) == "\t")
    {
        end++;
        written.end.column++;
    }

    std::string_view next = lexer.source(end, end + 1);
    bool codeFollows = next != "\n" && next != "\r";
    return ParseError::Fix{std::move(title), written, codeFollows ? comment + "\n" + indent : comment};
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

            const bool exportsType = lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == "type";
            if (FFlag::LuwuAttributesEverywhere && exportsType)
                return parseExportedType(attributeStart, keywordLoc, attributes);

            return parseExportValue(attributeStart, keywordLoc, attributes, FFlag::LuauCstAttr ? &cstAttrLists : nullptr);
        }

        bool isFinal = FFlag::DebugLuwuFinalBindings && atFinalDeclaration();
        if (isFinal || strcmp("const", lexer.current().data) == 0)
        {
            Location keywordLoc = lexer.current().location;
            if (isFinal)
                checkLuwuFeature(keywordLoc, kFinalBindingsFeature, /* enabled= */ true);
            nextLexeme();
            return parseLocal(attributeStart, keywordLoc, attributes, true, FFlag::LuauCstAttr ? &cstAttrLists : nullptr, isFinal);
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
                validateTypeAttributes(attributes);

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
    TempVector<CstAttrList*>* cstAttrLists,
    bool isFinal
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

        auto [body, var] = parseFunctionBody(
            false, matchFunction, name.name, &name, attributes, isConst, nullptr, &endMatchLexeme, /* isClassFunction= */ false, /* signatureOnly= */ false, isFinal
        );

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

            return parseDestructuring(start, start, isConst, /* name= */ std::nullopt, isFinal);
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
        {
            if (isFinal && parsingExport && i < values.size() && !reportExportedAgain(names[i].name, values[i]))
                replaceForwardDeclaration(names[i].name.name, names[i].name.location);

            // A declaration that's still being typed only reports its missing value
            vars.push_back(pushLocal(names[i], isFinal && equalsSignLocation));
            vars.back()->isFinal = isFinal;
        }

        Location end = values.empty() ? lexer.previousLocation() : values.back()->location;

        if (isFinal)
        {
            for (size_t i = 0; i < vars.size(); ++i)
                hoistFinalLocal(vars[i], end.end);
        }

        AstStatLocal* node = allocator.alloc<AstStatLocal>(Location(start, end), copy(vars), copy(values), equalsSignLocation, isConst);
        // Only when attributes are present do `start` and the keyword differ; every other path
        // passes the keyword's own location as `start`, so this keeps those byte-identical.
        node->keywordLocation = attributes.size > 0 ? localKeywordLocation : start;
        node->attributes = attributes;
        if (nameUses.enabled && !isConst && !equalsSignLocation)
        {
            for (AstLocal* local : vars)
                nameUses.withoutValue[local] = node;
        }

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
        // Luwu: a name that's still being typed (`const` alone) already reported that. The missing value isn't
        // reported too. Upstream reports both.
        // A final declaration doesn't report it for a value that failed to parse either.
        bool valueReportedError = isFinal && values.size() > 0 && values.back()->is<AstExprError>();
        bool missingValue = isConst && !isEnoughValues(values, vars.size()) && !namesReportedError && !valueReportedError;
        if (missingValue && parsingExport)
            valuelessExports.push_back({node->location, node, /* writtenAsLocal= */ false});
        else if (missingValue)
            report(node->location, "Missing initializer in %s declaration", isFinal ? "final" : "const");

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
AstStat* Parser::parseDestructuring(
    const Location& start,
    const Location& keywordLocation,
    bool isConst,
    std::optional<Name> name,
    bool isFinal
)
{
    DestructureTarget target;
    target.name = name;

    Location equalsLocation;
    AstExpr* value = parseDestructuringDeclaration(start, target, equalsLocation);
    Location location(start, value->location);
    if (isFinal)
        makeFinal(target);

    std::vector<AstStat*> statements = declareDestructured(target, value, location, keywordLocation, equalsLocation, isConst);
    if (isFinal)
    {
        for (AstStat* statement : statements)
        {
            for (AstLocal* local : statement->as<AstStatLocal>()->vars)
            {
                // Code can't name the hidden local of an unnamed pattern
                if (local->name != nameDestructured)
                    hoistFinalLocal(local, location.end);
            }
        }
    }
    pendingStatements.insert(pendingStatements.end(), statements.begin() + 1, statements.end());

    return statements.front();
}

// Luwu Final Bindings (rfcs/final-bindings.md): makes every name in `target`'s pattern a final binding
void Parser::makeFinal(DestructureTarget& target)
{
    target.isFinal = true;
    for (DestructureField& field : target.fields)
        makeFinal(field.target);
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
        size_t errorsBefore = parseErrors.size();
        target.test = std::make_shared<Pattern>(parsePattern(subject, /* ofExpression= */ false));
        if (parseErrors.size() == errorsBefore)
            reportBuiltinWithoutIs(*target.test, /* arm= */ "");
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
        if (target.isFinal && parsingExport)
            replaceForwardDeclaration(target.name->name, target.name->location);
        local = pushLocal(Binding(*target.name, target.annotation, Position{0, 0}, constBinding), target.isFinal);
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
        // The printer reads the keyword of the declaration from its first local
        local->isFinal = target.isFinal;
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

bool prefersCamelCase(AstStatBlock* root)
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
    return styles.camelCase > styles.snakeCase;
}

// Makes the errors' made up names camelCase when the file's style is camelCase
void Parser::useCamelCaseInGlobs(AstStatBlock* root)
{
    if (!prefersCamelCase(root))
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

void Parser::validateTypeAttributes(const AstArray<AstAttr*>& attributes)
{
    const bool declaresFunction = lexer.current().type == Lexeme::ReservedFunction;
    validateAttributeContexts(attributes, declaresFunction ? AstAttr::Context::TypeFunction : AstAttr::Context::TypeAlias);
}

AstStat* Parser::parseExportedType(const Location& start, const Location& exportLocation, const AstArray<AstAttr*>& attributes)
{
    const Location typeKeywordLocation = lexer.current().location;
    nextLexeme();

    validateTypeAttributes(attributes);

    AstStat* stat = parseTypeAlias(start, /* exported= */ true, typeKeywordLocation.begin, typeKeywordLocation, attributes);
    if (AstStatTypeAlias* alias = stat->as<AstStatTypeAlias>())
        alias->exportLocation = exportLocation;
    else if (AstStatTypeFunction* function = stat->as<AstStatTypeFunction>())
        function->exportLocation = exportLocation;
    return stat;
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
        return parseTypeFunction(start, exported, typeKeywordPosition, attributes);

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

// type function Name `(' arglist `)' `=' funcbody `end'
AstStat* Parser::parseTypeFunction(
    const Location& start,
    bool exported,
    Position typeKeywordPosition,
    const AstArray<AstAttr*>& attributes
)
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

    size_t oldTypeFunctionDepth = nameUses.typeFunctionDepth;
    nameUses.typeFunctionDepth = functionStack.size();

    AstExprFunction* body = parseFunctionBody(/* hasself */ false, matchFn, fnName->name, nullptr, AstArray<AstAttr*>({nullptr, 0})).first;

    nameUses.typeFunctionDepth = oldTypeFunctionDepth;

    matchRecoveryStopOnToken[Lexeme::ReservedEnd]--;

    // Luwu: a body with an incomplete statement never compiles, even when the statement was not reported. Upstream reports
    // all of them and only counts `parseErrors`.
    bool hasErrors = parseErrors.size() > errorsAtStart || unreportedIncompleteStatements > unreportedAtStart;

    // After hasErrors: a name clash doesn't make the function body unusable
    checkTypeName(*fnName, /* declared= */ false);

    AstStatTypeFunction* node =
        allocator.alloc<AstStatTypeFunction>(Location(start, body->location), fnName->name, fnName->location, body, exported, hasErrors);
    node->attributes = attributes;
    if (options.storeCstData)
        cstNodeMap[node] = allocator.alloc<CstStatTypeFunction>(typeKeywordPosition, matchFn.location.begin);
    return node;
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

// Luwu: upstream (still at 0.738) names the const variable only under LuauExportValueSyntax, and reports
// "Assigned expression must be a variable or a field" otherwise. Luwu always calls this, so the error
// names the variable (a class method's const `self` exists whatever that flag is).
AstExprError* Parser::reportLValueError(AstExpr* expr)
{
    if (expr->is<AstExprLocal>() && expr->as<AstExprLocal>()->local->isConst)
    {
        AstLocal* local = expr->as<AstExprLocal>()->local;
        if (local->isFinal)
            return reportExprError(
                expr->location,
                copy({expr}),
                kAssignedFinal,
                local->name.value,
                local->location.begin.line + 1
            );

        return reportExprError(expr->location, copy({expr}), "Variable '%s' is constant and may not be reassigned", local->name.value);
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
                kAssignedFinal,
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
        localAssignments[local->local].push_back({local->location, nameUses.blocks.size() > 1});
}

// varlist `=' explist
AstStat* Parser::parseAssignment(AstExpr* initial)
{
    initial = checkLValue(initial);
    recordAssignment(initial);

    TempVector<AstExpr*> vars(scratchExpr);
    TempVector<Position> varsCommaPositions(scratchPosition);
    vars.push_back(initial);

    while (lexer.current().type == ',')
    {
        if (options.storeCstData)
            varsCommaPositions.push_back(lexer.current().location.begin);
        nextLexeme();

        AstExpr* expr = checkLValue(parsePrimaryExpr(/* asStatement= */ true));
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
    else if (writtenAsLocal && FFlag::DebugLuwuFinalBindings)
    {
        report(keywordLocation, "Remove this 'local' keyword, exports are always final");
        addEditToReported(keywordLocation, keywordLocation, "");
    }
    else if (writtenAsLocal)
        report(
            keywordLocation,
            "Luwu does not support 'export local' syntax (exported values are always const), use a local binding and export it later"
        );
    else if (!valueless)
    {
        report(
            keywordLocation,
            // prose: user's wording
            FFlag::DebugLuwuFinalBindings ? "Remove this 'const' keyword, exports are always final and finals are always const"
                                          : "Remove this 'const' keyword, exported values are always const"
        );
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

        bool isForwardDeclaration = valueless.writtenAsLocal || assignedLater;
        if (isForwardDeclaration && FFlag::DebugLuwuFinalBindings)
            report(
                valueless.location,
                "Declare '%s' once with a value. Functions above an export can already read the export",
                stat->vars.data[0]->name.value
            );
        else if (isForwardDeclaration)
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
    // reportConflictingLocal and reportClassConflicts report the shared name
    if (FFlag::DebugLuwuFinalBindings)
        return;

    for (const Name& function : exportedFunctionNames)
    {
        AstStatClass** found = classesWithinModule.find(function.name);

        // An exported class of the same name is already a duplicate export
        if (!found || (*found)->exported)
            continue;

        report(
            function.location,
            kAssignedFinal,
            function.name.value,
            (*found)->location.begin.line + 1
        );
    }
}

// Luwu Final Bindings (rfcs/final-bindings.md): functions above an export can read it. A `local f` above `export function f`
// or `export f = 1` that was meant to declare it early is an error. The rest of the module parses as if the `local f` weren't there.
void Parser::replaceForwardDeclaration(const AstName& name, const Location& location)
{
    AstLocal** found = localMap.find(name);
    AstLocal* declared = found ? *found : nullptr;
    if (!declared)
        return;

    AstStatLocal* const* statement = nameUses.withoutValue.find(declared);
    if (!statement || !declaredInCurrentBlock(declared))
        return;

    report(
        location,
        "Remove 'local %s' on line %d. Functions above an export can already read the export",
        name.value,
        declared->location.begin.line + 1
    );
    if ((*statement)->vars.size == 1)
        addEditToReported(location, (*statement)->location, "");
    *found = declared->shadow;
    nameUses.replaced = declared;
    // No lint reports a name that failed to parse
    declared->name = nameError;
}

// Luwu Final Bindings (rfcs/final-bindings.md): `export f = f` for a local `f` of the same block declares `f` twice. Renaming
// the export would change the module's interface. Returns whether it reported that.
bool Parser::reportExportedAgain(const Name& name, const AstExpr* value)
{
    const AstExprLocal* read = value->as<AstExprLocal>();
    if (!read || read->local->name != name.name || !declaredInCurrentBlock(read->local))
        return false;

    // `export` fits on the line that sets `f` only when one top-level statement does. A value computed in several steps
    // needs a `do` expression.
    const std::vector<LocalAssignment>* assigned = localAssignments.find(read->local);
    const size_t setByOneStatement = nameUses.withoutValue.contains(read->local) ? 1 : 0;
    const bool isComputed =
        assigned && (assigned->size() > setByOneStatement ||
                     std::any_of(
                         assigned->begin(),
                         assigned->end(),
                         [](const LocalAssignment& assignment)
                         {
                             return assignment.isNested;
                         }
                     ));
    const unsigned int line = read->local->location.begin.line + 1;
    if (isComputed)
        report(
            name.location,
            "Use a 'do' expression to compute '%s': export %s = do ... give result. '%s' is already declared on line %d",
            name.name.value,
            name.name.value,
            name.name.value,
            line
        );
    else
        report(
            name.location,
            "Put 'export' on the line that sets '%s' and remove this one. '%s' is already declared on line %d",
            name.name.value,
            name.name.value,
            line
        );
    return true;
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

    // Luwu Final Bindings (rfcs/final-bindings.md): every export is a final binding
    const bool isFinal = FFlag::DebugLuwuFinalBindings && options.language == Language::Luwu;
    const bool writtenFinal = FFlag::DebugLuwuFinalBindings && atFinalDeclaration();
    if (writtenFinal)
    {
        Location finalLocation = lexer.current().location;
        if (checkLuwuFeature(finalLocation, kFinalBindingsFeature, /* enabled= */ true))
        {
            report(finalLocation, "Remove this 'final' keyword, exports are always final");
            addEditToReported(finalLocation, finalLocation, "");
        }
        nextLexeme();
    }


    auto checkDuplicateExport = [&](AstName name, const Location& location) -> bool
    {
        // reportConflictingLocal reports two final exports with one name
        if (declaredExportBindings.find(name))
            return hasErrorAt(location);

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

    const Location exportLocation = keywordLocation;
    auto exportLocalStat = [&](AstStat* stat, const Location& keywordLocation) -> AstStat*
    {
        if (AstStatLocal* localStat = stat->as<AstStatLocal>())
        {
            localStat->isExported = true;
            exportLocals(localStat);
            localStat->exportLocation = exportLocation;
            localStat->keywordLocation = keywordLocation;
            localStat->exportLocation = exportLocation;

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
                if (std::optional<std::string> path = spellMemberChain(function->name))
                    report(function->name->location, "'export function' takes a plain name, not '%s'", path->c_str());
            }
            return parsed;
        }

        if (Lexeme name = lexer.lookahead(); isFinal && name.type == Lexeme::Name)
            replaceForwardDeclaration(AstName(name.name), name.location);

        // Luwu Export Values (rfcs/export-values.md): without final bindings, like `function f()`, `export function f()` assigns a local `f` that's
        // already declared, so functions declared before it can call it. Upstream declares a new local, which leaves a
        // forward declaration (`local f`) nil.
        Lexeme name = lexer.lookahead();
        AstLocal** declared = name.type == Lexeme::Name ? localMap.find(AstName(name.name)) : nullptr;
        if (!isFinal && declared && *declared)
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
            const std::vector<LocalAssignment>* assigned = localAssignments.find(local);
            if (assigned && !wasConst)
            {
                for (const LocalAssignment& assignment : *assigned)
                {
                    // the function statement itself fills the local
                    if (assignment.location != filled->name->location)
                        report(assignment.location, "Variable '%s' is constant and may not be reassigned", local->name.value);
                }
            }

            return filled;
        }

        auto funcStat = parseLocal(start, keywordLocation, attributes, true, cstAttrLists, isFinal);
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

    const bool exportsClass = lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == "class";
    // With the feature on, parseLocal and the class branch check which attributes the export can have.
    if (attributes.size != 0 && lexer.current().type != Lexeme::ReservedFunction && !FFlag::LuwuAttributesEverywhere)
    {
        report(
            lexer.current().location,
            "Expected 'function' after export declaration with attribute, but got %s instead",
            lexer.current().toString().c_str()
        );
    }

    // Without the feature, the error above is the only one, and parseLocal must still return a declaration.
    const AstArray<AstAttr*> bindingAttributes = FFlag::LuwuAttributesEverywhere ? attributes : AstArray<AstAttr*>{nullptr, 0};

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
        AstStat* stat = exportLocalStat(parseLocal(start, start, bindingAttributes, true, nullptr, isFinal), localKeywordLocation);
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
        AstStat* stat = exportLocalStat(parseLocal(start, start, bindingAttributes, true, nullptr, isFinal), constKeywordLocation);
        parsingExport = false;
        if (AstStatLocal* localStat = stat->as<AstStatLocal>())
            reportRedundantExportKeyword(constKeywordLocation, "const", localStat, errorsBeforeDeclaration);
        return stat;
    }
    else if (exportsClass)
    {
        if (!FFlag::LuwuClasses)
            return reportLuwuFeatureStat(start, {}, kClassesFeature);

        if (FFlag::LuwuAttributesEverywhere)
            validateAttributeContexts(attributes, AstAttr::Context::Class);

        Location classKeywordLocation = lexer.current().location;
        nextLexeme();
        auto stat = parseClassStat(start, /*exported*/ true, classKeywordLocation, attributes);
        if (auto classStat = stat->as<AstStatClass>())
        {
            classStat->exportLocation = keywordLocation;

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
        AstStat* stat = exportLocalStat(parseLocal(start, start, bindingAttributes, true, nullptr, isFinal), start);
        parsingExport = false;
        if (AstStatLocal* localStat = stat->as<AstStatLocal>())
            localStat->keywordLocation = std::nullopt;
        return stat;
    }
    else if (destructurePatternFollows())
    {
        // Luwu Destructuring (rfcs/destructuring.md): `export .{x, y} = v` is `export const .{x, y} = v`. It has no
        // `const` keyword to point at.
        parsingExport = true;
        AstStat* stat = exportLocalStat(parseDestructuring(start, start, /* isConst= */ true, /* name= */ std::nullopt, isFinal), start);
        parsingExport = false;
        if (AstStatLocal* localStat = stat->as<AstStatLocal>())
            localStat->keywordLocation = std::nullopt;
        return stat;
    }

    return reportStatError(start, {}, {}, "'export' must be followed by an identifier or 'function'");
}

// var [`+=' | `-=' | `*=' | `/=' | `%=' | `^=' | `..='] exp
AstStat* Parser::parseCompoundAssignment(AstExpr* initial, AstExprBinary::Op op)
{
    initial = checkLValue(initial);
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
    bool signatureOnly,
    bool isFinal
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
        // A function that's still being typed only reports its missing parameters
        funLocal = pushLocal(Binding(*localName, nullptr, {0, 0}, isConst), isFinal && matchParen.type == '(');
        funLocal->isFinal = isFinal;

        // The body never reads nil because it only runs once the binding holds the function
        if (isFinal)
            hoistFinalLocal(funLocal, start.begin);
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
    misplacedTypes.site.name = name.location;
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

        TypeDeclarationSiteGuard site(*this, {});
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

std::tuple<bool, Location, AstTypePack*> Parser::parseDeclaredParameters(TempVector<Binding>& result)
{
    DeclaredParameters declaredParameters(*this);
    return parseBindingList(
        result,
        /* allowDot3= */ true,
        /* allowDefault= */ false,
        nullptr,
        nullptr,
        nullptr,
        /* isConst= */ false,
        /* allowAttributes= */ true
    );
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

// Parses the attributes of a function type's parameter and reports them when the parameter has no name:
// `(@deprecated volume: number) -> ()`.
AstArray<AstAttr*> Parser::parseTypeParameterAttributes()
{
    const size_t errorsBefore = parseErrors.size();
    AstArray<AstAttr*> attributes = parseAttributes(AstAttr::Context::Parameter);

    const bool named = lexer.current().type == Lexeme::Name && lexer.lookahead().type == ':';
    if (!named && attributes.size != 0 && parseErrors.size() == errorsBefore)
    {
        const AstAttr* attribute = attributes.data[0];
        report(attribute->location, "Attribute '@%s' can only be applied to a parameter with a name, like 'name: number'", attribute->name.value);
    }

    return attributes;
}

// TypeList ::= Type [`,' TypeList] | ...Type
AstTypePack* Parser::parseTypeList(
    TempVector<AstType*>& result,
    TempVector<std::optional<AstArgumentName>>& resultNames,
    std::vector<AstArray<AstAttr*>>& resultAttributes,
    TempVector<Position>* commaPositions,
    TempVector<Position>* nameColonPositions
)
{
    while (true)
    {
        if (FFlag::LuwuAttributesEverywhere && attributesFollow())
        {
            resultAttributes.resize(result.size());
            const size_t errorsBefore = parseErrors.size();
            resultAttributes.push_back(parseTypeParameterAttributes());

            // The attributes of a parameter that isn't typed yet have already reported an error
            if (lexer.current().type == ')' && parseErrors.size() != errorsBefore)
            {
                result.push_back(missingTypeHere());
                if (!resultNames.empty())
                    resultNames.push_back({});
                if (nameColonPositions && !nameColonPositions->empty())
                    nameColonPositions->push_back(Position::missing());
                break;
            }
        }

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
    std::vector<AstArray<AstAttr*>> parameterAttributes;
    AstTypePack* varargAnnotation = nullptr;

    // possibly () -> ReturnType
    if (lexer.current().type != ')')
    {
        if (options.storeCstData)
            varargAnnotation = parseTypeList(result, resultNames, parameterAttributes, &commaPositions, &nameColonPositions);
        else
            varargAnnotation = parseTypeList(result, resultNames, parameterAttributes);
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
    if (AstTypeFunction* function = tail->as<AstTypeFunction>())
        function->argAttributes = copy(parameterAttributes.data(), parameterAttributes.size());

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
    misplacedTypes.site.name = Location(begin.location.begin, lexer.previousLocation().end);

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

    TypeDeclarationSiteGuard site(*this, {});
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
    size_t errorsBefore = parseErrors.size();
    AstStatTypeAlias* alias = nullptr;
    {
        TypeDeclarationSiteGuard site(*this, {});
        AstStat* stat = parseTypeAlias(typeKeywordLocation, /* exported= */ false, typeKeywordLocation.begin, typeKeywordLocation);
        alias = stat->as<AstStatTypeAlias>();
    }
    LUAU_ASSERT(alias);

    // an error inside the declaration says what's wrong already
    if (parseErrors.size() == errorsBefore)
        reportMisplacedTypeDeclaration(alias, typeKeywordLocation);

    // the declared type stands where the declaration was, so the rest of the annotation still checks
    return alias->type;
}

void Parser::reportMisplacedTypeDeclaration(const AstStatTypeAlias* alias, const Location& typeKeywordLocation)
{
    using Kind = TypeDeclarationSite::Kind;

    const TypeDeclarationSite& site = misplacedTypes.site;
    const Location where(typeKeywordLocation, alias->nameLocation);
    const Location declaration(typeKeywordLocation.begin, lexer.previousLocation().end);
    const std::string name = alias->name.value;
    const std::string member = site.name ? sourceAt(*site.name) : "";
    const std::string specifier = *site.specifier ? std::string(site.specifier) + " " : "";

    // `gold: type Gold = T`, where the declaration is the whole type, and not a part of it like in `gold: (type Gold = T)?`
    bool isWholeType = false;
    if (site.name)
    {
        std::string between = sourceAt(Location(site.name->end, typeKeywordLocation.begin));
        between.erase(std::remove_if(between.begin(), between.end(), isSpace), between.end());
        isWholeType = between == ":";
    }

    // the uses of a generic type need type arguments, which a fix can't choose
    const bool fixable = alias->generics.size == 0 && alias->genericPacks.size == 0;

    // writes the declaration in front of the code at `start`, and only the type's name where the declaration was
    auto addFix = [&](Position start, const std::string& separator, std::string title)
    {
        if (!fixable)
            return;

        std::string indentation = indentationOf(start.line);
        bool startsLine = start.column == indentation.size();
        Position before = startsLine ? startWithComments(start) : start;

        std::string moved = specifier + sourceAt(declaration) + separator + (startsLine ? "\n" + indentation : " ");
        std::string kept = sourceAt(Location(before, declaration.begin));
        addFixToReported(where, {std::move(title), Location(before, declaration.end), moved + kept + name});
    };

    if (site.kind == Kind::TableProperty && isWholeType)
    {
        report(
            where,
            // prose: quick fix added
            "Did you mean 'type %s = ..., %s: %s'? A type can't be declared after '%s:'",
            name.c_str(),
            member.c_str(),
            name.c_str(),
            member.c_str()
        );
        addFix(site.start, ",", "Declare 'type " + name + "' before '" + member + "'");
    }
    else if (site.kind == Kind::ConstructorParameter || site.kind == Kind::ClassField)
    {
        std::string suggested = isWholeType ? specifier + member + ": " + name : name;
        report(
            where,
            // prose: quick fix added
            "Did you mean '%s'? Declare '%stype %s = ...' in the %s body",
            suggested.c_str(),
            specifier.c_str(),
            name.c_str(),
            site.bodyKind
        );

        if (site.kind == Kind::ClassField)
            addFix(site.start, "", "Declare '" + specifier + "type " + name + "' in the " + site.bodyKind + " body");
        else if (fixable && !skippedReport)
            misplacedTypes.atParameters.push_back({parseErrors.size() - 1, declaration, name, site.specifier, site.bodyKind});
    }
    else
    {
        // prose: quick fix added
        report(where, "Did you mean '%s'? Declare 'type %s = ...' in a separate statement", name.c_str(), name.c_str());
        addFix(statementStart, "", "Declare 'type " + name + "' in a separate statement");
    }
}

// Attaches the fixes that move types declared at constructor parameters to the start of the class body. Called with the
// class's header parsed and the body's first token as the current one.
void Parser::addMisplacedParameterTypeFixes()
{
    if (misplacedTypes.atParameters.empty())
        return;

    const Location headerEnd(lexer.previousLocation().end, lexer.previousLocation().end);
    const Lexeme& first = lexer.current();

    Position insertAt = headerEnd.end;
    std::string before = " ";
    std::string after;

    if (first.location.begin.line == insertAt.line)
    {
        // `class Player(gold: number)end`
        if (first.location.begin == insertAt)
            after = " ";
    }
    else
    {
        bool emptyBody = first.type == Lexeme::ReservedEnd || first.type == Lexeme::Eof;
        before = "\n" + (emptyBody ? indentationOf(insertAt.line) + "    " : indentationOf(first.location.begin.line));

        // a comment at the end of the header's line stays there
        std::string rest = sourceAt(Location(insertAt, Position(insertAt.line + 1, 0)));
        rest.erase(rest.find_last_not_of("\r\n") + 1);
        size_t comment = rest.find_first_not_of(" \t");
        bool lineComment = comment != std::string::npos && rest.compare(comment, 2, "--") == 0 && rest.compare(comment, 3, "--[") != 0;
        if (lineComment)
            insertAt.column += unsigned(rest.size());
    }

    for (const MisplacedParameterType& type : misplacedTypes.atParameters)
    {
        std::string specifier = *type.specifier ? std::string(type.specifier) + " " : "";
        std::string kept = sourceAt(Location(type.declaration.end, insertAt));
        std::string moved = before + specifier + sourceAt(type.declaration) + after;
        std::string title = "Declare '" + specifier + "type " + type.name + "' in the " + type.bodyKind + " body";
        parseErrors[type.errorIndex].addFix({std::move(title), Location(type.declaration.begin, insertAt), type.name + kept + moved});
    }
    misplacedTypes.atParameters.clear();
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

        TypeDeclarationSiteGuard site(*this, {TypeDeclarationSite::Kind::TableProperty, lexer.current().location.begin});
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
                misplacedTypes.site.name = Location(begin.location.begin, lexer.previousLocation().end);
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

            misplacedTypes.site.name = name->location;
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
    std::vector<AstArray<AstAttr*>> parameterAttributes;
    AstTypePack* varargAnnotation = nullptr;

    if (lexer.current().type != ')')
    {
        if (options.storeCstData)
            varargAnnotation = parseTypeList(params, names, parameterAttributes, &argCommaPositions, &nameColonPositions);
        else
            varargAnnotation = parseTypeList(params, names, parameterAttributes);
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
    if (AstTypeFunction* function = node->as<AstTypeFunction>())
        function->argAttributes = copy(parameterAttributes.data(), parameterAttributes.size());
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

            nameUses.typeofDepth++;
            AstExpr* expr = parseExpr();
            nameUses.typeofDepth--;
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
            expr = parseMatchPatternExpr(expr, /* subject= */ nullptr, start, dottedName(expr).value_or(""), /* arm= */ "");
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

        if (local->functionDepth < nameUses.typeFunctionDepth)
            return reportExprError(lexer.current().location, {}, kOuterLocalInTypeFunction, local->name.value);

        // In a body, resolveBodyNames may replace this node with an AstExprGlobal
        size_t size = bodyLocals.empty() ? sizeof(AstExprLocal) : sizeof(AstExprGlobal);
        bool upvalue = local->functionDepth != functionStack.size() - 1;
        AstExprLocal* expr = new (allocator.allocate(size)) AstExprLocal(name.location, local, upvalue);
        recordBodyName(expr, name.name, local);
        recordNameUse(name.name, /* declared= */ nullptr, expr);
        return expr;
    }

    // hoistFinalLocal and resolveBodyNames may turn this into an AstExprLocal
    static_assert(sizeof(AstExprGlobal) >= sizeof(AstExprLocal) && alignof(AstExprGlobal) == alignof(AstExprLocal), "reused in place");
    AstExprGlobal* expr = allocator.alloc<AstExprGlobal>(name.location, name.name);
    recordBodyName(expr, name.name, nullptr);
    recordNameUse(name.name, /* declared= */ nullptr, expr);
    return expr;
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): minBodyDepth needs the index of a local declared in a body.
// A constructor parameter enters the scope several times, and its latest index counts.
void Parser::pushLocalInScope(AstLocal* local)
{
    if (!bodyLocals.empty())
        bodyLocalIndices[local] = localStack.size();

    localStack.push_back(local);
    recordNameUse(local->name, local, /* expr= */ nullptr);
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): the outermost body whose declarations hide `local`. The bodies
// from there inwards start after the local.
size_t Parser::minBodyDepth(const AstLocal* local) const
{
    // a local missing from bodyLocalIndices is declared outside every body
    const size_t* index = bodyLocalIndices.find(const_cast<AstLocal*>(local));
    return index ? 1 + size_t(std::upper_bound(bodyLocals.begin(), bodyLocals.end(), *index) - bodyLocals.begin()) : 1;
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): `local` is the local the name means without nested declarations
void Parser::recordBodyName(AstNode* node, AstName name, AstLocal* local)
{
    // a type function runs without the module's values and types
    if (bodyLocals.empty() || nameUses.typeFunctionDepth > 0)
        return;

    size_t minDepth = local ? minBodyDepth(local) : 1;
    size_t maxDepth = bodyLocals.size() - (inTraitList ? 1 : 0);
    if (minDepth <= maxDepth)
        bodyNames.push_back({node, name, minDepth, maxDepth, functionStack.size() - 1});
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
        // hoistFinalLocal may have turned the name into a local declared inside the body
        if (const AstExprLocal* read = use.node->as<AstExprLocal>())
            use.minDepth = minBodyDepth(read->local);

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

        // Luwu Classes (rfcs/classes): in a block, a nested class is read through its local
        const AstStatClass* blockScoped = nullptr;
        for (const AstClassNestedDeclaration& nested : declarations)
            if (nested.classDecl && nested.classDecl->isBlockScoped() && use.name == nested.classDecl->memberName())
                blockScoped = nested.classDecl;

        if (blockScoped && !use.isAssigned)
        {
            new (use.node) AstExprLocal(use.node->location, blockScoped->name, blockScoped->name->functionDepth != use.functionDepth);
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
                kAssignedFinal,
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

    if (AstLocal* local = selfClass->blockLocal)
        return allocator.alloc<AstExprLocal>(location, local, local->functionDepth != functionStack.size() - 1);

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

    // In a condition, a `when` here is the condition's next clause
    bool whenIsClause = whenFollows() && whenClauseBracketDepth == openBracketDepth;
    bool armFollows = matchExpressionsAvailable() && !inMatchSubject() && !whenIsClause && (matchArmFollows() || catchArmFollows());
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
            report(keywords, "%s", kTryBeforeMatchStatement);
        else
            report(
                keywords,
                "Replace both keywords with 'try' to match against the result of a protected expression or wrap the RHS in parens to "
                "protect the entire match expression"
            );
        addEditToReported(keywords, keywords, "try");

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
            {
                BracketDepthScope whenScope{whenClauseBracketDepth, openBracketDepth};
                parseExprList(values, options.storeCstData ? &valuesCommaPositions : nullptr);
            }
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

// Luwu Integers (rfcs/integers.md): whether `lexeme` names a sized integer type (`u8`), which `is` tests as `is integer.u8`
static bool isSizedIntegerName(const Lexeme& lexeme)
{
    if (!FFlag::DebugLuwuIntegers || lexeme.type != Lexeme::Name)
        return false;

    for (int mode = IntegerMode_Dynamic + 1; mode < kIntegerModeCount; ++mode)
    {
        if (strcmp(lexeme.name, integerModeSuffix(IntegerMode(mode))) == 0)
            return true;
    }
    return false;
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
    return parseMatchPatternExpr(missing, /* subject= */ nullptr, keyword.location, "", /* arm= */ "");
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
// there's no value or it isn't a name. `arm` is the keyword before an arm's pattern: `case`, `catch`, or empty without one.
AstExpr* Parser::parseMatchPatternExpr(
    AstExpr* value,
    AstLocal* subject,
    const Location& start,
    const std::string& written,
    const char* arm
)
{
    // a `case` arm's pattern is inside a `match`, which already said when the feature is off
    if (!subject)
        checkLuwuFeature(lexer.current().location, kPatternFeature, FFlag::DebugLuwuMatchExpressions);
    size_t errorsBefore = parseErrors.size();
    Pattern pattern = parsePattern(written, /* ofExpression= */ value != nullptr);
    if (parseErrors.size() == errorsBefore)
        reportBuiltinWithoutIs(pattern, arm);
    return buildMatchPattern(value, subject, pattern, start);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `case string`, `case nil | string` and `Some(string)`. A
// builtin type's name needs `is` because it could also be a variable. The pattern still tests the type. The name is
// declared too, so code that meant to bind it has no second error where it's used.
void Parser::reportBuiltinWithoutIs(const Pattern& pattern, const char* arm)
{
    bool hasKeyword = pattern.keywordLocation.begin != pattern.keywordLocation.end;
    if (hasKeyword || skippingAlternatives)
        return;

    const PatternAlternative* builtin = nullptr;
    for (const PatternAlternative& alternative : pattern.alternatives)
    {
        if (!builtin && alternative.builtin.value)
            builtin = &alternative;
    }
    if (!builtin)
        return;

    Name name(builtin->builtin, builtin->location);
    if (patternBindings.allowed)
        patternBindings.namesAfterPipe.push_back(name);
    if (pattern.alternatives.size() == 1)
    {
        reportTakenPatternName(PatternName{name, arm, /* tested= */ false, builtin->library}, "a builtin");
        return;
    }

    // a name that binds has no alternatives, so `const` isn't a fix here
    bool isFirst = builtin == &pattern.alternatives.front();
    const char* text = name.name.value;
    report(
        name.location,
        // prose: quick fix added
        "Did you mean '%s%sis %s%s%s%s'? '%s' is a builtin and needs one 'is' before the first alternative",
        arm,
        *arm ? " " : "",
        isFirst ? "" : "... | ",
        builtin->library,
        text,
        isFirst ? " | ..." : "",
        text
    );
    // one edit reaches from the `is` to the last name that needs its library (`u8 | i8`)
    Position start = pattern.alternatives.front().location.begin;
    Position end = start;
    std::string replacement = "is ";
    for (const PatternAlternative& alternative : pattern.alternatives)
    {
        if (!*alternative.library)
            continue;
        replacement += sourceAt(Location(end, alternative.location.begin));
        replacement += alternative.library + sourceAt(alternative.location);
        end = alternative.location.end;
    }
    addEditToReported(name.location, Location(start, end), replacement);
}

// Luwu Integers (rfcs/integers.md): whether a sized integer type (`u8`) without its library follows. A local, class or
// trait of that name is what the pattern names instead. So is a name with more after it, like `u8.max`.
bool Parser::bareIntegerTypeFollows()
{
    if (!isSizedIntegerName(lexer.current()))
        return false;

    AstName name(lexer.current().name);
    AstLocal* const* local = localMap.find(name);
    Lexeme::Type next = lexer.lookahead().type;
    bool declared = (local && *local) || classesWithinModule.contains(name);
    return !declared && next != '.' && next != '(' && next != '{' && next != '[' && next != ':';
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): whether a pattern written without its `is` starts at
// a place that can also bind a name. A literal, `nil`, and a name with a `.`, `(`, or `{` after it start one. So does a
// `{`, and a bundle pattern after `case`. `none`, a primitive tag and an integer type do too, and reportBuiltinWithoutIs
// reports them. Any other name binds. A tag before `is` (`string is Cat`) is a name that checkPatternName reports.
bool Parser::patternWithoutKeywordFollows()
{
    const Lexeme& current = lexer.current();
    if (current.type == Lexeme::ReservedNil || current.type == '{' || literalPatternFollows())
        return true;

    const Lexeme& next = lexer.lookahead();
    bool none = current.type == Lexeme::Name && AstName(current.name) == nameNone;
    if (none || primitiveTagAt(current) || integerTagAt(current) || bareIntegerTypeFollows())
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

    // Luwu Integers (rfcs/integers.md): `u8` without `is` is reported and tests what `is integer.u8` does
    bool hasKeyword = pattern.keywordLocation.begin != pattern.keywordLocation.end;
    for (PatternAlternative& alternative : pattern.alternatives)
    {
        if (hasKeyword || !*alternative.library)
            continue;
        const Location& location = alternative.location;
        AstExpr* library = allocator.alloc<AstExprGlobal>(location, names.getOrAdd("integer"));
        alternative.operand = allocator.alloc<AstExprIndexName>(location, library, alternative.builtin, location, location.begin, '.');
    }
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
        AstExprGlobal* none = (*nothing)->as<AstExprGlobal>();
        if (none && none->name == nameNone)
            alternative.builtin = none->name;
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
    // a name like `bundle` binds unless `is` is before it
    bool bindsWithoutIs = builtinClass.has_value();
    if (!tag && !builtinClass)
        builtinClass = integerTagAt(lexer.current());
    if (tag || builtinClass)
    {
        alternative.tag = tag ? tag : builtinClass;
        alternative.tagIsTypeof = builtinClass.has_value();
        alternative.location = lexer.current().location;
        if (!bindsWithoutIs && lexer.current().type == Lexeme::Name)
            alternative.builtin = AstName(lexer.current().name);
        nextLexeme();

        // `is vector {x, y, z}`: a vector's components are fields
        if (*alternative.tag == "vector" && lexer.current().type == '{')
        {
            alternative.destructure = std::make_shared<DestructureTarget>();
            parsePatternFields(*alternative.destructure);
            alternative.location = Location(alternative.location, lexer.previousLocation());
            alternative.builtin = AstName();
        }
        return alternative;
    }

    if (bareIntegerTypeFollows())
    {
        alternative.builtin = AstName(lexer.current().name);
        alternative.library = "integer.";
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
// `shared` is set for the values of a pattern's names, which read each field from one hidden local.
AstExpr* Parser::withField(
    AstExpr* value,
    const DestructureTarget& target,
    size_t i,
    const Location& location,
    const FieldBody& body,
    SharedReads* shared
)
{
    const DestructureField& field = target.fields[i];
    if (AstExprDo** owner = shared ? shared->fields.find(&field) : nullptr)
    {
        AstExprDo* first = *owner;
        AstLocal* hidden = first->body->body.data[0]->as<AstStatLocal>()->vars.data[0];
        AstExprDo* node = giveFromField({}, body(hidden), location);
        node->declarationOwner = first;
        return node;
    }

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
    AstExprDo* node = giveFromField({declaration}, body(hidden), location);
    if (shared)
    {
        node->declarationOwner = node;
        shared->fields[&field] = node;
    }
    return node;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `do <declarations> give result`
AstExprDo* Parser::giveFromField(const std::vector<AstStat*>& declarations, AstExpr* result, const Location& location)
{
    std::vector<AstStat*> body = declarations;
    body.push_back(allocator.alloc<AstStatGive>(result->location, result));
    AstExprDo* node = allocator.alloc<AstExprDo>(location, allocator.alloc<AstStatBlock>(location, copy(body.data(), body.size())));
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
// The names of a pattern share one copy of each test through `shared`.
AstExpr* Parser::patternValue(AstExpr* value, const Pattern& pattern, AstName name, const Location& location, SharedReads& shared)
{
    AstExpr* chain = makeUnreachable(location);

    for (size_t i = pattern.alternatives.size(); i > 0; --i)
    {
        const PatternAlternative& alternative = pattern.alternatives[i - 1];
        bool binds = alternative.destructure && targetBinds(*alternative.destructure, name);
        AstExpr* bound =
            binds ? targetValue(value, *alternative.destructure, name, location, shared) : allocator.alloc<AstExprConstantNil>(location);

        AstExprIfElse** found = shared.conditions.find(&alternative);
        AstExprIfElse* owner = found ? *found : nullptr;
        AstExpr* condition = owner ? owner->condition : alternativeCondition(readAgain(value, location), alternative, location, FieldTests::All);
        AstExprIfElse* node = allocator.alloc<AstExprIfElse>(location, condition, true, bound, true, chain, location, location, location);
        node->conditionOwner = owner ? owner : node;
        shared.conditions[&alternative] = node->conditionOwner;
        chain = node;
    }
    return chain;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the value `target`, read from `value`, binds to `name`
AstExpr* Parser::targetValue(AstExpr* value, const DestructureTarget& target, AstName name, const Location& location, SharedReads& shared)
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
            return inTest && !direct ? patternValue(key, *field.test, name, location, shared) : key;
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
                    return patternValue(read, *field.test, name, location, shared);
                return targetValue(read, field, name, location, shared);
            },
            &shared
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
    SharedReads shared;
    for (const PatternBinding& binding : bindings)
    {
        AstExpr* value = patternValue(readLocal(location, local), pattern, binding.name.name, location, shared);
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

// Luwu try expressions: reports `match try e`, where `start` is the location of the `match`. Both keywords take arms and a
// reader can't tell which one gets them. The `match` gets them after this error, which keeps them from adding more errors.
// Returns the error's index in `parseErrors`.
std::optional<size_t> Parser::reportMatchTry(const Location& start, const AstMatchSubject& subject, bool isStatement)
{
    AstExprTry* tried = subject.value->as<AstExprTry>();
    bool named = subject.declaration && subject.declaration->keywordLocation;
    if (!tried || named)
        return std::nullopt;

    size_t index = parseErrors.size();
    Location keywords(start, tried->tryLocation);
    if (isStatement)
        report(
            keywords,
            "Write 'try const value = ... then' with 'catch' arms here: a 'try' doesn't need a 'match'. "
            "To match on its result instead, put parentheses around the 'try'"
        );
    else
        report(
            keywords,
            "Remove 'match' here: a 'try' takes 'case' and 'catch' arms itself. "
            "To match on its result instead, put parentheses around the 'try'"
        );

    addEditToReported(keywords, tried->location, "(" + sourceAt(tried->location) + ")");
    return parseErrors.size() > index ? std::optional<size_t>(index) : std::nullopt;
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
    BracketDepthScope whenScope{whenClauseBracketDepth, openBracketDepth};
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
    std::optional<size_t> matchTryError;
    if (!tried && !okSubject)
        matchTryError = reportMatchTry(start, subject, /* isStatement= */ false);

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

    // Luwu try expressions: removing the `match` works only without an `else`, which the arms of a `try` can't end in
    bool worksWithoutMatch = matchTryError && !arms.empty() && arms.back().kind != AstMatchArm::Else;
    if (worksWithoutMatch)
    {
        Location keyword(start.begin, subject.value->location.begin);
        parseErrors[*matchTryError].addFix({"Remove 'match'", keyword, ""});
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
    if (!tried)
        reportMatchTry(start, subject, /* isStatement= */ true);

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

    // with no arms, a declaration on the next line may have been read already (see leaveNextDeclaration) and stays in scope
    if (!arms.empty())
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
            "Did you mean '%s%s %s%s'? '%s' is %s. Write '%sconst %s' to bind a new '%s' anyway",
            before,
            keyword,
            written.library,
            name,
            name,
            kind.c_str(),
            before,
            name,
            name
        );
        addEditToReported(location, insertion, format("%s %s", keyword, written.library));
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
        return parseMatchPatternExpr(/* value= */ nullptr, subject, start, "", arm);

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

        // `1.4e3int` is 1400: a decimal literal can have a point and an exponent as long as its value is whole
        bool scientific = base == 10 && scratchData.find_first_of(".eE") != std::string::npos;
        if (scientific)
        {
            DecimalInteger decimal;
            DecimalIntegerResult read = parseDecimalInteger(scratchData.c_str(), decimal);
            if (read == DecimalIntegerResult::Malformed)
                return reportExprError(start, {}, "Malformed integer");
            if (read == DecimalIntegerResult::Fraction)
                return reportExprError(start, {}, "'%s' isn't a whole number: integer literals can't have a fraction", written.c_str());
            if (read == DecimalIntegerResult::TooLarge)
                return reportExprError(start, {}, "The exponent of '%s' is too large for an integer literal", written.c_str());

            std::string expanded(decimal.length, '0');
            decimal.write(&expanded[0]);
            scratchData = std::move(expanded);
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

AstLocal* Parser::pushLocal(const Binding& binding, bool isFinal, const char* classKind)
{
    const Name& name = binding.name;
    checkDoExprKeywordAsName(name);

    if (name.name == "continue")
        continueNameUses++;
    reportConflictingLocal(name, isFinal, classKind);
    AstLocal*& local = localMap[name.name];

    local = allocator.alloc<AstLocal>(
        name.name, name.location, /* shadow= */ local, functionStack.size() - 1, functionStack.back().loopDepth, binding.annotation, binding.isConst
    );
    local->attributes = binding.attributes;
    local->isFinal = isFinal;

    pushLocalInScope(local);

    return local;
}

void Parser::recordNameUse(const AstName& name, AstLocal* declared, AstExpr* expr)
{
    if (!nameUses.enabled)
        return;

    std::optional<size_t> previous;
    if (const size_t* last = nameUses.last.find(name))
        previous = *last;

    nameUses.last[name] = nameUses.uses.size();
    nameUses.uses.push_back(
        {declared,
         expr,
         previous,
         functionStack.size() - 1,
         nameUses.typeFunctionDepth,
         /* isAssigned= */ false,
         nameUses.typeofDepth > 0,
         inTraitList ? nameUses.blocks.size() : 0}
    );
}

// Luwu Final Bindings (rfcs/final-bindings.md): whether `local` is declared directly in the block being parsed, not in one
// around it
bool Parser::declaredInCurrentBlock(const AstLocal* local) const
{
    return !nameUses.blocks.empty() && nameUses.blocks.back().start <= local->location.begin;
}

bool Parser::hasErrorAt(const Location& location) const
{
    return std::any_of(
        parseErrors.begin(),
        parseErrors.end(),
        [&](const ParseError& error)
        {
            return error.getLocation() == location;
        }
    );
}

// Luwu Final Bindings (rfcs/final-bindings.md): the `with` body of `tags` is made before the tags are. Reports the reads of a
// tag that run while the body is made. `firstUse` is where the body's names start.
void Parser::reportTagReadsInBody(const std::vector<AstStatClass*>& tags, size_t firstUse)
{
    if (!FFlag::DebugLuwuFinalBindings)
        return;

    for (size_t i = firstUse; i < nameUses.uses.size(); ++i)
    {
        const NameUse& use = nameUses.uses[i];
        bool runsWithBody = use.expr && use.functionDepth == functionStack.size() - 1 && !use.inTypeof && !use.isAssigned;
        if (!runsWithBody)
            continue;

        const AstExprLocal* local = use.expr->as<AstExprLocal>();
        const AstExprGlobal* global = use.expr->as<AstExprGlobal>();
        for (const AstStatClass* tag : tags)
        {
            bool namesTag = local ? local->local == tag->name : global && !global->writtenName.value && global->name == tag->name->name;
            if (namesTag)
                // prose: user's wording
                report(
                    use.expr->location,
                    "The tag singleton '%s' may not be used in its anonymous trait block. Please use a real class instead of a tag if you need to do "
                    "classy things",
                    tag->declaredName()
                );
        }
    }
}

void Parser::reportSharedName(const Name& name, const char* kind, const Location& other)
{
    report(
        name.location,
        "Rename '%s'. %s %s can't share its name with another binding in the block ('%s' is also declared on line %d)",
        name.name.value,
        strcmp(kind, "enum") == 0 ? "An" : "A",
        kind,
        name.name.value,
        other.begin.line + 1
    );
}

// Luwu Final Bindings (rfcs/final-bindings.md): a block can't declare another binding with the name of one of its final
// bindings, classes, traits, enums, or tags. Reports the second of the two declarations. `isFinal` and `classKind` describe it.
void Parser::reportConflictingLocal(const Name& name, bool isFinal, const char* classKind)
{
    if (!nameUses.enabled || name.name == nameError)
        return;

    AstLocal* const* found = localMap.find(name.name);
    if (const AstLocal* existing = found ? *found : nullptr; existing && declaredInCurrentBlock(existing))
    {
        const char* existingKind = existing->classStat ? existing->classStat->kindName() : "final binding";
        // Two classes with one name in a block are an error with or without final bindings
        bool bothClasses = existing->classStat && classKind;
        if (bothClasses || (FFlag::DebugLuwuFinalBindings && (isFinal || existing->isFinal)))
            reportSharedName(name, classKind ? classKind : existingKind, existing->location);
        return;
    }

    AstStatClass* const* classStat = classesWithinModule.find(name.name);
    if (FFlag::DebugLuwuFinalBindings && classStat && nameUses.blocks.size() == 1)
        reportSharedName(name, (*classStat)->kindName(), (*classStat)->name->location);
}

// Luwu Final Bindings (rfcs/final-bindings.md): classes, traits, enums, and tags are final bindings of the module's top-level
// block. Reports the code above one that declares the same name, assigns to it, or reads it before it exists.
void Parser::reportClassConflicts(const AstStatClass* classStat)
{
    const AstName& name = classStat->name->name;
    if (!FFlag::DebugLuwuFinalBindings || !nameUses.enabled || name == nameError || nameUses.blocks.size() != 1)
        return;

    AstLocal* const* existing = localMap.find(name);
    if (existing && *existing && declaredInCurrentBlock(*existing))
    {
        reportSharedName(Name(name, classStat->name->location), classStat->kindName(), (*existing)->location);
        return;
    }

    const size_t* last = nameUses.last.find(name);
    for (std::optional<size_t> index = last ? std::optional<size_t>(*last) : std::nullopt; index; index = nameUses.uses[*index].previous)
    {
        const NameUse& use = nameUses.uses[*index];
        const AstExprGlobal* global = use.expr ? use.expr->as<AstExprGlobal>() : nullptr;
        // The value of a class's static field can read the class
        if (!global || global->writtenName.value || classStat->location.begin < global->location.begin)
            continue;

        if (use.isAssigned)
            reportLValueError(use.expr);
        else if (use.functionDepth == 0 && !use.inTypeof && use.traitListDepth != nameUses.blocks.size())
            reportReadBeforeValue(use.expr->location, name, classStat->name->location, classStat->kindName());
    }
}

// `classKind` is "class", "trait", "enum", or "tag" for the name of one
void Parser::reportReadBeforeValue(const Location& location, const AstName& name, const Location& declaration, const char* classKind)
{
    // prose: user's wording
    std::string message = format("Cannot use final binding '%s' before it exists (defined on line %d)", name.value, declaration.begin.line + 1);
    if (classKind)
    {
        // prose: user's wording
        Helpifier{options.analysisErrors}.appendTo(
            message,
            "nominal bindings are final",
            {format("'%s %s' creates a final binding; final bindings may not be used in the same code block before they exist", classKind, name.value),
             "final bindings may be used so functions and nominals (classes, traits, enums, and tags) can refer to each other regardless of the "
             "order they're defined"}
        );
    }
    report(location, "%s", message.c_str());
}

// Luwu Final Bindings (rfcs/final-bindings.md): makes `local` visible in the part of its block above its declaration. The
// uses there were parsed as a global or as a local from an outer block, and change to `local`. Reports the ones that assign
// to it or that run before it has a value. `declaredAt` is where the declaration has given it one.
void Parser::hoistFinalLocal(AstLocal* local, const Position& declaredAt)
{
    if (!nameUses.enabled || local->name == nameError || nameUses.blocks.empty())
        return;

    // Two bindings with this name in one block are already reported
    AstLocal* outer = local->shadow;
    bool conflictsWithClass = nameUses.blocks.size() == 1 && classesWithinModule.contains(local->name);
    bool conflictsWithLocal = outer && declaredInCurrentBlock(outer);
    if (FFlag::DebugLuwuFinalBindings && (conflictsWithClass || conflictsWithLocal))
        return;

    std::optional<size_t> index = nameUses.last[local->name];
    for (; index && *index >= nameUses.blocks.back().firstUse; index = nameUses.uses[*index].previous)
    {
        const NameUse& use = nameUses.uses[*index];
        if (use.declared)
        {
            if (use.declared != local && use.declared != nameUses.replaced && use.declared->shadow == outer)
                use.declared->shadow = local;
            continue;
        }

        if (!use.expr)
            continue;

        const AstExprLocal* localExpr = use.expr->as<AstExprLocal>();
        const AstExprGlobal* global = use.expr->as<AstExprGlobal>();
        bool namesOuterVariable = localExpr ? (localExpr->local == outer && !conflictsWithLocal) || localExpr->local == nameUses.replaced
                                             : global && !global->writtenName.value;
        if (!namesOuterVariable)
            continue;

        Location location = use.expr->location;
        if (local->functionDepth < use.typeFunctionDepth)
        {
            if (FFlag::DebugLuwuFinalBindings)
                report(location, kOuterLocalInTypeFunction, local->name.value);
            continue;
        }

        bool readInFunction = use.functionDepth != local->functionDepth;
        new (use.expr) AstExprLocal(location, local, /* upvalue= */ readInFunction);

        if (use.isAssigned)
            reportLValueError(use.expr);
        else if (use.inTypeof || use.traitListDepth == nameUses.blocks.size())
            continue;
        else if (readInFunction || !FFlag::DebugLuwuFinalBindings)
            local->hoistedUntil = declaredAt;
        else if (local->location.begin < location.begin)
            report(
                location,
                "Cannot use final binding '%s' in its definition. Give the final binding another name if you meant to read a different '%s'",
                local->name.value,
                local->name.value
            );
        else
            reportReadBeforeValue(location, local->name, local->location, local->classStat ? local->classStat->kindName() : nullptr);
    }
}

// Luwu Final Bindings (rfcs/final-bindings.md): reports the reads in a `repeat` loop's `until` condition of a final binding
// that a `continue` in the loop skips. `firstContinue` and `firstUse` are where the loop's `continue` statements and the
// condition's names start.
void Parser::reportSkippedFinalLocals(size_t firstContinue, size_t firstUse)
{
    if (!FFlag::DebugLuwuFinalBindings)
        return;

    std::optional<Position> skipsFrom;
    for (size_t i = firstContinue; i < nameUses.continues.size() && !skipsFrom; ++i)
    {
        const ContinueStat& stat = nameUses.continues[i];
        if (stat.functionDepth == functionStack.size() && stat.loopDepth == functionStack.back().loopDepth + 1)
            skipsFrom = stat.position;
    }
    nameUses.continues.erase(nameUses.continues.begin() + firstContinue, nameUses.continues.end());

    if (!skipsFrom)
        return;

    for (size_t i = firstUse; i < nameUses.uses.size(); ++i)
    {
        const AstExprLocal* read = nameUses.uses[i].expr ? nameUses.uses[i].expr->as<AstExprLocal>() : nullptr;
        if (!read || !read->local->isFinal || !declaredInCurrentBlock(read->local) || read->local->location.begin < *skipsFrom)
            continue;

        report(
            read->location,
            "Cannot use final binding '%s' here: the 'continue' on line %d can skip its definition on line %d",
            read->local->name.value,
            skipsFrom->line + 1,
            read->local->location.begin.line + 1
        );
    }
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
    nameUses.blocks.push_back({lexer.current().location.begin, nameUses.uses.size()});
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
    nameUses.blocks.pop_back();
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

// Luwu Final Bindings (rfcs/final-bindings.md): whether the current token is a `final` that starts a declaration
bool Parser::atFinalDeclaration()
{
    const Lexeme& current = lexer.current();
    if (current.type != Lexeme::Name || AstName(current.name) != "final")
        return false;

    Lexer probe = lexer;
    Lexeme::Type next = nextToken(probe).type;
    if (next != Lexeme::Type('.'))
        return next == Lexeme::Name || next == Lexeme::ReservedFunction;

    // `final .{x} = t`, `final .(x) = t`, and `final .[x] = t`
    Lexeme::Type bracket = nextToken(probe).type;
    return bracket == Lexeme::Type('{') || bracket == Lexeme::Type('(') || bracket == Lexeme::Type('[');
}

// Luwu Final Bindings (rfcs/final-bindings.md): reports the `final` before a `class Name`, `trait Name`,
// `enum Name`, or `tag Name` that starts at the current token.
// Returns whether there is one.
bool Parser::reportFinalBeforeClass(const Location& finalLocation)
{
    const Lexeme& current = lexer.current();
    if (current.type != Lexeme::Name || lexer.lookahead().type != Lexeme::Name)
        return false;

    AstName keyword(current.name);
    if (keyword != "class" && keyword != "trait" && keyword != "enum" && keyword != "tag")
        return false;

    report(finalLocation, "Remove 'final' here. The name of %s %s is always final", keyword == "enum" ? "an" : "a", current.name);
    addEditToReported(finalLocation, finalLocation, "");
    return true;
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

bool Parser::assignsDottedName()
{
    if (lexer.current().type != Lexeme::Name)
        return false;

    Lexer probe = lexer;
    const Lexeme* next = &nextToken(probe);
    if (next->type != '.')
        return false;

    while (next->type == '.')
    {
        if (nextToken(probe).type != Lexeme::Name)
            return false;
        next = &nextToken(probe);
    }

    // `A.b` alone is a half typed field: it isn't a statement
    if (next->type == '=' || next->type == Lexeme::ReservedEnd || next->type == Lexeme::Eof)
        return true;
    if (next->type != ':')
        return false;

    // `obj.x:method(` is a call, and anything else after the `:` starts a type annotation
    if (nextToken(probe).type != Lexeme::Name)
        return true;

    Lexeme::Type after = nextToken(probe).type;
    return after != '(' && after != '{' && after != Lexeme::RawString && after != Lexeme::QuotedString;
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

std::string Parser::indentationOf(unsigned int line) const
{
    size_t begin = lexer.offsetOf(Position(line, 0));
    size_t end = begin;
    while (lexer.source(end, end + 1) == " " || lexer.source(end, end + 1) == "\t")
        end++;
    return std::string(lexer.source(begin, end));
}

Position Parser::startWithComments(Position start) const
{
    for (size_t i = commentLocations.size(); i-- > 0;)
    {
        const Location& comment = commentLocations[i].location;
        if (comment.begin >= start)
            continue;

        bool endsOnLineAbove = comment.end.line + 1 == start.line;
        bool startsLine = comment.begin.column == indentationOf(comment.begin.line).size();
        // `--!strict` has to stay above the code
        size_t offset = lexer.offsetOf(comment.begin);
        bool isHotComment = lexer.source(offset, offset + 3) == "--!";
        if (!endsOnLineAbove || !startsLine || isHotComment)
            break;

        start = comment.begin;
    }
    return start;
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
