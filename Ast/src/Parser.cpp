// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/Parser.h"

#include "Luau/Ast.h"
#include "Luau/Common.h"
#include "Luau/Confusables.h"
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
LUAU_FLAGVERSION(LuauExportValueSyntax, 3)

LUAU_FASTFLAGVARIABLE(DebugLuauNoInline)
LUAU_FASTFLAG(LuwuDestructuring)
LUAU_FASTFLAGVARIABLE(LuauAllowGlobalDeclarationToBeCalledClass)
LUAU_FASTFLAGVARIABLE(LuauCstAttr)
LUAU_FASTFLAGVARIABLE(LuwuDefaultArguments)
LUAU_FASTFLAGVARIABLE(LuwuExternTypeGenericMethods)
LUAU_FASTFLAGVARIABLE(LuwuGenericNominals)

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

namespace
{

// Luwu Classes (rfcs/classes): `class` is a contextual keyword, so with the classes flags off a
// class declaration parses as a nonsense expression statement and reports something about assignments
// (upstream: "Incomplete statement: expected assignment or a function call").
// Users have read that as "my Luwu build is broken", so say what is actually wrong.
const LuwuFeature kClassesFeature{"classes", /* plural= */ true, "LuwuClasses"};
const LuwuFeature kDefaultArgumentsFeature{"default arguments", /* plural= */ true, "LuwuDefaultArguments"};

// Luwu Destructuring (rfcs/destructuring.md): destructuring always declares new locals, never assigns existing ones.
const char* const kDestructuringNeedsKeywordError = "Destructuring declares new locals; start it with 'local' or 'const'";
const LuwuFeature kDestructuringFeature{"destructuring", /* plural= */ false, "LuwuDestructuring"};
const LuwuFeature kDotTableFeature{"'.{...}' table constructors", /* plural= */ true, "LuwuDestructuring"};
const char* const kDotTableMissingBraceError = "Expected '{' after '.': '.{x, y}' builds a table from the locals 'x' and 'y'";
const char* const kDotTableFieldError = "Fields in '.{...}' are names or 'key = value'; use '{...}' for list items and '[key]' fields";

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

// Only ask this from a position that is unambiguously a field or a function, so the caller's message
// can say which one it is.
bool isDisallowedClassMemberName(const AstName& name)
{
    return name.value != nullptr && DISALLOWED_CLASS_MEMBER_NAMES.count(name.value) > 0;
}

} // namespace

using AttributeArgumentsValidator = std::function<std::vector<std::pair<Location, std::string>>(Location, const AstArray<AstExpr*>&)>;

struct AttributeEntry
{
    const char* name;
    AstAttr::Type type;
    std::optional<AttributeArgumentsValidator> argsValidator;
};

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

// Luwu: `@[inline(reason)]` takes one string constant, why the function should be inlined
std::vector<std::pair<Location, std::string>> inlineArgsValidator(Location attrLoc, const AstArray<AstExpr*>& args)
{
    if (args.size != 1)
        return {{attrLoc, "@inline needs one reason: write @[inline(\"why this function should be inlined\")]"}};

    if (!args.data[0]->is<AstExprConstantString>())
        return {{args.data[0]->location, "@inline's reason must be a string constant"}};

    return {};
}

AttributeEntry kAttributeEntries_DEPRECATED[] = {
    {"@checked", AstAttr::Type::Checked, {}},
    {"@native", AstAttr::Type::Native, {}},
    {"@deprecated", AstAttr::Type::Deprecated, {}},
    {nullptr, AstAttr::Type::Checked, {}}
};

AttributeEntry kAttributeEntries[] = {
    {"checked", AstAttr::Type::Checked, {}},
    {"native", AstAttr::Type::Native, {}},
    {"deprecated", AstAttr::Type::Deprecated, deprecatedArgsValidator},
    {nullptr, AstAttr::Type::Checked, {}}
};

// Luwu: an attribute that only parses while its Debug flag is on
struct DebugAttributeEntry
{
    AttributeEntry entry;
    Luau::FValue<bool>* flag;
};

// Luwu: upstream holds the flag in a `std::pair<AttributeEntry, Luau::FValue<bool>&>`. Built as C++20 (GCC 16's default,
// which `cxx_std_17` doesn't override), GCC 16 never initializes the first entry of that array, so the parser read a null
// name and crashed on any attribute. A plain struct with a pointer is initialized either way.
DebugAttributeEntry kDebugAttributeEntries[] = {
    {{"debugnoinline", AstAttr::Type::DebugNoinline, {}}, &FFlag::DebugLuauNoInline},
    {{"inline", AstAttr::Type::Inline, inlineArgsValidator}, &FFlag::DebugLuwuEncourageInline},
};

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
        if (!p.globs.empty())
            p.useCamelCaseInGlobs(root);
        size_t lines = p.lexer.current().location.end.line + (bufferSize > 0 && buffer[bufferSize - 1] != '\n');

        if (extraEndSuspects)
            *extraEndSuspects = std::move(p.extraEndSuspects);
        return ParseResult{root, lines, std::move(p.hotcomments), std::move(p.parseErrors), std::move(p.commentLocations), std::move(p.cstNodeMap)};
    }
    catch (ParseError& err)
    {
        // when catching a fatal error, append it to the list of non-fatal errors and return
        p.parseErrors.push_back(err);

        return ParseResult{nullptr, 0, {}, p.parseErrors, {}, std::move(p.cstNodeMap)};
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
    , recursionCounter(0)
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
    nameNumber = names.getOrAdd("number");
    nameError = names.getOrAdd(kParseNameError);
    nameDestructured = names.getOrAdd(kDestructuredLocalName);
    nameNil = names.getOrAdd("nil"); // nil is a reserved keyword

    matchRecoveryStopOnToken.assign(Lexeme::Type::Reserved_END, 0);
    matchRecoveryStopOnToken[Lexeme::Type::Eof] = 1;

    // required for lookahead() to work across a comment boundary and for nextLexeme() to work when captureComments is false
    lexer.setSkipComments(true);

    // read first lexeme (any hot comments get .header = true)
    LUAU_ASSERT(hotcommentHeader);
    nextLexeme();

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
    AstStatBlock* result = parseBlock();

    if (lexer.current().type != Lexeme::Eof)
        expectAndConsumeFail(Lexeme::Eof, nullptr);

    return result;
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

    const Position prevPosition = lexer.previousLocation().end;

    while (!blockEnds())
    {
        unsigned int oldRecursionCount = recursionCounter;

        incrementRecursionCounter("block");

        Position outerStatementStart = statementStart;
        statementStart = lexer.current().location.begin;

        AstStat* stat = parseStat();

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
    // guess the type from the token type
    switch (lexer.current().type)
    {
    case Lexeme::ReservedIf:
        return parseIf();
    case Lexeme::ReservedWhile:
        return parseWhile();
    case Lexeme::ReservedDo:
        return parseDo();
    case Lexeme::ReservedFor:
        return parseFor();
    case Lexeme::ReservedRepeat:
        return parseRepeat();
    case Lexeme::ReservedFunction:
        return parseFunctionStat(AstArray<AstAttr*>({nullptr, 0}));
    case Lexeme::ReservedLocal:
    {
        Location start = lexer.current().location;
        return parseLocal(start, start.begin, {nullptr, 0}, false);
    }
    case Lexeme::ReservedReturn:
        return parseReturn();
    case Lexeme::ReservedBreak:
        return parseBreak();
    case Lexeme::Attribute:
    case Lexeme::AttributeOpen:
        return parseAttributeStat();
    default:;
    }

    Location start = lexer.current().location;

    // Luwu Destructuring (rfcs/destructuring.md): `.{x} = t` with no `local`/`const`. Parsed as a `local` so the
    // rest of the file still sees its names.
    if (destructurePatternFollows())
    {
        reportDestructuringNeedsKeyword(start);
        return parseDestructuring(start, start, /* isConst= */ false);
    }

    // we need to disambiguate a few cases, primarily assignment (lvalue = ...) vs statements-that-are calls
    size_t errorsBeforeExpr = parseErrors.size();
    AstExpr* expr = parsePrimaryExpr(/* asStatement= */ true);

    // Luwu Destructuring (rfcs/destructuring.md): `name.{x} = t` with no `local`/`const`, see parsePrimaryExpr.
    // `type .{A} = module` is a type destructuring (parseTypeDestructuring).
    AstName leading = getIdentifier(expr);

    // Luwu Destructuring (rfcs/destructuring.md): `export .{x, y} = v` is `export const .{x, y} = v`
    if (FFlag::LuauExportValueSyntax && destructurePatternFollows() && leading == "export")
        return parseExportValue(expr->location, expr->location.begin, AstArray<AstAttr*>({nullptr, 0}));

    bool destructuringWithoutKeyword = destructurePatternFollows() && leading != "const" && leading != "type";
    if (destructuringWithoutKeyword)
    {
        reportDestructuringNeedsKeyword(expr->location);
        return parseDestructuring(start, start, /* isConst= */ false, Name(getIdentifier(expr), expr->location));
    }

    if (expr->is<AstExprCall>())
        return allocator.alloc<AstStatExpr>(expr->location, expr);

    // if the next token is , or =, it's an assignment (, means it's an assignment with multiple variables)
    if (lexer.current().type == ',' || lexer.current().type == '=')
        return parseAssignment(expr);

    // if the next token is a compound assignment operator, it's a compound assignment (these don't support multiple variables)
    if (std::optional<AstExprBinary::Op> op = parseCompoundOp(lexer.current()))
        return parseCompoundAssignment(expr, *op);

    // we know this isn't a call or an assignment; therefore it must be a context-sensitive keyword such as `type` or `continue`
    AstName ident = getIdentifier(expr);

    if (ident == "type")
        return parseTypeAlias(expr->location, /* exported= */ false, expr->location.begin, expr->location);

    if (ident == "class")
    {
        if (FFlag::LuwuClasses)
            return parseClassStat(start, /*exported*/ false, start);

        // Without the feature, `class` is an ordinary identifier, so only diagnose the shape a class
        // declaration actually has (`class Name`); anything else is someone's variable named `class`.
        if (lexer.current().type == Lexeme::Name)
            return reportLuwuFeatureStat(expr->location, copy({expr}), kClassesFeature);
    }

    if (ident == "export")
    {
        if (FFlag::LuauExportValueSyntax)
        {
            Lexeme current = lexer.current();

            if (current.type == Lexeme::ReservedLocal || current.type == Lexeme::ReservedFunction ||
                (current.type == Lexeme::Name && AstName(current.name) == "const") ||
                (current.type == Lexeme::Name && AstName(current.name) == "class"))
            {
                // `export class` routes here with the classes feature off too, so that it reports the
                // feature being disabled.
                return parseExportValue(expr->location, expr->location.begin, AstArray<AstAttr*>({nullptr, 0}));
            }
            else if (current.type == Lexeme::Name && AstName(current.name) == "type")
            {
                Position typeKeywordPosition = current.location.begin;
                Location typeKeywordLocation = current.location;
                nextLexeme();
                return parseTypeAlias(expr->location, /* exported= */ true, typeKeywordPosition, typeKeywordLocation);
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
        return parseContinue(expr->location);

    if (ident == "const")
        return parseLocal(expr->location, expr->location.begin, AstArray<AstAttr*>({nullptr, 0}), true);

    if (options.allowDeclarationSyntax)
    {
        if (ident == "declare")
            return parseDeclaration(expr->location, AstArray<AstAttr*>({nullptr, 0}));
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

        Lexeme matchDo = lexer.current();
        bool hasDo = expectHeaderPart(Lexeme::ReservedDo, "for loop");
        const Lexeme& matchEnd = blockOpener(matchFor, matchDo, hasDo);

        unsigned int localsBegin = saveLocals();

        functionStack.back().loopDepth++;

        std::vector<AstStat*> fields;
        AstArray<AstDestructurePattern*> destructure{nullptr, 0};
        AstArray<AstLocal*> vars = pushLoopLocals(Location(start, matchDo.location), values, names, patterns, fields, destructure);

        AstStatBlock* body = parseBlock();

        functionStack.back().loopDepth--;

        restoreLocals(localsBegin);

        Location end = lexer.current().location;

        bool hasEnd = expectMatchEndAndConsume(Lexeme::ReservedEnd, matchEnd);
        body->hasEnd = hasEnd;

        // Destructured fields are read at the start of every iteration
        AstStatBlock* loopBody = prependLoopFields(fields, body);

        AstStatForIn* node = allocator.alloc<AstStatForIn>(
            Location(start, end), vars, copy(values), loopBody, hasIn, inLocation, hasDo, matchDo.location, start
        );
        node->destructure = destructure;
        node->luwuOnly = destructure.size != 0;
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
    // Luwu Destructuring (rfcs/destructuring.md): a position (`x.1`) can only be read
    bool readsPosition = expr->is<AstExprIndexExpr>() && expr->as<AstExprIndexExpr>()->positional;
    return (expr->is<AstExprLocal>() && !expr->as<AstExprLocal>()->local->isConst) ||
           (expr->is<AstExprGlobal>() && !(FFlag::LuwuClasses && getMatchingClass(expr) != nullptr)) ||
           (expr->is<AstExprIndexExpr>() && !readsPosition) || expr->is<AstExprIndexName>();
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
    const AstArray<AstExpr*>& args
)
{
    // check if the attribute name is valid
    std::optional<AstAttr::Type> type;
    std::optional<AttributeArgumentsValidator> argsValidator;

    for (int i = 0; kAttributeEntries[i].name; ++i)
    {
        if (strcmp(attributeName, kAttributeEntries[i].name) == 0)
        {
            type = kAttributeEntries[i].type;
            argsValidator = kAttributeEntries[i].argsValidator;
            break;
        }
    }

    for (const auto& [attributeEntry, flag] : kDebugAttributeEntries)
    {
        if (*flag && strcmp(attributeName, attributeEntry.name) == 0)
        {
            type = attributeEntry.type;
            argsValidator = attributeEntry.argsValidator;
            break;
        }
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

// attrlist = '@[' parattr {',' parattr} ']'
void Parser::parseAttrList(TempVector<AstAttr*>& attributes, TempVector<CstAttrList*>* cstAttrLists)
{
    LUAU_ASSERT(FFlag::LuauCstAttr);

    Lexeme open = lexer.current();

    LUAU_ASSERT(open.type == Lexeme::Type::AttributeOpen);

    nextLexeme();

    AstArray<AstExpr*> empty;
    TempVector<Position> commaPositions(scratchPosition);

    if (lexer.current().type != ']')
    {
        while (true)
        {
            Name name = parseName("attribute name");

            Location nameLoc = name.location;
            const char* attrName = name.name.value;

            Lexeme argOpen = lexer.current();
            Lexeme::Type argOpenType = argOpen.type;

            if (argOpenType == Lexeme::RawString || argOpenType == Lexeme::QuotedString || argOpenType == '{' || argOpenType == '(')
            {
                Position openParenPosition = argOpenType == '(' ? argOpen.location.begin : Position::missing();
                TempVector<Position> argCommaPositions(scratchPosition2);
                Position closeParenPosition = Position::missing();

                auto [args, argsLocation, _exprLocation] =
                    options.storeCstData ? parseCallList(&argCommaPositions, &closeParenPosition) : parseCallList(nullptr, nullptr);

                for (const AstExpr* arg : args)
                {
                    if (!isConstantLiteral(arg) && !isLiteralTable(arg))
                        report(argsLocation, "Only literals can be passed as arguments for attributes");
                }

                std::optional<AstAttr::Type> type = validateAttribute(nameLoc, attrName, attributes, args);

                AstAttr* node =
                    allocator.alloc<AstAttr>(Location(nameLoc, argsLocation), type.value_or(AstAttr::Type::Unknown), args, AstName(attrName));

                if (options.storeCstData)
                    cstNodeMap[node] = allocator.alloc<CstParametrizedAttr>(openParenPosition, closeParenPosition, copy(argCommaPositions));

                attributes.push_back(node);
            }
            else
            {
                std::optional<AstAttr::Type> type = validateAttribute(nameLoc, attrName, attributes, empty);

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
        LUAU_ASSERT(cstAttrLists);
        cstAttrLists->push_back(allocator.alloc<CstAttrList>(
            open.location.begin, closingBracketFound ? lexer.previousLocation().begin : Position::missing(), copy(commaPositions)
        ));
    }
}

// attribute ::= '@' NAME
void Parser::parseAttribute_DEPRECATED(TempVector<AstAttr*>& attributes)
{
    LUAU_ASSERT(!FFlag::LuauCstAttr);

    AstArray<AstExpr*> empty;

    LUAU_ASSERT(lexer.current().type == Lexeme::Type::Attribute || lexer.current().type == Lexeme::Type::AttributeOpen);

    if (lexer.current().type == Lexeme::Type::Attribute)
    {
        Location loc = lexer.current().location;

        const char* name = lexer.current().name;
        std::optional<AstAttr::Type> type = validateAttribute(loc, name, attributes, empty);

        nextLexeme();

        attributes.push_back(allocator.alloc<AstAttr>(loc, type.value_or(AstAttr::Type::Unknown), empty, AstName(name)));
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

                if (lexer.current().type == Lexeme::RawString || lexer.current().type == Lexeme::QuotedString || lexer.current().type == '{' ||
                    lexer.current().type == '(')
                {

                    auto [args, argsLocation, _exprLocation] = parseCallList(nullptr);

                    for (const AstExpr* arg : args)
                    {
                        if (!isConstantLiteral(arg) && !isLiteralTable(arg))
                            report(argsLocation, "Only literals can be passed as arguments for attributes");
                    }

                    std::optional<AstAttr::Type> type = validateAttribute(nameLoc, attrName, attributes, args);

                    attributes.push_back(
                        allocator.alloc<AstAttr>(Location(nameLoc, argsLocation), type.value_or(AstAttr::Type::Unknown), args, AstName(attrName))
                    );
                }
                else
                {
                    std::optional<AstAttr::Type> type = validateAttribute(nameLoc, attrName, attributes, empty);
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
void Parser::parseAttribute(TempVector<AstAttr*>& attributes)
{
    LUAU_ASSERT(FFlag::LuauCstAttr);

    AstArray<AstExpr*> empty;

    LUAU_ASSERT(lexer.current().type == Lexeme::Type::Attribute);

    Location loc = lexer.current().location;

    const char* name = lexer.current().name;
    std::optional<AstAttr::Type> type = validateAttribute(loc, name, attributes, empty);

    nextLexeme();

    AstAttr* node = allocator.alloc<AstAttr>(loc, type.value_or(AstAttr::Type::Unknown), empty, AstName(name));
    attributes.push_back(node);
    if (options.storeCstData)
        cstNodeMap[node] = allocator.alloc<CstAttr>(/* hasAt */ true);
}

// attributes ::= {attribute}
AstArray<AstAttr*> Parser::parseAttributes(TempVector<CstAttrList*>* cstAttrLists)
{
    LUAU_ASSERT(cstAttrLists != nullptr ? FFlag::LuauCstAttr : true);

    Lexeme::Type type = lexer.current().type;

    LUAU_ASSERT(type == Lexeme::Attribute || type == Lexeme::AttributeOpen);

    TempVector<AstAttr*> attributes(scratchAttr);

    while (lexer.current().type == Lexeme::Attribute || lexer.current().type == Lexeme::AttributeOpen)
    {
        if (FFlag::LuauCstAttr)
        {
            if (lexer.current().type == Lexeme::Type::Attribute)
                parseAttribute(attributes);
            else
                parseAttrList(attributes, cstAttrLists);
        }
        else
            parseAttribute_DEPRECATED(attributes);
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
    attributes = parseAttributes(FFlag::LuauCstAttr ? &cstAttrLists : nullptr);

    Lexeme::Type type = lexer.current().type;

    switch (type)
    {
    case Lexeme::Type::ReservedFunction:
        return parseFunctionStat(attributes, FFlag::LuauCstAttr ? &cstAttrLists : nullptr);
    case Lexeme::Type::ReservedLocal:
        return parseLocal(
            FFlag::LuauCstAttr ? getAttributeStartLocation(attributes, &cstAttrLists, startLocation)
                               : (attributes.size > 0 ? attributes.data[0]->location : lexer.current().location),
            lexer.current().location.begin,
            attributes,
            false,
            FFlag::LuauCstAttr ? &cstAttrLists : nullptr
        );
    case Lexeme::Type::Name:
    {
        if (FFlag::LuauExportValueSyntax && AstName(lexer.current().name) == "export")
        {
            Location keywordLoc = lexer.current().location;
            nextLexeme();
            return parseExportValue(
                FFlag::LuauCstAttr ? getAttributeStartLocation(attributes, &cstAttrLists, startLocation)
                                   : (attributes.size > 0 ? attributes.data[0]->location : keywordLoc),
                keywordLoc.begin,
                attributes,
                FFlag::LuauCstAttr ? &cstAttrLists : nullptr
            );
        }

        if (strcmp("const", lexer.current().data) == 0)
        {
            Location keywordLoc = lexer.current().location;
            nextLexeme();
            return parseLocal(
                FFlag::LuauCstAttr ? getAttributeStartLocation(attributes, &cstAttrLists, startLocation)
                                   : (attributes.size > 0 ? attributes.data[0]->location : keywordLoc),
                keywordLoc.begin,
                attributes,
                true,
                FFlag::LuauCstAttr ? &cstAttrLists : nullptr
            );
        }
        if (options.allowDeclarationSyntax && !strcmp("declare", lexer.current().data))
        {
            AstExpr* expr = parsePrimaryExpr(/* asStatement= */ true);
            return parseDeclaration(expr->location, attributes);
        }
    }
        [[fallthrough]];
    default:
        return reportStatError(
            lexer.current().location,
            {},
            {},
            "Expected 'function', 'local function', 'const function', 'declare function' or a function type declaration after attribute, but got "
            "%s instead",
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
    const Position keywordPosition,
    const AstArray<AstAttr*>& attributes,
    bool isConst,
    TempVector<CstAttrList*>* cstAttrLists
)
{
    LUAU_ASSERT(cstAttrLists != nullptr ? FFlag::LuauCstAttr : true);

    if (!isConst)
        nextLexeme(); // local

    if (lexer.current().type == Lexeme::ReservedFunction)
    {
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
        if (destructuringFollows())
        {
            if (attributes.size != 0)
                report(attributes.data[0]->location, "Attributes can't be applied to a destructuring declaration");

            return parseDestructuring(start, start, isConst);
        }

        if (attributes.size != 0)
        {
            return reportStatError(
                lexer.current().location,
                {},
                {},
                "Expected 'function' after local declaration with attribute, but got %s instead",
                lexer.current().toString().c_str()
            );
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
        node->keywordLocation = start;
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
        if (isConst && !isEnoughValues(values, vars.size()) && !namesReportedError)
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
    size_t errorsBeforePattern = parseErrors.size();
    DestructureTarget target;
    target.name = name;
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

    Location equalsLocation = lexer.current().location;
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

    Location location(start, value->location);

    checkLuwuFeature(location, kDestructuringFeature, FFlag::LuwuDestructuring);

    std::vector<AstStat*> statements;
    size_t globsBefore = globs.size();
    AstDestructurePattern pattern = desugarDestructuring(target, value, location, equalsLocation, isConst, statements);

    if (globs.size() > globsBefore)
    {
        GlobSource source;
        bool hasTable = writesTable(value->location);
        if (!hasTable)
            source.subject = subjectSource(value, /* readFurther= */ pattern.fields.size != 0);
        source.prefix = prefixFromValue(value);
        describeGlobs(pattern, source, hasTable ? std::nullopt : std::optional<Location>(location));
    }

    AstStatLocal* first = statements.front()->as<AstStatLocal>();
    LUAU_ASSERT(first);
    first->keywordLocation = keywordLocation;
    first->destructure = allocator.alloc<AstDestructurePattern>(pattern);

    // Upstream's destructuring RFC (luau-lang/rfcs#260) is still open, so none of this is Luau syntax yet.
    for (AstStat* statement : statements)
    {
        statement->luwuOnly = true;

        if (statement != first)
            statement->as<AstStatLocal>()->destructuredFrom = first;
    }

    pendingStatements.insert(pendingStatements.end(), statements.begin() + 1, statements.end());

    return first;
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

    if (lexer.current().type == '(' || lexer.current().type == '[')
    {
        parseDestructureElements(target);
        target.patternLocation = Location(begin, *target.patternLocation);
        recursionCounter = oldRecursionCount;
        return;
    }

    Lexeme open = lexer.current();

    // `name.` with no `{` yet: the fields aren't parsed from the code after it, which is usually the next line
    if (!consumeExpected(Lexeme::Type('{'), "destructuring"))
    {
        target.patternLocation = Location(begin, lexer.previousLocation());
        target.closed = false;
        recursionCounter = oldRecursionCount;
        return;
    }

    if (lexer.current().type == '}')
        report(Location(begin, lexer.current().location), "A destructuring pattern needs at least one field");

    while (lexer.current().type != '}' && lexer.current().type != Lexeme::Eof)
    {
        bool startsField = lexer.current().type == Lexeme::Name || lexer.current().type == '[' || lexer.current().type == Lexeme::Number;
        bool startsGlob = lexer.current().type == '*' && FFlag::LuwuDestructuring;
        if (startsGlob)
        {
            Location star = lexer.current().location;
            nextLexeme();

            if (target.starLocation)
                report(star, "A pattern can have only one '*'");
            else
                target.starLocation = star;
        }
        else if (!startsField)
        {
            reportDestructureKeyError();
            skipDestructureField();
        }
        else
        {
            target.fields.push_back(parseDestructureField());
        }

        if (lexer.current().type == ',')
        {
            nextLexeme();
            continue;
        }

        // A `)` or `]` here closes something outside the pattern, which skipping a field never moves past
        if (lexer.current().type == '}' || lexer.current().type == Lexeme::Eof || isClosingBracket(lexer.current().type))
            break;

        // Two fields with no comma between them: report it and carry on with the next field
        if (lexer.current().type == Lexeme::Name)
        {
            report(lexer.current().location, "Expected ',' between destructured fields, got '%s'", lexer.current().name);
            continue;
        }

        report(lexer.current().location, "Expected ',' or '}' after a destructured field, got %s", lexer.current().toString().c_str());
        skipDestructureField();

        if (lexer.current().type == ',')
            nextLexeme();
    }

    target.patternLocation = Location(begin, lexer.current().location);
    target.closed = expectMatchAndConsume('}', open);

    recursionCounter = oldRecursionCount;
}

// `( elementlist )` of a positional pattern or `[ elementlist ]` of an array pattern, after its `.`. Each element is a
// binding of its own, read by position or by index.
void Parser::parseDestructureElements(DestructureTarget& target)
{
    Lexeme open = lexer.current();
    nextLexeme(); // ( or [

    bool array = open.type == '[';
    Lexeme::Type close = array ? Lexeme::Type(']') : Lexeme::Type(')');
    const char* kind = array ? "array" : "positional";
    const char* example = array ? "'local t.[x] = ...'" : "'local t.(x) = ...'";
    target.positional = !array;
    target.array = array;

    if (lexer.current().type == close)
        report(Location(open.location, lexer.current().location), "A%s %s pattern needs at least one element", array ? "n" : "", kind);

    while (lexer.current().type != close && lexer.current().type != Lexeme::Eof)
    {
        bool startsElement = lexer.current().type == Lexeme::Name || lexer.current().type == '.';
        bool startsGlob = lexer.current().type == '*' && FFlag::LuwuDestructuring;
        if (startsGlob)
        {
            Location star = lexer.current().location;
            nextLexeme();

            if (target.starLocation)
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
        if (lexer.current().type == Lexeme::Eof || isClosingBracket(lexer.current().type))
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

    target.patternLocation = Location(open.location, lexer.current().location);
    target.closed = expectMatchAndConsume(char(close), open);
}

// target ::= Name [pattern] [`:' Type] | pattern [`:' Type]
void Parser::parseDestructureTarget(DestructureTarget& target)
{
    if (lexer.current().type == Lexeme::Name)
        target.name = parseName("variable name");

    if (lexer.current().type == '.')
        parseDestructurePattern(target);

    if (lexer.current().type == ':')
    {
        nextLexeme();
        target.annotation = parseType();
    }
}

// field ::= Name [`.' `{' fieldlist `}'] | Name `as' target | `[' exp `]' `as' target | Number `as' target
Parser::DestructureField Parser::parseDestructureField()
{
    if (lexer.current().type == '[' || lexer.current().type == Lexeme::Number)
        return parseDestructureKeyField();

    DestructureField field{parseName("field name"), std::nullopt, {}};
    const char* key = field.key.name.value;

    if (lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == "as")
    {
        field.asLocation = lexer.current().location;
        nextLexeme();

        if (lexer.current().type == Lexeme::Name)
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
        parseDestructurePattern(field.target);

    if (lexer.current().type == ':')
    {
        nextLexeme();
        field.target.annotation = parseType();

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

    if (lexer.current().type == '=')
    {
        // A default value, which destructuring doesn't have: parse it so it doesn't cascade into more errors
        Location equals = lexer.current().location;
        nextLexeme();
        AstExpr* defaultValue = parseExpr();
        report(
            Location(equals, defaultValue->location),
            "Destructured fields can't have default values: a missing field is nil, or whatever the value's '__index' gives"
        );
    }

    return field;
}

// `[key] as target` or `position as target`, which bind under a name of their own since the key isn't one
Parser::DestructureField Parser::parseDestructureKeyField()
{
    Lexeme open = lexer.current();
    DestructureField field{Name(AstName(), open.location), std::nullopt, {}};
    size_t errorsBeforeKey = parseErrors.size();

    if (open.type == '[')
    {
        nextLexeme();
        field.keyExpr = parseExpr();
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

    if (lexer.current().type == Lexeme::Name)
        field.target.name = parseName("variable name");
    else if (lexer.current().type != '.')
        report(lexer.current().location, "Expected a name or '.{' after 'as', got %s", lexer.current().toString().c_str());

    if (lexer.current().type == '.')
        parseDestructurePattern(field.target);

    if (lexer.current().type == ':')
    {
        nextLexeme();
        field.target.annotation = parseType();
    }

    return field;
}

// Luwu Destructuring (rfcs/destructuring.md): the most positions `x.1` and `.{ 1 as a }` can name, which is the most
// LOP_GETPOSITIONAL reads
static constexpr unsigned kMaxPosition = 256;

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
void Parser::reportDestructureKeyError()
{
    const Lexeme& current = lexer.current();

    bool nestedWithoutField = current.type == '{' || current.type == '.';
    bool stringKey = current.type == Lexeme::QuotedString || current.type == Lexeme::RawString;

    if (current.type == Lexeme::Dot3)
        report(current.location, "Destructuring has no rest pattern; bind the value with a name to keep the rest: 'local t.{x} = ...'");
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
        report(current.location, "Expected a field name in the destructuring pattern, got %s", current.toString().c_str());
}

// Skips to the `,`, `}`, `)` or `]` that ends the current field or element, stepping over anything bracketed inside it.
// It stops at a closer without consuming it, so the loops that call it end at any closer.
void Parser::skipDestructureField()
{
    int depth = 0;

    while (lexer.current().type != Lexeme::Eof)
    {
        Lexeme::Type type = lexer.current().type;

        if (depth == 0 && (type == ',' || type == '}' || type == ')' || type == ']'))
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
    std::vector<AstStat*>& out
)
{
    AstLocal* local = nullptr;

    if (target.name)
    {
        local = pushLocal(Binding(*target.name, target.annotation, Position{0, 0}, isConst));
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

    out.push_back(allocator.alloc<AstStatLocal>(location, copy({local}), copy({value}), equalsLocation, isConst));

    return desugarDestructureFields(target, local, isConst, out);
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

        if (target.positional || target.array)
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
            read = element;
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

        AstDestructurePattern fieldTarget = desugarDestructuring(field.target, read, Location(keyLocation.begin, end), keyLocation, isConst, out);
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

// type Name [`<' varlist `>'] `=' Type
AstStat* Parser::parseTypeAlias(const Location& start, bool exported, Position typeKeywordPosition, const Location& typeKeywordLocation)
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

    // Use error name if the name is missing
    if (!name)
        name = Name(nameError, lexer.current().location);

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

    bool typeFollows = equalsFound || continuesOnSameLine();
    AstType* type = typeFollows ? parseType() : missingTypeHere();

    AstStatTypeAlias* node = allocator.alloc<AstStatTypeAlias>(
        Location(start, type->location), name->name, name->location, generics, genericPacks, type, exported, typeKeywordLocation
    );
    if (options.storeCstData)
        cstNodeMap[node] = allocator.alloc<CstStatTypeAlias>(
            typeKeywordPosition, genericsOpenPosition, genericsCommaPositions, genericsClosePosition, equalsPosition
        );
    return node;
}

// Luwu Destructuring (rfcs/destructuring.md): the module a type destructuring reads from, parsed as a type so a mistake
// is one error: a required module's name, or a dotted path to a module it exports (`hub.t`), read as one name.
// Nothing when the type isn't one.
std::optional<Parser::Name> Parser::parseModulePath()
{
    AstType* value = parseType();
    AstTypeReference* reference = value->as<AstTypeReference>();
    if (!reference || reference->hasParameterList)
    {
        report(value->location, "A type destructuring reads types from a required module: 'type .{A, B} = module'");
        return std::nullopt;
    }

    if (!reference->prefix)
        return Name(reference->name, reference->location);

    std::string path = std::string(reference->prefix->value) + "." + reference->name.value;
    Location location = reference->location;

    while (lexer.current().type == '.' && lexer.lookahead().type == Lexeme::Name)
    {
        nextLexeme();
        Name field = parseName("module name");
        path += ".";
        path += field.name.value;
        location = Location(location, field.location);
    }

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

namespace
{

const std::unordered_set<std::string> ALLOWED_METAMETHODS{
    "__call",
    "__concat",
    "__unm",
    "__add",
    "__sub",
    "__mul",
    "__div",
    "__mod",
    "__pow",
    "__tostring",
    "__eq",
    "__lt",
    "__le",
    "__iter",
    "__len",
    "__idiv",
};

const std::unordered_set<std::string> EXPLICITLY_DISALLOWED_METAMETHODS{
    "__index",
    "__newindex",
    "__mode",
    "__metatable",
    "__type",
};

} // namespace

// Luwu Classes (rfcs/classes): parse the parameter list of a class's primary constructor, e.g. the
// `(name: string, age = 0)` of `class Cat(name: string, age = 0)`. Each parameter also declares a field
// of the same name, public and mutable unless qualified. The list is compiled into a synthesized `__init`.
LUAU_NOINLINE AstClassPrimaryConstructor* Parser::parseClassPrimaryConstructor(
    const std::optional<Location>& qualifierLocation,
    AstClassMemberVisibility visibility
)
{
    LUAU_ASSERT(FFlag::LuwuClasses);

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

    while (lexer.current().type != ')')
    {
        if (lexer.current().type == Lexeme::Dot3)
        {
            report(lexer.current().location, "A class's primary constructor cannot be variadic");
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

            if (lexer.current().type == Lexeme::Name && lexer.lookahead().type == Lexeme::Name &&
                (AstName(lexer.current().name) == "public" || AstName(lexer.current().name) == "private"))
            {
                qualifiers.qualifierLocation = lexer.current().location;

                if (AstName(lexer.current().name) == "private")
                    qualifiers.visibility = AstClassMemberVisibility::Private;

                nextLexeme();
            }

            if (lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == "const" && lexer.lookahead().type == Lexeme::Name)
            {
                qualifiers.constLocation = lexer.current().location;
                qualifiers.isConst = true;
                nextLexeme();
            }

            // a primary constructor's parameters are function parameters that happen to belong to a
            // class, so their defaults ride on the same flag function parameter defaults do
            Binding binding = parseBinding(/* isConst= */ false, /* allowDefault= */ true);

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

        if (lexer.current().type != ',')
            break;

        Location commaLocation = lexer.current().location;
        nextLexeme();

        // Parameters follow the same rules as function parameters, which do not allow a trailing
        // comma either -- but say so, rather than reporting a missing parameter name.
        if (lexer.current().type == ')')
        {
            report(commaLocation, "A class's primary constructor cannot have a trailing comma");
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
    expectMatchAndConsume(')', matchParen);

    AstClassPrimaryConstructor* primaryConstructor = allocator.alloc<AstClassPrimaryConstructor>();
    primaryConstructor->qualifierLocation = qualifierLocation;
    primaryConstructor->visibility = visibility;
    primaryConstructor->args = copy(vars);
    primaryConstructor->argsDefaults = copy(varsDefaults);
    primaryConstructor->argsQualifiers = copy(argQualifiers);
    primaryConstructor->argLocation = Location(start, end);

    return primaryConstructor;
}

// Luwu Classes (rfcs/classes): does the current token in a class body start a statement rather than
// a member? A member is `name`, `name: T`, `name = expr` or a `function`. A statement keyword, or a name
// followed by a call, index or comma, means the class was never closed and we are now eating the code
// that follows it.
bool Parser::classBodyLooksLikeStatement()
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
    return next == '(' || next == '.' || next == ',' || next == '[';
}

// Luwu Classes (rfcs/classes): the grammar is also in the RFC's "Class definition syntax" section.
// classStatement ::= [`export'] `class' Name [`<' GenericTypeListWithDefaults `>'] [primaryCtor] {classMember} `end'
// primaryCtor ::= [access] `(' [ctorParam {`,' ctorParam}] `)'
// ctorParam ::= [access] [`const'] Name [`:' Type] [`=' exp]
// classMember ::= [access] [`const'] Name [`:' Type] [`=' exp] [`;']
//              | {attribute} [access] {attribute} `function' Name funcbody [`;']
// access ::= `public' | `private'
LUAU_NOINLINE AstStat* Parser::parseClassStat(const Location& start, bool exported, const Location& classKeywordLocation)
{
    LUAU_ASSERT(FFlag::LuwuClasses);
    size_t errorsBeforeClass = parseErrors.size();
    checkLuwuFeature(classKeywordLocation, kClassesFeature, /* enabled= */ true);
    std::optional<Name> name = parseNameOpt("type name");

    // Use error name if the name is missing
    if (!name)
        name = Name(nameError, lexer.current().location);

    AstArray<AstGenericType*> generics{};
    AstArray<AstGenericTypePack*> genericPacks{};
    if (FFlag::LuwuGenericNominals)
    {
        // Luwu Classes (rfcs/classes): a class's generic parameter list may carry defaults, like
        // a type alias's -- `class Box<T = string>`.
        std::tie(generics, genericPacks) = parseGenericTypeList(/* withDefaultValues= */ true);
    }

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

    // Luwu Classes (rfcs/classes): no classical inheritance. Upstream Luau spells it `class A extends B`.
    // Here that would parse as a class with two bare fields, `extends` and `B`, so report what's actually
    // wrong for anyone porting upstream classes. Checked both before and after a primary constructor.
    auto rejectExtends = [&]()
    {
        if (lexer.current().type != Lexeme::Name || AstName(lexer.current().name) != "extends" ||
            lexer.lookahead().type != Lexeme::Name)
            return;

        Location extendsLocation = lexer.current().location;
        nextLexeme();
        Location baseLocation = lexer.current().location;
        nextLexeme();

        report(
            Location(extendsLocation, baseLocation),
            "Luwu classes don't support classical inheritance ('extends'); consider composing your classes (holding an object of another "
            "class in your class) or waiting for Luwu traits"
        );
    };

    // Luwu Classes (rfcs/classes): `implements` is reserved in the class header for traits. Like
    // `extends`, it would otherwise parse as a list of bare fields. The whole interface list is consumed
    // so it produces only one error.
    auto rejectImplements = [&]()
    {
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

        report(Location(implementsLocation, lastLocation), "The 'implements' keyword has not yet been implemented");
    };

    rejectExtends();
    rejectImplements();

    AstClassPrimaryConstructor* primaryConstructor = nullptr;

    if (lexer.current().type == '(')
        primaryConstructor = parseClassPrimaryConstructor(ctorQualifierLocation, ctorVisibility);

    if (primaryConstructor)
    {
        rejectExtends();
        rejectImplements();
    }

    // Every parameter declares a field of the same name, so a *method* with that name collides with it.
    // A *field* with that name doesn't: restating a parameter's field in the class body is how the RFC
    // gives it an access specifier or modifier. So parameters are kept out of classMemberNamespace, and a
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

    // Not pushed as a local: this is what makes hoisted classes work.
    AstLocal* nameLocal =
        allocator.alloc<AstLocal>(name->name, name->location, nullptr, functionStack.size() - 1, functionStack.back().loopDepth, nullptr, true);

    TempVector<AstClassMember> declarations(scratchClassDeclarations);

    // TODO: This does not seem particularly performant, but we need to
    // establish the invariant that properties and methods share a
    // namespace, so writing something like:
    //
    //  class Foo
    //      public x
    //      function x() end
    //  end
    //
    // ... must fail. This gets the job done but maybe we can do something
    // slightly more performant here (e.g.: a "scratch" set).
    DenseHashSet<AstName> classMemberNamespace{{}};

    // Members without an access specifier, collected while parsing the body. Whether they are errors
    // depends on whether any other member has a specifier, which is only known once the whole class is
    // parsed (see the all-or-nothing check after the body, rfcs/classes).
    std::vector<std::pair<Location, bool>> unqualifiedMemberLocations; // (location, isFunction)
    std::vector<Location> explicitPublicQualifierLocations;
    // Primary constructor parameters whose field the class body restates with an explicit access
    // specifier: that is the other place a parameter's field may be qualified.
    DenseHashSet<AstName> paramsQualifiedInBody{{}};

    // Set once we conclude the class was never closed, so the trailing `end` isn't reported missing a
    // second time.
    bool unterminated = false;

    while (!classBodyEnds())
    {
        // A class body and a statement list overlap: `const x = f()` is valid as either. So a class
        // missing its `end` swallows the statements after it, and the error shows up at whichever token
        // finally isn't a member, often many lines away. When the current token reads as a statement,
        // report the missing `end` here and hand the rest of the file back to the enclosing block.
        if (classBodyLooksLikeStatement())
        {
            report(
                lexer.current().location,
                "Expected 'end' (to close 'class' at line %d), got %s",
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

        auto memberAttributesFollow = [&]()
        {
            return lexer.current().type == Lexeme::Attribute || lexer.current().type == Lexeme::AttributeOpen;
        };

        auto parseMemberAttributes = [&]()
        {
            attributes = parseAttributes(FFlag::LuauCstAttr ? &cstAttrLists : nullptr);
        };

        if (memberAttributesFollow())
            parseMemberAttributes();

        // Luwu Classes (rfcs/classes): functions in a class are always const, so `const function` is rejected
        // rather than being read as a field -- it's valid outside a class, and easy to paste into one. The `const`
        // is dropped so the function itself still parses.
        auto rejectConstFunction = [&]()
        {
            if (lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == "const" &&
                lexer.lookahead().type == Lexeme::ReservedFunction)
            {
                Location constLocation = lexer.current().location;
                report(constLocation, "Functions in a class are always const; remove 'const' here");
                addEditToReported(constLocation, constLocation, "");
                nextLexeme();
            }
        };

        rejectConstFunction();

        if (lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == "const")
        {
            const Lexeme& next = lexer.lookahead();
            if (next.type == Lexeme::Name && (AstName(next.name) == "public" || AstName(next.name) == "private"))
            {
                report(lexer.current().location, "The 'const' modifier must come after the access specifier, e.g. '%s const'", next.name);
                nextLexeme(); // skip the misplaced 'const' and let the access specifier parse normally
            }
        }

        // An access specifier only counts as one when a member follows it. `public: number` is a member
        // *named* `public`. The RFC disallows that name, and reporting it is clearer than reporting a
        // missing field name (rfcs/classes).
        auto qualifierIntroducesMember = [&]()
        {
            Lexeme::Type next = lexer.lookahead().type;
            // An attribute can only introduce a method, so it counts as a member following the
            // specifier: `private @native function ...`.
            return next == Lexeme::Name || next == Lexeme::ReservedFunction || next == Lexeme::Attribute || next == Lexeme::AttributeOpen;
        };

        if (lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == "public" && qualifierIntroducesMember())
        {
            qualifierLocation = lexer.current().location;
            explicitPublicQualifierLocations.push_back(*qualifierLocation);
            nextLexeme();
        }
        else if (lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == "private" &&
                 qualifierIntroducesMember())
        {
            qualifierLocation = lexer.current().location;
            visibility = AstClassMemberVisibility::Private;
            sawPrivateMember = true;
            nextLexeme();
        }

        // `public @native function` -- the attributes may equally well follow the access specifier.
        if (qualifierLocation && memberAttributesFollow())
        {
            if (attributes.size > 0)
            {
                report(lexer.current().location, "Attributes on a class member must all be written on the same side of the access specifier");

                // Report and keep going: both lists are still kept on the function, so the member
                // behaves as written and the CST has an entry for every attribute it prints.
                AstArray<AstAttr*> after = parseAttributes(FFlag::LuauCstAttr ? &cstAttrLists : nullptr);
                attributes = concatAttributes(attributes, after);
            }
            else
                parseMemberAttributes();
        }

        // `public const function`
        if (qualifierLocation)
            rejectConstFunction();

        // A field cannot carry attributes; say so rather than reporting a missing field name at the
        // `function` that never came.
        if (attributes.size > 0 && lexer.current().type != Lexeme::ReservedFunction)
        {
            report(lexer.current().location, "Expected 'function' after attribute, but got %s instead", lexer.current().toString().c_str());

            attributes = {nullptr, 0};

            // A field name still parses as a field, with whatever access specifier came with it.
            // Anything else, most often the class's own `end`, goes back around the loop. Parsing it as
            // a field would consume the `end` and swallow the rest of the file. The attributes were
            // consumed either way, so the loop still makes progress.
            if (lexer.current().type != Lexeme::Name)
                continue;
        }

        // Luwu Classes (rfcs/classes): anything but `function` starts a property, qualified or not
        // (upstream requires a qualifier here); whether the class needed qualifiers is checked after
        // the class body.
        if (lexer.current().type != Lexeme::ReservedFunction)
        {
            std::optional<Location> constLocation;
            bool isConst = false;
            // As with the access specifiers above, `const` is only the modifier when a field name
            // follows it; `const = 1` declares a field named `const`.
            if (lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == "const" &&
                lexer.lookahead().type == Lexeme::Name)
            {
                constLocation = lexer.current().location;
                isConst = true;
                nextLexeme();
            }

            std::optional<Name> propName = parseNameOpt("class field name");
            if (!propName)
            {
                nextLexeme(); // skip the unexpected token to avoid an infinite loop
                continue;
            }

            if (isDisallowedClassMemberName(propName->name))
                report(propName->location, "Fields are not allowed to be named '%s'", propName->name.value);

            if (!qualifierLocation)
                unqualifiedMemberLocations.push_back({propName->location, /* isFunction */ false});

            // Luwu Classes (rfcs/classes): restating a primary constructor parameter's field in the
            // body is how an *unqualified* parameter gets its access specifier. A parameter that already
            // has one can be restated, but not contradicted: with `public text` in the header and
            // `private text` in the body, a reader couldn't trust either.
            if (int paramIndex = findPrimaryConstructorParam(propName->name); paramIndex >= 0)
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

            std::optional<Location> equalsLocation;
            AstExpr* defaultValue = nullptr;
            if (lexer.current().type == '=')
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

                // A field initializer is the only place a primary constructor's parameters are
                // visible; they are not in scope for the class's methods.
                unsigned int localsBegin = saveLocals();

                if (primaryConstructor)
                    pushClassPrimaryConstructorParams(primaryConstructor);

                defaultValue = parseExpr();

                restoreLocals(localsBegin);
                functionStack.pop_back();
            }

            if (strncmp(propName->name.value, "__", 2) == 0)
                report(propName->location, "Class fields cannot start with '__'");

            bool hasSemicolon = false;
            if (lexer.current().type == ';')
            {
                nextLexeme();
                hasSemicolon = true;
            }

            if (classMemberNamespace.contains(propName->name))
            {
                report(propName->location, "Duplicate class member '%s'", propName->name.value);
            }
            else
            {
                classMemberNamespace.insert(propName->name);

                // Either both of these are present or neither are.
                LUAU_ASSERT((bool)propType == (bool)typeColonLocation);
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
                    }
                );
            }
        }
        else
        {
            auto matchFunction = lexer.current();
            nextLexeme();

            Name name = parseName("method name");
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
                /* isClassFunction= */ true
            );

            matchRecoveryStopOnToken[Lexeme::ReservedEnd]--;

            if (isDisallowedClassMemberName(name.name))
                report(name.location, "Functions are not allowed to be named '%s'", name.name.value);

            if (body->args.size > 0 && body->args.data[0]->name == "self" && body->args.data[0]->annotation != nullptr)
                report(body->args.data[0]->annotation->location, "The 'self' parameter cannot have a type annotation");

            if (strncmp(name.name.value, "__", 2) == 0)
            {
                if (name.name == "__init")
                {
                    // The primary constructor already defines this class's `__init`.
                    if (primaryConstructor)
                        report(
                            name.location,
                            "Cannot define an '__init' constructor because this class defines a primary constructor on line %d; remove the "
                            "primary constructor to define '__init' explicitly",
                            primaryConstructor->argLocation.begin.line + 1
                        );

                    // `__init` is not a metamethod (it applies to the class itself, not its
                    // instances), but it's a valid special method to define: it overrides the
                    // class's constructor. It must take `self` as its first parameter.
                    if (body->args.size == 0 || body->args.data[0]->name != "self")
                        report(name.location, "'__init' must take 'self' as its first parameter");
                }
                else if (EXPLICITLY_DISALLOWED_METAMETHODS.count(name.name.value) > 0)
                    report(name.location, "Classes cannot define '%s' as a metamethod", name.name.value);
                else if (ALLOWED_METAMETHODS.count(name.name.value) == 0)
                    report(name.location, "Cannot use '%s' as a method name: names starting with '__' are reserved", name.name.value);
            }

            bool hasSemicolon = false;
            if (lexer.current().type == ';')
            {
                // used by linter to explicitly ignore SameLineStatement with class prop decls
                nextLexeme();
                hasSemicolon = true;
            }

            if (classMemberNamespace.contains(name.name) || primaryConstructorParams.contains(name.name))
            {
                report(name.location, "Duplicate class member '%s'", name.name.value);
            }
            else
            {
                classMemberNamespace.insert(name.name);

                if (!qualifierLocation)
                    unqualifiedMemberLocations.push_back({name.location, /* isFunction */ true});

                declarations.push_back(
                    AstClassMethod{
                        qualifierLocation,
                        visibility,
                        matchFunction.location,
                        name.name,
                        name.location,
                        body,
                        hasSemicolon,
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
    bool classParsed = parseErrors.size() == errorsBeforeClass;
    bool needsQualifiers = sawPrivateMember || sawQualifiedParam || !explicitPublicQualifierLocations.empty();
    if (classParsed && needsQualifiers)
    {
        if (sawPrivateMember || sawQualifiedParam)
        {
            for (const auto& [loc, isFunction] : unqualifiedMemberLocations)
            {
                // Do not inline these ternaries because doing so causes MSVC to miscompile in Windows Debug CI.
                // It is some weird issue with format string %s specifically in MSVC RTC1 that will cause a segfault.
                const char* memberKind = isFunction ? "function" : "field";

                if (sawPrivateMember)
                    report(
                        loc,
                        "This class contains non-public members; put the 'public' or 'private' keyword in front of this %s to prevent ambiguity",
                        memberKind
                    );
                else
                    report(
                        loc,
                        "This class mixes explicit and implicit 'public'; put the 'public' or 'private' keyword in front of this %s to prevent "
                        "ambiguity",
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
                    "This class mixes explicit and implicit 'public'; remove 'public' or add 'public' or 'private' to all other members to prevent "
                    "ambiguity"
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
        noteEndClosing(start.begin);
    bool hasEnd = unterminated ? false : expectAndConsume(Lexeme::ReservedEnd, "class");
    Location location{start, end};

    // We only allow classes at the top level: we can make use of the
    // recursion counter to check this, though it's a little clowny.
    if (recursionCounter > 1)
        report(nameLocal->location, "Cannot declare class '%s' inside another statement or expression", nameLocal->name.value);

    AstStatClass* cls = allocator.alloc<AstStatClass>(
        location, nameLocal, copy(declarations), exported, classKeywordLocation, generics, genericPacks, primaryConstructor
    );
    cls->hasEnd = hasEnd;
    if (classesWithinModule.contains(nameLocal->name))
    {
        // We do not allow shadowing classes with the same name.
        return reportStatError(
            nameLocal->location,
            {},
            copy({static_cast<AstStat*>(cls)}),
            "A class named '%s' has already been declared in this module",
            nameLocal->name.value
        );
    }
    classesWithinModule[nameLocal->name] = cls;
    return cls;
}

// type function Name `(' arglist `)' `=' funcbody `end'
AstStat* Parser::parseTypeFunction(const Location& start, bool exported, Position typeKeywordPosition)
{
    Lexeme matchFn = lexer.current();
    nextLexeme();

    size_t errorsAtStart = parseErrors.size();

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

    bool hasErrors = parseErrors.size() > errorsAtStart;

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
        std::tie(vararg, varargLocation, varargAnnotation) = parseBindingList(args, /* allowDot3 */ true, /* allowDefault= */ false);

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

AstStat* Parser::parseDeclaration(const Location& start, const AstArray<AstAttr*>& attributes)
{
    // `declare` token is already parsed at this point

    if ((attributes.size != 0) && (lexer.current().type != Lexeme::ReservedFunction))
        return reportStatError(
            lexer.current().location,
            {},
            {},
            "Expected a function type declaration after attribute, but got %s instead",
            lexer.current().toString().c_str()
        );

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
            std::tie(vararg, varargLocation, varargAnnotation) = parseBindingList(args, /* allowDot3= */ true, /* allowDefault= */ false);

        expectMatchAndConsume(')', matchParen);

        AstTypePack* retTypes;
        retTypes = parseOptionalReturnType();
        if (!retTypes)
            retTypes = allocator.alloc<AstTypePackExplicit>(lexer.current().location, AstTypeList{copy<AstType*>(nullptr, 0), nullptr});
        Location end = lexer.current().location;

        TempVector<AstType*> vars(scratchType);
        TempVector<AstArgumentName> varNames(scratchArgName);

        for (size_t i = 0; i < args.size(); ++i)
        {
            if (!args[i].annotation)
                return reportStatError(Location(start, end), {}, {}, "All declaration parameters must be annotated");

            vars.push_back(args[i].annotation);
            varNames.push_back({args[i].name.name, args[i].name.location});
        }

        if (vararg && !varargAnnotation)
            return reportStatError(Location(start, end), {}, {}, "All declaration parameters must be annotated");

        return allocator.alloc<AstStatDeclareFunction>(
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
    }
    // When FFlag::LuauAllowGlobalDeclarationToBeCalledClass is set, `declare class : T` is parsed as a
    // global variable declaration whose name is `class`, not as a malformed class declaration. This allows
    // us to support a global table like string/math/bit32 called `class`. CLI-203833 tracks the work to actually
    // remove support for `declare class X [extends Y]` syntax.
    else if (AstName(lexer.current().name) == "extern")
    {
        nextLexeme();
        if (AstName(lexer.current().name) != "type")
            return reportStatError(
                lexer.current().location, {}, {}, "Expected `type` keyword after `extern`, but got %s instead", lexer.current().name
            );

        Location classLocation = lexer.current().location;
        nextLexeme();

        Location classStart = lexer.current().location;
        Name className = parseName("type name");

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
        std::optional<Location> extendsLocation = std::nullopt;

        if (AstName(lexer.current().name) == "extends")
        {
            extendsLocation = lexer.current().location;
            nextLexeme();
            superName = parseName("supertype name").name;
        }

        if (AstName(lexer.current().name) != "with")
            report(
                lexer.current().location,
                "Expected `with` keyword before listing properties of the external type, but got %s instead",
                lexer.current().name
            );
        else
            nextLexeme();

        TempVector<AstDeclaredExternTypeProperty> props(scratchDeclaredClassProps);
        AstTableIndexer* indexer = nullptr;

        while (lexer.current().type != Lexeme::ReservedEnd)
        {
            AstArray<AstAttr*> attributes{nullptr, 0};

            if (lexer.current().type == Lexeme::Attribute || lexer.current().type == Lexeme::AttributeOpen)
            {
                attributes = Parser::parseAttributes();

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

                if (lexer.current().type == Lexeme::Name && lexer.lookahead().type != ':')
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

        return allocator.alloc<AstStatDeclareExternType>(
            Location(classStart, classEnd),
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
    }
    else if (std::optional<Name> globalName = parseNameOpt("global variable name"))
    {
        expectAndConsume(':', "global variable declaration");

        AstType* type = parseType(/* in declaration context */ true);
        return allocator.alloc<AstStatDeclareGlobal>(Location(start, type->location), globalName->name, globalName->location, type, start);
    }
    else
    {
        return reportStatError(start, {}, {}, "declare must be followed by an identifier, 'function', or 'extern type'");
    }
}

// Luwu: upstream (still at 0.738) names the const variable only under LuauExportValueSyntax, and reports
// "Assigned expression must be a variable or a field" otherwise. Luwu always calls this, so the error
// names the variable (a class method's const `self` exists whatever that flag is).
AstExprError* Parser::reportLValueError(AstExpr* expr)
{
    if (expr->is<AstExprIndexExpr>() && expr->as<AstExprIndexExpr>()->positional)
        return reportExprError(expr->location, copy({expr}), "A position can only be read; assign the field by its name");

    if (expr->is<AstExprLocal>() && expr->as<AstExprLocal>()->local->isConst)
    {
        AstExprLocal* local = expr->as<AstExprLocal>();
        return reportExprError(expr->location, copy({expr}), "Variable '%s' is constant and may not be reassigned", local->local->name.value);
    }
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

    return reportExprError(expr->location, copy({expr}), "Assigned expression must be a variable or a field");
}

// varlist `=' explist
AstStat* Parser::parseAssignment(AstExpr* initial)
{
    if (!isExprLValue(initial))
        initial = reportLValueError(initial);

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

AstStat* Parser::parseExportValue(
    const Location& start,
    const Position keywordPosition,
    const AstArray<AstAttr*>& attributes,
    TempVector<CstAttrList*>* cstAttrLists
)
{
    if (functionStack.size() != 1 || recursionCounter != 1)
        report(start, "'export' may only be applied to top-level statements");

    if (hasModuleReturn)
        report(start, "Exporting values is not compatible with top-level return (export/return conflict)");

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

        if (lexer.lookahead().type == Lexeme::ReservedFunction)
        {
            report(start, "'export' must be followed by an identifier or 'function'; try removing 'local'");
            addEditToReported(start, localKeywordLocation, "");
            // still parse the function for error recovery
            return parseLocal(start, localKeywordLocation.begin, {nullptr, 0}, true);
        }

        return exportLocalStat(parseLocal(start, keywordPosition, {nullptr, 0}, false), localKeywordLocation);
    }
    else if (lexer.current().type == Lexeme::ReservedFunction)
    {
        auto funcStat = parseLocal(start, keywordPosition, attributes, true, cstAttrLists);
        if (!funcStat->is<AstStatLocalFunction>())
            // parseLocal returned a parse error
            return funcStat;

        auto func = funcStat->as<AstStatLocalFunction>();

        if (!checkDuplicateExport(func->name->name, func->name->location))
            report(func->name->location, "Duplicate exported identifier '%s'", func->name->name.value);

        func->name->isExported = true;
        func->name->isConst = true;
        return func;
    }
    else if (lexer.current().type == Lexeme::Name && AstName(lexer.current().name) == "const")
    {
        Location constKeywordLocation = lexer.current().location;
        nextLexeme();

        if (lexer.current().type == Lexeme::ReservedFunction)
        {
            report(start, "'export' must be followed by an identifier or 'function'");
            // still parse the function for error recovery
            return parseLocal(start, constKeywordLocation.begin, {nullptr, 0}, true);
        }

        return exportLocalStat(parseLocal(start, constKeywordLocation.begin, {nullptr, 0}, true), constKeywordLocation);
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
    bool isClassFunction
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
        if (cstNode)
            std::tie(vararg, varargLocation, varargAnnotation) = parseBindingList(
                args,
                /* allowDot3= */ true,
                /* allowDefault= */ true,
                &cstNode->argsCommaPositions,
                nullptr,
                &cstNode->varargAnnotationColonPosition
            );
        else
            std::tie(vararg, varargLocation, varargAnnotation) =
                parseBindingList(args, /* allowDot3= */ true, /* allowDefault= */ true);
    }

    std::optional<Location> argLocation;

    if (matchParen.type == Lexeme::Type('(') && lexer.current().type == Lexeme::Type(')'))
        argLocation = Location(matchParen.position, lexer.current().location.end);

    if (!paramsMissing)
        expectMatchAndConsume(')', matchParen, true);

    matchRecoveryStopOnToken[')']--;

    AstTypePack* typelist = parseOptionalReturnType(cstNode ? &cstNode->returnSpecifierPosition : nullptr);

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

    AstStatBlock* body = parseBlock();

    functionStack.pop_back();

    restoreLocals(localsBegin);

    Location end = lexer.current().location;

    bool hasEnd = expectMatchEndAndConsume(Lexeme::ReservedEnd, endMatchLexeme ? *endMatchLexeme : matchFunction);
    body->hasEnd = hasEnd;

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

Parser::Binding Parser::parseBinding(bool isConst, bool allowDefault)
{
    std::optional<Name> name;

    // Luwu: `local` above `total += 1`, read by upstream as `local total` and a stray `+= 1`
    if (nextLineStartsStatement(cantFollowBindingName))
        report(lexer.previousLocation(), "Expected a variable name; the next line starts a new statement");
    else
        name = parseNameBeforeDeclaration("variable name");

    // Use placeholder if the name is missing
    if (!name)
        name = Name(nameError, lexer.current().location);

    Position colonPosition = lexer.current().type == ':' ? lexer.current().location.begin : Position::missing();
    AstType* annotation = parseOptionalType();

    AstExpr* defaultValue = nullptr;
    if (allowDefault && lexer.current().type == '=')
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

        defaultValue = parseExpr();

        functionStack.pop_back();
    }

    if (options.storeCstData)
        return Binding(*name, annotation, colonPosition, isConst, defaultValue);
    else
        return Binding(*name, annotation, Position::missing(), isConst, defaultValue);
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
    bool isConst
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
            result.push_back(parseBinding(isConst, allowDefault));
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
    AstType* tail = parseFunctionTypeTail(begin, {nullptr, 0}, {}, {}, copy(result), copy(resultNames), varargAnnotation);

    if (options.storeCstData && tail->is<AstTypeFunction>())
    {
        cstNodeMap[tail] = allocator.alloc<CstTypeFunction>(
            Position::missing(),
            AstArray<Position>{},
            Position::missing(),
            location.begin,
            copy(nameColonPositions),
            copy(commaPositions),
            closeParenthesesPosition,
            returnArrowPosition
        );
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

// TableProp ::= Name `:' Type
// TablePropOrIndexer ::= TableProp | TableIndexer
// PropList ::= TablePropOrIndexer {fieldsep TablePropOrIndexer} [fieldsep]
// TableType ::= `{' PropList `}'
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

    while (lexer.current().type != '}')
    {
        AstTableAccess access = AstTableAccess::ReadWrite;
        std::optional<Location> accessLocation;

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
                    props.push_back(AstTableProp{AstName(chars->data), begin.location, type, access, accessLocation});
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
        else if (props.empty() && !indexer && !(lexer.current().type == Lexeme::Name && lexer.lookahead().type == ':'))
        {
            AstType* type = parseType();

            // array-like table type: {T} desugars into {[number]: T}
            isArray = true;
            Location nullTypeLocation = Location(start.begin, 0);
            AstType* index = allocator.alloc<AstTypeReference>(nullTypeLocation, std::nullopt, nameNumber, std::nullopt, nullTypeLocation);
            indexer = allocator.alloc<AstTableIndexer>(AstTableIndexer{index, type, type->location, access, accessLocation});
            break;
        }
        else
        {
            std::optional<Name> name = parseNameOpt("table field");

            if (!name)
                break;

            bool colonFound = expectAndConsume(':', "table field");
            Position colonPosition = colonFound ? lexer.previousLocation().begin : Position::missing();

            AstType* type = parseType(inDeclarationContext);

            props.push_back(AstTableProp{name->name, name->location, type, access, accessLocation});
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
    AstType* node = parseFunctionTypeTail(begin, attributes, generics, genericPacks, paramTypes, paramNames, varargAnnotation);
    if (options.storeCstData && node->is<AstTypeFunction>())
    {
        cstNodeMap[node] = allocator.alloc<CstTypeFunction>(
            genericsOpenPosition,
            genericsCommaPositions,
            genericsClosePosition,
            openArgsFound ? parameterStart.location.begin : Position::missing(),
            copy(nameColonPositions),
            copy(argCommaPositions),
            closeArgsFound ? closeArgsLocation.begin : Position::missing(),
            returnArrowPosition
        );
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
    AstTypePack* varargAnnotation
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

    AstTypeList paramTypes = AstTypeList{params, varargAnnotation};
    return allocator.alloc<AstTypeFunction>(
        Location(begin.location, returnType->location), attributes, generics, genericPacks, paramTypes, paramNames, returnType
    );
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
            attributes = Parser::parseAttributes();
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

            AstExpr* expr = parseExpr();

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
        TempVector<Position> parametersCommaPositions(scratchPosition);
        Position parametersClosingPosition = Position::missing();

        if (lexer.current().type == '<')
        {
            hasParameters = true;
            if (options.storeCstData)
                parameters = parseTypeParams(&parametersOpeningPosition, &parametersCommaPositions, &parametersClosingPosition);
            else
                parameters = parseTypeParams();
        }

        Location end = lexer.previousLocation();

        AstTypeReference* node =
            allocator.alloc<AstTypeReference>(Location(start, end), prefix, name.name, prefixLocation, name.location, hasParameters, parameters, prefixLocal);
        if (options.storeCstData)
            cstNodeMap[node] = allocator.alloc<CstTypeReference>(
                prefixPointPosition, parametersOpeningPosition, copy(parametersCommaPositions), parametersClosingPosition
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

    AstLocal* const* value = localMap.find(name->name);

    if (value && *value)
    {
        AstLocal* local = *value;

        if (local->functionDepth < typeFunctionDepth)
            return reportExprError(lexer.current().location, {}, "Type function cannot reference outer local '%s'", local->name.value);

        return allocator.alloc<AstExprLocal>(name->location, local, local->functionDepth != functionStack.size() - 1);
    }

    return allocator.alloc<AstExprGlobal>(name->location, name->name);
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

    Name index = parseIndexName("method name", opPosition);
    AstExpr* func = allocator.alloc<AstExprIndexName>(Location(start, index.location.end), expr, index.name, index.location, opPosition, ':');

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
        return allocator.alloc<AstExprError>(location, copy({func}), unsigned(parseErrors.size() - 1));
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

static ConstantNumberParseResult parseInteger64(int64_t& result, const char* data, int base)
{
    LUAU_ASSERT(base == 2 || base == 10 || base == 16);

    char* end = nullptr;

    if (base == 10)
    {
        result = strtoll(data, &end, 10);

        if (end == data || *end != 'i' || end[1] != '\0')
            return ConstantNumberParseResult::Malformed;

        if (((result == LLONG_MIN) || (result == LLONG_MAX)) && (errno == ERANGE))
        {
            // 'errno' might have been set before we called 'strtoll', but we don't want the overhead of resetting a TLS variable on each call
            // so we only reset it when we get a result that might be an out-of-range error and parse again to make sure
            errno = 0;
            result = strtoll(data, &end, 10);

            if (errno == ERANGE)
                return ConstantNumberParseResult::IntOverflow;
        }
    }
    else
    {
        if (base == 2 && data[0] == '0' && (data[1] == 'b' || data[1] == 'B'))
            return ConstantNumberParseResult::Malformed;

        // hex and binary literals represent bit patterns covering the full uint64 range
        unsigned long long u = strtoull(data, &end, base);

        if (end == data || *end != 'i' || end[1] != '\0')
            return ConstantNumberParseResult::Malformed;

        if ((u == ULLONG_MAX) && (errno == ERANGE))
        {
            // 'errno' might have been set before we called 'strtoull', but we don't want the overhead of resetting a TLS variable on each call
            // so we only reset it when we get a result that might be an out-of-range error and parse again to make sure
            errno = 0;
            u = strtoull(data, &end, base);

            if (errno == ERANGE)
                return base == 2 ? ConstantNumberParseResult::BinOverflow : ConstantNumberParseResult::HexOverflow;
        }

        result = (int64_t)u;
    }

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

    attributes = parseAttributes(FFlag::LuauCstAttr ? &cstAttrLists : nullptr);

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

        return parseFunctionBody(false, matchFunction, AstName(), nullptr, AstArray<AstAttr*>{nullptr, 0}, false, nullptr).first;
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
    else if (dotTableFollows() || dotTableMissingBraceFollows())
    {
        return parseDotTableConstructor();
    }
    else if (lexer.current().type == Lexeme::ReservedIf)
    {
        return parseIfElseExpr();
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

            items.push_back({AstExprTable::Item::Kind::General, key, value});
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

            items.push_back({AstExprTable::Item::Kind::Record, key, value});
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

            items.push_back({AstExprTable::Item::Kind::List, nullptr, expr});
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

        unsigned position = parsePositionNumber(Location(segmentBegin, segmentEnd), written.substr(dot + 1, next - dot - 1), "x.1");
        if (position == 0)
            return allocator.alloc<AstExprError>(Location(start, number.location.end), copy({expr}), unsigned(parseErrors.size() - 1));

        AstExpr* index = allocator.alloc<AstExprConstantNumber>(digits, double(position));
        AstExprIndexExpr* read = allocator.alloc<AstExprIndexExpr>(Location(start, segmentEnd), expr, index);
        read->positional = true;
        expr = read;
        dot = next;
    }

    return expr;
}

AstExpr* Parser::parseNumber()
{
    Location start = lexer.current().location;

    scratchData.assign(lexer.current().data, lexer.current().getLength());
    AstArray<char> sourceData;
    if (options.storeCstData)
        sourceData = copy(scratchData);

    // Remove all internal _ - they don't hold any meaning and this allows parsing code to just pass the string pointer to strtod et al
    if (scratchData.find('_') != std::string::npos)
    {
        scratchData.erase(std::remove(scratchData.begin(), scratchData.end(), '_'), scratchData.end());
    }

    if (FFlag::LuauIntegerType2 && (scratchData.back() == 'i'))
    {
        int64_t value = 0;
        ConstantNumberParseResult result;
        if ((strncmp(scratchData.c_str(), "0x", 2) == 0) || (strncmp(scratchData.c_str(), "0X", 2) == 0))
            result = parseInteger64(value, scratchData.c_str(), 16); // pass in '0x' prefix, it's handled by strtoll
        else if ((strncmp(scratchData.c_str(), "0b", 2) == 0) || (strncmp(scratchData.c_str(), "0B", 2) == 0))
            result = parseInteger64(value, scratchData.c_str() + 2, 2);
        else
            result = parseInteger64(value, scratchData.c_str(), 10);

        nextLexeme();

        if (result == ConstantNumberParseResult::Malformed)
            return reportExprError(start, {}, "Malformed integer");

        if (result != ConstantNumberParseResult::Ok)
            return reportExprError(start, {}, "Integer overflow");

        AstExprConstantInteger* node = allocator.alloc<AstExprConstantInteger>(start, value, result);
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

AstLocal* Parser::pushLocal(const Binding& binding)
{
    const Name& name = binding.name;
    AstLocal*& local = localMap[name.name];

    local = allocator.alloc<AstLocal>(
        name.name, name.location, /* shadow= */ local, functionStack.size() - 1, functionStack.back().loopDepth, binding.annotation, binding.isConst
    );

    localStack.push_back(local);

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

        localStack.push_back(arg);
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
    auto advance = [&probe]() -> const Lexeme&
    {
        const Lexeme* next = &probe.next();
        while (next->type == Lexeme::Comment || next->type == Lexeme::BlockComment)
            next = &probe.next();
        return *next;
    };

    unsigned int line = current.location.begin.line;
    const Lexeme* next = &advance();
    if (word == "export")
    {
        if (next->type != Lexeme::Name || AstName(next->name) != "type" || next->location.begin.line != line)
            return false;
        next = &advance();
    }

    if (next->location.begin.line != line)
        return false;
    if (next->type == Lexeme::ReservedFunction)
        return true;
    if (next->type != Lexeme::Name)
        return false;

    Lexeme::Type after = advance().type;
    return after == '=' || after == '<';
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

void Parser::nextLexeme()
{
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
        if (lexeme.type == Lexeme::Comment && lexeme.getLength() && lexeme.data[0] == '!')
        {
            const char* text = lexeme.data;

            unsigned int end = lexeme.getLength();
            while (end > 0 && isSpace(text[end - 1]))
                --end;

            hotcomments.push_back({hotcommentHeader, lexeme.location, std::string(text + 1, text + end)});
        }

        type = lexer.next(/* skipComments= */ false, /* updatePrevLocation= */ false).type;
    }
}

} // namespace Luau
