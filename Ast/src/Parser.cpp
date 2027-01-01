// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/Parser.h"

#include "ParserInternal.h"

#include "Luau/Ast.h"
#include "Luau/ClassMemberNames.h"
#include "Luau/Common.h"
#include "Luau/Confusables.h"
#include "Luau/Helpifier.h"
#include "Luau/IntegerParsing.h"
#include "Luau/StringUtils.h"
#include "Luau/TimeTrace.h"

#include <algorithm>
#include <unordered_set>

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

LUAU_FASTINTVARIABLE(LuauRecursionLimit, 1000)
LUAU_FASTINTVARIABLE(LuauTypeLengthLimit, 1000)
LUAU_FASTINTVARIABLE(LuauParseErrorLimit, 100)
LUAU_FASTFLAG(DebugLuwuEncourageInline)

// Warning: If you are introducing new syntax, ensure that it is behind a separate
// flag so that we don't break production games by reverting syntax changes.
// See docs/SyntaxChanges.md for an explanation.
LUAU_FASTFLAGVARIABLE(LuauSolverV2)
LUAU_DYNAMIC_FASTFLAGVARIABLE(DebugLuauReportReturnTypeVariadicWithTypeSuffix, false)
LUAU_FASTFLAGVARIABLE(LuauIntegerType2)
LUAU_FASTFLAGVARIABLE(LuauExportValueSyntax)
LUAU_FASTFLAG(DebugLuwuTryExpressions)
LUAU_FASTFLAG(DebugLuwuIntegers)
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
// Luwu Declare Statements (rfcs/declare-statements.md): `declare` in ordinary source, where upstream only accepts it
// in definition files. Still in progress.
LUAU_FASTFLAGVARIABLE(LuwuDeclareStatements)
LUAU_FASTFLAGVARIABLE(LuauAllowGlobalDeclarationToBeCalledClass)
LUAU_FASTFLAGVARIABLE(LuauCstAttr)
LUAU_FASTFLAGVARIABLE(LuwuDefaultArguments)
LUAU_FASTFLAGVARIABLE(LuwuExternTypeGenericMethods)
LUAU_FASTFLAGVARIABLE(LuwuGenericNominals)
LUAU_FASTFLAG(DebugLuwuNestedDeclarations)
LUAU_FASTFLAG(DebugLuwuClassesInFunctions)
LUAU_FASTFLAGVARIABLE(DebugLuwuFinalBindings)

// Clip with DebugLuauReportReturnTypeVariadicWithTypeSuffix
bool luau_telemetry_parsed_return_type_variadic_with_type_suffix = false;

namespace Luau
{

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
const LuwuFeature kTryExpressionsFeature{"'try' expressions", /* plural= */ true, "DebugLuwuTryExpressions"};
const LuwuFeature kErrorHintsFeature{"error hints", /* plural= */ true, "DebugLuwuTryExpressions"};
const LuwuFeature kIntegersFeature{"integers", /* plural= */ true, "DebugLuwuIntegers"};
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
        size_t lines = p.lexer.current().location.end.line + (bufferSize > 0 && buffer[bufferSize - 1] != '\n');

        if (extraEndSuspects)
            *extraEndSuspects = std::move(p.extraEndSuspects);
        return ParseResult{root, lines, std::move(p.hotcomments), std::move(p.parseErrors), std::move(p.commentLocations), std::move(p.cstNodeMap), std::move(p.blockClasses.blocks)};
    }
    catch (ParseError& err)
    {
        // when catching a fatal error, append it to the list of non-fatal errors and return
        p.parseErrors.push_back(err);

        return ParseResult{nullptr, 0, {}, p.parseErrors, {}, std::move(p.cstNodeMap), {}};
    }
}

// Luwu: an extra `end` closes the block around it early, and everything after it fails to parse up to the end of the
// file. Upstream reports those errors. When a file has errors and an `end` looked extra while parsing (noteEndClosing),
// Luwu parses it again without that `end` and keeps that parse unless it has more errors. Skipping an `end` that was
// needed leaves its block unclosed, which adds an error, so code without errors keeps its parse however it's indented.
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
    nameNumber = names.getOrAdd("number");
    nameAny = names.getOrAdd("any");
    nameError = names.getOrAdd(kParseNameError);
    nameNil = names.getOrAdd("nil"); // nil is a reserved keyword
    nameClass = names.getOrAdd("class");
    nameTrait = names.getOrAdd("trait");

    matchRecoveryStopOnToken.assign(Lexeme::Type::Reserved_END, 0);
    matchRecoveryStopOnToken[Lexeme::Type::Eof] = 1;

    // required for lookahead() to work across a comment boundary and for nextLexeme() to work when captureComments is false
    lexer.setSkipComments(true);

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
        expectAndConsumeFail(Lexeme::Eof, nullptr);

    reportValuelessExports(result);
    reportExportedClassNames();

    if (traitsEnabled())
        checkTraitsDeclaredBeforeUse(result);

    return result;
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
    return stat->is<AstStatBreak>() || stat->is<AstStatContinue>() || stat->is<AstStatReturn>();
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

AstStatBlock* Parser::parseBlockNoScope()
{
    TempVector<AstStat*> body(scratchStat);

    bool outerBlockAllowsDeclarations = blockAllowsDeclarations;
    blockAllowsDeclarations = nextBlockAllowsDeclarations;
    nextBlockAllowsDeclarations = false;

    const Position prevPosition = lexer.previousLocation().end;

    std::optional<Position> outerEnclosingBodyStart = enclosingBodyStart;
    enclosingBodyStart = recursionCounter == 0 ? std::nullopt : std::optional<Position>(statementStart);

    while (!blockEnds())
    {
        unsigned int oldRecursionCount = recursionCounter;

        incrementRecursionCounter("block");

        Position outerStatementStart = statementStart;
        statementStart = lexer.current().location.begin;

        AstStat* stat = parseStat();

        statementStart = outerStatementStart;
        recursionCounter = oldRecursionCount;

        if (lexer.current().type == ';')
        {
            nextLexeme();
            stat->hasSemicolon = true;
            stat->location.end = lexer.previousLocation().end;
        }

        body.push_back(stat);

        for (AstStat* desugared : pendingStatements)
            body.push_back(desugared);
        pendingStatements.clear();

        if (isStatLast(stat))
            break;
    }

    blockAllowsDeclarations = outerBlockAllowsDeclarations;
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
        reportStatementAttributes(commentAttributes);
        return parseIf();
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
        reportStatementAttributes(commentAttributes);
        return parseReturn();
    case Lexeme::ReservedBreak:
        reportStatementAttributes(commentAttributes);
        return parseBreak();
    case Lexeme::Attribute:
    case Lexeme::AttributeOpen:
        return parseAttributeStat();
    default:;
    }

    Location start = lexer.current().location;

    // we need to disambiguate a few cases, primarily assignment (lvalue = ...) vs statements-that-are calls
    size_t errorsBeforeExpr = parseErrors.size();
    AstExpr* expr = parsePrimaryExpr(/* asStatement= */ true);

    if (expr->is<AstExprCall>())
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

    // if the next token is a compound assignment operator, it's a compound assignment (these don't support multiple variables)
    if (std::optional<AstExprBinary::Op> op = parseCompoundOp(lexer.current()))
    {
        reportStatementAttributes(commentAttributes);
        return parseCompoundAssignment(expr, *op);
    }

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
        reportStatementAttributes(commentAttributes);
        return parseContinue(expr->location);
    }

    if (ident == "const")
        return parseLocal(expr->location, expr->location, commentAttributes, true);

    // Luwu Final Bindings (rfcs/final-bindings.md): `final` is a variable's name unless a name or `function` follows it
    if (FFlag::DebugLuwuFinalBindings && ident == "final" &&
        (lexer.current().type == Lexeme::Name || lexer.current().type == Lexeme::ReservedFunction))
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

    // Luwu: an expression that already reported an error (`obj.` with no name yet) is incomplete for that reason, so
    // the statement doesn't report it again, and neither does a second incomplete statement on the same line (`n o`).
    // Upstream reports "Incomplete statement" for each.
    bool alreadyReported = parseErrors.size() > errorsBeforeExpr || incompleteStatementLine == expr->location.begin.line;
    if (alreadyReported)
        return allocator.alloc<AstStatError>(expr->location, copy({expr}), AstArray<AstStat*>{}, unsigned(parseErrors.size() - 1));

    incompleteStatementLine = expr->location.begin.line;
    return reportStatError(expr->location, copy({expr}), {}, "Incomplete statement: expected assignment or a function call");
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

    AstExpr* cond = parseExpr();

    Lexeme matchThen = lexer.current();
    std::optional<Location> thenLocation;
    bool hasThen = expectAndConsume(Lexeme::ReservedThen, "if statement");
    if (hasThen)
        thenLocation = matchThen.location;
    matchThen = blockOpener(matchIf, matchThen, hasThen);

    AstStatBlock* thenbody = parseBlock();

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

    return allocator.alloc<AstStatIf>(Location(start, end), cond, thenbody, elsebody, thenLocation, elseLocation, start);
}

// while exp do block end
AstStat* Parser::parseWhile()
{
    Location start = lexer.current().location;

    Lexeme matchWhile = lexer.current();
    nextLexeme(); // while

    AstExpr* cond = parseExpr();

    Lexeme matchDo = lexer.current();
    bool hasDo = expectAndConsume(Lexeme::ReservedDo, "while loop");
    const Lexeme& matchEnd = blockOpener(matchWhile, matchDo, hasDo);

    functionStack.back().loopDepth++;

    AstStatBlock* body = parseBlock();

    functionStack.back().loopDepth--;

    Location end = lexer.current().location;

    bool hasEnd = expectMatchEndAndConsume(Lexeme::ReservedEnd, matchEnd);
    body->hasEnd = hasEnd;

    return allocator.alloc<AstStatWhile>(Location(start, end), cond, body, hasDo, matchDo.location, start);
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

    Binding varname = parseBinding();

    if (lexer.current().type == '=')
    {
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

        Lexeme matchDo = lexer.current();
        bool hasDo = expectHeaderPart(Lexeme::ReservedDo, "for loop");
        const Lexeme& matchEnd = blockOpener(matchFor, matchDo, hasDo);

        unsigned int localsBegin = saveLocals();

        functionStack.back().loopDepth++;

        AstLocal* var = pushLocal(varname);

        AstStatBlock* body = parseBlock();

        functionStack.back().loopDepth--;

        restoreLocals(localsBegin);

        Location end = lexer.current().location;

        bool hasEnd = expectMatchEndAndConsume(Lexeme::ReservedEnd, matchEnd);
        body->hasEnd = hasEnd;

        AstStatFor* node = allocator.alloc<AstStatFor>(Location(start, end), var, from, to, step, body, hasDo, matchDo.location, start);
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
                parseBindingList(names, false, false, &varsCommaPosition, &initialCommaPosition);
            }
            else
            {
                nextLexeme();

                parseBindingList(names);
            }
        }

        Location inLocation = lexer.current().location;
        bool hasIn = expectHeaderPart(Lexeme::ReservedIn, "for loop");
        bool stopped = headerStopped();

        TempVector<AstExpr*> values(scratchExpr);
        TempVector<Position> valuesCommaPositions(scratchPosition);
        if (stopped)
            values.push_back(missingValue());
        else
            parseExprList(values, options.storeCstData ? &valuesCommaPositions : nullptr);

        Lexeme matchDo = lexer.current();
        bool hasDo = expectHeaderPart(Lexeme::ReservedDo, "for loop");
        const Lexeme& matchEnd = blockOpener(matchFor, matchDo, hasDo);

        unsigned int localsBegin = saveLocals();

        functionStack.back().loopDepth++;

        TempVector<AstLocal*> vars(scratchLocal);

        for (size_t i = 0; i < names.size(); ++i)
            vars.push_back(pushLocal(names[i]));

        AstStatBlock* body = parseBlock();

        functionStack.back().loopDepth--;

        restoreLocals(localsBegin);

        Location end = lexer.current().location;

        bool hasEnd = expectMatchEndAndConsume(Lexeme::ReservedEnd, matchEnd);
        body->hasEnd = hasEnd;

        AstStatForIn* node = allocator.alloc<AstStatForIn>(
            Location(start, end), copy(vars), copy(values), body, hasIn, inLocation, hasDo, matchDo.location, start
        );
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

bool Parser::isExprLValue(AstExpr* expr)
{
    // Luwu Traits (rfcs/classes/traits.md): `obj:Trait.name = value` writes a scoped field. `obj:Trait:name` is only ever
    // called.
    AstExprIndexName* index = expr->as<AstExprIndexName>();
    AstExprGlobal* global = expr->as<AstExprGlobal>();

    // the target was parsed just now, so it's the last name when it is one
    if (!bodyNames.empty() && bodyNames.back().node == expr)
        bodyNames.back().isAssigned = true;

    return (expr->is<AstExprLocal>() && !expr->as<AstExprLocal>()->local->isConst) ||
           (global && !global->writtenAsSelf && !(FFlag::LuwuClasses && getMatchingClass(expr) != nullptr)) ||
           expr->is<AstExprIndexExpr>() || (index && (!index->qualifiedTrait || index->op == '.'));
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
    case Lexeme::Type::Name:
    {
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
                "Expected 'function', 'local function', 'const function', 'declare function', 'type', 'class' or an assignment after attribute"
            );
        }

        // Without LuwuAttributesEverywhere, any other name is reported by the default case.
        LUAU_FALLTHROUGH;
    }
    default:
        return reportStatError(
            lexer.current().location,
            {},
            {},
            FFlag::LuwuAttributesEverywhere
                ? "Expected 'function', 'local function', 'const function', 'declare function', 'type', 'class', an assignment or a function "
                  "type declaration after attribute, but got %s instead"
                : "Expected 'function', 'local function', 'const function', 'declare function' or a function type declaration after attribute, "
                  "but got %s instead",
            lexer.current().toString().c_str()
        );
    }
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

// return [explist]
AstStat* Parser::parseReturn()
{
    Location start = lexer.current().location;

    nextLexeme();

    TempVector<AstExpr*> list(scratchExpr);
    TempVector<Position> commaPositions(scratchPosition);

    if (!blockFollow(lexer.current()) && lexer.current().type != ';')
        parseExprList(list, options.storeCstData ? &commaPositions : nullptr);

    Location end = list.empty() ? start : list.back()->location;

    AstStatReturn* node = allocator.alloc<AstStatReturn>(Location(start, end), copy(list), start);
    if (options.storeCstData)
        cstNodeMap[node] = allocator.alloc<CstStatReturn>(copy(commaPositions));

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

    bool hasErrors = parseErrors.size() > errorsAtStart;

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

    const Location exportLocation = keywordLocation;
    auto exportLocalStat = [&](AstStat* stat, const Location& keywordLocation) -> AstStat*
    {
        if (AstStatLocal* localStat = stat->as<AstStatLocal>())
        {
            localStat->isExported = true;
            localStat->exportLocation = exportLocation;

            for (AstLocal* local : localStat->vars)
            {
                if (!checkDuplicateExport(local->name, local->location))
                {
                    report(local->location, "Duplicate exported identifier '%s'", local->name.value);
                    continue;
                }

                local->isExported = true;
            }

            localStat->keywordLocation = keywordLocation;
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
    bool paramsMissing = lexer.current().type != '(' && !continuesOnSameLine();
    if (paramsMissing && !statementReportedError())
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
    if (signatureOnly)
    {
        // Like `declare function`, a signature with no return type returns nothing.
        if (!typelist)
            typelist = allocator.alloc<AstTypePackExplicit>(lexer.previousLocation(), AstTypeList{copy<AstType*>(nullptr, 0), nullptr});

        end = lexer.previousLocation();
        body = allocator.alloc<AstStatBlock>(Location(end.end, end.end), AstArray<AstStat*>{nullptr, 0});
        body->hasEnd = true;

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

    misplacedTypes.site.name = name->location;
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

        TypeDeclarationSiteGuard site(*this, {});
        defaultValue = parseExpr();

        functionStack.pop_back();
    }

    if (options.storeCstData)
        return Binding(*name, annotation, colonPosition, isConst, defaultValue, attributes);
    else
        return Binding(*name, annotation, Position::missing(), isConst, defaultValue, attributes);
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

        result.push_back(parseBinding(isConst, allowDefault, allowAttributes));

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
AstExpr* Parser::parseExpr(unsigned int limit)
{
    static const BinaryOpPriority binaryPriority[] = {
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
    else
    {
        expr = parseAssertionExpr();
    }

    // expand while operators have priorities higher than `limit'
    std::optional<AstExprBinary::Op> op = parseBinaryOp(lexer.current());

    if (!op)
        op = checkBinaryConfusables(binaryPriority, limit);

    while (op && binaryPriority[*op].left > limit)
    {
        Position opPosition = lexer.current().location.begin;
        nextLexeme();

        // read sub-expression with higher priority
        AstExpr* next = parseExpr(binaryPriority[*op].right);

        expr = allocator.alloc<AstExprBinary>(Location(start, next->location), *op, expr, next);
        if (options.storeCstData)
            cstNodeMap[expr] = allocator.alloc<CstExprOp>(opPosition);
        op = parseBinaryOp(lexer.current());

        if (!op)
            op = checkBinaryConfusables(binaryPriority, limit);

        // note: while the parser isn't recursive here, we're generating recursive structures of unbounded depth
        incrementRecursionCounter("expression");
    }

    recursionCounter = oldRecursionCount;

    return expr;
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

// prefixexp -> NAME | '(' expr ')'
AstExpr* Parser::parsePrefixExpr()
{
    if (lexer.current().type == '(')
    {
        Position start = lexer.current().location.begin;

        MatchLexeme matchParen = lexer.current();
        nextLexeme();

        AstExpr* expr = parseExpr();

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
    else
    {
        return parseNameExpr("expression");
    }
}

// primaryexp -> prefixexp { `.' NAME | `[' exp `]' | `:' NAME funcargs | funcargs }
AstExpr* Parser::parsePrimaryExpr(bool asStatement)
{
    Position start = lexer.current().location.begin;

    AstExpr* expr = parsePrefixExpr();

    unsigned int oldRecursionCount = recursionCounter;

    while (true)
    {
        if (lexer.current().type == '.')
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
        else if (lexer.current().type == '<' && lexer.lookahead().type == '<')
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

    return expr;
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
        if (FFlag::LuwuTraits && index.name != nameError && (afterName == ':' || afterName == '.'))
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

    if (lexer.current().type == '<' && lexer.lookahead().type == '<')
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

static ConstantNumberParseResult parseInteger(double& result, const char* data, int base)
{
    LUAU_ASSERT(base == 2 || base == 16);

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
            return base == 2 ? ConstantNumberParseResult::BinOverflow : ConstantNumberParseResult::HexOverflow;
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
LUAU_NOINLINE AstExpr* Parser::parseAttributedFunction(const Location& start)
{
    AstArray<AstAttr*> attributes{nullptr, 0};
    TempVector<CstAttrList*> cstAttrLists(scratchCstAttrList);

    attributes = parseAttributes(AstAttr::Context::InlinableFunction, FFlag::LuauCstAttr ? &cstAttrLists : nullptr);

    if (lexer.current().type != Lexeme::ReservedFunction)
    {
        return reportExprError(start, {}, "Expected 'function' declaration after attribute, but got %s instead", lexer.current().toString().c_str());
    }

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
        return parseAttributedFunction(start);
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
    else if (lexer.current().type == Lexeme::ReservedIf)
    {
        return parseIfElseExpr();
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
    default:
        return false;
    }
}

// Luwu try expressions: `try` takes the whole expression after it, so `try a + b` protects both operands
AstExpr* Parser::parseTryExpr()
{
    Location tryLocation = lexer.current().location;
    checkLuwuFeature(tryLocation, kTryExpressionsFeature, FFlag::DebugLuwuTryExpressions);
    nextLexeme();

    AstExpr* expr = parseExpr();
    return allocator.alloc<AstExprTry>(Location(tryLocation, expr->location), tryLocation, expr);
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
    else if (lexer.current().type == '{')
    {
        Position argStart = lexer.current().location.end;
        AstExpr* expr = parseTableConstructor();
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

    while (lexer.current().type != '}')
    {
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

        // Luwu: a new line declaring a constant or a type ends an unclosed table, so the statement loop parses the
        // declaration. Read as the next element, it would loop forever: parseExpr reports it without consuming it.
        // Upstream has no such recovery and reads `const` as a global.
        bool declarationFollows = startsConstDeclaration() || startsTypeAliasDeclaration();
        bool elementFollows = lexer.current().type == '[' || lexer.current().type == Lexeme::Name;

        if (lexer.current().type == ',' || lexer.current().type == ';')
        {
            nextLexeme();
        }
        else if (elementFollows && !declarationFollows)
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

AstExpr* Parser::parseIfElseExpr()
{
    bool hasElse = false;
    Location start = lexer.current().location;

    nextLexeme(); // skip if / elseif

    size_t errorsBefore = parseErrors.size();
    AstExpr* condition = parseExpr();

    if (lexer.current().type != Lexeme::ReservedThen && !continuesOnSameLine())
        return unfinishedIfElseExpr(start, condition, errorsBefore, "then", /* hasThen= */ false);

    bool hasThen = expectAndConsume(Lexeme::ReservedThen, "if then else expression");
    std::optional<Location> thenLocation = hasThen ? std::optional<Location>(lexer.previousLocation()) : std::nullopt;
    Position thenPosition = hasThen ? lexer.previousLocation().begin : Position::missing();

    AstExpr* trueExpr = parseExpr();
    AstExpr* falseExpr = nullptr;

    bool elseFollows = lexer.current().type == Lexeme::ReservedElse || lexer.current().type == Lexeme::ReservedElseif;
    if (!elseFollows && !continuesOnSameLine())
        return unfinishedIfElseExpr(start, condition, errorsBefore, "else", hasThen, trueExpr, thenLocation);

    Position elsePosition = lexer.current().location.begin;
    // An `elseif` clause parses into a nested AstExprIfElse whose own ifLocation is the `elseif`
    // token, so this node has no `else` keyword of its own to record.
    std::optional<Location> elseLocation = std::nullopt;
    bool isElseIf = false;
    if (lexer.current().type == Lexeme::ReservedElseif)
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
        hasElse = expectAndConsume(Lexeme::ReservedElse, "if then else expression");
        if (hasElse)
            elseLocation = lexer.previousLocation();
        falseExpr = parseExpr();
    }

    Location end = falseExpr->location;

    AstExprIfElse* node =
        allocator.alloc<AstExprIfElse>(Location(start, end), condition, hasThen, trueExpr, hasElse, falseExpr, start, thenLocation, elseLocation);
    if (options.storeCstData)
        cstNodeMap[node] = allocator.alloc<CstExprIfElse>(thenPosition, elsePosition, isElseIf);
    return node;
}

// Luwu: an if-else expression still being typed above the next statement (`local a = if c` above `total += 1`). It gets
// one error, on its own line, and stops there; upstream reports each missing part on the next line's code. `keyword`
// is the first part missing; nothing is reported when its parts already did.
AstExpr* Parser::unfinishedIfElseExpr(
    const Location& start,
    AstExpr* condition,
    size_t errorsBefore,
    const char* keyword,
    bool hasThen,
    AstExpr* trueExpr,
    std::optional<Location> thenLocation
)
{
    if (parseErrors.size() == errorsBefore)
        report(lexer.previousLocation(), "Expected '%s' when parsing if then else expression", keyword);

    Position stop = lexer.previousLocation().end;
    AstExpr* missing = allocator.alloc<AstExprError>(Location(stop, stop), copy<AstExpr*>({}), unsigned(parseErrors.size() - 1));

    AstExprIfElse* node = allocator.alloc<AstExprIfElse>(
        Location(start.begin, stop), condition, hasThen, trueExpr ? trueExpr : missing, false, missing, start, thenLocation, std::nullopt
    );
    if (options.storeCstData)
        cstNodeMap[node] = allocator.alloc<CstExprIfElse>(thenLocation ? thenLocation->begin : Position::missing(), Position::missing(), false);
    return node;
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

        AstExprConstantNumber* node = allocator.alloc<AstExprConstantNumber>(start, value, result);
        if (options.storeCstData)
            cstNodeMap[node] = allocator.alloc<CstExprConstantNumber>(sourceData);
        return node;
    }
}

AstLocal* Parser::pushLocal(const Binding& binding, bool isFinal, const char* classKind)
{
    const Name& name = binding.name;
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

    Lexeme::Type next = lexer.lookahead().type;
    return next == Lexeme::Name || next == Lexeme::ReservedFunction;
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
    std::string typeString = Lexeme(Location(Position(0, 0), 0), type).toString();
    std::string currLexemeString = lexer.current().toString();

    if (context)
        report(lexer.current().location, "Expected %s when parsing %s, got %s", typeString.c_str(), context, currLexemeString.c_str());
    else
        report(lexer.current().location, "Expected %s, got %s", typeString.c_str(), currLexemeString.c_str());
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

void Parser::nextLexeme()
{
    pendingCommentAttributes.clear();

    Lexeme::Type type = lexer.next(/* skipComments= */ false, true).type;

    while (type == Lexeme::BrokenComment || type == Lexeme::Comment || type == Lexeme::BlockComment)
    {
        const Lexeme& lexeme = lexer.current();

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
}

} // namespace Luau
