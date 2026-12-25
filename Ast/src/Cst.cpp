// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/Ast.h"
#include "Luau/Cst.h"
#include "Luau/Common.h"

LUAU_FASTFLAG(LuauCstAttr)

namespace Luau
{

int gCstRttiIndex = 0;

CstAttr::CstAttr(bool hasAt)
    : CstNode(CstClassIndex())
    , hasAt(hasAt)
{
    LUAU_ASSERT(FFlag::LuauCstAttr);
}

CstParametrizedAttr::CstParametrizedAttr(Position openParenPosition, Position closeParenPosition, AstArray<Position> argsCommaPositions)
    : CstNode(CstClassIndex())
    , openParenPosition(openParenPosition)
    , closeParenPosition(closeParenPosition)
    , argsCommaPositions(argsCommaPositions)
{
    LUAU_ASSERT(FFlag::LuauCstAttr);
}

CstAttrList::CstAttrList(Position atBracketPosition, Position closeBracketPosition, AstArray<Position> commaPositions)
    : atBracketPosition(atBracketPosition)
    , closeBracketPosition(closeBracketPosition)
    , commaPositions(commaPositions)
{
    LUAU_ASSERT(FFlag::LuauCstAttr);
}

CstExprGroup::CstExprGroup(Position closePosition)
    : CstNode(CstClassIndex())
    , closePosition(closePosition)
{
}

CstExprConstantNumber::CstExprConstantNumber(const AstArray<char>& value)
    : CstNode(CstClassIndex())
    , value(value)
{
}

CstExprConstantString::CstExprConstantString(AstArray<char> sourceString, QuoteStyle quoteStyle, unsigned int blockDepth)
    : CstNode(CstClassIndex())
    , sourceString(sourceString)
    , quoteStyle(quoteStyle)
    , blockDepth(blockDepth)
{
    LUAU_ASSERT(blockDepth == 0 || quoteStyle == QuoteStyle::QuotedRaw);
}

CstExprConstantInteger::CstExprConstantInteger(const AstArray<char>& value)
    : CstNode(CstClassIndex())
    , value(value)
{
}

CstExprCall::CstExprCall(Position openParens, Position closeParens, AstArray<Position> commaPositions)
    : CstNode(CstClassIndex())
    , openParens(openParens)
    , closeParens(closeParens)
    , commaPositions(commaPositions)
{
}

CstExprIndexExpr::CstExprIndexExpr(Position openBracketPosition, Position closeBracketPosition)
    : CstNode(CstClassIndex())
    , openBracketPosition(openBracketPosition)
    , closeBracketPosition(closeBracketPosition)
{
}

CstExprFunction::CstExprFunction()
    : CstNode(CstClassIndex())
{
}

CstExprTable::CstExprTable(const AstArray<Item>& items)
    : CstNode(CstClassIndex())
    , items(items)
{
}

CstExprOp::CstExprOp(Position opPosition)
    : CstNode(CstClassIndex())
    , opPosition(opPosition)
{
}

CstExprCompareChain::CstExprCompareChain(const AstArray<Position>& opPositions)
    : CstNode(CstClassIndex())
    , opPositions(opPositions)
{
}

CstExprTypeAssertion::CstExprTypeAssertion(Position opPosition)
    : CstNode(CstClassIndex())
    , opPosition(opPosition)
{
}

CstExprIfElse::CstExprIfElse(Position thenPosition, Position elsePosition, bool isElseIf)
    : CstNode(CstClassIndex())
    , thenPosition(thenPosition)
    , elsePosition(elsePosition)
    , isElseIf(isElseIf)
{
}

CstExprInterpString::CstExprInterpString(AstArray<AstArray<char>> sourceStrings, AstArray<Position> stringPositions)
    : CstNode(CstClassIndex())
    , sourceStrings(sourceStrings)
    , stringPositions(stringPositions)
{
}

CstExprExplicitTypeInstantiation::CstExprExplicitTypeInstantiation(CstTypeInstantiation instantiation)
    : CstNode(CstClassIndex())
    , instantiation(instantiation)
{
}

CstStatDo::CstStatDo(Position statsStartPosition, Position endPosition)
    : CstNode(CstClassIndex())
    , statsStartPosition(statsStartPosition)
    , endPosition(endPosition)
{
}

CstStatRepeat::CstStatRepeat(Position untilPosition)
    : CstNode(CstClassIndex())
    , untilPosition(untilPosition)
{
}

CstStatReturn::CstStatReturn(AstArray<Position> commaPositions)
    : CstNode(CstClassIndex())
    , commaPositions(commaPositions)
{
}

CstStatLocal::CstStatLocal(
    AstArray<Position> varsAnnotationColonPositions,
    AstArray<Position> varsCommaPositions,
    AstArray<Position> valuesCommaPositions
)
    : CstNode(CstClassIndex())
    , varsAnnotationColonPositions(varsAnnotationColonPositions)
    , varsCommaPositions(varsCommaPositions)
    , valuesCommaPositions(valuesCommaPositions)
{
}

CstStatFor::CstStatFor(Position annotationColonPosition, Position equalsPosition, Position endCommaPosition, Position stepCommaPosition)
    : CstNode(CstClassIndex())
    , annotationColonPosition(annotationColonPosition)
    , equalsPosition(equalsPosition)
    , endCommaPosition(endCommaPosition)
    , stepCommaPosition(stepCommaPosition)
{
}

CstStatForIn::CstStatForIn(
    AstArray<Position> varsAnnotationColonPositions,
    AstArray<Position> varsCommaPositions,
    AstArray<Position> valuesCommaPositions
)
    : CstNode(CstClassIndex())
    , varsAnnotationColonPositions(varsAnnotationColonPositions)
    , varsCommaPositions(varsCommaPositions)
    , valuesCommaPositions(valuesCommaPositions)
{
}

CstStatAssign::CstStatAssign(AstArray<Position> varsCommaPositions, Position equalsPosition, AstArray<Position> valuesCommaPositions)
    : CstNode(CstClassIndex())
    , varsCommaPositions(varsCommaPositions)
    , equalsPosition(equalsPosition)
    , valuesCommaPositions(valuesCommaPositions)
{
}

CstStatCompoundAssign::CstStatCompoundAssign(Position opPosition)
    : CstNode(CstClassIndex())
    , opPosition(opPosition)
{
}

CstStatPush::CstStatPush(Position opPosition, AstArray<Position> valuesCommaPositions)
    : CstNode(CstClassIndex())
    , opPosition(opPosition)
    , valuesCommaPositions(valuesCommaPositions)
{
}

CstStatFunction::CstStatFunction(Position functionKeywordPosition)
    : CstNode(CstClassIndex())
    , attrLists({})
    , functionKeywordPosition(functionKeywordPosition)
{
}

CstStatFunction::CstStatFunction(AstArray<CstAttrList*> attrLists, Position functionKeywordPosition)
    : CstNode(CstClassIndex())
    , attrLists(attrLists)
    , functionKeywordPosition(functionKeywordPosition)
{
    LUAU_ASSERT(FFlag::LuauCstAttr);
}

CstStatLocalFunction::CstStatLocalFunction(Position localKeywordPosition, Position functionKeywordPosition)
    : CstNode(CstClassIndex())
    , attrLists({})
    , localKeywordPosition(localKeywordPosition)
    , functionKeywordPosition(functionKeywordPosition)
{
}

CstStatLocalFunction::CstStatLocalFunction(AstArray<CstAttrList*> attrLists, Position localKeywordPosition, Position functionKeywordPosition)
    : CstNode(CstClassIndex())
    , attrLists(attrLists)
    , localKeywordPosition(localKeywordPosition)
    , functionKeywordPosition(functionKeywordPosition)
{
    LUAU_ASSERT(FFlag::LuauCstAttr);
}

CstGenericType::CstGenericType(Position defaultEqualsPosition)
    : CstNode(CstClassIndex())
    , defaultEqualsPosition(defaultEqualsPosition)
{
}

CstGenericTypePack::CstGenericTypePack(Position ellipsisPosition, Position defaultEqualsPosition)
    : CstNode(CstClassIndex())
    , ellipsisPosition(ellipsisPosition)
    , defaultEqualsPosition(defaultEqualsPosition)
{
}

CstStatTypeAlias::CstStatTypeAlias(
    Position typeKeywordPosition,
    Position genericsOpenPosition,
    AstArray<Position> genericsCommaPositions,
    Position genericsClosePosition,
    Position equalsPosition
)
    : CstNode(CstClassIndex())
    , typeKeywordPosition(typeKeywordPosition)
    , genericsOpenPosition(genericsOpenPosition)
    , genericsCommaPositions(genericsCommaPositions)
    , genericsClosePosition(genericsClosePosition)
    , equalsPosition(equalsPosition)
{
}

CstStatTypeFunction::CstStatTypeFunction(Position typeKeywordPosition, Position functionKeywordPosition)
    : CstNode(CstClassIndex())
    , typeKeywordPosition(typeKeywordPosition)
    , functionKeywordPosition(functionKeywordPosition)
{
}

CstTypeReference::CstTypeReference(
    Position prefixPointPosition,
    Position openParametersPosition,
    AstArray<Position> parametersCommaPositions,
    Position closeParametersPosition
)
    : CstNode(CstClassIndex())
    , prefixPointPosition(prefixPointPosition)
    , openParametersPosition(openParametersPosition)
    , parametersCommaPositions(parametersCommaPositions)
    , closeParametersPosition(closeParametersPosition)
{
}

CstTypeTable::CstTypeTable(AstArray<Item> items, bool isArray)
    : CstNode(CstClassIndex())
    , items(items)
    , isArray(isArray)
{
}

CstTypeFunction::CstTypeFunction(
    Position openGenericsPosition,
    AstArray<Position> genericsCommaPositions,
    Position closeGenericsPosition,
    Position openArgsPosition,
    AstArray<Position> argumentNameColonPositions,
    AstArray<Position> argumentsCommaPositions,
    Position closeArgsPosition,
    Position returnArrowPosition
)
    : CstNode(CstClassIndex())
    , openGenericsPosition(openGenericsPosition)
    , genericsCommaPositions(genericsCommaPositions)
    , closeGenericsPosition(closeGenericsPosition)
    , openArgsPosition(openArgsPosition)
    , argumentNameColonPositions(argumentNameColonPositions)
    , argumentsCommaPositions(argumentsCommaPositions)
    , closeArgsPosition(closeArgsPosition)
    , returnArrowPosition(returnArrowPosition)
{
}

CstTypeTypeof::CstTypeTypeof(Position openPosition, Position closePosition)
    : CstNode(CstClassIndex())
    , openPosition(openPosition)
    , closePosition(closePosition)
{
}

CstTypeUnion::CstTypeUnion(Position leadingPosition, AstArray<Position> separatorPositions)
    : CstNode(CstClassIndex())
    , leadingPosition(leadingPosition)
    , separatorPositions(separatorPositions)
{
}

CstTypeIntersection::CstTypeIntersection(Position leadingPosition, AstArray<Position> separatorPositions)
    : CstNode(CstClassIndex())
    , leadingPosition(leadingPosition)
    , separatorPositions(separatorPositions)
{
}

CstTypeSingletonString::CstTypeSingletonString(AstArray<char> sourceString, CstExprConstantString::QuoteStyle quoteStyle, unsigned int blockDepth)
    : CstNode(CstClassIndex())
    , sourceString(sourceString)
    , quoteStyle(quoteStyle)
    , blockDepth(blockDepth)
{
    LUAU_ASSERT(quoteStyle != CstExprConstantString::QuoteStyle::QuotedInterp);
}

CstTypeGroup::CstTypeGroup(Position closePosition)
    : CstNode(CstClassIndex())
    , closePosition(closePosition)
{
}

CstTypePackExplicit::CstTypePackExplicit()
    : CstNode(CstClassIndex())
    , openParenthesesPosition(Position::missing())
    , closeParenthesesPosition(Position::missing())
    , commaPositions({})
{
}

CstTypePackExplicit::CstTypePackExplicit(Position openParenthesesPosition, Position closeParenthesesPosition, AstArray<Position> commaPositions)
    : CstNode(CstClassIndex())
    , openParenthesesPosition(openParenthesesPosition)
    , closeParenthesesPosition(closeParenthesesPosition)
    , commaPositions(commaPositions)
{
}

CstTypePackGeneric::CstTypePackGeneric(Position ellipsisPosition)
    : CstNode(CstClassIndex())
    , ellipsisPosition(ellipsisPosition)
{
}

std::string toString(CstExprConstantString::QuoteStyle quoteStyle)
{
    switch (quoteStyle)
    {
    case CstExprConstantString::QuoteStyle::QuotedSingle:
        return "single";
    case CstExprConstantString::QuoteStyle::QuotedDouble:
        return "double";
    case CstExprConstantString::QuoteStyle::QuotedRaw:
        return "raw";
    case CstExprConstantString::QuoteStyle::QuotedInterp:
        return "interp";
    }
    return "unknown";
}

template<>
std::optional<CstExprConstantString::QuoteStyle> fromString<CstExprConstantString::QuoteStyle>(std::string_view s)
{
    if (s == "single")
        return CstExprConstantString::QuoteStyle::QuotedSingle;
    if (s == "double")
        return CstExprConstantString::QuoteStyle::QuotedDouble;
    if (s == "raw")
        return CstExprConstantString::QuoteStyle::QuotedRaw;
    if (s == "interp")
        return CstExprConstantString::QuoteStyle::QuotedInterp;
    return std::nullopt;
}

std::string toString(CstExprTable::Separator separator)
{
    switch (separator)
    {
    case CstExprTable::Separator::Comma:
        return "comma";
    case CstExprTable::Separator::Semicolon:
        return "semicolon";
    case CstExprTable::Separator::Missing:
        return "none";
    }
    return "unknown";
}

template<>
std::optional<CstExprTable::Separator> fromString<CstExprTable::Separator>(std::string_view s)
{
    if (s == "comma" || s == ",")
        return CstExprTable::Separator::Comma;
    if (s == "semicolon" || s == ";")
        return CstExprTable::Separator::Semicolon;
    if (s == "none" || s == "missing")
        return CstExprTable::Separator::Missing;
    return std::nullopt;
}

std::string toString(CstTypeTable::Item::Kind kind)
{
    switch (kind)
    {
    case CstTypeTable::Item::Kind::Indexer:
        return "indexer";
    case CstTypeTable::Item::Kind::Property:
        return "property";
    case CstTypeTable::Item::Kind::StringProperty:
        return "stringProperty";
    case CstTypeTable::Item::Kind::Declaration:
        return "declaration";
    }
    return "unknown";
}

template<>
std::optional<CstTypeTable::Item::Kind> fromString<CstTypeTable::Item::Kind>(std::string_view s)
{
    if (s == "indexer")
        return CstTypeTable::Item::Kind::Indexer;
    if (s == "property")
        return CstTypeTable::Item::Kind::Property;
    if (s == "stringProperty")
        return CstTypeTable::Item::Kind::StringProperty;
    if (s == "declaration")
        return CstTypeTable::Item::Kind::Declaration;
    return std::nullopt;
}

} // namespace Luau
