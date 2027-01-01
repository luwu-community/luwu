// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/PrettyPrinter.h"

#include "Luau/Cst.h"
#include "Luau/Parser.h"
#include "Luau/StringUtils.h"
#include "Luau/Common.h"

#include <algorithm>
#include <limits>
#include <math.h>

LUAU_FASTFLAG(LuwuClasses)
LUAU_FASTFLAG(LuauExportValueSyntax)

LUAU_FASTFLAG(LuauCstAttr)
LUAU_FASTFLAG(LuwuDefaultArguments)

namespace
{
bool isIdentifierStartChar(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

bool isDigit(char c)
{
    return c >= '0' && c <= '9';
}

bool isIdentifierChar(char c)
{
    return isIdentifierStartChar(c) || isDigit(c);
}

const std::vector<std::string> keywords = {"and",   "break", "do",  "else", "elseif", "end",    "false", "for",  "function", "if",   "in",
                                           "local", "nil",   "not", "or",   "repeat", "return", "then",  "true", "until",    "while"};

} // namespace

namespace Luau
{

struct Writer
{
    virtual ~Writer() {}

    virtual void advance(const Position&) = 0;
    // Luwu: moves to `newPos` without writing the source it skips
    virtual void skipTo(const Position& newPos) = 0;
    virtual void newline() = 0;
    virtual void space() = 0;
    virtual void maybeSpace(const Position& newPos, int reserve) = 0;
    virtual void write(std::string_view) = 0;
    virtual void writeMultiline(std::string_view) = 0;
    virtual void identifier(std::string_view name) = 0;
    virtual void keyword(std::string_view) = 0;
    virtual void symbol(std::string_view) = 0;
    virtual void literal(std::string_view) = 0;
    virtual void string(std::string_view) = 0;
    virtual void sourceString(std::string_view, CstExprConstantString::QuoteStyle quoteStyle, unsigned int blockDepth) = 0;
};

struct StringWriter : Writer
{
    std::string ss;
    Position pos{0, 0};
    char lastChar = '\0'; // used to determine whether we need to inject an extra space to preserve grammatical correctness.

    const std::string& str() const
    {
        return ss;
    }

    void advance(const Position& newPos) override
    {
        while (pos.line < newPos.line)
            newline();

        if (pos.column < newPos.column)
            write(std::string(newPos.column - pos.column, ' '));
    }

    void skipTo(const Position& newPos) override
    {
        if (pos < newPos)
            pos = newPos;
    }

    void maybeSpace(const Position& newPos, int reserve) override
    {
        if (pos.column + reserve < newPos.column)
            space();
    }

    void newline() override
    {
        ss += '\n';
        pos.column = 0;
        ++pos.line;
        lastChar = '\n';
    }

    void space() override
    {
        ss += ' ';
        ++pos.column;
        lastChar = ' ';
    }

    void writeMultiline(std::string_view s) override
    {
        if (s.empty())
            return;

        ss.append(s.data(), s.size());
        lastChar = s[s.size() - 1];

        size_t index = 0;
        size_t numLines = 0;
        while (true)
        {
            auto newlinePos = s.find('\n', index);
            if (newlinePos == std::string::npos)
                break;
            numLines++;
            index = newlinePos + 1;
        }

        pos.line += unsigned(numLines);
        if (numLines > 0)
            pos.column = unsigned(s.size()) - unsigned(index);
        else
            pos.column += unsigned(s.size());
    }

    void write(std::string_view s) override
    {
        if (s.empty())
            return;

        ss.append(s.data(), s.size());
        pos.column += unsigned(s.size());
        lastChar = s[s.size() - 1];
    }

    void write(char c)
    {
        ss += c;
        pos.column += 1;
        lastChar = c;
    }

    void identifier(std::string_view s) override
    {
        if (s.empty())
            return;

        if (isIdentifierChar(lastChar))
            space();

        write(s);
    }

    void keyword(std::string_view s) override
    {
        if (s.empty())
            return;

        if (isIdentifierChar(lastChar))
            space();

        write(s);
    }

    void symbol(std::string_view s) override
    {
        // `local x: Box<number>=5` doesn't parse because `>=` is one token.
        if (lastChar == '>' && !s.empty() && s[0] == '=')
            space();

        write(s);
    }

    void literal(std::string_view s) override
    {
        if (s.empty())
            return;

        else if (isIdentifierChar(lastChar) && isDigit(s[0]))
            space();

        write(s);
    }

    void string(std::string_view s) override
    {
        char quote = '\'';
        if (std::string::npos != s.find(quote))
            quote = '\"';

        write(quote);
        write(escape(s));
        write(quote);
    }

    void sourceString(std::string_view s, CstExprConstantString::QuoteStyle quoteStyle, unsigned int blockDepth) override
    {
        if (quoteStyle == CstExprConstantString::QuoteStyle::QuotedRaw)
        {
            auto blocks = std::string(blockDepth, '=');
            write('[');
            write(blocks);
            write('[');
            writeMultiline(s);
            write(']');
            write(blocks);
            write(']');
        }
        else
        {
            LUAU_ASSERT(blockDepth == 0);

            char quote = '"';
            switch (quoteStyle)
            {
            case CstExprConstantString::QuoteStyle::QuotedDouble:
                quote = '"';
                break;
            case CstExprConstantString::QuoteStyle::QuotedSingle:
                quote = '\'';
                break;
            case CstExprConstantString::QuoteStyle::QuotedInterp:
                quote = '`';
                break;
            default:
                LUAU_ASSERT(!"Unhandled quote type");
            }

            write(quote);
            writeMultiline(s);
            write(quote);
        }
    }
};

class CommaSeparatorInserter
{
public:
    explicit CommaSeparatorInserter(Writer& w, const Position* commaPosition = nullptr)
        : first(true)
        , writer(w)
        , commaPosition(commaPosition)
    {
    }
    void operator()()
    {
        if (first)
            first = !first;
        else
        {
            if (commaPosition)
            {
                writer.advance(*commaPosition);
                commaPosition++;
            }
            writer.symbol(",");
        }
    }

private:
    bool first;
    Writer& writer;
    const Position* commaPosition;
};

class ArgNameInserter
{
public:
    ArgNameInserter(Writer& w, const AstArray<std::optional<AstArgumentName>>& names, const AstArray<Position>& colonPositions)
        : writer(w)
        , names(names)
        , colonPositions(colonPositions)
    {
    }

    void operator()()
    {
        if (idx < names.size)
        {
            const auto name = names.data[idx];
            if (name.has_value())
            {
                writer.advance(name->second.begin);
                writer.identifier(name->first.value);
                if (idx < colonPositions.size)
                    writer.advance(colonPositions.data[idx]);
                writer.symbol(":");
            }
        }
        idx++;
    }

private:
    Writer& writer;
    const AstArray<std::optional<AstArgumentName>>& names;
    const AstArray<Position>& colonPositions;
    size_t idx = 0;
};

struct Printer
{
    explicit Printer(Writer& writer, CstNodeMap cstNodeMap)
        : writer(writer)
        , cstNodeMap(std::move(cstNodeMap))
    {
    }

    bool writeTypes = false;
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): leave out each `_` a pattern doesn't need
    // (`case _ is Cat` prints as `case is Cat`)
    bool withoutPlaceholders = false;
    // Luwu Declare Statements (rfcs/declare-statements.md): set while printing a declared class, whose methods have no body
    bool declaringClass = false;
    // The name of the declared class printed last, to skip the global the parser added for it
    std::optional<Location> declaredClassName;
    Writer& writer;
    CstNodeMap cstNodeMap;

    template<typename T>
    T* lookupCstNode(AstNode* astNode)
    {
        if (const auto cstNode = cstNodeMap[astNode])
            return cstNode->as<T>();
        return nullptr;
    }

    // If pos has a value, advances to it and writes s. Otherwise does nothing.
    void maybeAdvanceAndWrite(const Position& pos, std::string_view s, bool alwaysWrite = false)
    {
        if (pos.hasValue())
        {
            advance(pos);
            writer.write(s);
        }
        else if (alwaysWrite)
            writer.write(s);
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the `const` or `local` before a name a pattern binds
    void visualizePatternKeyword(const AstLocal* local)
    {
        if (local->hasPatternKeyword)
        {
            writer.maybeSpace(local->location.begin, 6);
            writer.keyword(local->isConst ? "const" : "local");
        }
    }

    // Luwu Destructuring (rfcs/destructuring.md): `[name].{field: T, key as name: T, key as [name].{...}: T}: T` or
    // `[name].(name: T, [name].{...}: T)`, from the source form the parser kept.
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `element` is true for an element of a positional or
    // array pattern. Only there can a `_` before `is` be left out (`Cat(is string)`).
    void visualizeDestructuring(const AstDestructurePattern& pattern, bool element = false)
    {
        if (pattern.local->name != kDestructuredLocalName)
        {
            visualizePatternKeyword(pattern.local);
            advance(pattern.local->location.begin);
            writer.identifier(pattern.local->name.value);
        }
        else if (pattern.placeholder && element && pattern.test && withoutPlaceholders)
        {
            skipPlaceholder(*pattern.placeholder, pattern.test->keywordLocation.begin);
        }
        else if (pattern.placeholder)
        {
            advance(pattern.placeholder->begin);
            writer.identifier("_");
        }

        visualizeDestructurePattern(pattern);
    }

    // The `.{...}` of a pattern, if any, then the pattern the value is tested with and the annotation on the local it binds.
    void visualizeDestructurePattern(const AstDestructurePattern& pattern)
    {
        visualizeDestructureFields(pattern);

        // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `name is <pattern>`
        if (pattern.test && !pattern.test->implicit)
            visualize(*pattern.test);

        if (writeTypes && pattern.local->annotation)
        {
            writer.symbol(":");
            visualizeTypeAnnotation(*pattern.local->annotation);
        }
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a class pattern's fields (`Cat(name)`, `Pod {x}`) have
    // no `.`. A bundle pattern ending in `..` is `openEnded`, and `rest` is the name after `.. as`.
    void visualizeDestructureFields(const AstDestructurePattern& pattern, bool dot = true, bool openEnded = false, AstLocal* rest = nullptr)
    {
        if (!pattern.location)
            return;

        advance(pattern.location->begin);
        if (dot)
            writer.symbol(".");

        if (pattern.positional || pattern.array)
        {
            writer.symbol(pattern.array ? "[" : "(");

            CommaSeparatorInserter elementComma(writer, nullptr);
            for (const AstDestructureField& element : pattern.fields)
            {
                elementComma();
                // a pattern's alternatives share their locals, whose locations are in the first alternative
                advance(element.keyLocation.begin);
                visualizeDestructuring(element.target, /* element= */ true);
            }

            if (openEnded)
            {
                elementComma();
                writer.space();
                writer.symbol("..");
            }
            if (rest)
            {
                writer.space();
                writer.keyword("as");
                visualizePatternKeyword(rest);
                advance(rest->location.begin);
                writer.identifier(rest->name.value);
            }
            if (pattern.glob)
            {
                elementComma();
                advance(pattern.glob->starLocation.begin);
                writer.symbol("*");
            }

            advanceBefore(pattern.location->end, 1);
            writer.symbol(pattern.array ? "]" : ")");
            return;
        }

        writer.symbol("{");

        CommaSeparatorInserter comma(writer, nullptr);
        const AstExprGlobDestructure* unwrittenGlob = pattern.glob;
        auto writeGlob = [&]()
        {
            comma();
            advance(unwrittenGlob->starLocation.begin);
            writer.symbol("*");
            unwrittenGlob = nullptr;
        };

        for (const AstDestructureField& field : pattern.fields)
        {
            if (unwrittenGlob && unwrittenGlob->starLocation.begin < field.keyLocation.begin)
                writeGlob();
            comma();
            if (!field.asLocation)
                visualizePatternKeyword(field.target.local);
            advance(field.keyLocation.begin);
            if (field.keyIsPosition)
            {
                visualize(*field.keyExpr);
            }
            else if (field.keyExpr)
            {
                writer.symbol("[");
                visualize(*field.keyExpr);
                advanceBefore(field.keyLocation.end, 1);
                writer.symbol("]");
            }
            else
            {
                writer.identifier(field.key.value);
            }

            if (field.asLocation)
            {
                advance(field.asLocation->begin);
                writer.keyword("as");

                if (field.target.local->name != kDestructuredLocalName)
                {
                    visualizePatternKeyword(field.target.local);
                    advance(field.target.local->location.begin);
                    writer.identifier(field.target.local->name.value);
                }
                else if (field.target.placeholder)
                {
                    advance(field.target.placeholder->begin);
                    writer.identifier("_");
                }
            }

            visualizeDestructurePattern(field.target);
        }
        if (unwrittenGlob)
            writeGlob();

        advanceBefore(pattern.location->end, 1);
        writer.symbol("}");
    }

    void visualize(const AstLocal& local, Position colonPosition)
    {
        advance(local.location.begin);

        writer.identifier(local.name.value);
        if (writeTypes && local.annotation)
        {
            maybeAdvanceAndWrite(colonPosition, ":", true);
            visualizeTypeAnnotation(*local.annotation);
        }
    }

    void visualizeTypePackAnnotation(AstTypePack& annotation, bool forVarArg, bool unconditionallyParenthesize = true, bool forFunctionReturn = false)
    {
        advance(annotation.location.begin);
        if (const AstTypePackVariadic* variadicTp = annotation.as<AstTypePackVariadic>())
        {
            if (!forVarArg)
                writer.symbol("...");

            visualizeTypeAnnotation(*variadicTp->variadicType);
        }
        else if (AstTypePackGeneric* genericTp = annotation.as<AstTypePackGeneric>())
        {
            writer.symbol(genericTp->genericName.value);
            if (const auto cstNode = lookupCstNode<CstTypePackGeneric>(genericTp))
                advance(cstNode->ellipsisPosition);
            writer.symbol("...");
        }
        else if (AstTypePackExplicit* explicitTp = annotation.as<AstTypePackExplicit>())
        {
            LUAU_ASSERT(!forVarArg);
            if (const auto cstNode = lookupCstNode<CstTypePackExplicit>(explicitTp))
                visualizeTypeList(
                    explicitTp->typeList,
                    /* unconditionallyParenthesize */ false,
                    cstNode->openParenthesesPosition,
                    cstNode->closeParenthesesPosition,
                    cstNode->commaPositions
                );
            else if (forFunctionReturn)
            {
                size_t packSize = explicitTp->typeList.types.size + (explicitTp->typeList.tailType != nullptr ? 1 : 0);
                visualizeTypeList(
                    explicitTp->typeList, /* unconditionallyParenthesize */ forFunctionReturn ? packSize != 1 : unconditionallyParenthesize
                );
            }
            else
                visualizeTypeList(explicitTp->typeList, unconditionallyParenthesize);
        }
        else
        {
            LUAU_ASSERT(!"Unknown TypePackAnnotation kind");
        }
    }

    void visualizeNamedTypeList(
        const AstTypeList& list,
        bool unconditionallyParenthesize,
        Position openParenthesesPosition,
        Position closeParenthesesPosition,
        const AstArray<Position>& commaPositions,
        const AstArray<std::optional<AstArgumentName>>& argNames,
        const AstArray<Position>& argNamesColonPositions,
        const AstArray<AstArray<AstAttr*>>& argAttributes = {}
    )
    {
        size_t typeCount = list.types.size + (list.tailType != nullptr ? 1 : 0);
        if (typeCount == 0)
        {
            maybeAdvanceAndWrite(openParenthesesPosition, "(", unconditionallyParenthesize);

            maybeAdvanceAndWrite(closeParenthesesPosition, ")", unconditionallyParenthesize);
        }
        else if (typeCount == 1)
        {
            bool shouldParenthesize = unconditionallyParenthesize && (list.types.size == 0 || !list.types.data[0]->is<AstTypeGroup>());
            // bool shouldParenthesize = unconditionallyParenthesize && list.types.size != 1; // don't parenthesize singleton type packs
            maybeAdvanceAndWrite(openParenthesesPosition, "(", shouldParenthesize);

            if (argAttributes.size > 0)
                visualizeAttributesOf(argAttributes.data[0], nullptr);
            ArgNameInserter(writer, argNames, argNamesColonPositions)();

            // Only variadic tail
            if (list.types.size == 0)
            {
                visualizeTypePackAnnotation(*list.tailType, false);
            }
            else
            {
                visualizeTypeAnnotation(*list.types.data[0]);
            }

            maybeAdvanceAndWrite(closeParenthesesPosition, ")", shouldParenthesize);
        }
        else
        {
            maybeAdvanceAndWrite(openParenthesesPosition, "(", unconditionallyParenthesize);

            CommaSeparatorInserter comma(writer, commaPositions.size > 0 ? commaPositions.begin() : nullptr);
            ArgNameInserter argName(writer, argNames, argNamesColonPositions);
            for (size_t i = 0; i < list.types.size; ++i)
            {
                comma();
                if (i < argAttributes.size)
                    visualizeAttributesOf(argAttributes.data[i], nullptr);
                argName();
                visualizeTypeAnnotation(*list.types.data[i]);
            }

            if (list.tailType)
            {
                comma();
                visualizeTypePackAnnotation(*list.tailType, false);
            }

            maybeAdvanceAndWrite(closeParenthesesPosition, ")", unconditionallyParenthesize);
        }
    }

    void visualizeTypeList(
        const AstTypeList& list,
        bool unconditionallyParenthesize,
        Position openParenthesesPosition = Position::missing(),
        Position closeParenthesesPosition = Position::missing(),
        AstArray<Position> commaPositions = {}
    )
    {
        visualizeNamedTypeList(list, unconditionallyParenthesize, openParenthesesPosition, closeParenthesesPosition, commaPositions, {}, {});
    }

    bool isIntegerish(double d)
    {
        if (d <= std::numeric_limits<int>::max() && d >= std::numeric_limits<int>::min())
            return double(int(d)) == d && !(d == 0.0 && signbit(d));
        else
            return false;
    }

    void visualize(AstExpr& expr)
    {
        advance(expr.location.begin);

        if (const auto& a = expr.as<AstExprGroup>())
        {
            writer.symbol("(");

            visualize(*a->expr);

            if (const auto cstNode = lookupCstNode<CstExprGroup>(a))
                maybeAdvanceAndWrite(cstNode->closePosition, ")");
            else
            {
                advanceBefore(a->location.end, 1);
                writer.symbol(")");
            }
        }
        else if (expr.is<AstExprConstantNil>())
        {
            writer.keyword("nil");
        }
        else if (const auto& a = expr.as<AstExprConstantBool>())
        {
            if (a->value)
                writer.keyword("true");
            else
                writer.keyword("false");
        }
        else if (const auto& a = expr.as<AstExprConstantNumber>())
        {
            if (const auto cstNode = lookupCstNode<CstExprConstantNumber>(a))
            {
                writer.literal(std::string_view(cstNode->value.data, cstNode->value.size));
            }
            else
            {
                if (isinf(a->value))
                {
                    if (a->value > 0)
                        writer.literal("1e500");
                    else
                        writer.literal("-1e500");
                }
                else if (isnan(a->value))
                    writer.literal("0/0");
                else
                {
                    if (isIntegerish(a->value))
                        writer.literal(std::to_string(int(a->value)));
                    else
                    {
                        char buffer[100];
                        size_t len = snprintf(buffer, sizeof(buffer), "%.17g", a->value);
                        writer.literal(std::string_view{buffer, len});
                    }
                }
            }
        }
        else if (const auto& a = expr.as<AstExprConstantInteger>())
        {
            if (const auto cstNode = lookupCstNode<CstExprConstantInteger>(a))
            {
                writer.literal(std::string_view(cstNode->value.data, cstNode->value.size));
            }
            else
            {
                // Luwu Integers (rfcs/integers.md): the value with its mode's suffix (`5u8`). Upstream writes `5i`, which
                // Luwu doesn't parse. A u64 past INT64_MAX holds its bits, so it's written unsigned.
                IntegerMode mode = IntegerMode(a->mode);
                std::string digits;
                if (a->parseResult == ConstantNumberParseResult::HeapInteger && a->stringValue)
                    digits = a->stringValue;
                else if (mode == IntegerMode_U64)
                    digits = std::to_string((unsigned long long)a->value);
                else
                    digits = std::to_string((long long)a->value);
                writer.literal(digits + integerModeSuffix(mode));
            }
        }
        else if (const auto& a = expr.as<AstExprConstantString>())
        {
            if (const auto cstNode = lookupCstNode<CstExprConstantString>(a))
            {
                writer.sourceString(
                    std::string_view(cstNode->sourceString.data, cstNode->sourceString.size), cstNode->quoteStyle, cstNode->blockDepth
                );
            }
            else
                writer.string(std::string_view(a->value.data, a->value.size));
        }
        else if (const auto& a = expr.as<AstExprLocal>())
        {
            writer.identifier(a->local->name.value);
        }
        else if (const auto& a = expr.as<AstExprGlobal>())
        {
            // Luwu Traits (rfcs/classes/traits.md): `Self` names the class or trait it refers to
            writer.identifier(a->writtenAsSelf ? "Self" : a->sourceName().value);
        }
        else if (expr.is<AstExprSelfClass>())
        {
            writer.identifier("Self");
        }
        else if (expr.is<AstExprVarargs>())
        {
            writer.symbol("...");
        }
        else if (const auto& a = expr.as<AstExprCall>())
        {
            // Luwu bundles: the callee `.(a, b)` calls isn't in the source
            if (a->fromDotPositional)
            {
                advance(a->location.begin);
                writer.symbol(".");
            }
            else
            {
                visualize(*a->func);
            }

            const auto cstNode = lookupCstNode<CstExprCall>(a);

            if (writeTypes && (a->typeArguments.size > 0 || (cstNode && cstNode->explicitTypes)))
            {
                visualizeExplicitTypeInstantiation(a->typeArguments, cstNode && cstNode->explicitTypes ? cstNode->explicitTypes : nullptr);
            }

            if (cstNode)
                maybeAdvanceAndWrite(cstNode->openParens, "(");
            else
                writer.symbol("(");

            CommaSeparatorInserter comma(writer, cstNode ? cstNode->commaPositions.begin() : nullptr);
            for (const auto& arg : a->args)
            {
                comma();
                visualize(*arg);
            }

            if (cstNode)
                maybeAdvanceAndWrite(cstNode->closeParens, ")");
            else
                writer.symbol(")");
        }
        else if (const auto& a = expr.as<AstExprIndexName>())
        {
            visualize(*a->expr);

            // Luwu Traits (rfcs/classes/traits.md): `obj:Trait:name`, `Class:Trait.name`, `obj:[expr]:name`
            if (a->qualifiedTrait && a->dynamicTrait)
            {
                writer.symbol(":");
                writer.symbol("[");
                visualize(*a->qualifiedTrait);
                writer.symbol("]");
            }
            else if (a->qualifiedTrait)
            {
                writer.symbol(":");
                visualize(*a->qualifiedTrait);
            }

            advance(a->opPosition);
            writer.symbol(std::string(1, a->op));
            advance(a->indexLocation.begin);
            writer.write(a->index.value);
        }
        else if (const auto& a = expr.as<AstExprIndexExpr>(); a && a->positional)
        {
            // Luwu Destructuring (rfcs/destructuring.md): `x.1`
            visualize(*a->expr);
            writer.symbol(".");
            visualize(*a->index);
        }
        else if (const auto& a = expr.as<AstExprIndexExpr>())
        {
            const auto cstNode = lookupCstNode<CstExprIndexExpr>(a);

            visualize(*a->expr);

            if (cstNode)
                maybeAdvanceAndWrite(cstNode->openBracketPosition, "[");
            else
                writer.symbol("[");

            visualize(*a->index);

            if (cstNode)
                maybeAdvanceAndWrite(cstNode->closeBracketPosition, "]");
            else
                writer.symbol("]");
        }
        else if (const auto& a = expr.as<AstExprFunction>())
        {
            if (FFlag::LuauCstAttr)
            {
                if (const CstExprFunction* cstNode = lookupCstNode<CstExprFunction>(a))
                {
                    visualizeAttributes(a->attributes, &cstNode->attrLists);
                    if (cstNode->functionKeywordPosition.hasValue())
                        advance(cstNode->functionKeywordPosition);
                }
                else
                {
                    for (const auto& attribute : a->attributes)
                        visualizeAttribute(*attribute);
                }
            }
            else
            {
                for (const auto& attribute : a->attributes)
                    visualizeAttribute(*attribute);

                if (const auto cstNode = lookupCstNode<CstExprFunction>(a); cstNode && cstNode->functionKeywordPosition.hasValue())
                    advance(cstNode->functionKeywordPosition);
            }

            writer.keyword("function");
            visualizeFunctionBody(*a);
        }
        else if (const auto& a = expr.as<AstExprTable>())
        {
            // Luwu Destructuring (rfcs/destructuring.md): a `.{x, y}` table prints its bare names back as written
            const CstExprTable* cstTable = lookupCstNode<CstExprTable>(a);
            bool dotTable = cstTable && cstTable->dotPosition.hasValue();
            if (dotTable)
            {
                writer.symbol(".");

                // a `.` with no `{` typed after it yet
                if (!cstTable->openBracePosition.hasValue())
                    return;

                advance(cstTable->openBracePosition);
            }

            writer.symbol("{");

            const CstExprTable::Item* cstItem = nullptr;
            if (cstTable)
            {
                LUAU_ASSERT(cstTable->items.size == a->items.size);
                cstItem = cstTable->items.begin();
            }

            bool first = true;

            for (const auto& item : a->items)
            {
                bool barePunnedName = dotTable && item.kind == AstExprTable::Item::Kind::Record && item.key->location == item.value->location;

                if (!cstItem)
                {
                    if (first)
                        first = false;
                    else
                        writer.symbol(",");
                }

                visualizeAttributesOf(item.attributes, nullptr);

                // Luwu: `function name() end`, written as such rather than `name = function() end`
                if (AstExprFunction* fn = item.value->as<AstExprFunction>(); cstItem && cstItem->namedFunction && fn)
                {
                    for (const auto& attribute : fn->attributes)
                        visualizeAttribute(*attribute);

                    if (const auto cstNode = lookupCstNode<CstExprFunction>(fn); cstNode && cstNode->functionKeywordPosition.hasValue())
                        advance(cstNode->functionKeywordPosition);
                    writer.keyword("function");

                    const auto& name = item.key->as<AstExprConstantString>()->value;
                    advance(item.key->location.begin);
                    writer.identifier(std::string_view(name.data, name.size));

                    visualizeFunctionBody(*fn);

                    if (cstItem->separator != CstExprTable::Separator::Missing)
                        maybeAdvanceAndWrite(cstItem->separatorPosition, cstItem->separator == CstExprTable::Separator::Comma ? "," : ";", true);
                    cstItem++;
                    continue;
                }

                switch (item.kind)
                {
                case AstExprTable::Item::Kind::List:
                    break;

                case AstExprTable::Item::Kind::Record:
                {
                    const auto& value = item.key->as<AstExprConstantString>()->value;

                    advance(item.key->location.begin);

                    writer.identifier(std::string_view(value.data, value.size));

                    if (barePunnedName)
                        break;

                    if (cstItem)
                        advance(cstItem->equalsPosition);
                    else
                        writer.maybeSpace(item.value->location.begin, 1);
                    writer.symbol("=");
                }
                break;

                case AstExprTable::Item::Kind::General:
                {
                    if (cstItem)
                    {
                        LUAU_ASSERT(cstItem->indexerOpenPosition.hasValue());
                        maybeAdvanceAndWrite(cstItem->indexerOpenPosition, "[", true);

                        visualize(*item.key);

                        maybeAdvanceAndWrite(cstItem->indexerClosePosition, "]");

                        maybeAdvanceAndWrite(cstItem->equalsPosition, "=");
                    }
                    else
                    {
                        writer.symbol("[");
                        visualize(*item.key);
                        writer.symbol("]");
                        writer.maybeSpace(item.value->location.begin, 1);
                        writer.symbol("=");
                    }
                }
                break;

                default:
                    LUAU_ASSERT(!"Unknown table item kind");
                }

                if (!barePunnedName)
                {
                    advance(item.value->location.begin);
                    visualize(*item.value);
                }

                if (cstItem)
                {
                    if (cstItem->separator != CstExprTable::Separator::Missing)
                    {
                        LUAU_ASSERT(cstItem->separatorPosition.hasValue());
                        maybeAdvanceAndWrite(cstItem->separatorPosition, cstItem->separator == CstExprTable::Separator::Comma ? "," : ";", true);
                    }
                    cstItem++;
                }
            }

            Position endPos = expr.location.end;
            if (endPos.column > 0)
                --endPos.column;

            advance(endPos);

            writer.symbol("}");
            advance(expr.location.end);
        }
        else if (const auto& a = expr.as<AstExprUnary>())
        {
            if (const auto cstNode = lookupCstNode<CstExprOp>(a))
                advance(cstNode->opPosition);

            switch (a->op)
            {
            case AstExprUnary::Op::Not:
                writer.keyword("not");
                break;
            case AstExprUnary::Op::Minus:
                writer.symbol("-");
                break;
            case AstExprUnary::Op::Len:
                writer.symbol("#");
                break;
            }
            visualize(*a->expr);
        }
        // Luwu Push and Pop Operators (rfcs/push-pop-operators.md), `<-` syntax
        else if (const auto& a = expr.as<AstExprPop>())
        {
            if (const auto cstNode = lookupCstNode<CstExprOp>(a))
                advance(cstNode->opPosition);

            writer.symbol("<-");
            visualize(*a->expr);
        }
        else if (const auto& a = expr.as<AstExprBinary>())
        {
            visualize(*a->left);

            if (const auto cstNode = lookupCstNode<CstExprOp>(a))
                advance(cstNode->opPosition);
            else
            {
                switch (a->op)
                {
                case AstExprBinary::Add:
                case AstExprBinary::Sub:
                case AstExprBinary::Mul:
                case AstExprBinary::Div:
                case AstExprBinary::FloorDiv:
                case AstExprBinary::Mod:
                case AstExprBinary::Pow:
                case AstExprBinary::CompareLt:
                case AstExprBinary::CompareGt:
                    writer.maybeSpace(a->right->location.begin, 2);
                    break;
                case AstExprBinary::Concat:
                case AstExprBinary::CompareNe:
                case AstExprBinary::CompareEq:
                case AstExprBinary::CompareLe:
                case AstExprBinary::CompareGe:
                case AstExprBinary::Or:
                    writer.maybeSpace(a->right->location.begin, 3);
                    break;
                case AstExprBinary::And:
                    writer.maybeSpace(a->right->location.begin, 4);
                    break;
                default:
                    LUAU_ASSERT(!"Unknown Op");
                }
            }

            writer.symbol(toString(a->op));

            visualize(*a->right);
        }
        else if (const auto& a = expr.as<AstExprCompareChain>())
        {
            const auto* cstNode = lookupCstNode<CstExprCompareChain>(a);

            visualize(*a->operands.data[0]);

            for (size_t i = 0; i < a->ops.size; ++i)
            {
                AstExprBinary::Op op = a->ops.data[i];
                AstExpr* operand = a->operands.data[i + 1];

                if (cstNode)
                    advance(cstNode->opPositions.data[i]);
                else
                    writer.maybeSpace(operand->location.begin, op == AstExprBinary::CompareLt || op == AstExprBinary::CompareGt ? 2 : 3);

                writer.symbol(toString(op));

                visualize(*operand);
            }
        }
        else if (const auto& a = expr.as<AstExprTypeAssertion>())
        {
            visualize(*a->expr);

            if (writeTypes)
            {
                if (const auto* cstNode = lookupCstNode<CstExprTypeAssertion>(a))
                    advance(cstNode->opPosition);
                else
                    writer.maybeSpace(a->annotation->location.begin, 2);
                writer.symbol("::");
                visualizeTypeAnnotation(*a->annotation);
            }
        }
        else if (const auto& a = expr.as<AstExprIfElse>())
        {
            visualizeAttributesBefore(a->attributes, a->ifLocation);
            writer.keyword("if");
            visualizeElseIfExpr(*a);
        }
        else if (const auto& a = expr.as<AstExprMatch>())
        {
            visualizeAttributesBefore(a->attributes, a->matchLocation);
            // Luwu ok operators: `value ? case ...`
            if (a->okPosition)
            {
                visualize(*a->subject.value);
                advance(*a->okPosition);
                writer.symbol("?");
            }
            else
            {
                visualizeMatchSubject(a->subject, a->arms);
            }

            for (const AstMatchArm& arm : a->writtenArms())
            {
                visualizeMatchArmHead(arm);
                visualize(*arm.value);
            }
        }
        else if (const auto& a = expr.as<AstExprMatchPattern>())
        {
            if (a->value)
                visualize(*a->value);

            if (a->hasKeyword())
            {
                advance(a->keywordLocation.begin);
                writer.keyword(a->implements ? "implements" : "is");
            }
            if (a->negated)
                writer.keyword("not");

            for (size_t i = 0; i < a->alternatives.size; ++i)
            {
                if (i != 0)
                {
                    writer.maybeSpace(a->alternatives.data[i].location.begin, 2);
                    writer.symbol("|");
                }
                visualizePatternAlternative(a->alternatives.data[i]);
            }
        }
        else if (const auto& a = expr.as<AstExprDo>())
        {
            // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): the shorthand (`x or return v`) is just its statement
            if (!a->shorthand)
                writer.keyword("do");

            for (AstStat* stat : a->body->body)
                visualize(*stat);
        }
        else if (const auto& a = expr.as<AstExprTableComprehension>())
        {
            // Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): prints the clauses back from the loop they are
            // stored as (see AstExprTableComprehension)
            writer.symbol("{");

            AstStat* stat = a->loop;
            Location doLocation;

            while (stat && !stat->is<AstStatComprehensionItem>())
            {
                AstStatBlock* body = nullptr;

                if (AstStatFor* range = stat->as<AstStatFor>())
                {
                    const auto cstNode = lookupCstNode<CstStatFor>(range);

                    advance(range->forLocation.begin);
                    writer.keyword("for");
                    visualize(*range->var, cstNode ? cstNode->annotationColonPosition : Position::missing());

                    if (cstNode)
                        advance(cstNode->equalsPosition);
                    writer.symbol("=");
                    visualize(*range->from);

                    if (cstNode)
                        maybeAdvanceAndWrite(cstNode->endCommaPosition, ",");
                    else
                        writer.symbol(",");
                    visualize(*range->to);

                    if (range->step)
                    {
                        if (cstNode)
                            advance(cstNode->stepCommaPosition);
                        writer.symbol(",");
                        visualize(*range->step);
                    }

                    body = visualizeLoopWhen(*range->body, range->whenGuard);
                    doLocation = range->doLocation;
                }
                else
                {
                    AstStatForIn* generic = stat->as<AstStatForIn>();
                    LUAU_ASSERT(generic);
                    const auto cstNode = lookupCstNode<CstStatForIn>(generic);

                    advance(generic->forLocation.begin);
                    writer.keyword("for");

                    visualizeLoopVars(*generic, cstNode);

                    advance(generic->inLocation.begin);
                    writer.keyword("in");

                    CommaSeparatorInserter valComma(writer, cstNode ? cstNode->valuesCommaPositions.begin() : nullptr);
                    for (AstExpr* value : generic->values)
                    {
                        valComma();
                        visualize(*value);
                    }

                    body = visualizeLoopWhen(*generic->body, generic->whenGuard);
                    doLocation = generic->doLocation;
                }

                // the clause's next `for` or the item, after any destructured fields
                LUAU_ASSERT(body->body.size >= 1);
                stat = body->body.data[body->body.size - 1];
            }

            // a `do` item without `give` prints its own `do`
            advance(doLocation.begin);
            if (a->item->hasGive)
                writer.keyword("give");

            const auto cstNode = lookupCstNode<CstExprTable>(a);
            const CstExprTable::Item* cstItem = cstNode && cstNode->items.size == 1 ? cstNode->items.begin() : nullptr;

            visualizeComprehensionItem(*a->item, cstItem);

            Position endPos = expr.location.end;
            if (endPos.column > 0)
                --endPos.column;

            advance(endPos);
            writer.symbol("}");
            advance(expr.location.end);
        }
        else if (const auto& a = expr.as<AstExprTry>())
        {
            writer.keyword("try");
            visualize(*a->expr);
        }
        // Luwu ok operators: the step's `.`, `:` or `[` is its parent's
        else if (const auto& a = expr.as<AstExprOkStep>())
        {
            visualize(*a->expr);
            writer.symbol("?");
        }
        else if (const auto& a = expr.as<AstExprOkTest>())
        {
            visualize(*a->expr);
            writer.symbol("?");
        }
        else if (const auto& a = expr.as<AstExprOkChain>())
        {
            visualize(*a->expr);
        }
        else if (const auto& a = expr.as<AstExprOkCoalesce>())
        {
            visualize(*a->left);
            advance(a->opPosition);
            writer.symbol("?");
            visualize(*a->right);
        }
        else if (const auto& a = expr.as<AstExprInterpString>())
        {
            const auto* cstNode = lookupCstNode<CstExprInterpString>(a);

            writer.symbol("`");

            size_t index = 0;

            for (const auto& string : a->strings)
            {
                if (cstNode)
                {
                    if (index > 0)
                    {
                        advance(cstNode->stringPositions.data[index]);
                        writer.symbol("}");
                    }
                    const AstArray<char> sourceString = cstNode->sourceStrings.data[index];
                    writer.writeMultiline(std::string_view(sourceString.data, sourceString.size));
                }
                else
                {
                    writer.write(escape(std::string_view(string.data, string.size), /* escapeForInterpString = */ true));
                }

                if (index < a->expressions.size)
                {
                    writer.symbol("{");
                    visualize(*a->expressions.data[index]);
                    if (!cstNode)
                        writer.symbol("}");
                }

                index++;
            }

            writer.symbol("`");
        }
        else if (const auto& a = expr.as<AstExprError>())
        {
            writer.symbol("(error-expr");

            for (size_t i = 0; i < a->expressions.size; i++)
            {
                writer.symbol(i == 0 ? ": " : ", ");
                visualize(*a->expressions.data[i]);
            }

            writer.symbol(")");
        }
        else if (const auto& a = expr.as<AstExprInstantiate>())
        {
            visualize(*a->expr);

            if (writeTypes)
            {
                const CstExprExplicitTypeInstantiation* cstExprNode = lookupCstNode<CstExprExplicitTypeInstantiation>(a);

                visualizeExplicitTypeInstantiation(a->typeArguments, cstExprNode ? &cstExprNode->instantiation : nullptr);
            }
        }
        else if (expr.is<AstExprGlobDestructure>())
        {
            // Only reached when the desugared read is printed alone: visualizeDestructureFields writes the `*` of a declaration
            writer.symbol(".{*}");
        }
        else
        {
            LUAU_ASSERT(!"Unknown AstExpr");
        }
    }

    void writeEnd(const Location& loc)
    {
        Position endPos = loc.end;
        if (endPos.column >= 3)
            endPos.column -= 3;
        advance(endPos);
        writer.keyword("end");
    }

    void advance(const Position& newPos)
    {
        LUAU_ASSERT(newPos.hasValue());
        writer.advance(newPos);
    }

    void advanceBefore(const Position& newPos, unsigned int tokenLength)
    {
        if (newPos.column >= tokenLength)
            advance(Position{newPos.line, newPos.column - tokenLength});
        else
            advance(newPos);
    }

    // Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): `value`, `[key] = value` or `[key] op= value`
    void visualizeComprehensionItem(const AstStatComprehensionItem& item, const CstExprTable::Item* cstItem)
    {
        if (item.key)
        {
            std::string assignment = item.accumulate ? toString(*item.accumulate) + "=" : "=";

            if (cstItem)
            {
                maybeAdvanceAndWrite(cstItem->indexerOpenPosition, "[", true);
                visualize(*item.key);
                maybeAdvanceAndWrite(cstItem->indexerClosePosition, "]");
                maybeAdvanceAndWrite(cstItem->equalsPosition, assignment);
            }
            else
            {
                writer.symbol("[");
                visualize(*item.key);
                writer.symbol("]");
                writer.maybeSpace(item.value->location.begin, 1);
                writer.symbol(assignment);
            }
        }

        visualize(*item.value);
    }

    void visualize(AstStat& program)
    {
        // Luwu Destructuring (rfcs/destructuring.md): the first statement a destructuring declaration desugars to
        // prints the whole declaration, so the rest print nothing but a trailing `;`.
        bool desugaredLocal = program.is<AstStatLocal>() && program.as<AstStatLocal>()->isDesugaredField();
        bool desugaredTypeAlias = program.is<AstStatTypeAlias>() && program.as<AstStatTypeAlias>()->destructuredFrom;
        if (desugaredLocal || desugaredTypeAlias)
        {
            if (program.hasSemicolon)
            {
                advanceBefore(program.location.end, 1);
                writer.symbol(";");
            }
            return;
        }

        // Luwu Declare Statements (rfcs/declare-statements.md): a declared function's location starts at `declare`, after its attributes
        const AstStatDeclareFunction* declared = program.as<AstStatDeclareFunction>();
        if (declared && declared->attributes.size > 0)
            advance(declared->attributes.data[0]->location.begin);
        else
            advance(program.location.begin);

        if (const auto& block = program.as<AstStatBlock>())
        {
            if (const auto cstNode = lookupCstNode<CstStatDo>(block))
            {
                writer.keyword("do");

                advance(cstNode->statsStartPosition);

                for (const auto& s : block->body)
                    visualize(*s);

                maybeAdvanceAndWrite(cstNode->endPosition, "end");
            }
            else
            {
                for (const auto& s : block->body)
                    visualize(*s);

                writer.advance(block->location.end);
                writeEnd(program.location);
            }
        }
        else if (const auto& a = program.as<AstStatIf>(); a && a->isLeaveGuard)
        {
            // Luwu Guards (rfcs/control-flow/guards.md): `continue if x`
            LUAU_ASSERT(a->thenbody->body.size == 1);
            visualize(*a->thenbody->body.data[0]);
            advance(a->ifLocation.begin);
            writer.keyword("if");
            visualize(*a->condition);
        }
        else if (const auto& a = program.as<AstStatIf>())
        {
            visualizeAttributesBefore(a->attributes, a->ifLocation);
            writer.keyword("if");
            visualizeElseIf(*a);
        }
        else if (const auto& a = program.as<AstStatMatch>())
        {
            visualizeAttributesBefore(a->attributes, a->matchLocation);
            visualizeMatchSubject(a->subject, a->arms);
            for (const AstMatchArm& arm : a->arms)
            {
                visualizeMatchArmHead(arm);
                visualizeBlock(*arm.body);
            }
            if (a->armsEndLocation)
            {
                advance(a->armsEndLocation->begin);
                writer.keyword("end");
            }
            if (a->hasEnd)
            {
                advanceBefore(a->location.end, 3);
                writer.keyword("end");
            }
        }
        else if (const auto& a = program.as<AstStatWhile>())
        {
            writer.keyword("while");
            visualizeIfCondition(*a->condition, a->clauses);
            // TODO: what if 'hasDo = false'?
            advance(a->doLocation.begin);
            writer.keyword("do");
            visualizeBlock(*a->body);
            advance(a->body->location.end);
            writer.keyword("end");
        }
        else if (const auto& a = program.as<AstStatRepeat>())
        {
            writer.keyword("repeat");
            visualizeBlock(*a->body);
            if (const auto cstNode = lookupCstNode<CstStatRepeat>(a))
                maybeAdvanceAndWrite(cstNode->untilPosition, "until");
            else
            {
                advanceBefore(a->condition->location.begin, 6);
                writer.keyword("until");
            }
            visualize(*a->condition);
        }
        else if (program.is<AstStatBreak>())
            writer.keyword("break");
        else if (program.is<AstStatContinue>())
            writer.keyword("continue");
        else if (const auto& a = program.as<AstStatGive>())
        {
            // Luwu Do Expressions (rfcs/control-flow/do-expressions.md)
            writer.keyword("give");

            const auto cstNode = a->item ? lookupCstNode<CstExprTable>(a->item) : nullptr;
            const CstExprTable::Item* cstItem = cstNode && cstNode->items.size == 1 ? cstNode->items.begin() : nullptr;

            if (a->item)
                visualizeComprehensionItem(*a->item, cstItem);
            else
                visualize(*a->value);
        }
        else if (const auto& a = program.as<AstStatReturn>())
        {
            const auto cstNode = lookupCstNode<CstStatReturn>(a);

            visualizeAttributesBefore(a->attributes, a->returnLocation);
            writer.keyword("return");

            CommaSeparatorInserter comma(writer, cstNode ? cstNode->commaPositions.begin() : nullptr);
            for (const auto& expr : a->list)
            {
                comma();
                visualize(*expr);
            }
        }
        else if (const auto& a = program.as<AstStatExpr>())
        {
            visualize(*a->expr);
        }
        else if (const auto& a = program.as<AstStatLocal>())
        {
            const auto cstNode = lookupCstNode<CstStatLocal>(a);

            if (a->attributes.size > 0)
            {
                visualizeAttributesOf(a->attributes, nullptr);

                // The statement starts at its attributes, so the `local`/`const` keyword has to be
                // advanced to rather than written where we happen to be.
                if (a->keywordLocation.has_value() && !a->isExported)
                    advance(a->keywordLocation->begin);
            }

            if (FFlag::LuauExportValueSyntax && a->isExported)
            {
                visualizeExportKeyword(a->isExported, a->exportLocation);

                // Luwu: `export value = y` has no keyword after `export`
                if (a->keywordLocation.has_value())
                {
                    advance(a->keywordLocation->begin);
                    writer.keyword(a->isConst && !a->exportWrittenAsLocal ? "const" : "local");
                }
            }
            else
            {
                bool isFinal = a->vars.size > 0 && a->vars.data[0]->isFinal;
                writer.keyword(isFinal ? "final" : a->isConst ? "const" : "local");
            }

            if (a->destructure)
            {
                visualizeDestructuring(*a->destructure);
            }
            else
            {
                CommaSeparatorInserter varComma(writer, cstNode ? cstNode->varsCommaPositions.begin() : nullptr);
                for (size_t i = 0; i < a->vars.size; i++)
                {
                    varComma();
                    if (cstNode)
                    {
                        LUAU_ASSERT(cstNode->varsAnnotationColonPositions.size > i);
                        visualize(*a->vars.data[i], cstNode->varsAnnotationColonPositions.data[i]);
                    }
                    else
                        visualize(*a->vars.data[i], Position{0, 0});
                }
            }

            if (a->equalsSignLocation)
            {
                advance(a->equalsSignLocation->begin);
                writer.symbol("=");
            }


            CommaSeparatorInserter valueComma(writer, cstNode ? cstNode->valuesCommaPositions.begin() : nullptr);
            for (const auto& value : a->values)
            {
                valueComma();
                visualize(*value);
            }
        }
        else if (const auto& a = program.as<AstStatFor>())
        {
            const auto cstNode = lookupCstNode<CstStatFor>(a);

            writer.keyword("for");

            visualize(*a->var, cstNode ? cstNode->annotationColonPosition : Position::missing());

            if (cstNode)
                advance(cstNode->equalsPosition);
            writer.symbol("=");

            visualize(*a->from);

            if (cstNode)
                maybeAdvanceAndWrite(cstNode->endCommaPosition, ",");
            else
                writer.symbol(",");

            visualize(*a->to);

            if (a->step)
            {
                if (cstNode)
                    advance(cstNode->stepCommaPosition);
                writer.symbol(",");

                visualize(*a->step);
            }

            AstStatBlock* body = visualizeLoopWhen(*a->body, a->whenGuard);
            advance(a->doLocation.begin);
            writer.keyword("do");
            visualizeBlock(*body);

            advance(a->body->location.end);
            writer.keyword("end");
        }
        else if (const auto& a = program.as<AstStatForIn>())
        {
            const auto cstNode = lookupCstNode<CstStatForIn>(a);

            writer.keyword("for");

            visualizeLoopVars(*a, cstNode);

            advance(a->inLocation.begin);
            writer.keyword("in");

            CommaSeparatorInserter valComma(writer, cstNode ? cstNode->valuesCommaPositions.begin() : nullptr);

            for (const auto& val : a->values)
            {
                valComma();
                visualize(*val);
            }

            AstStatBlock* body = visualizeLoopWhen(*a->body, a->whenGuard);
            advance(a->doLocation.begin);
            writer.keyword("do");

            visualizeBlock(*body);

            advance(a->body->location.end);
            writer.keyword("end");
        }
        else if (const auto& a = program.as<AstStatAssign>())
        {
            const auto cstNode = lookupCstNode<CstStatAssign>(a);

            visualizeAttributesOf(a->attributes, nullptr);

            CommaSeparatorInserter varComma(writer, cstNode ? cstNode->varsCommaPositions.begin() : nullptr);
            for (const auto& var : a->vars)
            {
                varComma();
                visualize(*var);
            }

            if (cstNode)
                maybeAdvanceAndWrite(cstNode->equalsPosition, "=");
            else
            {
                writer.space();
                writer.symbol("=");
            }

            CommaSeparatorInserter valueComma(writer, cstNode ? cstNode->valuesCommaPositions.begin() : nullptr);
            for (const auto& value : a->values)
            {
                valueComma();
                visualize(*value);
            }
        }
        else if (const auto& a = program.as<AstStatOkAssign>())
        {
            visualize(*a->var);
            advance(a->opPosition);
            writer.symbol("?=");
            visualize(*a->value);
        }
        else if (const auto& a = program.as<AstStatCompoundAssign>())
        {
            const auto cstNode = lookupCstNode<CstStatCompoundAssign>(a);

            visualize(*a->var);

            if (cstNode)
                advance(cstNode->opPosition);

            switch (a->op)
            {
            case AstExprBinary::Add:
                if (!cstNode)
                    writer.maybeSpace(a->value->location.begin, 2);
                writer.symbol("+=");
                break;
            case AstExprBinary::Sub:
                if (!cstNode)
                    writer.maybeSpace(a->value->location.begin, 2);
                writer.symbol("-=");
                break;
            case AstExprBinary::Mul:
                if (!cstNode)
                    writer.maybeSpace(a->value->location.begin, 2);
                writer.symbol("*=");
                break;
            case AstExprBinary::Div:
                if (!cstNode)
                    writer.maybeSpace(a->value->location.begin, 2);
                writer.symbol("/=");
                break;
            case AstExprBinary::FloorDiv:
                if (!cstNode)
                    writer.maybeSpace(a->value->location.begin, 3);
                writer.symbol("//=");
                break;
            case AstExprBinary::Mod:
                if (!cstNode)
                    writer.maybeSpace(a->value->location.begin, 2);
                writer.symbol("%=");
                break;
            case AstExprBinary::Pow:
                if (!cstNode)
                    writer.maybeSpace(a->value->location.begin, 2);
                writer.symbol("^=");
                break;
            case AstExprBinary::Concat:
                if (!cstNode)
                    writer.maybeSpace(a->value->location.begin, 3);
                writer.symbol("..=");
                break;
            default:
                LUAU_ASSERT(!"Unexpected compound assignment op");
            }

            visualize(*a->value);
        }
        else if (const auto& a = program.as<AstStatPush>())
        {
            const auto cstNode = lookupCstNode<CstStatPush>(a);

            visualize(*a->target);

            if (cstNode)
                advance(cstNode->opPosition);
            else
                writer.space();
            writer.symbol("<+");

            CommaSeparatorInserter valueComma(writer, cstNode ? cstNode->valuesCommaPositions.begin() : nullptr);
            for (const auto& value : a->values)
            {
                valueComma();
                visualize(*value);
            }
        }
        else if (const auto& a = program.as<AstStatFunction>())
        {
            if (FFlag::LuauCstAttr)
            {
                if (const CstStatFunction* cstNode = lookupCstNode<CstStatFunction>(a))
                {
                    visualizeAttributes(a->func->attributes, &cstNode->attrLists);
                    advance(cstNode->functionKeywordPosition);
                }
                else
                    visualizeAttributes(a->func->attributes, nullptr);
            }
            else
            {
                for (const auto& attribute : a->func->attributes)
                    visualizeAttribute(*attribute);
                if (const auto cstNode = lookupCstNode<CstStatFunction>(a))
                    advance(cstNode->functionKeywordPosition);
            }
            writer.keyword("function");
            visualize(*a->name);
            visualizeFunctionBody(*a->func);
        }
        else if (const auto& a = program.as<AstStatLocalFunction>())
        {
            const auto cstNode = lookupCstNode<CstStatLocalFunction>(a);

            if (FFlag::LuauCstAttr && cstNode)
                visualizeAttributes(a->func->attributes, &cstNode->attrLists);
            else
            {
                for (const auto& attribute : a->func->attributes)
                    visualizeAttribute(*attribute);
            }

            if (cstNode)
                advance(cstNode->localKeywordPosition);

            if (FFlag::LuauExportValueSyntax && a->name->isExported)
            {
                writer.keyword("export");

                // Luwu: `export const function f()`, whose `const` isn't at the keyword position `export` is
                bool constWritten = cstNode && a->constKeywordBegin != Position::missing() && a->constKeywordBegin != cstNode->localKeywordPosition;
                if (constWritten)
                {
                    advance(a->constKeywordBegin);
                    writer.keyword("const");
                }
            }
            else
            {
                writer.keyword(a->name->keyword());
            }

            if (cstNode)
                advance(cstNode->functionKeywordPosition);
            else
                writer.space();

            writer.keyword("function");
            advance(a->name->location.begin);
            writer.identifier(a->name->name.value);
            visualizeFunctionBody(*a->func);
        }
        else if (const auto& a = program.as<AstStatTypeAlias>())
        {
            if (writeTypes && a->destructure)
            {
                visualizeTypeDestructuring(*a);
            }
            else if (writeTypes)
            {
                const auto* cstNode = lookupCstNode<CstStatTypeAlias>(a);

                visualizeAttributesOf(a->attributes, nullptr);

                visualizeExportKeyword(a->exported, a->exportLocation);

                if (cstNode)
                    advance(cstNode->typeKeywordPosition);

                writer.keyword("type");

                // Luwu Nested Declarations (rfcs/nested-declarations.md): `type Response.Success = T`
                for (const AstQualifierName& qualifier : a->qualifiers)
                {
                    advance(qualifier.location.begin);
                    writer.identifier(qualifier.name.value);
                    if (qualifier.dotPosition.hasValue())
                        advance(qualifier.dotPosition);
                    writer.symbol(".");
                }

                advance(a->nameLocation.begin);
                writer.identifier(a->name.value);
                if (a->generics.size > 0 || a->genericPacks.size > 0)
                {
                    if (cstNode)
                        advance(cstNode->genericsOpenPosition);
                    writer.symbol("<");
                    CommaSeparatorInserter comma(writer, cstNode ? cstNode->genericsCommaPositions.begin() : nullptr);

                    for (auto o : a->generics)
                    {
                        comma();

                        writer.advance(o->location.begin);
                        writer.identifier(o->name.value);

                        if (o->defaultValue)
                        {
                            if (const CstGenericType* genericTypeCstNode = lookupCstNode<CstGenericType>(o))
                                advance(genericTypeCstNode->defaultEqualsPosition);
                            else
                                writer.maybeSpace(o->defaultValue->location.begin, 2);

                            writer.symbol("=");
                            visualizeTypeAnnotation(*o->defaultValue);
                        }
                    }

                    for (auto o : a->genericPacks)
                    {
                        comma();

                        const auto* genericTypePackCstNode = lookupCstNode<CstGenericTypePack>(o);

                        writer.advance(o->location.begin);
                        writer.identifier(o->name.value);
                        if (genericTypePackCstNode)
                            maybeAdvanceAndWrite(genericTypePackCstNode->ellipsisPosition, "...");
                        else
                            writer.symbol("...");

                        if (o->defaultValue)
                        {
                            if (cstNode)
                                advance(genericTypePackCstNode->defaultEqualsPosition);
                            else
                                writer.maybeSpace(o->defaultValue->location.begin, 2);
                            writer.symbol("=");
                            visualizeTypePackAnnotation(*o->defaultValue, false);
                        }
                    }

                    if (cstNode)
                        maybeAdvanceAndWrite(cstNode->genericsClosePosition, ">");
                    else
                        writer.symbol(">");
                }
                if (cstNode)
                    maybeAdvanceAndWrite(cstNode->equalsPosition, "=");
                else
                {
                    writer.maybeSpace(a->type->location.begin, 2);
                    writer.symbol("=");
                }

                visualizeTypeAnnotation(*a->type);
                if (a->errorHint)
                    visualizeErrorHint(*a->errorHint, cstNode ? cstNode->errorHintPosition : Position::missing());
            }
        }
        else if (const auto& t = program.as<AstStatTypeFunction>())
        {
            if (writeTypes)
            {
                const auto cstNode = lookupCstNode<CstStatTypeFunction>(t);
                visualizeAttributesOf(t->attributes, nullptr);
                visualizeExportKeyword(t->exported, t->exportLocation);
                if (cstNode)
                    advance(cstNode->typeKeywordPosition);
                else
                    writer.space();
                writer.keyword("type");
                if (cstNode)
                    advance(cstNode->functionKeywordPosition);
                else
                    writer.space();
                writer.keyword("function");
                advance(t->nameLocation.begin);
                writer.identifier(t->name.value);
                visualizeFunctionBody(*t->body);
            }
        }
        else if (const auto& a = program.as<AstStatError>())
        {
            writer.symbol("(error-stat");

            for (size_t i = 0; i < a->expressions.size; i++)
            {
                writer.symbol(i == 0 ? ": " : ", ");
                visualize(*a->expressions.data[i]);
            }

            for (size_t i = 0; i < a->statements.size; i++)
            {
                writer.symbol(i == 0 && a->expressions.size == 0 ? ": " : ", ");
                visualize(*a->statements.data[i]);
            }

            writer.symbol(")");
        }
        else if (const auto& a = program.as<AstStatDeclareGlobal>(); a && declaredClassName == a->nameLocation)
        {
            // `declare class Name` already declared this global
        }
        else if (const auto& a = program.as<AstStatDeclareGlobal>())
        {
            writer.keyword("declare");
            writer.advance(a->nameLocation.begin);
            writer.identifier(a->name.value);

            if (a->type)
            {
                writer.symbol(":");
                visualizeTypeAnnotation(*a->type);
            }
        }
        else if (const auto& a = program.as<AstStatDeclareFunction>())
        {
            visualizeDeclareFunction(*a);
        }
        else if (const auto& a = program.as<AstStatDeclareExternType>())
        {
            visualizeDeclareExternType(*a);
        }
        else if (const auto& a = program.as<AstStatDeclareClass>())
        {
            visualizeDeclareClass(*a);
        }
        else if (const auto& c = program.as<AstStatClass>(); c && FFlag::LuwuClasses)
        {
            // Luwu Tags (rfcs/tags.md): a `with` body is written after its last tag
            if (c->tagStatement.isBody)
                return;

            visualizeAttributesOf(c->attributes, nullptr);

            // Luwu Tags (rfcs/tags.md): a tag after the first in `tag A, B` shares its keywords
            bool listed = c->tagStatement.continuesList;

            visualizeExportKeyword(c->exported && !listed, c->exportLocation);

            // With attributes the statement starts at them rather than at `class`, so advance to the
            // keyword instead of assuming we are already sitting on it.
            if (listed)
            {
                writer.symbol(",");
            }
            else
            {
                writer.advance(c->keywordLocation.begin);
                writer.keyword(c->kindName());
                // Luwu Declare Statements (rfcs/declare-statements.md): `class type Name` declares no value
                if (declaringClass && declaredClassName != c->name->location)
                    writer.keyword("type");
            }
            writer.advance(c->name->location.begin);
            writer.identifier(c->declaredName());

            if (writeTypes)
                visualizeClassGenerics(*c);

            // Luwu Classes (rfcs/classes): the primary constructor's parameter list has to be
            // reproduced even when it is empty -- `class Counter()` and `class Counter` differ, the
            // former having no default table constructor.
            if (const AstClassPrimaryConstructor* primaryConstructor = c->primaryConstructor)
            {
                visualizeClassQualifiers(primaryConstructor->qualifierLocation, primaryConstructor->visibility, std::nullopt);

                writer.advance(primaryConstructor->argLocation.begin);
                writer.symbol("(");

                CommaSeparatorInserter comma(writer);

                // the parser builds both parallel to `args`
                LUAU_ASSERT(primaryConstructor->argsDefaults.size == primaryConstructor->args.size);
                LUAU_ASSERT(primaryConstructor->argsQualifiers.size == primaryConstructor->args.size);

                for (size_t i = 0; i < primaryConstructor->args.size; ++i)
                {
                    AstLocal* arg = primaryConstructor->args.data[i];

                    comma();

                    const AstClassPrimaryConstructorParamQualifiers& qualifiers = primaryConstructor->argsQualifiers.data[i];
                    visualizeQualifiersAndAttributes(arg->attributes, qualifiers.qualifierLocation, qualifiers.visibility, qualifiers.constLocation);

                    advance(arg->location.begin);
                    writer.identifier(arg->name.value);

                    if (writeTypes && arg->annotation)
                    {
                        // `name = T` in a declared class: a parameter of type T that has a default
                        if (qualifiers.declaredDefaultLocation)
                        {
                            writer.advance(qualifiers.declaredDefaultLocation->begin);
                            writer.symbol("=");
                        }
                        else
                            writer.symbol(":");
                        visualizeTypeAnnotation(*arg->annotation);
                    }

                    if (AstExpr* defaultValue = primaryConstructor->argsDefaults.data[i])
                    {
                        writer.maybeSpace(defaultValue->location.begin, 2);
                        writer.symbol("=");
                        visualize(*defaultValue);
                    }
                }

                writer.symbol(")");
            }

            // Luwu Traits (rfcs/classes/traits.md): a class's `implements` list or a trait's `needs` list
            if (c->implementsLocation)
                visualizeClassTraitRefs(*c->implementsLocation, "implements", c->implements);
            if (c->needsLocation)
                visualizeClassTraitRefs(*c->needsLocation, "needs", c->needs);

            auto visualizeMember = [&](const AstClassMember& member)
            {
                visit(
                    overloaded{
                        [&](const AstClassProperty& prop)
                        {
                            visualizeExpectModifiers(prop);
                            visualizeQualifiersAndAttributes(prop.attributes, prop.qualifierLocation, prop.visibility, prop.constLocation, &prop);
                            // Luwu Traits (rfcs/classes/traits.md): `Animal.species = value`
                            if (prop.qualifiedTrait)
                            {
                                visualize(*prop.qualifiedTrait);
                                writer.symbol(".");
                            }
                            writer.advance(prop.nameLocation.begin);
                            writer.identifier(prop.name.value);
                            if (writeTypes && prop.ty)
                            {
                                // `name = T` in a declared class has no colon
                                const bool typedByDefault = !prop.typeColonLocation;
                                LUAU_ASSERT(!typedByDefault || (declaringClass && prop.equalsLocation));
                                const Location separator = typedByDefault ? *prop.equalsLocation : *prop.typeColonLocation;
                                writer.advance(separator.begin);
                                writer.symbol(typedByDefault ? "=" : ":");
                                visualizeTypeAnnotation(*prop.ty);
                            }
                            if (prop.defaultValue)
                            {
                                if (prop.equalsLocation)
                                    writer.advance(prop.equalsLocation->begin);
                                else
                                    writer.maybeSpace(prop.defaultValue->location.begin, 2);
                                writer.symbol("=");
                                visualize(*prop.defaultValue);
                            }
                        },
                        [&](const AstClassMethod& method)
                        {
                            // A method's attributes may be written on either side of the access
                            // specifier, so emit them in source order -- `advance`
                            // never moves backwards, and writing them in the wrong order would run
                            // them into the keyword.
                            auto visualizeMethodAttributes = [&]()
                            {
                                const CstExprFunction* cstNode = lookupCstNode<CstExprFunction>(method.function);
                                visualizeAttributesOf(method.function->attributes, cstNode ? &cstNode->attrLists : nullptr);
                            };

                            const bool attributesPrecedeQualifier = method.function->attributes.size > 0 && method.qualifierLocation &&
                                                                    method.function->attributes.data[0]->location.begin <
                                                                        method.qualifierLocation->begin;

                            if (!method.qualifierLocation || attributesPrecedeQualifier)
                                visualizeMethodAttributes();

                            visualizeExpectModifiers(method);

                            if (method.qualifierLocation)
                            {
                                visualizeClassQualifiers(method.qualifierLocation, method.visibility, std::nullopt);

                                if (!attributesPrecedeQualifier)
                                    visualizeMethodAttributes();
                            }

                            visualizePlacementAndFinal(method);
                            writer.advance(method.keywordLocation.begin);
                            writer.keyword("function");
                            // Luwu Traits (rfcs/classes/traits.md): `function Json.name`
                            if (method.qualifiedTrait)
                            {
                                visualize(*method.qualifiedTrait);
                                writer.symbol(".");
                            }
                            writer.advance(method.nameLocation.begin);
                            writer.identifier(method.functionName.value);
                            if (method.isOptional)
                                writer.symbol("?");
                            visualizeFunctionBody(*method.function);
                        }
                    },
                    member
                );
            };

            // Luwu Nested Declarations (rfcs/nested-declarations.md): a member type, class or trait in the body
            auto visualizeNested = [&](const AstClassNestedDeclaration& nested)
            {
                if (nested.classDecl && nested.classDecl->tagStatement.isBody)
                    return;

                visualizeClassQualifiers(nested.qualifierLocation, nested.visibility, std::nullopt);
                // Luwu Enums (rfcs/nested-declarations.md)
                if (nested.variantLocation || nested.associatedLocation)
                {
                    writer.advance(nested.variantLocation ? nested.variantLocation->begin : nested.associatedLocation->begin);
                    writer.keyword(nested.variantLocation ? "variant" : "associated");
                }
                visualizePlacementAndFinal(nested);
                if (nested.constLocation)
                {
                    writer.advance(nested.constLocation->begin);
                    writer.keyword("const");
                }

                // `own const Argument = class InvalidArgument`
                if (nested.classDecl && nested.classDecl->memberNameLocation && nested.classDecl->equalsLocation)
                {
                    writer.advance(nested.classDecl->memberNameLocation->begin);
                    writer.identifier(nested.classDecl->memberName());
                    writer.advance(nested.classDecl->equalsLocation->begin);
                    writer.symbol("=");
                }

                if (nested.typeAlias)
                    visualize(*nested.typeAlias);
                else
                    visualize(*nested.classDecl);
            };

            // the members and the nested declarations, in source order
            const AstStatClass* body = c->tagStatement.body ? c->tagStatement.body : c;
            if (body != c)
            {
                writer.advance(body->keywordLocation.begin);
                writer.keyword("with");
            }

            const AstClassNestedDeclaration* nested = body->nestedDeclarations.begin();
            for (const auto& member : body->members)
            {
                const AstClassProperty* prop = member.get_if<AstClassProperty>();
                Position memberStart = prop ? prop->nameLocation.begin : member.get_if<AstClassMethod>()->keywordLocation.begin;

                for (; nested != body->nestedDeclarations.end() && nested->location().begin < memberStart; ++nested)
                    visualizeNested(*nested);

                visualizeMember(member);
            }

            for (; nested != body->nestedDeclarations.end(); ++nested)
                visualizeNested(*nested);

            // Luwu Tags (rfcs/tags.md): a tag without a `with` body has no `end`
            bool hasBody = body != c || !c->isTag();

            // Luwu Nested Declarations (rfcs/nested-declarations.md): a nested class's `end` is indented with the class
            if (hasBody && c->outerClass && body->hasEnd)
            {
                advance(Position{body->location.end.line, body->location.end.column - 3});
                writer.keyword("end");
                return;
            }

            // Luwu Declare Statements (rfcs/declare-statements.md): write a declared class's `end` at its source column
            if (hasBody && declaringClass)
                writeEnd(c->location);
            else if (hasBody)
            {
                writer.newline();
                writer.keyword("end");
                writer.newline();
            }
        }
        else
        {
            LUAU_ASSERT(!"Unknown AstStat");
        }

        if (program.hasSemicolon)
        {
            advanceBefore(program.location.end, 1);
            writer.symbol(";");
        }
    }

    // Luwu Classes (rfcs/classes): the access specifier and `const` modifier of a class member, a
    // primary constructor parameter or the primary constructor itself, each written only if the source had it.
    void visualizeClassQualifiers(
        const std::optional<Location>& qualifierLocation,
        AstClassMemberVisibility visibility,
        const std::optional<Location>& constLocation
    )
    {
        if (qualifierLocation)
        {
            writer.advance(qualifierLocation->begin);
            writer.keyword(visibility == AstClassMemberVisibility::Private ? "private" : "public");
        }

        if (constLocation)
        {
            writer.advance(constLocation->begin);
            writer.keyword("const");
        }
    }

    // Luwu Classes (rfcs/classes): a field's or a primary constructor parameter's attributes, access
    // specifier and `const` modifier. Attributes may be written on either side of the specifier, and
    // `advance` never moves backwards, so everything is emitted in source order.
    void visualizeQualifiersAndAttributes(
        const AstArray<AstAttr*>& attributes,
        const std::optional<Location>& qualifierLocation,
        AstClassMemberVisibility visibility,
        const std::optional<Location>& constLocation,
        const AstClassMemberModifiers* modifiers = nullptr
    )
    {
        size_t next = 0;

        auto visualizeAttributesBefore = [&](std::optional<Position> end)
        {
            size_t first = next;
            while (next < attributes.size && (!end || attributes.data[next]->location.begin < *end))
                next++;

            if (next == first)
                return;

            visualizeAttributesOf(AstArray<AstAttr*>{attributes.data + first, next - first}, nullptr);
        };

        if (qualifierLocation)
        {
            visualizeAttributesBefore(qualifierLocation->begin);
            writer.advance(qualifierLocation->begin);
            writer.keyword(visibility == AstClassMemberVisibility::Private ? "private" : "public");
        }

        if (modifiers)
            visualizePlacementAndFinal(*modifiers);

        if (constLocation)
        {
            visualizeAttributesBefore(constLocation->begin);
            writer.advance(constLocation->begin);
            writer.keyword("const");
        }

        visualizeAttributesBefore(std::nullopt);
    }

    // Luwu Traits (rfcs/classes/traits.md): `expect` and `class to implement` or `trait to implement`
    void visualizeExpectModifiers(const AstClassMemberModifiers& modifiers)
    {
        if (modifiers.expectLocation)
        {
            writer.advance(modifiers.expectLocation->begin);
            writer.keyword("expect");
        }

        if (modifiers.expectTargetLocation)
        {
            writer.advance(modifiers.expectTargetLocation->begin);
            writer.keyword(modifiers.expectTarget == AstClassExpectTarget::Trait ? "trait" : "class");
            writer.keyword("to");
            writer.keyword("implement");
        }
    }

    // Luwu Traits (rfcs/classes/traits.md): the modifiers a member has between its access specifier and `const`.
    // This prints the words where they're written, which Placement's toString doesn't know
    void visualizePlacementAndFinal(const AstClassMemberModifiers& modifiers)
    {
        if (modifiers.scopedLocation)
        {
            writer.advance(modifiers.scopedLocation->begin);
            writer.keyword("scoped");
        }

        if (const AstClassInheritPattern* pattern = modifiers.inheritPattern)
        {
            writer.advance(pattern->location.begin);
            writer.keyword("inherit");
            if (pattern->openParenLocation)
            {
                writer.advance(pattern->openParenLocation->begin);
                writer.symbol("(");
            }

            for (const AstClassInheritWordAt& word : pattern->words)
            {
                if (word.ampersandLocation)
                {
                    writer.advance(word.ampersandLocation->begin);
                    writer.symbol("&");
                }
                writer.advance(word.location.begin);
                writer.identifier(toString(word.word));
            }

            if (pattern->closeParenLocation)
            {
                writer.advance(pattern->closeParenLocation->begin);
                writer.symbol(")");
            }
        }
        else if (modifiers.placementLocation)
        {
            writer.advance(modifiers.placementLocation->begin);
            writer.keyword(toString(modifiers.placementKeyword));
        }

        if (modifiers.finalLocation)
        {
            writer.advance(modifiers.finalLocation->begin);
            writer.keyword("final");
        }
    }

    // Luwu Traits (rfcs/classes/traits.md): `implements A, m.B<X>, C(args)` or `needs A`
    void visualizeClassTraitRefs(const Location& keywordLocation, const char* keyword, const AstArray<AstClassTraitRef>& refs)
    {
        writer.advance(keywordLocation.begin);
        writer.keyword(keyword);

        CommaSeparatorInserter comma(writer);
        for (const AstClassTraitRef& ref : refs)
        {
            // Luwu Enums (rfcs/nested-declarations.md): a variant's entry for its trait isn't written
            // Luwu Tags (rfcs/tags.md): neither is a tag's entry for its `with` body
            if (ref.isVariantOf || ref.isTagBody)
                continue;

            comma();
            visualize(*ref.trait);

            if (writeTypes && ref.typeArguments.size > 0)
            {
                CommaSeparatorInserter typeComma(writer);
                writer.symbol("<");
                for (const AstTypeOrPack& argument : ref.typeArguments)
                {
                    typeComma();
                    if (argument.type)
                        visualizeTypeAnnotation(*argument.type);
                    else
                        visualizeTypePackAnnotation(*argument.typePack, false);
                }
                writer.symbol(">");
            }

            if (ref.hasArgs)
            {
                writer.advance(ref.argsLocation.begin);
                writer.symbol("(");
                CommaSeparatorInserter argComma(writer);
                for (AstExpr* arg : ref.args)
                {
                    argComma();
                    visualize(*arg);
                }
                writer.symbol(")");
            }
        }
    }

    // Luwu Classes (rfcs/classes): `class Box<T, U = string, V...>`. Classes carry no CST node of
    // their own, so the brackets and commas are written where they fall; each generic still advances to
    // its own location.
    void visualizeClassGenerics(const AstStatClass& c)
    {
        visualizeGenericsWithDefaults(c.generics, c.genericPacks);
    }

    // The generic parameter list of a class, an extern type or a declared function
    void visualizeGenericsWithDefaults(const AstArray<AstGenericType*>& generics, const AstArray<AstGenericTypePack*>& genericPacks)
    {
        if (generics.size == 0 && genericPacks.size == 0)
            return;

        writer.symbol("<");
        CommaSeparatorInserter comma(writer);

        for (AstGenericType* generic : generics)
        {
            comma();

            writer.advance(generic->location.begin);
            writer.identifier(generic->name.value);

            if (generic->defaultValue)
            {
                const CstGenericType* cstNode = lookupCstNode<CstGenericType>(generic);
                if (cstNode && cstNode->defaultEqualsPosition.hasValue())
                    advance(cstNode->defaultEqualsPosition);
                else
                    writer.maybeSpace(generic->defaultValue->location.begin, 2);

                writer.symbol("=");
                visualizeTypeAnnotation(*generic->defaultValue);
            }
        }

        for (AstGenericTypePack* genericPack : genericPacks)
        {
            comma();

            const CstGenericTypePack* cstNode = lookupCstNode<CstGenericTypePack>(genericPack);

            writer.advance(genericPack->location.begin);
            writer.identifier(genericPack->name.value);
            if (cstNode)
                maybeAdvanceAndWrite(cstNode->ellipsisPosition, "...");
            else
                writer.symbol("...");

            if (genericPack->defaultValue)
            {
                if (cstNode && cstNode->defaultEqualsPosition.hasValue())
                    advance(cstNode->defaultEqualsPosition);
                else
                    writer.maybeSpace(genericPack->defaultValue->location.begin, 2);

                writer.symbol("=");
                visualizeTypePackAnnotation(*genericPack->defaultValue, false);
            }
        }

        writer.symbol(">");
    }

    void visualizeFunctionBody(AstExprFunction& func)
    {
        const auto cstNode = lookupCstNode<CstExprFunction>(&func);

        if (func.generics.size > 0 || func.genericPacks.size > 0)
        {
            CommaSeparatorInserter comma(writer, cstNode ? cstNode->genericsCommaPositions.begin() : nullptr);

            if (cstNode)
                maybeAdvanceAndWrite(cstNode->openGenericsPosition, "<");
            else
                writer.symbol("<");

            for (const auto& o : func.generics)
            {
                comma();

                writer.advance(o->location.begin);
                writer.identifier(o->name.value);
            }

            for (const auto& o : func.genericPacks)
            {
                comma();

                writer.advance(o->location.begin);
                writer.identifier(o->name.value);
                if (const auto* genericTypePackCstNode = lookupCstNode<CstGenericTypePack>(o))
                    advance(genericTypePackCstNode->ellipsisPosition);
                writer.symbol("...");
            }

            if (cstNode)
                maybeAdvanceAndWrite(cstNode->closeGenericsPosition, ">");
            else
                writer.symbol(">");
        }

        if (func.argLocation)
            advance(func.argLocation->begin);
        writer.symbol("(");
        CommaSeparatorInserter comma(writer, cstNode ? cstNode->argsCommaPositions.begin() : nullptr);

        for (size_t i = 0; i < func.args.size; ++i)
        {
            AstLocal* local = func.args.data[i];

            comma();

            visualizeAttributesOf(local->attributes, nullptr);

            advance(local->location.begin);
            writer.identifier(local->name.value);
            if (writeTypes && local->annotation)
            {
                if (cstNode)
                {
                    LUAU_ASSERT(cstNode->argsAnnotationColonPositions.size > i);
                    maybeAdvanceAndWrite(cstNode->argsAnnotationColonPositions.data[i], ":");
                }
                else
                    writer.symbol(":");

                visualizeTypeAnnotation(*local->annotation);
            }

            if (FFlag::LuwuDefaultArguments)
            {
                if (AstExpr* defaultValue = func.argsDefaults.data[i])
                {
                    writer.maybeSpace(defaultValue->location.begin, 2);
                    writer.symbol("=");
                    visualize(*defaultValue);
                }
            }
        }

        if (func.vararg)
        {
            comma();
            advance(func.varargLocation.begin);
            writer.symbol("...");

            if (func.varargAnnotation)
            {
                if (cstNode)
                    maybeAdvanceAndWrite(cstNode->varargAnnotationColonPosition, ":");
                else
                    writer.symbol(":");

                visualizeTypePackAnnotation(*func.varargAnnotation, true);
            }
        }

        if (func.argLocation)
            advanceBefore(func.argLocation->end, 1);
        writer.symbol(")");

        if (writeTypes && (func.returnAnnotation != nullptr || func.errorHint != nullptr))
        {
            if (cstNode)
                maybeAdvanceAndWrite(cstNode->returnSpecifierPosition, ":");
            else
                writer.symbol(":");

            if (!cstNode)
                writer.space();

            if (func.returnAnnotation)
                visualizeTypePackAnnotation(*func.returnAnnotation, false, false, true);

            if (func.errorHint)
                visualizeErrorHint(*func.errorHint, cstNode ? cstNode->errorHintPosition : Position::missing());
        }

        // a declared class's method is a signature
        if (declaringClass)
            return;

        visualizeBlock(*func.body);
        advance(func.body->location.end);
        writer.keyword("end");
    }

    // Luwu Declare Statements (rfcs/declare-statements.md): a declaration's types are its source, so they are written
    // whether or not the caller asked for types

    // The `(a: T, ...: U): R` of a declared function or extern type method. `end` is where the declaration ends.
    void visualizeDeclaredSignature(
        const AstTypeList& params,
        const AstArray<AstArgumentName>& paramNames,
        AstTypePack& retTypes,
        const Position& end,
        bool isMethod
    )
    {
        writer.symbol("(");
        CommaSeparatorInserter comma(writer);

        // the parser leaves `self` out of a method's parameters
        if (isMethod)
        {
            comma();
            writer.identifier("self");
        }

        LUAU_ASSERT(params.types.size == paramNames.size);
        for (size_t i = 0; i < params.types.size; ++i)
        {
            comma();
            writer.advance(paramNames.data[i].second.begin);
            writer.identifier(paramNames.data[i].first.value);
            writer.symbol(":");
            visualizeTypeAnnotation(*params.types.data[i]);
        }

        if (params.tailType)
        {
            comma();
            // the type starts five columns after the `...` of `...: T`
            advanceBefore(params.tailType->location.begin, 5);
            writer.symbol("...");
            writer.symbol(":");
            visualizeTypePackAnnotation(*params.tailType, true);
        }

        writer.symbol(")");

        // an omitted return type is an empty pack placed at the token after the declaration
        if (retTypes.location.begin < end)
        {
            writer.symbol(":");
            writer.space();
            visualizeTypePackAnnotation(retTypes, false, false, true);
        }
    }

    void visualizeDeclareFunction(AstStatDeclareFunction& declaration)
    {
        const bool outerWriteTypes = std::exchange(writeTypes, true);

        visualizeAttributesOf(declaration.attributes, nullptr);
        writer.advance(declaration.declareLocation.begin);
        writer.keyword("declare");
        writer.advance(declaration.functionLocation.begin);
        writer.keyword("function");
        writer.advance(declaration.nameLocation.begin);
        writer.identifier(declaration.name.value);
        visualizeGenericsWithDefaults(declaration.generics, declaration.genericPacks);

        // `AstStatDeclareFunction` keeps the names apart from the types
        visualizeDeclaredSignature(declaration.params, declaration.paramNames, *declaration.retTypes, declaration.location.end, false);

        writeTypes = outerWriteTypes;
    }

    void visualizeDeclaredMethod(const AstDeclaredExternTypeProperty& method)
    {
        // a method the parser rejected has an error type in place of its signature
        const AstTypeFunction* signature = method.ty->as<AstTypeFunction>();
        if (!signature)
            return;

        visualizeAttributesOf(signature->attributes, nullptr);
        writer.advance(method.location.begin);
        writer.keyword("function");
        writer.advance(method.nameLocation.begin);
        writer.identifier(method.name.value);
        visualizeGenericsWithDefaults(signature->generics, signature->genericPacks);

        std::vector<AstArgumentName> names;
        for (const std::optional<AstArgumentName>& name : signature->argNames)
        {
            LUAU_ASSERT(name);
            names.push_back(*name);
        }

        visualizeDeclaredSignature(
            signature->argTypes, AstArray<AstArgumentName>{names.data(), names.size()}, *signature->returnTypes, method.location.end, true
        );
    }

    void visualizeDeclaredProperty(const AstDeclaredExternTypeProperty& prop)
    {
        // a name the lexer can't read back was written `["name"]`
        const bool quoted = prop.location.begin != prop.nameLocation.begin;

        if (prop.access != AstTableAccess::ReadWrite)
        {
            advanceBefore(prop.location.begin, prop.access == AstTableAccess::Read ? 5 : 6);
            writer.keyword(prop.access == AstTableAccess::Read ? "read" : "write");
        }

        writer.advance(prop.location.begin);

        if (quoted)
        {
            writer.symbol("[");
            writer.string(prop.name.value);
            writer.symbol("]");
        }
        else
            writer.identifier(prop.name.value);

        writer.symbol(":");
        visualizeTypeAnnotation(*prop.ty);
    }

    void visualizeDeclaredIndexer(const AstTableIndexer& indexer)
    {
        visualizeAttributesOf(indexer.attributes, nullptr);

        if (indexer.accessLocation)
        {
            writer.advance(indexer.accessLocation->begin);
            writer.keyword(indexer.access == AstTableAccess::Read ? "read" : "write");
        }

        writer.advance(indexer.location.begin);
        writer.symbol("[");
        visualizeTypeAnnotation(*indexer.indexType);
        writer.symbol("]");
        writer.symbol(":");
        visualizeTypeAnnotation(*indexer.resultType);
    }

    void visualizeDeclareExternType(AstStatDeclareExternType& declaration)
    {
        const bool outerWriteTypes = std::exchange(writeTypes, true);

        if (declaration.exportLocation)
        {
            writer.advance(declaration.exportLocation->begin);
            writer.keyword("export");
        }

        writer.advance(declaration.declareLocation.begin);
        writer.keyword("declare");
        writer.keyword("extern");
        writer.advance(declaration.classLocation.begin);
        writer.keyword("type");
        writer.advance(declaration.nameLocation.begin);
        writer.identifier(declaration.name.value);
        visualizeGenericsWithDefaults(declaration.generics, declaration.genericPacks);

        if (declaration.extendsLocation)
        {
            writer.advance(declaration.extendsLocation->begin);
            writer.keyword("extends");
            if (declaration.superNameLocation)
                writer.advance(declaration.superNameLocation->begin);
            writer.identifier(declaration.superName->value);
        }

        if (declaration.withLocation)
        {
            writer.advance(declaration.withLocation->begin);
            writer.keyword("with");
        }

        const AstTableIndexer* indexer = declaration.indexer;

        for (const AstDeclaredExternTypeProperty& prop : declaration.props)
        {
            if (indexer && indexer->location.begin < prop.location.begin)
            {
                visualizeDeclaredIndexer(*indexer);
                indexer = nullptr;
            }

            if (prop.isMethod)
                visualizeDeclaredMethod(prop);
            else
                visualizeDeclaredProperty(prop);
        }

        if (indexer)
            visualizeDeclaredIndexer(*indexer);

        writeEnd(declaration.location);

        writeTypes = outerWriteTypes;
    }

    void visualizeDeclareClass(AstStatDeclareClass& declaration)
    {
        const bool outerWriteTypes = std::exchange(writeTypes, true);
        const bool outerDeclaringClass = std::exchange(declaringClass, true);

        if (declaration.declareLocation)
        {
            writer.advance(declaration.declareLocation->begin);
            writer.keyword("declare");
            declaredClassName = declaration.shape->name->location;
        }

        visualize(*declaration.shape);

        declaringClass = outerDeclaringClass;
        writeTypes = outerWriteTypes;
    }

    void visualizeBlock(AstStatBlock& block)
    {
        for (const auto& s : block.body)
            visualize(*s);
        writer.advance(block.location.end);
    }

    void visualizeBlock(AstStat& stat)
    {
        if (AstStatBlock* block = stat.as<AstStatBlock>())
            visualizeBlock(*block);
        else
            LUAU_ASSERT(!"visualizeBlock was expecting an AstStatBlock");
    }

    // Luwu Destructuring (rfcs/destructuring.md): a `for ... in` loop's variables. A destructured one prints its pattern.
    void visualizeLoopVars(const AstStatForIn& loop, const CstStatForIn* cstNode)
    {
        CommaSeparatorInserter varComma(writer, cstNode ? cstNode->varsCommaPositions.begin() : nullptr);
        for (size_t i = 0; i < loop.vars.size; i++)
        {
            varComma();

            if (loop.destructure.size > i && loop.destructure.data[i])
            {
                visualizeDestructuring(*loop.destructure.data[i]);
                continue;
            }

            bool hasColon = cstNode && cstNode->varsAnnotationColonPositions.size > i;
            visualize(*loop.vars.data[i], hasColon ? cstNode->varsAnnotationColonPositions.data[i] : Position::missing());
        }
    }

    // Luwu If Local (rfcs/control-flow/if-local.md): prints a loop's `when` chain, if its body holds one (AstStatFor::whenGuard),
    // and returns the block as written. Destructured fields at the start of the body print with the loop's bindings, and
    // print nothing themselves.
    AstStatBlock* visualizeLoopWhen(AstStatBlock& body, AstStatIf* guard)
    {
        if (!guard)
            return &body;

        // a single plain `when` is stored as an ordinary condition, and its `when` is the if's keyword
        if (guard->clauses.size == 0)
        {
            advance(guard->ifLocation.begin);
            writer.keyword("when");
        }

        visualizeIfCondition(*guard->condition, guard->clauses);
        return guard->thenbody;
    }

    // Luwu try expressions: `try const target = e`, from the declaration that binds the target to the value of the result
    void visualizeTryBinding(const AstExprTry& tried, const AstMatchArm& then)
    {
        AstStatLocal* declaration = then.clauses.data[1].declaration;
        LUAU_ASSERT(declaration);

        writer.keyword("try");
        advance(then.keywordLocation.begin);
        writer.keyword(declaration->isConst ? "const" : "local");
        if (declaration->destructure)
            visualizeDestructuring(*declaration->destructure);
        else
            visualize(*declaration->vars.data[0], Position{0, 0});
        if (declaration->equalsSignLocation)
            advance(declaration->equalsSignLocation->begin);
        writer.symbol("=");
        visualize(*tried.expr);
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `match value` or `match const name = value`
    // Luwu try expressions: `try e` or `try const name = e`
    void visualizeMatchSubject(const AstMatchSubject& subject, const AstArray<AstMatchArm>& arms)
    {
        if (subject.tried)
        {
            if (arms.size > 0 && arms.data[0].kind == AstMatchArm::TryThen)
                visualizeTryBinding(*subject.tried, arms.data[0]);
            else
                visualize(*subject.value);
            return;
        }

        writer.keyword("match");

        AstStatLocal* declaration = subject.declaration;
        bool named = declaration && declaration->keywordLocation.has_value();
        if (!named)
        {
            visualize(*subject.value);
            return;
        }

        writer.keyword(declaration->vars.data[0]->isConst ? "const" : "local");
        writer.identifier(declaration->vars.data[0]->name.value);
        writer.symbol("=");
        visualize(*subject.value);
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): one alternative of a pattern, as written
    void visualizePatternAlternative(const AstPatternAlternative& alternative)
    {
        advance(alternative.location.begin);
        if (alternative.kind == AstPatternAlternative::Tag)
            writer.identifier(alternative.tag.value);
        else if (alternative.operand)
            visualize(*alternative.operand);

        // Luwu Destructuring (rfcs/destructuring.md): what the alternative binds, `.(a, b)` for a bundle
        if (alternative.fields)
        {
            bool dot = alternative.kind == AstPatternAlternative::Bundle || alternative.dotted;
            visualizeDestructureFields(*alternative.fields, dot, alternative.openEnded, alternative.rest);
        }
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): an arm up to its value or block, as written:
    // `case [name] [pattern] [when ...] then`, `when ... then` or `else`
    // Luwu try expressions: `catch [name] [pattern] [when ...] then`, or `[when ...] then` after `try const x = e`
    void visualizeMatchArmHead(const AstMatchArm& arm)
    {
        if (arm.kind == AstMatchArm::TryThen)
        {
            visualizeClauses(arm.clauses, arm.headClauses);
            // the arms can follow the value directly in a statement
            if (arm.thenLocation)
            {
                advance(arm.thenLocation->begin);
                writer.keyword("then");
            }
            return;
        }

        advance(arm.keywordLocation.begin);
        if (arm.kind == AstMatchArm::Else || arm.kind == AstMatchArm::TryElse)
        {
            writer.keyword("else");
            return;
        }

        if (arm.kind == AstMatchArm::Case || arm.kind == AstMatchArm::Catch)
            visualizeCaseBinding(arm);

        if (arm.clauses.size == 0)
        {
            if (arm.kind == AstMatchArm::When)
                writer.keyword("when");
            visualize(*arm.condition);
        }
        else
        {
            visualizeIfCondition(*arm.condition, arm.clauses);
        }

        if (arm.thenLocation)
            advance(arm.thenLocation->begin);
        writer.keyword("then");
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `case` or `catch` and the name after it, if any
    void visualizeCaseBinding(const AstMatchArm& arm)
    {
        writer.keyword(arm.kind == AstMatchArm::Catch ? "catch" : "case");

        std::optional<Location> placeholder = arm.unneededPlaceholder();
        if (placeholder && withoutPlaceholders)
            skipPlaceholder(*placeholder, arm.pattern()->location.begin);
        else if (arm.binding)
        {
            if (arm.binding->hasPatternKeyword)
            {
                writer.keyword(arm.binding->isConst ? "const" : "local");
                advance(arm.binding->location.begin);
            }
            writer.identifier(arm.binding->name.value);
        }
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): leaves out a `_` and the space after it, up to `next`.
    // The space before it stays, so the `is` after it isn't run into what comes before.
    void skipPlaceholder(const Location& placeholder, const Position& next)
    {
        advance(placeholder.begin);
        writer.skipTo(next);
    }

    // Luwu If Local (rfcs/control-flow/if-local.md): a `when` chain prints clause by clause. A binding prints through its
    // declaration, which also prints a destructuring pattern back as written.
    void visualizeIfCondition(AstExpr& condition, const AstArray<AstIfClause>& clauses)
    {
        if (clauses.size == 0)
        {
            visualize(condition);
            return;
        }

        visualizeClauses(clauses, /* first= */ 0);
    }

    void visualizeClauses(const AstArray<AstIfClause>& clauses, size_t first)
    {
        for (size_t i = first; i < clauses.size; ++i)
        {
            const AstIfClause& clause = clauses.data[i];
            // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): what a pattern made isn't written
            if (clause.fromPattern)
                continue;

            if (clause.declaration && clause.declaration->destructuredFrom)
                continue;

            if (clause.whenLocation)
            {
                advance(clause.whenLocation->begin);
                writer.keyword("when");
            }

            if (clause.declaration)
                visualize(static_cast<AstStat&>(*clause.declaration));
            else
                visualize(*clause.expr);
        }
    }

    // Luwu Destructuring (rfcs/destructuring.md): `[export] type .{A, B as C} = module`, from the source form the parser
    // kept on the first alias.
    void visualizeTypeDestructuring(const AstStatTypeAlias& first)
    {
        const AstTypeDestructure& pattern = *first.destructure;

        if (first.exported)
            writer.keyword("export");

        advance(first.typeLocation.begin);
        writer.keyword("type");

        advance(pattern.location.begin);
        writer.symbol(".");
        writer.symbol("{");

        CommaSeparatorInserter comma(writer, nullptr);
        for (const AstTypeDestructureField& field : pattern.fields)
        {
            const AstTypeReference* reference = field.alias->destructuredReference();
            LUAU_ASSERT(reference);

            comma();
            advance(reference->nameLocation.begin);
            writer.identifier(reference->name.value);

            if (field.asLocation)
            {
                advance(field.asLocation->begin);
                writer.keyword("as");
                advance(field.alias->nameLocation.begin);
                writer.identifier(field.alias->name.value);
            }
        }

        if (pattern.closed)
        {
            advanceBefore(pattern.location.end, 1);
            writer.symbol("}");
        }

        if (!pattern.equalsLocation)
            return;

        advance(pattern.equalsLocation->begin);
        writer.symbol("=");

        if (pattern.module != kParseNameError)
        {
            advance(pattern.moduleLocation.begin);
            writer.identifier(pattern.module.value);
        }
    }

    void visualizeElseIf(AstStatIf& elseif)
    {
        visualizeIfCondition(*elseif.condition, elseif.clauses);
        if (elseif.thenLocation)
            advance(elseif.thenLocation->begin);
        writer.keyword("then");
        visualizeBlock(*elseif.thenbody);

        if (elseif.elsebody == nullptr)
        {
            advance(elseif.thenbody->location.end);
            writer.keyword("end");
        }
        else if (auto elseifelseif = elseif.elsebody->as<AstStatIf>())
        {
            if (elseif.elseLocation)
                advance(elseif.elseLocation->begin);
            writer.keyword("elseif");
            visualizeElseIf(*elseifelseif);
        }
        else
        {
            if (elseif.elseLocation)
                advance(elseif.elseLocation->begin);
            writer.keyword("else");

            visualizeBlock(*elseif.elsebody);
            advance(elseif.elsebody->location.end);
            writer.keyword("end");
        }
    }

    void visualizeElseIfExpr(AstExprIfElse& elseif)
    {
        const auto cstNode = lookupCstNode<CstExprIfElse>(&elseif);

        visualizeIfCondition(*elseif.condition, elseif.clauses);
        if (cstNode)
            maybeAdvanceAndWrite(cstNode->thenPosition, "then");
        else
            writer.keyword("then");

        visualize(*elseif.trueExpr);

        if (elseif.falseExpr)
        {
            if (cstNode)
                advance(cstNode->elsePosition);
            if (auto elseifelseif = elseif.falseExpr->as<AstExprIfElse>(); elseifelseif && (!cstNode || cstNode->isElseIf))
            {
                writer.keyword("elseif");
                visualizeElseIfExpr(*elseifelseif);
            }
            else
            {
                writer.keyword("else");
                visualize(*elseif.falseExpr);
            }
        }
    }

    // Prints the `export` of a type or class. Attributes can put it on a later line than the statement's start.
    void visualizeExportKeyword(bool exported, const std::optional<Location>& exportLocation)
    {
        if (!exported)
            return;

        if (exportLocation)
            advance(exportLocation->begin);
        writer.keyword("export");
    }

    void visualizeAttribute(AstAttr& attribute)
    {
        // Luwu Attributes (rfcs/attributes-for-types-variables-fields-classes.md): a `--@[...]` comment is dropped
        // like every other comment
        if (attribute.comment)
            return;

        advance(attribute.location.begin);
        if (FFlag::LuauCstAttr)
        {
            if (const CstAttr* cstNode = lookupCstNode<CstAttr>(&attribute))
            {
                if (cstNode->hasAt)
                    writer.symbol("@");
                writer.identifier(attribute.name.value);

                // Luwu Attributes (rfcs/attributes-for-types-variables-fields-classes.md): arguments written
                // after a bare `@name`, which the parser reports but keeps.
                for (AstExpr* arg : attribute.args)
                    visualize(*arg);
            }
            else if (const CstParametrizedAttr* cstParamNode = lookupCstNode<CstParametrizedAttr>(&attribute))
            {
                writer.identifier(attribute.name.value);

                maybeAdvanceAndWrite(cstParamNode->openParenPosition, "(");

                const size_t commaPositionSize = cstParamNode->argsCommaPositions.size;

                for (size_t i = 0; i < attribute.args.size; ++i)
                {
                    visualize(*attribute.args.data[i]);
                    if (i < commaPositionSize)
                        maybeAdvanceAndWrite(cstParamNode->argsCommaPositions.data[i], ",");
                }

                maybeAdvanceAndWrite(cstParamNode->closeParenPosition, ")");
            }
            else
            {
                writer.symbol("@");
                writer.identifier(attribute.name.value);
            }
        }
        else
        {
            writer.symbol("@");
            writer.identifier(attribute.name.value);
        }
    }

    // Luwu Attributes (rfcs/attributes-for-types-variables-fields-classes.md): prints the attributes of any
    // position, under either setting of LuauCstAttr. `attrLists` is the position's own record of its `@[...]`
    // lists, for a position that keeps one.
    void visualizeAttributesOf(const AstArray<AstAttr*>& attributes, const AstArray<CstAttrList*>* attrLists)
    {
        if (FFlag::LuauCstAttr)
            visualizeAttributes(attributes, attrLists);
        else
        {
            for (const auto& attribute : attributes)
                visualizeAttribute(*attribute);
        }
    }

    // Luwu Attributes (rfcs/attributes-for-types-variables-fields-classes.md): the attributes of a node that starts at
    // them, up to its `keyword`
    void visualizeAttributesBefore(const AstArray<AstAttr*>& attributes, const Location& keyword)
    {
        if (attributes.size == 0)
            return;

        visualizeAttributesOf(attributes, nullptr);
        advance(keyword.begin);
    }

    void visualizeAttributes(const AstArray<AstAttr*>& attributes, const AstArray<CstAttrList*>* attrLists)
    {
        LUAU_ASSERT(FFlag::LuauCstAttr);

        // Luwu Attributes (rfcs/attributes-for-types-variables-fields-classes.md): a position that keeps no list
        // of its own finds each `@[...]` through the attribute that opens it. Without CST there are no lists to
        // find, and every attribute prints with its own `@`.
        if (attrLists == nullptr)
        {
            std::vector<CstAttrList*> openedLists;
            for (AstAttr* attribute : attributes)
            {
                if (const CstAttr* cstAttr = lookupCstNode<CstAttr>(attribute); cstAttr && cstAttr->openedList)
                    openedLists.push_back(cstAttr->openedList);
                else if (const CstParametrizedAttr* cstParam = lookupCstNode<CstParametrizedAttr>(attribute); cstParam && cstParam->openedList)
                    openedLists.push_back(cstParam->openedList);
            }

            AstArray<CstAttrList*> anchored{openedLists.data(), openedLists.size()};
            visualizeAttributes(attributes, &anchored);
            return;
        }

        auto currentAttribute = attributes.begin();
        auto currentAttrList = attrLists->begin();

        const auto attributesEnd = attributes.end();
        const auto attrListsEnd = attrLists->end();

        while (currentAttribute != attributesEnd || currentAttrList != attrListsEnd)
        {
            if (currentAttrList == attrListsEnd || (*currentAttribute)->location.begin < (*currentAttrList)->atBracketPosition)
            {
                visualizeAttribute(**currentAttribute);
                ++currentAttribute;
            }
            else
            {
                const CstAttrList* cstAttrList = *currentAttrList;
                // Start of attribute list
                advance(cstAttrList->atBracketPosition);
                writer.symbol("@[");

                for (const Position& commaPosition : cstAttrList->commaPositions)
                {
                    LUAU_ASSERT(currentAttribute != attributesEnd);
                    LUAU_ASSERT((*currentAttribute)->location.begin < commaPosition);

                    visualizeAttribute(**currentAttribute);
                    ++currentAttribute;

                    advance(commaPosition);
                    writer.symbol(",");
                }

                LUAU_ASSERT(currentAttribute != attributesEnd);
                visualizeAttribute(**currentAttribute);
                ++currentAttribute;

                maybeAdvanceAndWrite(cstAttrList->closeBracketPosition, "]");

                ++currentAttrList;
            }
        }
    }

    // Luwu try expressions: `! E` after a return type
    void visualizeErrorHint(AstType& errorHint, const Position& bangPosition)
    {
        if (bangPosition.hasValue())
            advance(bangPosition);
        else
            writer.space();
        writer.symbol("!");
        if (!bangPosition.hasValue())
            writer.space();
        visualizeTypeAnnotation(errorHint);
    }

    void visualizeTypeAnnotation(AstType& typeAnnotation)
    {
        advance(typeAnnotation.location.begin);
        if (const auto& a = typeAnnotation.as<AstTypeReference>(); a && a->fromDotPositional)
        {
            // Luwu bundles: `.(A, B)` names its class nowhere in the source
            const auto cstNode = lookupCstNode<CstTypeReference>(a);
            CommaSeparatorInserter comma(writer, cstNode ? cstNode->parametersCommaPositions.begin() : nullptr);

            writer.symbol(".");
            if (cstNode)
                advance(cstNode->openParametersPosition);
            writer.symbol("(");
            for (auto o : a->parameters)
            {
                comma();
                if (o.type)
                    visualizeTypeAnnotation(*o.type);
                else if (o.typePack)
                    visualizeTypePackAnnotation(*o.typePack, false);
            }

            if (cstNode)
                maybeAdvanceAndWrite(cstNode->closeParametersPosition, ")");
            else
                writer.symbol(")");
        }
        else if (const auto& a = typeAnnotation.as<AstTypeReference>())
        {
            const auto cstNode = lookupCstNode<CstTypeReference>(a);

            auto visualizeParameters = [&](const AstArray<AstTypeOrPack>& parameters,
                                           const Position* commaPositions,
                                           Position openPosition,
                                           Position closePosition)
            {
                CommaSeparatorInserter comma(writer, cstNode ? commaPositions : nullptr);

                if (cstNode)
                    advance(openPosition);
                writer.symbol("<");

                for (auto o : parameters)
                {
                    comma();

                    if (o.type)
                        visualizeTypeAnnotation(*o.type);
                    else
                        visualizeTypePackAnnotation(*o.typePack, false);
                }

                if (cstNode)
                    maybeAdvanceAndWrite(closePosition, ">");
                else
                    writer.symbol(">");
            };

            // Luwu Nested Declarations (rfcs/nested-declarations.md): `m.Response<number>.Success`
            for (const AstTypeReferenceQualifier& qualifier : a->qualifiers)
            {
                advance(qualifier.location.begin);
                writer.write(qualifier.name.value);
                if (qualifier.hasParameterList)
                    visualizeParameters(
                        qualifier.parameters,
                        qualifier.parametersCommaPositions.begin(),
                        qualifier.openParametersPosition,
                        qualifier.closeParametersPosition
                    );
                if (qualifier.dotPosition.hasValue())
                    advance(qualifier.dotPosition);
                writer.symbol(".");
            }

            if (a->prefix && a->qualifiers.size == 0)
            {
                writer.write(a->prefix->value);
                if (cstNode)
                    advance(cstNode->prefixPointPosition);
                writer.symbol(".");
            }

            advance(a->nameLocation.begin);
            writer.write(a->name.value);
            if (a->parameters.size > 0 || a->hasParameterList)
                visualizeParameters(
                    a->parameters,
                    cstNode ? cstNode->parametersCommaPositions.begin() : nullptr,
                    cstNode ? cstNode->openParametersPosition : Position::missing(),
                    cstNode ? cstNode->closeParametersPosition : Position::missing()
                );
        }
        else if (const auto& a = typeAnnotation.as<AstTypeFunction>())
        {
            const auto cstNode = lookupCstNode<CstTypeFunction>(a);

            if (a->generics.size > 0 || a->genericPacks.size > 0)
            {
                CommaSeparatorInserter comma(writer, cstNode ? cstNode->genericsCommaPositions.begin() : nullptr);
                if (cstNode)
                    advance(cstNode->openGenericsPosition);
                writer.symbol("<");

                for (const auto& o : a->generics)
                {
                    comma();

                    writer.advance(o->location.begin);
                    writer.identifier(o->name.value);
                }

                for (const auto& o : a->genericPacks)
                {
                    comma();

                    writer.advance(o->location.begin);
                    writer.identifier(o->name.value);
                    if (const auto* genericTypePackCstNode = lookupCstNode<CstGenericTypePack>(o))
                        advance(genericTypePackCstNode->ellipsisPosition);
                    writer.symbol("...");
                }

                if (cstNode)
                    maybeAdvanceAndWrite(cstNode->closeGenericsPosition, ">");
                else
                    writer.symbol(">");
            }

            visualizeNamedTypeList(
                a->argTypes,
                cstNode == nullptr,
                cstNode ? cstNode->openArgsPosition : Position::missing(),
                cstNode ? cstNode->closeArgsPosition : Position::missing(),
                cstNode ? cstNode->argumentsCommaPositions : Luau::AstArray<Position>{},
                a->argNames,
                cstNode ? cstNode->argumentNameColonPositions : Luau::AstArray<Position>{},
                a->argAttributes
            );

            if (cstNode)
                advance(cstNode->returnArrowPosition);
            writer.symbol("->");

            visualizeTypePackAnnotation(*a->returnTypes, false, cstNode == nullptr);

            if (a->errorHint)
                visualizeErrorHint(*a->errorHint, cstNode ? cstNode->errorHintPosition : Position::missing());
        }
        else if (const auto& a = typeAnnotation.as<AstTypeTable>())
        {
            AstTypeReference* indexType = a->indexer ? a->indexer->indexType->as<AstTypeReference>() : nullptr;

            writer.symbol("{");

            const auto cstNode = lookupCstNode<CstTypeTable>(a);
            if (cstNode)
            {
                if (cstNode->isArray)
                {
                    LUAU_ASSERT(a->props.size == 0 && indexType && indexType->name == "number");
                    visualizeAttributesOf(a->indexer->attributes, nullptr);
                    if (a->indexer->accessLocation)
                    {
                        LUAU_ASSERT(a->indexer->access != AstTableAccess::ReadWrite);
                        advance(a->indexer->accessLocation->begin);
                        writer.keyword(a->indexer->access == AstTableAccess::Read ? "read" : "write");
                    }
                    visualizeTypeAnnotation(*a->indexer->resultType);
                }
                else
                {
                    const AstTableProp* prop = a->props.begin();
                    AstStatTypeAlias* const* declaration = a->declarations.begin();

                    for (const CstTypeTable::Item& item : cstNode->items)
                    {
                        // Luwu Nested Declarations (rfcs/nested-declarations.md): a `type Slot = T` entry
                        if (item.kind == CstTypeTable::Item::Kind::Declaration)
                        {
                            LUAU_ASSERT(declaration != a->declarations.end());
                            visualize(**declaration);
                            ++declaration;

                            if (item.separator != CstExprTable::Separator::Missing)
                                maybeAdvanceAndWrite(item.separatorPosition, item.separator == CstExprTable::Separator::Comma ? "," : ";", true);
                            continue;
                        }

                        // we store indexer as part of items to preserve property ordering
                        if (item.kind == CstTypeTable::Item::Kind::Indexer)
                        {
                            LUAU_ASSERT(a->indexer);

                            visualizeAttributesOf(a->indexer->attributes, nullptr);

                            if (a->indexer->accessLocation)
                            {
                                LUAU_ASSERT(a->indexer->access != AstTableAccess::ReadWrite);
                                advance(a->indexer->accessLocation->begin);
                                writer.keyword(a->indexer->access == AstTableAccess::Read ? "read" : "write");
                            }

                            advance(item.indexerOpenPosition);
                            writer.symbol("[");

                            visualizeTypeAnnotation(*a->indexer->indexType);

                            maybeAdvanceAndWrite(item.indexerClosePosition, "]");

                            maybeAdvanceAndWrite(item.colonPosition, ":");

                            visualizeTypeAnnotation(*a->indexer->resultType);

                            if (item.separator != CstExprTable::Separator::Missing)
                            {
                                LUAU_ASSERT(item.separatorPosition.hasValue());
                                maybeAdvanceAndWrite(item.separatorPosition, item.separator == CstExprTable::Separator::Comma ? "," : ";", true);
                            }
                        }
                        else
                        {
                            visualizeAttributesOf(prop->attributes, nullptr);

                            if (prop->accessLocation)
                            {
                                LUAU_ASSERT(prop->access != AstTableAccess::ReadWrite);
                                advance(prop->accessLocation->begin);
                                writer.keyword(prop->access == AstTableAccess::Read ? "read" : "write");
                            }

                            if (item.kind == CstTypeTable::Item::Kind::StringProperty)
                            {
                                LUAU_ASSERT(item.indexerOpenPosition.hasValue());
                                maybeAdvanceAndWrite(item.indexerOpenPosition, "[");

                                advance(item.stringPosition);
                                writer.sourceString(
                                    std::string_view(item.stringInfo->sourceString.data, item.stringInfo->sourceString.size),
                                    item.stringInfo->quoteStyle,
                                    item.stringInfo->blockDepth
                                );

                                maybeAdvanceAndWrite(item.indexerClosePosition, "]");
                            }
                            else
                            {
                                advance(prop->location.begin);
                                writer.identifier(prop->name.value);
                            }

                            maybeAdvanceAndWrite(item.colonPosition, ":");

                            visualizeTypeAnnotation(*prop->type);

                            if (item.separator != CstExprTable::Separator::Missing)
                            {
                                LUAU_ASSERT(item.separatorPosition.hasValue());
                                maybeAdvanceAndWrite(item.separatorPosition, item.separator == CstExprTable::Separator::Comma ? "," : ";", true);
                            }

                            ++prop;
                        }
                    }
                }
            }
            else
            {
                if (a->props.size == 0 && a->declarations.size == 0 && indexType && indexType->name == "number")
                {
                    visualizeTypeAnnotation(*a->indexer->resultType);
                }
                else
                {
                    CommaSeparatorInserter comma(writer);

                    // Luwu Nested Declarations (rfcs/nested-declarations.md): `type Slot = T` entries
                    for (AstStatTypeAlias* declaration : a->declarations)
                    {
                        comma();
                        visualize(*declaration);
                    }

                    for (size_t i = 0; i < a->props.size; ++i)
                    {
                        comma();
                        visualizeAttributesOf(a->props.data[i].attributes, nullptr);
                        advance(a->props.data[i].location.begin);
                        writer.identifier(a->props.data[i].name.value);
                        if (a->props.data[i].type)
                        {
                            writer.symbol(":");
                            visualizeTypeAnnotation(*a->props.data[i].type);
                        }
                    }
                    if (a->indexer)
                    {
                        comma();
                        visualizeAttributesOf(a->indexer->attributes, nullptr);
                        writer.symbol("[");
                        visualizeTypeAnnotation(*a->indexer->indexType);
                        writer.symbol("]");
                        writer.symbol(":");
                        visualizeTypeAnnotation(*a->indexer->resultType);
                    }
                }
            }

            Position endPos = a->location.end;
            if (endPos.column > 0)
                --endPos.column;
            advance(endPos);

            writer.symbol("}");
        }
        else if (auto a = typeAnnotation.as<AstTypeTypeof>())
        {
            writer.keyword("typeof");

            if (const CstTypeTypeof* cstNode = lookupCstNode<CstTypeTypeof>(a))
            {
                maybeAdvanceAndWrite(cstNode->openPosition, "(");
                visualize(*a->expr);
                maybeAdvanceAndWrite(cstNode->closePosition, ")");
            }
            else
            {
                writer.symbol("(");
                visualize(*a->expr);
                writer.symbol(")");
            }
        }
        else if (const auto& a = typeAnnotation.as<AstTypeUnion>())
        {
            const auto cstNode = lookupCstNode<CstTypeUnion>(a);

            if (!cstNode && a->types.size == 2)
            {
                AstType* l = a->types.data[0];
                AstType* r = a->types.data[1];

                auto lta = l->as<AstTypeReference>();
                if (lta && lta->name == "nil" && !r->is<AstTypeOptional>())
                    std::swap(l, r);

                // it's still possible that we had a (T | U) or (T | nil) and not (nil | T)
                auto rta = r->as<AstTypeReference>();
                if (rta && rta->name == "nil")
                {
                    bool wrap = l->as<AstTypeIntersection>() || l->as<AstTypeFunction>();

                    if (wrap)
                        writer.symbol("(");

                    visualizeTypeAnnotation(*l);

                    if (wrap)
                        writer.symbol(")");

                    writer.symbol("?");
                    return;
                }
            }

            if (cstNode)
                maybeAdvanceAndWrite(cstNode->leadingPosition, "|");

            size_t separatorIndex = 0;
            for (size_t i = 0; i < a->types.size; ++i)
            {
                if (const auto optional = a->types.data[i]->as<AstTypeOptional>())
                {
                    advance(optional->location.begin);
                    writer.symbol("?");
                    continue;
                }

                if (i > 0)
                {
                    if (cstNode)
                    {
                        advance(cstNode->separatorPositions.data[separatorIndex]);
                        separatorIndex++;
                    }
                    else
                        writer.maybeSpace(a->types.data[i]->location.begin, 2);
                    writer.symbol("|");
                }

                bool wrap = !cstNode && (a->types.data[i]->as<AstTypeIntersection>() || a->types.data[i]->as<AstTypeFunction>());

                if (wrap)
                    writer.symbol("(");

                visualizeTypeAnnotation(*a->types.data[i]);

                if (wrap)
                    writer.symbol(")");
            }
        }
        else if (const auto& a = typeAnnotation.as<AstTypeIntersection>())
        {
            const auto cstNode = lookupCstNode<CstTypeIntersection>(a);

            if (cstNode)
                maybeAdvanceAndWrite(cstNode->leadingPosition, "&");

            for (size_t i = 0; i < a->types.size; ++i)
            {
                if (i > 0)
                {
                    if (cstNode)
                        advance(cstNode->separatorPositions.data[i - 1]);
                    else
                        writer.maybeSpace(a->types.data[i]->location.begin, 2);
                    writer.symbol("&");
                }

                bool wrap = !cstNode && (a->types.data[i]->as<AstTypeUnion>() || a->types.data[i]->as<AstTypeFunction>());

                if (wrap)
                    writer.symbol("(");

                visualizeTypeAnnotation(*a->types.data[i]);

                if (wrap)
                    writer.symbol(")");
            }
        }
        else if (const auto& a = typeAnnotation.as<AstTypeNegation>())
        {
            writer.symbol("~");

            // In source code, a union or intersection has an AstTypeGroup around it and a function type has a CST node.
            // A type made by the type checker has neither.
            bool wrap = !lookupCstNode<CstTypeFunction>(a->inner) &&
                        (a->inner->is<AstTypeUnion>() || a->inner->is<AstTypeIntersection>() || a->inner->is<AstTypeFunction>());

            if (wrap)
                writer.symbol("(");

            visualizeTypeAnnotation(*a->inner);

            if (wrap)
                writer.symbol(")");
        }
        else if (const auto& a = typeAnnotation.as<AstTypeGroup>())
        {
            writer.symbol("(");

            visualizeTypeAnnotation(*a->type);

            if (const CstTypeGroup* cstNode = lookupCstNode<CstTypeGroup>(a))
                maybeAdvanceAndWrite(cstNode->closePosition, ")");
            else
            {
                advanceBefore(a->location.end, 1);
                writer.symbol(")");
            }
        }
        else if (const auto& a = typeAnnotation.as<AstTypeSingletonBool>())
        {
            writer.keyword(a->value ? "true" : "false");
        }
        else if (const auto& a = typeAnnotation.as<AstTypeSingletonString>())
        {
            if (const auto cstNode = lookupCstNode<CstTypeSingletonString>(a))
            {
                writer.sourceString(
                    std::string_view(cstNode->sourceString.data, cstNode->sourceString.size), cstNode->quoteStyle, cstNode->blockDepth
                );
            }
            else
                writer.string(std::string_view(a->value.data, a->value.size));
        }
        else if (typeAnnotation.is<AstTypeError>())
        {
            writer.symbol("%error-type%");
        }
        else
        {
            LUAU_ASSERT(!"Unknown AstType");
        }
    }

    void visualizeExplicitTypeInstantiation(const AstArray<AstTypeOrPack>& typeArguments, const CstTypeInstantiation* cstNode)
    {
        if (cstNode)
            maybeAdvanceAndWrite(cstNode->leftArrow1Position, std::string_view("<"));
        else
            writer.symbol("<");

        if (cstNode)
            maybeAdvanceAndWrite(cstNode->leftArrow2Position, std::string_view("<"));
        else
            writer.symbol("<");

        CommaSeparatorInserter comma(writer, cstNode ? cstNode->commaPositions.begin() : nullptr);
        for (const auto& typeOrPack : typeArguments)
        {
            if (typeOrPack.type)
            {
                comma();
                visualizeTypeAnnotation(*typeOrPack.type);
            }
            else
            {
                LUAU_ASSERT(typeOrPack.typePack);
                comma();
                visualizeTypePackAnnotation(*typeOrPack.typePack, /* forVarArg = */ false);
            }
        }

        if (cstNode)
            maybeAdvanceAndWrite(cstNode->rightArrow1Position, ">");
        else
            writer.symbol(">");

        if (cstNode)
            maybeAdvanceAndWrite(cstNode->rightArrow2Position, ">");
        else
            writer.symbol(">");
    }
};

std::string toString(AstNode* node)
{
    StringWriter writer;
    writer.pos = node->location.begin;

    Printer printer(writer, CstNodeMap{nullptr});
    printer.writeTypes = true;

    if (auto statNode = node->asStat())
        printer.visualize(*statNode);
    else if (auto exprNode = node->asExpr())
        printer.visualize(*exprNode);
    else if (auto typeNode = node->asType())
        printer.visualizeTypeAnnotation(*typeNode);

    return writer.str();
}

std::string toStringCaseHead(const AstMatchArm& arm)
{
    LUAU_ASSERT(arm.pattern());

    StringWriter writer;
    writer.pos = arm.keywordLocation.begin;

    Printer printer(writer, CstNodeMap{nullptr});
    printer.writeTypes = true;
    printer.withoutPlaceholders = true;
    printer.visualizeCaseBinding(arm);
    printer.visualize(*arm.pattern());

    return writer.str();
}

std::string toStringWithoutPlaceholders(AstNode* node)
{
    StringWriter writer;
    writer.pos = node->location.begin;

    Printer printer(writer, CstNodeMap{nullptr});
    printer.writeTypes = true;
    printer.withoutPlaceholders = true;
    if (AstExpr* expr = node->asExpr())
        printer.visualize(*expr);
    else if (AstStat* stat = node->asStat())
        printer.visualize(*stat);

    return writer.str();
}

void dump(AstNode* node)
{
    printf("%s\n", toString(node).c_str());
}

std::string prettyPrint(AstStatBlock& block, const CstNodeMap& cstNodeMap)
{
    StringWriter writer;
    Printer(writer, cstNodeMap).visualizeBlock(block);
    return writer.str();
}

std::string prettyPrint(AstStatBlock& block)
{
    return prettyPrint(block, CstNodeMap{nullptr});
}

std::string prettyPrintWithTypes(AstStatBlock& block, const CstNodeMap& cstNodeMap)
{
    StringWriter writer;
    Printer printer(writer, cstNodeMap);
    printer.writeTypes = true;
    printer.visualizeBlock(block);
    return writer.str();
}

std::string prettyPrintWithTypes(AstStatBlock& block)
{
    return prettyPrintWithTypes(block, CstNodeMap{nullptr});
}

PrettyPrintResult prettyPrint(std::string_view source, ParseOptions options, bool withTypes, bool ignoreParseErrors)
{
    options.storeCstData = true;

    auto allocator = Allocator{};
    auto names = AstNameTable{allocator};
    ParseResult parseResult = Parser::parse(source.data(), source.size(), names, allocator, std::move(options));

    if (!parseResult.errors.empty() && !ignoreParseErrors)
    {
        // PrettyPrintResult keeps track of only a single error
        const ParseError& error = parseResult.errors.front();

        return PrettyPrintResult{"", error.getLocation(), error.what()};
    }

    LUAU_ASSERT(parseResult.root);
    if (!parseResult.root)
        return PrettyPrintResult{"", {}, "Internal error: Parser yielded empty parse tree"};

    if (withTypes)
        return PrettyPrintResult{prettyPrintWithTypes(*parseResult.root, parseResult.cstNodeMap)};

    return PrettyPrintResult{prettyPrint(*parseResult.root, parseResult.cstNodeMap)};
}

std::string toString(const AstDestructurePattern& pattern)
{
    bool named = pattern.local->name != kDestructuredLocalName;

    StringWriter writer;
    writer.pos = named || !pattern.location ? pattern.local->location.begin : pattern.location->begin;

    Printer printer(writer, CstNodeMap{nullptr});
    printer.visualizeDestructuring(pattern);

    return writer.str();
}

} // namespace Luau
