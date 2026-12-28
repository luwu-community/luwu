// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/Ast.h"

#include "Luau/Common.h"

#include <cstring>

LUAU_FASTFLAG(LuwuDefaultArguments)
LUAU_FASTFLAG(LuwuTraits)
LUAU_FASTFLAG(LuwuVisitPatternClauses)
LUAU_FASTFLAG(DebugLuwuTags)

namespace Luau
{

namespace
{
// Luwu unified AST walk: calls `endVisit` when a node's `visit` returns, on every return path and while an exception
// unwinds the walk
struct AstEndVisitScope
{
    AstVisitor* visitor;
    AstNode* node;

    ~AstEndVisitScope()
    {
        visitor->endVisit(node);
    }
};
} // namespace

static AstAttr* findAttributeInArray(const AstArray<AstAttr*> attributes, AstAttr::Type attributeType)
{
    for (const auto attribute : attributes)
    {
        if (attribute->type == attributeType)
            return attribute;
    }

    return nullptr;
}

static bool hasAttributeInArray(const AstArray<AstAttr*> attributes, AstAttr::Type attributeType)
{
    return findAttributeInArray(attributes, attributeType) != nullptr;
}

std::optional<AstAttr::DeprecatedInfo> findDeprecatedInfo(const AstArray<AstAttr*>& attributes)
{
    if (const AstAttr* attr = findAttributeInArray(attributes, AstAttr::Type::Deprecated))
        return attr->deprecatedInfo();

    return std::nullopt;
}

static void visitTypeList(AstVisitor* visitor, const AstTypeList& list)
{
    for (AstType* ty : list.types)
        ty->visit(visitor);

    if (list.tailType)
        list.tailType->visit(visitor);
}

static void visitTypeOrPackArray(AstVisitor* visitor, const AstArray<AstTypeOrPack>& arrayOfTypeOrPack)
{
    for (const AstTypeOrPack& param : arrayOfTypeOrPack)
    {
        if (param.type)
            param.type->visit(visitor);
        else
            param.typePack->visit(visitor);
    }
}

AstAttr::AstAttr(const Location& location, Type type, AstArray<AstExpr*> args)
    : AstNode(ClassIndex(), location)
    , type(type)
    , args(args)
{
}

AstAttr::AstAttr(const Location& location, Type type, AstArray<AstExpr*> args, AstName name)
    : AstNode(ClassIndex(), location)
    , type(type)
    , args(args)
    , name(name)
{
}

void AstAttr::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    // Luwu Attributes (rfcs/attributes-for-types-variables-fields-classes.md): upstream visits only the attribute
    // itself. Its arguments are visited too, for a visitor that opts in to attributes (see AstVisitor).
    if (visitor->visit(this))
    {
        for (AstExpr* arg : args)
            arg->visit(visitor);

        if (refinedType)
            refinedType->visit(visitor);
    }
}

bool AstVisitor::visitsPatternClauses() const
{
    return FFlag::LuwuVisitPatternClauses || visitsPatternChecks();
}

// Luwu Attributes (rfcs/attributes-for-types-variables-fields-classes.md): upstream never visits a node's
// attributes. Luwu does, and AstVisitor::visit(AstAttr*) returns false unless a visitor opts in, so only the
// visitors that look for what is at a position see them.
static void visitAttributes(const AstArray<AstAttr*>& attributes, AstVisitor* visitor)
{
    for (AstAttr* attr : attributes)
        attr->visit(visitor);
}

// Luwu unified AST walk: a declaration's generic parameters and their defaults. Upstream visits them only for type
// aliases, but `visit` is the only child list, so every declaration with generics visits them.
static void visitGenerics(const AstArray<AstGenericType*>& generics, const AstArray<AstGenericTypePack*>& genericPacks, AstVisitor* visitor)
{
    for (AstGenericType* generic : generics)
        generic->visit(visitor);

    for (AstGenericTypePack* generic : genericPacks)
        generic->visit(visitor);
}

AstAttr::DeprecatedInfo AstAttr::deprecatedInfo() const
{
    AstAttr::DeprecatedInfo info;
    info.deprecated = type == AstAttr::Type::Deprecated;

    if (info.deprecated && args.size > 0 && args.data[0]->is<AstExprTable>())
    {
        AstExprTable* table = args.data[0]->as<AstExprTable>();
        if (auto useValue = table->getRecord("use"))
        {
            if ((*useValue)->is<AstExprConstantString>())
            {
                AstArray<char> use = (*useValue)->as<AstExprConstantString>()->value;
                info.use = {{use.data, use.size}};
            }
        }
        if (auto reasonValue = table->getRecord("reason"))
        {
            if ((*reasonValue)->is<AstExprConstantString>())
            {
                AstArray<char> reason = (*reasonValue)->as<AstExprConstantString>()->value;
                info.reason = {{reason.data, reason.size}};
            }
        }
    }

    return info;
}

std::string toString(AstAttr::Type type)
{
    switch (type)
    {
    case AstAttr::Type::Checked:
        return "checked";
    case AstAttr::Type::Native:
        return "native";
    case AstAttr::Type::Deprecated:
        return "deprecated";
    case AstAttr::Type::Noinline:
        return "noinline";
    case AstAttr::Type::Truthy:
        return "truthy";
    case AstAttr::Type::Nolint:
        return "nolint";
    case AstAttr::Type::Lint:
        return "lint";
    case AstAttr::Type::Nodiscard:
        return "nodiscard";
    default:
        return "unknown";
    }
}

template<>
std::optional<AstAttr::Type> fromString<AstAttr::Type>(std::string_view s)
{
    if (s == "checked")
        return AstAttr::Type::Checked;
    if (s == "native")
        return AstAttr::Type::Native;
    if (s == "deprecated")
        return AstAttr::Type::Deprecated;
    if (s == "noinline")
        return AstAttr::Type::Noinline;
    if (s == "truthy")
        return AstAttr::Type::Truthy;
    if (s == "nolint")
        return AstAttr::Type::Nolint;
    if (s == "lint")
        return AstAttr::Type::Lint;
    if (s == "nodiscard")
        return AstAttr::Type::Nodiscard;
    if (s == "unknown")
        return AstAttr::Type::Unknown;
    return std::nullopt;
}

int gAstRttiIndex = 0;

AstGenericType::AstGenericType(const Location& location, AstName name, AstType* defaultValue)
    : AstNode(ClassIndex(), location)
    , name(name)
    , defaultValue(defaultValue)
{
}

void AstGenericType::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        if (defaultValue)
            defaultValue->visit(visitor);
    }
}

AstGenericTypePack::AstGenericTypePack(const Location& location, AstName name, AstTypePack* defaultValue)
    : AstNode(ClassIndex(), location)
    , name(name)
    , defaultValue(defaultValue)
{
}

void AstGenericTypePack::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        if (defaultValue)
            defaultValue->visit(visitor);
    }
}

AstExprGroup::AstExprGroup(const Location& location, AstExpr* expr)
    : AstExpr(ClassIndex(), location)
    , expr(expr)
{
}

void AstExprGroup::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
        expr->visit(visitor);
}

AstExprConstantNil::AstExprConstantNil(const Location& location)
    : AstExpr(ClassIndex(), location)
{
}

void AstExprConstantNil::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    visitor->visit(this);
}

AstExprConstantBool::AstExprConstantBool(const Location& location, bool value)
    : AstExpr(ClassIndex(), location)
    , value(value)
{
}

void AstExprConstantBool::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    visitor->visit(this);
}

AstExprConstantNumber::AstExprConstantNumber(const Location& location, double value, ConstantNumberParseResult parseResult)
    : AstExpr(ClassIndex(), location)
    , value(value)
    , parseResult(parseResult)
{
}

void AstExprConstantNumber::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    visitor->visit(this);
}

AstExprConstantInteger::AstExprConstantInteger(const Location& location, int64_t value, ConstantNumberParseResult parseResult)
    : AstExpr(ClassIndex(), location)
    , value(value)
    , stringValue(nullptr)
    , parseResult(parseResult)
{
}

AstExprConstantInteger::AstExprConstantInteger(const Location& location, const char* stringValue, ConstantNumberParseResult parseResult)
    : AstExpr(ClassIndex(), location)
    , value(0)
    , stringValue(stringValue)
    , parseResult(parseResult)
{
}

void AstExprConstantInteger::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    visitor->visit(this);
}

AstExprConstantString::AstExprConstantString(const Location& location, const AstArray<char>& value, QuoteStyle quoteStyle)
    : AstExpr(ClassIndex(), location)
    , value(value)
    , quoteStyle(quoteStyle)
{
}

void AstExprConstantString::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    visitor->visit(this);
}

bool AstExprConstantString::isQuoted() const
{
    return quoteStyle == QuoteStyle::QuotedSimple || quoteStyle == QuoteStyle::QuotedRaw;
}

std::string toString(AstExprConstantString::QuoteStyle style)
{
    switch (style)
    {
    case AstExprConstantString::QuoteStyle::QuotedSimple:
        return "simple";
    case AstExprConstantString::QuoteStyle::QuotedSingle:
        return "single";
    case AstExprConstantString::QuoteStyle::QuotedRaw:
        return "raw";
    case AstExprConstantString::QuoteStyle::Unquoted:
        return "unquoted";
    default:
        return "simple";
    }
}

template<>
std::optional<AstExprConstantString::QuoteStyle> fromString<AstExprConstantString::QuoteStyle>(std::string_view s)
{
    if (s == "simple")
        return AstExprConstantString::QuoteStyle::QuotedSimple;
    if (s == "single")
        return AstExprConstantString::QuoteStyle::QuotedSingle;
    if (s == "raw")
        return AstExprConstantString::QuoteStyle::QuotedRaw;
    if (s == "unquoted")
        return AstExprConstantString::QuoteStyle::Unquoted;
    return std::nullopt;
}

AstExprLocal::AstExprLocal(const Location& location, AstLocal* local, bool upvalue)
    : AstExpr(ClassIndex(), location)
    , local(local)
    , upvalue(upvalue)
{
}

void AstExprLocal::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    visitor->visit(this);
}

AstExprGlobal::AstExprGlobal(const Location& location, const AstName& name)
    : AstExpr(ClassIndex(), location)
    , name(name)
{
}

void AstExprGlobal::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    visitor->visit(this);
}

AstExprVarargs::AstExprVarargs(const Location& location)
    : AstExpr(ClassIndex(), location)
{
}

void AstExprVarargs::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    visitor->visit(this);
}

AstExprCall::AstExprCall(
    const Location& location,
    AstExpr* func,
    const AstArray<AstExpr*>& args,
    bool self,
    const AstArray<AstTypeOrPack>& explicitTypes,
    const Location& argLocation
)
    : AstExpr(ClassIndex(), location)
    , func(func)
    , typeArguments(explicitTypes)
    , args(args)
    , self(self)
    , argLocation(argLocation)
{
}

void AstExprCall::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        func->visit(visitor);

        // Luwu unified AST walk: `f<<T>>(x)`'s type arguments, which upstream doesn't visit
        for (const AstTypeOrPack& argument : typeArguments)
        {
            if (argument.type)
                argument.type->visit(visitor);
            if (argument.typePack)
                argument.typePack->visit(visitor);
        }

        for (AstExpr* arg : args)
            arg->visit(visitor);
    }
}

AstExprIndexName::AstExprIndexName(
    const Location& location,
    AstExpr* expr,
    const AstName& index,
    const Location& indexLocation,
    const Position& opPosition,
    char op
)
    : AstExpr(ClassIndex(), location)
    , expr(expr)
    , index(index)
    , indexLocation(indexLocation)
    , opPosition(opPosition)
    , op(op)
{
}

void AstExprIndexName::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        expr->visit(visitor);

        if (qualifiedTrait)
            qualifiedTrait->visit(visitor);
    }
}

AstExprIndexExpr::AstExprIndexExpr(const Location& location, AstExpr* expr, AstExpr* index)
    : AstExpr(ClassIndex(), location)
    , expr(expr)
    , index(index)
{
}

void AstExprIndexExpr::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        expr->visit(visitor);
        index->visit(visitor);
    }
}

AstExprFunction::AstExprFunction(
    const Location& location,
    const AstArray<AstAttr*>& attributes,
    const AstArray<AstGenericType*>& generics,
    const AstArray<AstGenericTypePack*>& genericPacks,
    AstLocal* self,
    const AstArray<AstLocal*>& args,
    const AstArray<AstExpr*>& argsDefaults,
    bool vararg,
    const Location& varargLocation,
    AstStatBlock* body,
    size_t functionDepth,
    const AstName& debugname,
    AstTypePack* returnAnnotation,
    AstTypePack* varargAnnotation,
    const std::optional<Location>& argLocation
)
    : AstExpr(ClassIndex(), location)
    , attributes(attributes)
    , generics(generics)
    , genericPacks(genericPacks)
    , self(self)
    , args(args)
    , argsDefaults(argsDefaults)
    , returnAnnotation(returnAnnotation)
    , vararg(vararg)
    , varargLocation(varargLocation)
    , varargAnnotation(varargAnnotation)
    , body(body)
    , functionDepth(functionDepth)
    , debugname(debugname)
    , argLocation(argLocation)
{
    // Luwu Function Default Arguments (rfcs/function-default-arguments.md): upstream Luau has no default arguments.
    for (AstExpr* argDefault : argsDefaults)
    {
        if (argDefault)
            luwuOnly = true;
    }
}

void AstExprFunction::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        visitAttributes(attributes, visitor);
        visitGenerics(generics, genericPacks, visitor);

        for (AstLocal* arg : args)
            visitAttributes(arg->attributes, visitor);

        for (AstLocal* arg : args)
        {
            if (arg->annotation)
                arg->annotation->visit(visitor);
        }

        if (FFlag::LuwuDefaultArguments)
        {
            for (AstExpr* argDefault : argsDefaults)
            {
                if (argDefault)
                    argDefault->visit(visitor);
            }
        }

        if (varargAnnotation)
            varargAnnotation->visit(visitor);

        if (returnAnnotation)
            returnAnnotation->visit(visitor);

        if (errorHint)
            errorHint->visit(visitor);

        body->visit(visitor);
    }
}

bool AstExprFunction::hasNativeAttribute() const
{
    for (const auto attribute : attributes)
    {
        if (attribute->type == AstAttr::Type::Native)
            return true;
    }
    return false;
}

bool AstExprFunction::hasAttribute(const AstAttr::Type attributeType) const
{
    return hasAttributeInArray(attributes, attributeType);
}

AstAttr* AstExprFunction::getAttribute(const AstAttr::Type attributeType) const
{
    return findAttributeInArray(attributes, attributeType);
}

AstExprTable::AstExprTable(const Location& location, const AstArray<Item>& items)
    : AstExpr(ClassIndex(), location)
    , items(items)
{
}

void AstExprTable::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        for (const Item& item : items)
        {
            visitAttributes(item.attributes, visitor);

            if (item.key)
                item.key->visit(visitor);

            item.value->visit(visitor);
        }
    }
}

std::optional<AstExpr*> AstExprTable::getRecord(const char* key) const
{
    for (const AstExprTable::Item& item : items)
    {
        if (item.kind == AstExprTable::Item::Kind::Record)
        {
            if (strcmp(item.key->as<AstExprConstantString>()->value.data, key) == 0)
                return item.value;
        }
    }
    return {};
}

std::string toString(AstExprTable::Item::Kind kind)
{
    switch (kind)
    {
    case AstExprTable::Item::Kind::List:
        return "list";
    case AstExprTable::Item::Kind::Record:
        return "record";
    case AstExprTable::Item::Kind::General:
        return "general";
    default:
        return "list";
    }
}

template<>
std::optional<AstExprTable::Item::Kind> fromString<AstExprTable::Item::Kind>(std::string_view s)
{
    if (s == "list")
        return AstExprTable::Item::Kind::List;
    if (s == "record")
        return AstExprTable::Item::Kind::Record;
    if (s == "general")
        return AstExprTable::Item::Kind::General;
    return std::nullopt;
}

AstExprUnary::AstExprUnary(const Location& location, Op op, AstExpr* expr)
    : AstExpr(ClassIndex(), location)
    , op(op)
    , expr(expr)
{
}

void AstExprUnary::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
        expr->visit(visitor);
}

std::string toString(AstExprUnary::Op op)
{
    switch (op)
    {
    case AstExprUnary::Op::Minus:
        return "-";
    case AstExprUnary::Op::Not:
        return "not";
    case AstExprUnary::Op::Len:
        return "#";
    default:
        LUAU_ASSERT(false);
        return ""; // MSVC requires this even though the switch/case is exhaustive
    }
}

template<>
std::optional<AstExprUnary::Op> fromString<AstExprUnary::Op>(std::string_view s)
{
    if (s == "-")
        return AstExprUnary::Op::Minus;
    if (s == "not")
        return AstExprUnary::Op::Not;
    if (s == "#")
        return AstExprUnary::Op::Len;
    return std::nullopt;
}

AstExprBinary::AstExprBinary(const Location& location, Op op, AstExpr* left, AstExpr* right)
    : AstExpr(ClassIndex(), location)
    , op(op)
    , left(left)
    , right(right)
{
}

void AstExprBinary::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        left->visit(visitor);
        right->visit(visitor);
    }
}

std::string toString(AstExprBinary::Op op)
{
    switch (op)
    {
    case AstExprBinary::Add:
        return "+";
    case AstExprBinary::Sub:
        return "-";
    case AstExprBinary::Mul:
        return "*";
    case AstExprBinary::Div:
        return "/";
    case AstExprBinary::FloorDiv:
        return "//";
    case AstExprBinary::Mod:
        return "%";
    case AstExprBinary::Pow:
        return "^";
    case AstExprBinary::Concat:
        return "..";
    case AstExprBinary::CompareNe:
        return "~=";
    case AstExprBinary::CompareEq:
        return "==";
    case AstExprBinary::CompareLt:
        return "<";
    case AstExprBinary::CompareLe:
        return "<=";
    case AstExprBinary::CompareGt:
        return ">";
    case AstExprBinary::CompareGe:
        return ">=";
    case AstExprBinary::And:
        return "and";
    case AstExprBinary::Or:
        return "or";
    default:
        LUAU_ASSERT(false);
        return ""; // MSVC requires this even though the switch/case is exhaustive
    }
}

template<>
std::optional<AstExprBinary::Op> fromString<AstExprBinary::Op>(std::string_view s)
{
    if (s == "+")
        return AstExprBinary::Add;
    if (s == "-")
        return AstExprBinary::Sub;
    if (s == "*")
        return AstExprBinary::Mul;
    if (s == "/")
        return AstExprBinary::Div;
    if (s == "//")
        return AstExprBinary::FloorDiv;
    if (s == "%")
        return AstExprBinary::Mod;
    if (s == "^")
        return AstExprBinary::Pow;
    if (s == "..")
        return AstExprBinary::Concat;
    if (s == "~=")
        return AstExprBinary::CompareNe;
    if (s == "==")
        return AstExprBinary::CompareEq;
    if (s == "<")
        return AstExprBinary::CompareLt;
    if (s == "<=")
        return AstExprBinary::CompareLe;
    if (s == ">")
        return AstExprBinary::CompareGt;
    if (s == ">=")
        return AstExprBinary::CompareGe;
    if (s == "and")
        return AstExprBinary::And;
    if (s == "or")
        return AstExprBinary::Or;
    return std::nullopt;
}

AstExprCompareChain::AstExprCompareChain(const Location& location, const AstArray<AstExpr*>& operands, const AstArray<AstExprBinary::Op>& ops)
    : AstExpr(ClassIndex(), location)
    , operands(operands)
    , ops(ops)
{
    LUAU_ASSERT(ops.size >= 2 && operands.size == ops.size + 1);

    // Luwu Comparison Chaining (rfcs/comparison-chaining.md): upstream Luau parses `a < b < c` as `(a < b) < c`.
    luwuOnly = true;
}

void AstExprCompareChain::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        for (AstExpr* operand : operands)
            operand->visit(visitor);
    }
}

Location AstExprCompareChain::comparisonLocation(size_t i) const
{
    LUAU_ASSERT(i < ops.size);
    return Location(operands.data[i]->location, operands.data[i + 1]->location);
}

AstExprTypeAssertion::AstExprTypeAssertion(const Location& location, AstExpr* expr, AstType* annotation)
    : AstExpr(ClassIndex(), location)
    , expr(expr)
    , annotation(annotation)
{
}

void AstExprTypeAssertion::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        expr->visit(visitor);
        annotation->visit(visitor);
    }
}

AstExprIfElse::AstExprIfElse(
    const Location& location,
    AstExpr* condition,
    bool hasThen,
    AstExpr* trueExpr,
    bool hasElse,
    AstExpr* falseExpr,
    const Location& ifLocation,
    const std::optional<Location>& thenLocation,
    const std::optional<Location>& elseLocation
)
    : AstExpr(ClassIndex(), location)
    , condition(condition)
    , hasThen(hasThen)
    , trueExpr(trueExpr)
    , hasElse(hasElse)
    , falseExpr(falseExpr)
    , ifLocation(ifLocation)
    , thenLocation(thenLocation)
    , elseLocation(elseLocation)
{
}

// Luwu If Local (rfcs/control-flow/if-local.md)
static void visitIfCondition(AstExpr* condition, const AstArray<AstIfClause>& clauses, AstVisitor* visitor)
{
    if (clauses.size == 0)
    {
        condition->visit(visitor);
        return;
    }

    for (const AstIfClause& clause : clauses)
    {
        if (clause.fromPattern && !visitor->visitsPatternClauses())
            continue;

        if (clause.declaration)
            clause.declaration->visit(visitor);
        else
            clause.expr->visit(visitor);
    }
}

static Location ifConditionLocation(AstExpr* condition, const AstArray<AstIfClause>& clauses)
{
    if (clauses.size == 0)
        return condition->location;

    const AstIfClause& first = clauses.data[0];
    Position begin = first.declaration ? first.declaration->location.begin : first.expr->location.begin;
    return Location{begin, clauses.data[clauses.size - 1].expr->location.end};
}

Location AstExprIfElse::conditionLocation() const
{
    return ifConditionLocation(condition, clauses);
}

void AstExprIfElse::visitCondition(AstVisitor* visitor)
{
    visitIfCondition(condition, clauses, visitor);
}

void AstExprIfElse::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        visitAttributes(attributes, visitor);
        visitCondition(visitor);
        trueExpr->visit(visitor);
        falseExpr->visit(visitor);
    }
}

AstExprMatchPattern::AstExprMatchPattern(
    const Location& location,
    AstExpr* value,
    AstLocal* subject,
    const Location& keywordLocation,
    bool negated,
    bool implements,
    const AstArray<AstPatternAlternative>& alternatives
)
    : AstExpr(ClassIndex(), location)
    , value(value)
    , subject(subject)
    , keywordLocation(keywordLocation)
    , negated(negated)
    , implements(implements)
    , alternatives(alternatives)
{
}

// Luwu Destructuring (rfcs/destructuring.md): the expressions and nested patterns in a pattern's fields
static void visitPatternFields(const AstDestructurePattern& pattern, AstVisitor* visitor)
{
    for (const AstDestructureField& field : pattern.fields)
    {
        if (field.keyExpr && !(field.keyLocal && visitor->visitsPatternClauses()))
            field.keyExpr->visit(visitor);
        visitPatternFields(field.target, visitor);
    }

    if (pattern.test)
        pattern.test->visit(visitor);
}

void AstExprMatchPattern::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (!visitor->visit(this))
        return;

    // a pattern nested in a field of several alternatives has no plain-code meaning of its own
    if (visitor->visitsPatternChecks() && checked)
    {
        checked->visit(visitor);
        return;
    }

    // A pattern with a subject reads its value from it, and a clause declares the subject with the value
    if (value && !(subject && visitor->visitsPatternClauses()))
        value->visit(visitor);
    for (const AstPatternAlternative& alternative : alternatives)
    {
        if (alternative.operand)
            alternative.operand->visit(visitor);
        // A binding pattern's clauses hold its fields: a visitor that sees the clauses skips them here. The compiler compiles
        // the fields of other patterns from here, apart from the keys their clauses read (keyLocal).
        if (alternative.fields && !(nestedPatternsAreClauses && visitor->visitsPatternClauses()))
            visitPatternFields(*alternative.fields, visitor);
    }
}

void AstMatchArm::visitCondition(AstVisitor* visitor) const
{
    if (condition)
        visitIfCondition(condition, clauses, visitor);
}

AstExpr* AstMatchArm::pattern() const
{
    if ((kind != Case && kind != Catch) || !condition)
        return nullptr;

    // Luwu try expressions: a `catch` arm's pattern follows the two clauses that read the error
    AstExpr* written = kind == Catch ? clauses.data[2].expr : condition;
    AstExprMatchPattern* test = written->as<AstExprMatchPattern>();
    bool testsSubject = test && !test->value;
    return testsSubject ? written : nullptr;
}

std::optional<Location> AstMatchArm::unneededPlaceholder() const
{
    bool placeholder = binding && binding->name == "_";
    if (!placeholder || !pattern())
        return std::nullopt;
    return binding->location;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the header's declaration (or the tested local), then
// each arm's condition and value or block
static void visitMatch(const AstMatchSubject& subject, const AstArray<AstMatchArm>& arms, AstVisitor* visitor)
{
    if (subject.declaration)
        subject.declaration->visit(visitor);
    else
        subject.value->visit(visitor);

    for (const AstMatchArm& arm : arms)
    {
        arm.visitCondition(visitor);
        if (arm.value)
            arm.value->visit(visitor);
        if (arm.body)
            arm.body->visit(visitor);
    }
}

AstArray<AstMatchArm> AstExprMatch::writtenArms() const
{
    bool lastIsWritten = arms.size == 0 || arms.data[arms.size - 1].kind != AstMatchArm::TryOk;
    return {arms.data, lastIsWritten ? arms.size : arms.size - 1};
}

bool matchesEveryValue(const AstMatchSubject& subject, const AstArray<AstMatchArm>& arms)
{
    if (arms.size == 0)
        return false;

    if (subject.tried)
    {
        for (const AstMatchArm& arm : arms)
        {
            if (arm.takesEveryOk)
                return true;
        }
        return false;
    }

    const AstMatchArm& last = arms.data[arms.size - 1];
    return last.kind == AstMatchArm::Else || last.catchAll;
}

AstExprMatch::AstExprMatch(const Location& location, const AstMatchSubject& subject, const AstArray<AstMatchArm>& arms)
    : AstExpr(ClassIndex(), location)
    , subject(subject)
    , arms(arms)
{
}

void AstExprMatch::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        visitAttributes(attributes, visitor);
        visitMatch(subject, arms, visitor);
    }
}

AstStatMatch::AstStatMatch(const Location& location, const AstMatchSubject& subject, const AstArray<AstMatchArm>& arms, bool hasEnd)
    : AstStat(ClassIndex(), location)
    , subject(subject)
    , arms(arms)
    , hasEnd(hasEnd)
{
}

void AstStatMatch::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        visitAttributes(attributes, visitor);
        visitMatch(subject, arms, visitor);
    }
}

bool AstExprDo::alwaysLeaves() const
{
    return shorthand || gives().empty();
}

std::vector<AstStatGive*> AstExprDo::gives() const
{
    struct GiveFinder : AstVisitor
    {
        std::vector<AstStatGive*> found;

        bool visit(AstStatGive* give) override
        {
            found.push_back(give);
            return false;
        }

        // a nested `do` expression's gives are its own, except the shorthand's (`x or give v`), and a function's body is
        // another function
        bool visit(AstExprDo* expr) override
        {
            return expr->shorthand;
        }

        bool visit(AstExprFunction*) override
        {
            return false;
        }
    };

    GiveFinder finder;
    for (AstStat* stat : body->body)
        stat->visit(&finder);

    return std::move(finder.found);
}

AstExpr* withoutGroups(AstExpr* expr)
{
    while (AstExprGroup* group = expr->as<AstExprGroup>())
        expr = group->expr;

    return expr;
}

AstExprDo* asLeave(AstExpr* operand)
{
    AstExprDo* leave = withoutGroups(operand)->as<AstExprDo>();
    return leave && leave->alwaysLeaves() ? leave : nullptr;
}

AstExprBinary* asLeaveGuard(AstExpr* expr)
{
    AstExprBinary* binary = expr->as<AstExprBinary>();
    bool isAndOr = binary && (binary->op == AstExprBinary::Or || binary->op == AstExprBinary::And);
    return isAndOr && asLeave(binary->right) ? binary : nullptr;
}

AstExprBinary* asOrLeave(AstExpr* expr)
{
    AstExprBinary* guard = asLeaveGuard(expr);
    return guard && guard->op == AstExprBinary::Or ? guard : nullptr;
}

AstExprBinary* asLeaveEitherWay(AstExpr* expr)
{
    AstExprBinary* guard = asOrLeave(expr);
    AstExprBinary* left = guard ? asLeaveGuard(withoutGroups(guard->left)) : nullptr;
    return left && left->op == AstExprBinary::And ? left : nullptr;
}

AstExprOkCoalesce* asOkLeave(AstExpr* expr)
{
    AstExprOkCoalesce* coalesce = expr->as<AstExprOkCoalesce>();
    return coalesce && asLeave(coalesce->right) ? coalesce : nullptr;
}

bool isLeaveStatement(AstExpr* expr)
{
    if (asOkLeave(expr))
        return true;

    AstExprBinary* binary = expr->as<AstExprBinary>();
    while (binary && (binary->op == AstExprBinary::Or || binary->op == AstExprBinary::And))
    {
        if (asLeave(binary->right))
            return true;

        binary = withoutGroups(binary->right)->as<AstExprBinary>();
    }

    return false;
}

AstExprDo::AstExprDo(const Location& location, AstStatBlock* body)
    : AstExpr(ClassIndex(), location)
    , body(body)
{
}

void AstExprDo::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
        body->visit(visitor);
}

AstExprTableComprehension::AstExprTableComprehension(
    const Location& location,
    AstStat* loop,
    AstStatComprehensionItem* item,
    unsigned clauseCount
)
    : AstExpr(ClassIndex(), location)
    , loop(loop)
    , item(item)
    , clauseCount(clauseCount)
{
}

void AstExprTableComprehension::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
        loop->visit(visitor);
}

AstExprPop::AstExprPop(const Location& location, AstExpr* expr)
    : AstExpr(ClassIndex(), location)
    , expr(expr)
{
    luwuOnly = true;
}

void AstExprPop::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
        expr->visit(visitor);
}

AstExprError::AstExprError(const Location& location, const AstArray<AstExpr*>& expressions, unsigned messageIndex)
    : AstExpr(ClassIndex(), location)
    , expressions(expressions)
    , messageIndex(messageIndex)
{
}

AstExprInterpString::AstExprInterpString(const Location& location, const AstArray<AstArray<char>>& strings, const AstArray<AstExpr*>& expressions)
    : AstExpr(ClassIndex(), location)
    , strings(strings)
    , expressions(expressions)
{
}

void AstExprInterpString::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        for (AstExpr* expr : expressions)
            expr->visit(visitor);
    }
}

AstExprSelfClass::AstExprSelfClass(const Location& location, AstExprCall* classOf)
    : AstExpr(ClassIndex(), location)
    , classOf(classOf)
{
}

void AstExprSelfClass::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
        classOf->visit(visitor);
}

AstExprTry::AstExprTry(const Location& location, const Location& tryLocation, AstExpr* expr)
    : AstExpr(ClassIndex(), location)
    , tryLocation(tryLocation)
    , expr(expr)
{
}

void AstExprTry::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
        expr->visit(visitor);
}

AstExprOkStep::AstExprOkStep(const Location& location, AstExpr* expr)
    : AstExpr(ClassIndex(), location)
    , expr(expr)
{
}

void AstExprOkStep::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
        expr->visit(visitor);
}

AstExprOkTest::AstExprOkTest(const Location& location, AstExpr* expr)
    : AstExpr(ClassIndex(), location)
    , expr(expr)
{
}

void AstExprOkTest::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
        expr->visit(visitor);
}

AstExprOkChain::AstExprOkChain(const Location& location, AstExpr* expr)
    : AstExpr(ClassIndex(), location)
    , expr(expr)
{
}

void AstExprOkChain::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
        expr->visit(visitor);
}

AstExprOkCoalesce::AstExprOkCoalesce(const Location& location, AstExpr* left, AstExpr* right, const Position& opPosition)
    : AstExpr(ClassIndex(), location)
    , left(left)
    , right(right)
    , opPosition(opPosition)
{
}

void AstExprOkCoalesce::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        left->visit(visitor);
        right->visit(visitor);
    }
}

AstExprInstantiate::AstExprInstantiate(const Location& location, AstExpr* expr, AstArray<AstTypeOrPack> types)
    : AstExpr(ClassIndex(), location)
    , expr(expr)
    , typeArguments(types)
{
}

void AstExprInstantiate::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        expr->visit(visitor);
        visitTypeOrPackArray(visitor, typeArguments);
    }
}

AstExprGlobDestructure::AstExprGlobDestructure(
    const Location& location,
    const Location& starLocation,
    AstExpr* value,
    AstArray<char> source
)
    : AstExpr(ClassIndex(), location)
    , starLocation(starLocation)
    , value(value)
    , source(source)
{
}

void AstExprGlobDestructure::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
        value->visit(visitor);
}

void AstExprError::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        for (AstExpr* expression : expressions)
            expression->visit(visitor);
    }
}

AstStatBlock::AstStatBlock(const Location& location, const AstArray<AstStat*>& body, bool hasEnd)
    : AstStat(ClassIndex(), location)
    , body(body)
    , hasEnd(hasEnd)
{
}

void AstStatBlock::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        for (AstStat* stat : body)
            stat->visit(visitor);
    }
}

AstStatIf::AstStatIf(
    const Location& location,
    AstExpr* condition,
    AstStatBlock* thenbody,
    AstStat* elsebody,
    const std::optional<Location>& thenLocation,
    const std::optional<Location>& elseLocation,
    const Location& ifLocation
)
    : AstStat(ClassIndex(), location)
    , condition(condition)
    , thenbody(thenbody)
    , elsebody(elsebody)
    , thenLocation(thenLocation)
    , elseLocation(elseLocation)
    , ifLocation(ifLocation)
{
}

Location AstStatIf::conditionLocation() const
{
    return ifConditionLocation(condition, clauses);
}

void AstStatIf::visitCondition(AstVisitor* visitor)
{
    visitIfCondition(condition, clauses, visitor);
}

void AstStatIf::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        visitAttributes(attributes, visitor);
        visitCondition(visitor);
        thenbody->visit(visitor);

        if (elsebody)
            elsebody->visit(visitor);
    }
}

AstStatWhile::AstStatWhile(
    const Location& location,
    AstExpr* condition,
    AstStatBlock* body,
    bool hasDo,
    const Location& doLocation,
    const Location& whileLocation
)
    : AstStat(ClassIndex(), location)
    , condition(condition)
    , body(body)
    , hasDo(hasDo)
    , doLocation(doLocation)
    , whileLocation(whileLocation)
{
}

Location AstStatWhile::conditionLocation() const
{
    return ifConditionLocation(condition, clauses);
}

void AstStatWhile::visitCondition(AstVisitor* visitor)
{
    visitIfCondition(condition, clauses, visitor);
}

void AstStatWhile::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        visitCondition(visitor);
        body->visit(visitor);
    }
}

AstStatRepeat::AstStatRepeat(
    const Location& location,
    AstExpr* condition,
    AstStatBlock* body,
    bool DEPRECATED_hasUntil,
    const Location& repeatLocation,
    const Location& untilLocation
)
    : AstStat(ClassIndex(), location)
    , condition(condition)
    , body(body)
    , DEPRECATED_hasUntil(DEPRECATED_hasUntil)
    , repeatLocation(repeatLocation)
    , untilLocation(untilLocation)
{
}

void AstStatRepeat::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        body->visit(visitor);
        condition->visit(visitor);
    }
}

AstStatBreak::AstStatBreak(const Location& location)
    : AstStat(ClassIndex(), location)
{
}

void AstStatBreak::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    visitor->visit(this);
}

AstStatGive::AstStatGive(const Location& location, AstExpr* value)
    : AstStat(ClassIndex(), location)
    , value(value)
{
}

void AstStatGive::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (!visitor->visit(this))
        return;

    if (item)
        item->visit(visitor);
    else
        value->visit(visitor);
}

AstStatComprehensionItem::AstStatComprehensionItem(const Location& location, AstExpr* key, AstExpr* value)
    : AstStat(ClassIndex(), location)
    , key(key)
    , value(value)
{
}

void AstStatComprehensionItem::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        if (key)
            key->visit(visitor);
        value->visit(visitor);
    }
}

AstStatContinue::AstStatContinue(const Location& location)
    : AstStat(ClassIndex(), location)
{
}

void AstStatContinue::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    visitor->visit(this);
}

AstStatReturn::AstStatReturn(const Location& location, const AstArray<AstExpr*>& list, const Location& returnLocation)
    : AstStat(ClassIndex(), location)
    , list(list)
    , returnLocation(returnLocation)
{
}

void AstStatReturn::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        visitAttributes(attributes, visitor);

        for (AstExpr* expr : list)
            expr->visit(visitor);
    }
}

AstStatExpr::AstStatExpr(const Location& location, AstExpr* expr)
    : AstStat(ClassIndex(), location)
    , expr(expr)
{
}

void AstStatExpr::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
        expr->visit(visitor);
}

AstStatLocal::AstStatLocal(
    const Location& location,
    const AstArray<AstLocal*>& vars,
    const AstArray<AstExpr*>& values,
    const std::optional<Location>& equalsSignLocation,
    bool isConst
)
    : AstStat(ClassIndex(), location)
    , vars(vars)
    , values(values)
    , isConst(isConst)
    , equalsSignLocation(equalsSignLocation)
{
}

void AstStatLocal::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        visitAttributes(attributes, visitor);

        for (AstLocal* var : vars)
        {
            if (var->annotation)
                var->annotation->visit(visitor);
        }

        for (AstExpr* expr : values)
            expr->visit(visitor);
    }
}

AstStatFor::AstStatFor(
    const Location& location,
    AstLocal* var,
    AstExpr* from,
    AstExpr* to,
    AstExpr* step,
    AstStatBlock* body,
    bool hasDo,
    const Location& doLocation,
    const Location& forLocation
)
    : AstStat(ClassIndex(), location)
    , var(var)
    , from(from)
    , to(to)
    , step(step)
    , body(body)
    , hasDo(hasDo)
    , doLocation(doLocation)
    , forLocation(forLocation)
{
}

void AstStatFor::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        if (var->annotation)
            var->annotation->visit(visitor);

        from->visit(visitor);
        to->visit(visitor);

        if (step)
            step->visit(visitor);

        body->visit(visitor);
    }
}

AstStatForIn::AstStatForIn(
    const Location& location,
    const AstArray<AstLocal*>& vars,
    const AstArray<AstExpr*>& values,
    AstStatBlock* body,
    bool hasIn,
    const Location& inLocation,
    bool hasDo,
    const Location& doLocation,
    const Location& forLocation
)
    : AstStat(ClassIndex(), location)
    , vars(vars)
    , values(values)
    , body(body)
    , hasIn(hasIn)
    , inLocation(inLocation)
    , hasDo(hasDo)
    , doLocation(doLocation)
    , forLocation(forLocation)
{
}

void AstStatForIn::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        for (AstLocal* var : vars)
        {
            if (var->annotation)
                var->annotation->visit(visitor);
        }

        for (AstExpr* expr : values)
            expr->visit(visitor);

        body->visit(visitor);
    }
}

AstStatAssign::AstStatAssign(const Location& location, const AstArray<AstExpr*>& vars, const AstArray<AstExpr*>& values)
    : AstStat(ClassIndex(), location)
    , vars(vars)
    , values(values)
{
}

void AstStatAssign::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        visitAttributes(attributes, visitor);

        for (AstExpr* lvalue : vars)
            lvalue->visit(visitor);

        for (AstExpr* expr : values)
            expr->visit(visitor);
    }
}

AstStatCompoundAssign::AstStatCompoundAssign(const Location& location, AstExprBinary::Op op, AstExpr* var, AstExpr* value)
    : AstStat(ClassIndex(), location)
    , op(op)
    , var(var)
    , value(value)
{
}

void AstStatCompoundAssign::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        var->visit(visitor);
        value->visit(visitor);
    }
}

AstStatPush::AstStatPush(const Location& location, AstExpr* target, const Location& opLocation, const AstArray<AstExpr*>& values)
    : AstStat(ClassIndex(), location)
    , target(target)
    , opLocation(opLocation)
    , values(values)
{
    luwuOnly = true;
}

void AstStatPush::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        target->visit(visitor);

        for (AstExpr* value : values)
            value->visit(visitor);
    }
}

AstStatOkAssign::AstStatOkAssign(const Location& location, AstExpr* var, AstExpr* read, AstExpr* value, const Position& opPosition)
    : AstStat(ClassIndex(), location)
    , var(var)
    , read(read)
    , value(value)
    , opPosition(opPosition)
{
}

void AstStatOkAssign::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        var->visit(visitor);
        value->visit(visitor);
    }
}

AstStatFunction::AstStatFunction(const Location& location, AstExpr* name, AstExprFunction* func, const Location& functionLocation)
    : AstStat(ClassIndex(), location)
    , name(name)
    , func(func)
    , functionLocation(functionLocation)
{
}

void AstStatFunction::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        name->visit(visitor);
        func->visit(visitor);
    }
}

AstStatLocalFunction::AstStatLocalFunction(
    const Location& location,
    AstLocal* name,
    AstExprFunction* func,
    bool isConst,
    Position constKeywordBegin,
    const Location& keywordLocation,
    const Location& functionLocation
)
    : AstStat(ClassIndex(), location)
    , name(name)
    , func(func)
    , isConst(isConst)
    , constKeywordBegin(constKeywordBegin)
    , keywordLocation(keywordLocation)
    , functionLocation(functionLocation)
{
}

void AstStatLocalFunction::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
        func->visit(visitor);
}

AstStatTypeAlias::AstStatTypeAlias(
    const Location& location,
    const AstName& name,
    const Location& nameLocation,
    const AstArray<AstGenericType*>& generics,
    const AstArray<AstGenericTypePack*>& genericPacks,
    AstType* type,
    bool exported,
    const Location& typeLocation
)
    : AstStat(ClassIndex(), location)
    , name(name)
    , nameLocation(nameLocation)
    , generics(generics)
    , genericPacks(genericPacks)
    , type(type)
    , exported(exported)
    , typeLocation(typeLocation)
{
}

AstTypeReference* AstStatTypeAlias::destructuredReference() const
{
    if (!destructure && !destructuredFrom)
        return nullptr;

    return type->as<AstTypeReference>();
}

void AstStatTypeAlias::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        visitAttributes(attributes, visitor);
        visitGenerics(generics, genericPacks, visitor);

        type->visit(visitor);

        if (errorHint)
            errorHint->visit(visitor);
    }
}

AstStatTypeFunction::AstStatTypeFunction(
    const Location& location,
    const AstName& name,
    const Location& nameLocation,
    AstExprFunction* body,
    bool exported,
    bool hasErrors
)
    : AstStat(ClassIndex(), location)
    , name(name)
    , nameLocation(nameLocation)
    , body(body)
    , exported(exported)
    , hasErrors(hasErrors)
{
}

void AstStatTypeFunction::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
        body->visit(visitor);
}

AstStatDeclareGlobal::AstStatDeclareGlobal(
    const Location& location,
    const AstName& name,
    const Location& nameLocation,
    AstType* type,
    const Location& declareLocation
)
    : AstStat(ClassIndex(), location)
    , name(name)
    , nameLocation(nameLocation)
    , type(type)
    , declareLocation(declareLocation)
{
}

void AstStatDeclareGlobal::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this) && type)
        type->visit(visitor);
}

AstStatDeclareFunction::AstStatDeclareFunction(
    const Location& location,
    const AstName& name,
    const Location& nameLocation,
    const AstArray<AstGenericType*>& generics,
    const AstArray<AstGenericTypePack*>& genericPacks,
    const AstTypeList& params,
    const AstArray<AstArgumentName>& paramNames,
    bool vararg,
    const Location& varargLocation,
    AstTypePack* retTypes,
    const Location& declareLocation,
    const Location& functionLocation
)
    : AstStat(ClassIndex(), location)
    , attributes()
    , name(name)
    , nameLocation(nameLocation)
    , generics(generics)
    , genericPacks(genericPacks)
    , params(params)
    , paramNames(paramNames)
    , vararg(vararg)
    , varargLocation(varargLocation)
    , retTypes(retTypes)
    , declareLocation(declareLocation)
    , functionLocation(functionLocation)
{
}

AstStatClass::AstStatClass(
    const Location& location,
    AstLocal* name,
    AstArray<AstClassMember> members,
    bool exported,
    const Location& keywordLocation,
    const AstArray<AstGenericType*>& generics,
    const AstArray<AstGenericTypePack*>& genericPacks,
    AstClassPrimaryConstructor* primaryConstructor
)
    : AstStat(ClassIndex(), location)
    , name(name)
    , members(members)
    , exported(exported)
    , generics(generics)
    , genericPacks(genericPacks)
    , primaryConstructor(primaryConstructor)
    , keywordLocation(keywordLocation)
{
    LUAU_ASSERT(FFlag::LuwuClasses);

    // Luwu Classes (rfcs/classes): upstream Luau is designing its own class syntax, and we don't know what
    // it will settle on, so every class declaration counts as Luwu-only.
    luwuOnly = true;
}

void AstStatClass::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    LUAU_ASSERT(FFlag::LuwuClasses);
    if (visitor->visit(this))
    {
        visitAttributes(attributes, visitor);

        for (AstGenericType* generic : generics)
            generic->visit(visitor);

        for (AstGenericTypePack* genericPack : genericPacks)
            genericPack->visit(visitor);

        if (extendsBase)
            extendsBase->visit(visitor);

        if (primaryConstructor)
        {
            for (AstLocal* arg : primaryConstructor->args)
            {
                visitAttributes(arg->attributes, visitor);

                if (arg->annotation)
                    arg->annotation->visit(visitor);
            }

            for (AstExpr* argDefault : primaryConstructor->argsDefaults)
            {
                if (argDefault)
                    argDefault->visit(visitor);
            }
        }

        auto visitTraitRefs = [&](const AstArray<AstClassTraitRef>& refs)
        {
            for (const AstClassTraitRef& ref : refs)
            {
                ref.trait->visit(visitor);

                for (const AstTypeOrPack& param : ref.typeArguments)
                {
                    if (param.type)
                        param.type->visit(visitor);
                    else if (param.typePack)
                        param.typePack->visit(visitor);
                }

                for (AstExpr* arg : ref.args)
                    arg->visit(visitor);
            }
        };

        visitTraitRefs(needs);
        visitTraitRefs(implements);

        for (const auto& member : members)
        {
            Luau::visit(
                overloaded{
                    [&](const AstClassProperty& prop)
                    {
                        visitAttributes(prop.attributes, visitor);

                        if (prop.qualifiedTrait)
                            prop.qualifiedTrait->visit(visitor);
                        if (prop.ty)
                            prop.ty->visit(visitor);
                        if (prop.defaultValue)
                            prop.defaultValue->visit(visitor);
                    },
                    [&](const AstClassMethod& method)
                    {
                        if (method.qualifiedTrait)
                            method.qualifiedTrait->visit(visitor);

                        method.function->visit(visitor);
                    }
                },
                member
            );
        }

        for (const AstClassNestedDeclaration& nested : nestedDeclarations)
        {
            if (nested.typeAlias)
                nested.typeAlias->visit(visitor);
            else if (nested.classDecl)
                nested.classDecl->visit(visitor);
        }
    }
}

const char* AstStatClass::declaredName() const
{
    return writtenName.value ? writtenName.value : memberName();
}

const char* AstStatClass::memberName() const
{
    // only a nested class's name has a `.`, which no identifier can
    const char* dot = strrchr(name->name.value, '.');
    return dot ? dot + 1 : name->name.value;
}

const AstClassProperty* AstStatClass::tagField() const
{
    for (const AstClassMember& member : members)
    {
        const AstClassProperty* prop = member.get_if<AstClassProperty>();
        if (prop && prop->placement == AstClassMemberPlacement::Default && !prop->inheritPattern)
            return prop;
    }

    return nullptr;
}

bool AstStatClass::isSealed() const
{
    return isEnum;
}

const char* AstStatClass::kindName() const
{
    if (isEnum)
        return "enum";
    // Luwu Tags (rfcs/tags.md)
    if (tagKind != AstTagKind::None)
        return tagKind == AstTagKind::Class ? "tag class" : "tag";
    return isTrait ? "trait" : "class";
}

Location AstClassNestedDeclaration::location() const
{
    Location declaration = typeAlias ? typeAlias->location : classDecl->location;
    std::optional<Location> variantWord = variantLocation ? variantLocation : associatedLocation;
    Location start = qualifierLocation ? *qualifierLocation : variantWord ? *variantWord : declaration;
    return Location(start, declaration);
}

uint8_t classPlacementBits(const AstClassNestedDeclaration& nested)
{
    if (!nested.inheritPattern && nested.placement == AstClassMemberPlacement::Default)
        return AstClassInherit_Own;

    return classPlacementBits(nested.placement, nested.inheritPattern, /* isField */ true);
}

bool reachesImplementingClasses(const AstClassNestedDeclaration& nested)
{
    return (classPlacementBits(nested) & AstClassInherit_Classes) != 0;
}

std::string toString(AstClassMemberVisibility visibility)
{
    switch (visibility)
    {
    case AstClassMemberVisibility::Public:
        return "public";
    case AstClassMemberVisibility::Private:
        return "private";
    default:
        return "unknown";
    }
}

const char* toString(AstClassMemberPlacement placement)
{
    switch (placement)
    {
    case AstClassMemberPlacement::Shared:
        return "shared";
    case AstClassMemberPlacement::Static:
        return "static";
    case AstClassMemberPlacement::TraitOnly:
        return "own";
    case AstClassMemberPlacement::Default:
        break;
    }

    return nullptr;
}

const char* toString(AstClassInheritWord word)
{
    switch (word)
    {
    case AstClassInherit_Own:
        return "own";
    case AstClassInherit_Classes:
        return "classes";
    case AstClassInherit_Objects:
        return "objects";
    case AstClassInherit_Traits:
        return "traits";
    case AstClassInherit_Tags:
        return "tags";
    }

    return nullptr;
}

ClassMemberNamePlacement toClassMemberNamePlacement(AstClassMemberPlacement placement)
{
    switch (placement)
    {
    case AstClassMemberPlacement::Static:
        return ClassMemberNamePlacement::Static;
    case AstClassMemberPlacement::TraitOnly:
        return ClassMemberNamePlacement::TraitOnly;
    case AstClassMemberPlacement::Shared:
    case AstClassMemberPlacement::Default:
        break;
    }

    return ClassMemberNamePlacement::Shared;
}

AstClassMemberPlacement classMemberPlacementIn(bool isTrait, AstClassMemberPlacement placement)
{
    if (!isTrait && placement == AstClassMemberPlacement::TraitOnly)
        return AstClassMemberPlacement::Static;
    return placement;
}

bool isInlineIntegerConstant(const AstExprConstantInteger* literal, bool negated)
{
    bool negatedUnsigned = negated && isUnsignedIntegerMode(IntegerMode(literal->mode));
    return literal->parseResult != ConstantNumberParseResult::HeapInteger && !negatedUnsigned;
}

bool isConstantClassDefault(AstExpr* expr)
{
    while (AstExprGroup* group = expr->as<AstExprGroup>())
        expr = group->expr;

    if (expr->is<AstExprConstantNil>() || expr->is<AstExprConstantBool>() || expr->is<AstExprConstantNumber>() ||
        expr->is<AstExprConstantString>())
        return true;

    if (AstExprConstantInteger* literal = expr->as<AstExprConstantInteger>())
        return isInlineIntegerConstant(literal, /* negated= */ false);

    // `-1` parses as a unary op over a literal. Numeric literals only: `-"5"` is coerced and `-true`
    // raises when the code runs. Neither is a constant the class can hold.
    if (AstExprUnary* unary = expr->as<AstExprUnary>(); unary && unary->op == AstExprUnary::Op::Minus)
    {
        AstExpr* operand = unary->expr;

        while (AstExprGroup* group = operand->as<AstExprGroup>())
            operand = group->expr;

        AstExprConstantInteger* literal = operand->as<AstExprConstantInteger>();
        return operand->is<AstExprConstantNumber>() || (literal && isInlineIntegerConstant(literal, /* negated= */ true));
    }

    return false;
}

bool hasSelfParameter(const AstExprFunction& fn)
{
    return fn.args.size > 0 && fn.args.data[0]->name == "self";
}

bool hasClassParameter(const AstExprFunction& fn)
{
    return fn.args.size > 0 && fn.args.data[0]->name == "Self";
}

AstClassMemberPlacement effectivePlacement(const AstClassMethod& method)
{
    return effectivePlacement(method.placement, method.functionName, *method.function);
}

AstClassMemberPlacement effectivePlacement(AstClassMemberPlacement placement, AstName name, const AstExprFunction& function)
{
    if (placement != AstClassMemberPlacement::Default)
        return placement;

    // with the placement modifiers off, objects read every function of a class
    if (!FFlag::LuwuTraits)
        return AstClassMemberPlacement::Shared;

    if (const ClassMemberName* special = findClassMemberName(name.value))
    {
        // the class value's own metamethod takes the class as `Self`
        if (special->onValues && hasClassParameter(function))
            return AstClassMemberPlacement::Static;

        switch (special->placement)
        {
        case ClassMemberNamePlacement::Static:
            return AstClassMemberPlacement::Static;
        case ClassMemberNamePlacement::TraitOnly:
            return AstClassMemberPlacement::TraitOnly;
        case ClassMemberNamePlacement::Shared:
            return AstClassMemberPlacement::Shared;
        }
    }

    return hasSelfParameter(function) ? AstClassMemberPlacement::Shared : AstClassMemberPlacement::Static;
}

uint8_t classPlacementBits(AstClassMemberPlacement placement, const AstClassInheritPattern* pattern, bool isField)
{
    if (pattern)
        return pattern->bits;

    const uint8_t onValue = AstClassInherit_Own | AstClassInherit_Classes;
    // Luwu Tags (rfcs/tags.md): `shared` is `inherit(own & classes & objects & tags)`
    const uint8_t values = AstClassInherit_Objects | (FFlag::DebugLuwuTags ? AstClassInherit_Tags : 0);

    switch (placement)
    {
    case AstClassMemberPlacement::Static:
        return onValue;
    case AstClassMemberPlacement::TraitOnly:
        return AstClassInherit_Own;
    case AstClassMemberPlacement::Shared:
        return onValue | values;
    case AstClassMemberPlacement::Default:
        break;
    }

    return isField ? AstClassInherit_Objects : onValue | values;
}

uint8_t classPlacementBits(const AstClassProperty& prop)
{
    return classPlacementBits(prop.placement, prop.inheritPattern, /* isField */ true);
}

uint8_t classPlacementBits(const AstClassMethod& method)
{
    return classPlacementBits(effectivePlacement(method), method.inheritPattern, /* isField */ false);
}

bool isObjectField(const AstClassProperty& prop)
{
    uint8_t bits = classPlacementBits(prop);
    bool perObject = (bits & AstClassInherit_Objects) != 0 && (bits & (AstClassInherit_Own | AstClassInherit_Classes)) == 0;
    return perObject && !prop.scopedLocation && !prop.qualifiedTrait;
}

bool isClassOnlyPlacement(uint8_t bits)
{
    return (bits & (AstClassInherit_Own | AstClassInherit_Classes)) != 0 && (bits & AstClassInherit_Objects) == 0;
}

uint8_t valueMetamethodBits(const AstClassMethod& method)
{
    const ClassMemberName* special = findClassMemberName(method.functionName.value);
    if (!special || !special->onValues || method.qualifiedTrait || method.scopedLocation)
        return 0;

    const uint8_t onValue = AstClassInherit_Own | AstClassInherit_Classes;
    bool placementWritten = method.placement != AstClassMemberPlacement::Default || method.inheritPattern;
    if (!placementWritten)
        return hasClassParameter(*method.function) ? onValue : 0;

    return classPlacementBits(method) & onValue;
}

bool isValueMetamethod(const AstClassMethod& method, bool inTrait)
{
    uint8_t valueBits = valueMetamethodBits(method);
    if (valueBits == 0 || (classPlacementBits(method) & (AstClassInherit_Objects | AstClassInherit_Traits | AstClassInherit_Tags)) != 0)
        return false;

    // in a class, `own` and `classes` both mean the class value
    return !inTrait || valueBits == AstClassInherit_Own;
}

// The name and location of the name of `member`
static std::pair<const char*, Location> classMemberName(const AstClassMember& member)
{
    if (const AstClassProperty* prop = member.get_if<AstClassProperty>())
        return {prop->name.value, prop->nameLocation};

    const AstClassMethod* method = member.get_if<AstClassMethod>();
    return {method->functionName.value, method->nameLocation};
}

std::optional<unsigned> classNumericalFieldPosition(AstName name)
{
    // the largest position LOP_GETPOSITIONAL reaches is far below this; it only keeps the number from overflowing
    constexpr unsigned kLargestReadPosition = 100000;

    if (!name.value || name.value[0] < '1' || name.value[0] > '9')
        return std::nullopt;

    unsigned position = 0;
    for (const char* c = name.value; *c; ++c)
    {
        if (*c < '0' || *c > '9' || position > kLargestReadPosition)
            return std::nullopt;

        position = position * 10 + unsigned(*c - '0');
    }

    return position;
}

bool classParametersWritePositions(const AstClassPrimaryConstructor& ctor)
{
    for (const AstClassPrimaryConstructorParamQualifiers& qualifiers : ctor.argsQualifiers)
        if (qualifiers.positionModifier)
            return true;

    return false;
}

std::optional<unsigned> classFieldWrittenPosition(const AstClassProperty& prop)
{
    if (std::optional<unsigned> numerical = classNumericalFieldPosition(prop.name))
        return numerical;
    if (prop.positionModifier)
        return prop.positionModifier->position;
    return std::nullopt;
}

AstClassPositions::AstClassPositions(const AstStatClass& cls)
{
    auto claim = [&](std::vector<AstClassPosition>& list, unsigned position, const AstClassPosition& member)
    {
        if (position == 0)
            return;

        if (list.size() < position)
            list.resize(position);

        AstClassPosition& slot = list[position - 1];
        if (slot.name.value)
            overlaps.push_back({slot, member, position});
        else
            slot = member;
    };

    // a position written on a body field, or spelled by its numerical name
    auto writtenPosition = [](const AstClassProperty& prop) -> std::optional<std::optional<unsigned>>
    {
        if (std::optional<unsigned> numerical = classNumericalFieldPosition(prop.name))
            return numerical;
        if (prop.positionModifier)
            return prop.positionModifier->position;
        return std::nullopt;
    };

    auto positionLocation = [](const AstClassProperty& prop)
    {
        return prop.positionModifier ? prop.positionModifier->location : prop.nameLocation;
    };

    // A trait's parameters become fields of the classes implementing it, which have their own constructors and positions
    const AstClassPrimaryConstructor* ctor = cls.isTrait ? nullptr : cls.primaryConstructor;

    // the object field in the body that restates a parameter
    auto restatement = [&](AstName name) -> const AstClassProperty*
    {
        for (const AstClassMember& member : cls.members)
            if (const AstClassProperty* prop = member.get_if<AstClassProperty>(); prop && prop->name == name && isObjectField(*prop))
                return prop;
        return nullptr;
    };

    // the parameters whose position comes from their index, claimed after every written position. A list with a
    // `position(...)` modifier gives none.
    std::vector<size_t> implicitParameters;
    bool writesPositions = ctor && classParametersWritePositions(*ctor);

    for (size_t i = 0; ctor && i < ctor->args.size; ++i)
    {
        AstLocal* param = ctor->args.data[i];
        const AstClassProperty* restated = restatement(param->name);
        AstClassPosition member{param->name, param->location};

        std::optional<std::optional<unsigned>> written;
        if (std::optional<unsigned> numerical = classNumericalFieldPosition(param->name))
            written = numerical;
        else if (i < ctor->argsQualifiers.size && ctor->argsQualifiers.data[i].positionModifier)
        {
            const AstClassPositionModifier& modifier = *ctor->argsQualifiers.data[i].positionModifier;
            written = modifier.position;
            member.location = modifier.location;
            member.fromModifier = true;
        }

        if (restated && restated->positionModifier)
        {
            written = restated->positionModifier->position;
            member.location = restated->positionModifier->location;
            member.fromModifier = true;
        }

        if (!written && !writesPositions)
            implicitParameters.push_back(i);
        else if (written && *written)
            claim(objects, **written, member);
    }

    for (const AstClassMember& member : cls.members)
    {
        const AstClassProperty* prop = member.get_if<AstClassProperty>();
        if (!prop || prop->qualifiedTrait || prop->scopedLocation)
            continue;

        bool parameterField = false;
        for (size_t i = 0; ctor && i < ctor->args.size; ++i)
            parameterField = parameterField || (ctor->args.data[i]->name == prop->name && isObjectField(*prop));
        if (parameterField)
            continue;

        std::optional<std::optional<unsigned>> written = writtenPosition(*prop);
        if (!written || !*written)
            continue;

        AstClassPosition position{prop->name, positionLocation(*prop), prop->positionModifier.has_value()};
        uint8_t bits = classPlacementBits(*prop);

        // A trait's own value reads its `own` members, and its classes' values the `classes` ones and the ones it expects
        // as their own. In a class, `own` and `classes` both mean the class value.
        bool expected = prop->expectLocation.has_value();
        bool onValue = cls.isTrait ? (bits & AstClassInherit_Own) && !expected : (bits & (AstClassInherit_Own | AstClassInherit_Classes)) != 0;
        bool onClassValues = cls.isTrait && ((bits & AstClassInherit_Classes) || (expected && (bits & AstClassInherit_Own)));

        if (onValue)
            claim(values, **written, position);
        if (onClassValues)
            claim(classValues, **written, position);
        if (bits & AstClassInherit_Objects)
            claim(objects, **written, position);
    }

    for (size_t i : implicitParameters)
    {
        bool taken = i < objects.size() && objects[i].name.value;
        if (!taken)
            claim(objects, unsigned(i + 1), AstClassPosition{ctor->args.data[i]->name, ctor->args.data[i]->location});
    }
}

AstClassMemberIndex::AstClassMemberIndex(const AstStatClass& cls)
    : primaryConstructor(cls.primaryConstructor)
{
    hasConstructor = primaryConstructor != nullptr;

    for (const AstClassMember& member : cls.members)
    {
        const AstClassProperty* prop = member.get_if<AstClassProperty>();
        const AstClassMethod* method = member.get_if<AstClassMethod>();
        bool expected = prop ? prop->expectLocation.has_value() : method->expectLocation.has_value();

        if (method && method->functionName == "__init")
        {
            hasConstructor = true;
            expectsInit |= expected;
        }
        else if (method && method->functionName == "__create" && !expected)
            definesCreate = true;
        else if (method && method->functionName == "__wrap")
            definesWrap = true;

        bool qualified = prop ? prop->qualifiedTrait != nullptr : method->qualifiedTrait != nullptr;
        if (qualified)
            continue;

        Entry& entry = entries[classMemberName(member).first];
        if (!entry.member)
            entry.member = &member;
        if (!entry.provided && !expected)
            entry.provided = &member;

        if (prop)
        {
            entry.objectField |= isObjectField(*prop);
            entry.fieldHasDefault |= prop->defaultValue != nullptr;
        }
    }

    if (primaryConstructor)
    {
        for (size_t i = 0; i < primaryConstructor->args.size; ++i)
        {
            Entry& entry = entries[primaryConstructor->args.data[i]->name.value];
            if (!entry.parameter)
                entry.parameter = i;
        }
    }
}

const AstClassMemberIndex::Entry* AstClassMemberIndex::find(std::string_view name) const
{
    auto it = entries.find(name);
    return it != entries.end() ? &it->second : nullptr;
}

std::optional<Location> AstClassMemberIndex::location(std::string_view name) const
{
    const Entry* entry = find(name);
    if (entry && entry->member)
        return classMemberName(*entry->member).second;

    if (primaryConstructor && name == "__init")
        return primaryConstructor->argLocation;

    if (entry && entry->parameter)
        return primaryConstructor->args.data[*entry->parameter]->location;

    return std::nullopt;
}

std::optional<Location> AstClassMemberIndex::providedLocation(std::string_view name) const
{
    const Entry* entry = find(name);
    if (entry && entry->provided)
        return classMemberName(*entry->provided).second;

    return std::nullopt;
}

template<>
std::optional<AstClassMemberVisibility> fromString<AstClassMemberVisibility>(std::string_view s)
{
    if (s == "public")
        return AstClassMemberVisibility::Public;
    if (s == "private")
        return AstClassMemberVisibility::Private;
    return std::nullopt;
}

AstStatDeclareFunction::AstStatDeclareFunction(
    const Location& location,
    const AstArray<AstAttr*>& attributes,
    const AstName& name,
    const Location& nameLocation,
    const AstArray<AstGenericType*>& generics,
    const AstArray<AstGenericTypePack*>& genericPacks,
    const AstTypeList& params,
    const AstArray<AstArgumentName>& paramNames,
    bool vararg,
    const Location& varargLocation,
    AstTypePack* retTypes,
    const Location& declareLocation,
    const Location& functionLocation
)
    : AstStat(ClassIndex(), location)
    , attributes(attributes)
    , name(name)
    , nameLocation(nameLocation)
    , generics(generics)
    , genericPacks(genericPacks)
    , params(params)
    , paramNames(paramNames)
    , vararg(vararg)
    , varargLocation(varargLocation)
    , retTypes(retTypes)
    , declareLocation(declareLocation)
    , functionLocation(functionLocation)
{
}

void AstStatDeclareFunction::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        visitAttributes(attributes, visitor);
        visitGenerics(generics, genericPacks, visitor);

        visitTypeList(visitor, params);
        retTypes->visit(visitor);
        if (errorHint)
            errorHint->visit(visitor);
    }
}

bool AstStatDeclareFunction::isCheckedFunction() const
{
    for (const AstAttr* attr : attributes)
    {
        if (attr->type == AstAttr::Type::Checked)
            return true;
    }

    return false;
}

bool AstStatDeclareFunction::hasAttribute(AstAttr::Type attributeType) const
{
    return hasAttributeInArray(attributes, attributeType);
}

AstAttr* AstStatDeclareFunction::getAttribute(const AstAttr::Type attributeType) const
{
    return findAttributeInArray(attributes, attributeType);
}

AstStatDeclareExternType::AstStatDeclareExternType(
    const Location& location,
    const AstName& name,
    std::optional<AstName> superName,
    const AstArray<AstDeclaredExternTypeProperty>& props,
    const Location& declareLocation,
    const Location& classLocation,
    const std::optional<Location>& extendsLocation,
    AstTableIndexer* indexer,
    const AstArray<AstGenericType*>& generics,
    const AstArray<AstGenericTypePack*>& genericPacks
)
    : AstStat(ClassIndex(), location)
    , name(name)
    , superName(superName)
    , props(props)
    , indexer(indexer)
    , generics(generics)
    , genericPacks(genericPacks)
    , declareLocation(declareLocation)
    , classLocation(classLocation)
    , extendsLocation(extendsLocation)
{
    // Luwu Generic Nominals (rfcs/generics-on-extern-types.md): upstream Luau parses no generic parameters on an
    // extern type or on its methods.
    // A method isn't a node of its own, so a generic method marks the whole declaration.
    if (generics.size > 0 || genericPacks.size > 0)
        luwuOnly = true;

    for (const AstDeclaredExternTypeProperty& prop : props)
    {
        const AstTypeFunction* method = prop.isMethod ? prop.ty->as<AstTypeFunction>() : nullptr;
        bool isGenericMethod = method && (method->generics.size > 0 || method->genericPacks.size > 0);
        if (isGenericMethod)
            luwuOnly = true;
    }
}

void AstStatDeclareExternType::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        visitGenerics(generics, genericPacks, visitor);

        for (const AstDeclaredExternTypeProperty& prop : props)
            prop.ty->visit(visitor);

        if (indexer)
        {
            visitAttributes(indexer->attributes, visitor);
            indexer->indexType->visit(visitor);
            indexer->resultType->visit(visitor);
        }
    }
}

AstStatDeclareClass::AstStatDeclareClass(const Location& location, AstStatClass* shape, std::optional<Location> declareLocation)
    : AstStat(ClassIndex(), location)
    , shape(shape)
    , declareLocation(declareLocation)
{
    luwuOnly = true;
}

// Only the declared class's type annotations: its functions have no bodies, and its name is not a local.
void AstStatDeclareClass::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (!visitor->visit(this))
        return;

    for (AstGenericType* generic : shape->generics)
        generic->visit(visitor);

    for (AstGenericTypePack* genericPack : shape->genericPacks)
        genericPack->visit(visitor);

    if (shape->primaryConstructor)
    {
        for (AstLocal* arg : shape->primaryConstructor->args)
        {
            if (arg->annotation)
                arg->annotation->visit(visitor);
        }
    }

    for (const AstClassMember& member : shape->members)
    {
        if (const AstClassProperty* prop = member.get_if<AstClassProperty>())
        {
            if (prop->ty)
                prop->ty->visit(visitor);
        }
        else if (const AstClassMethod* method = member.get_if<AstClassMethod>())
        {
            AstExprFunction* function = method->function;

            for (AstGenericType* generic : function->generics)
                generic->visit(visitor);

            for (AstGenericTypePack* genericPack : function->genericPacks)
                genericPack->visit(visitor);

            for (AstLocal* arg : function->args)
            {
                if (arg->annotation)
                    arg->annotation->visit(visitor);
            }

            if (function->varargAnnotation)
                function->varargAnnotation->visit(visitor);

            if (function->returnAnnotation)
                function->returnAnnotation->visit(visitor);

            if (function->errorHint)
                function->errorHint->visit(visitor);
        }
    }
}

AstStatError::AstStatError(
    const Location& location,
    const AstArray<AstExpr*>& expressions,
    const AstArray<AstStat*>& statements,
    unsigned messageIndex
)
    : AstStat(ClassIndex(), location)
    , expressions(expressions)
    , statements(statements)
    , messageIndex(messageIndex)
{
}

void AstStatError::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        for (AstNode* expression : expressions)
            expression->visit(visitor);

        for (AstNode* statement : statements)
            statement->visit(visitor);
    }
}

AstTypeReference::AstTypeReference(
    const Location& location,
    std::optional<AstName> prefix,
    AstName name,
    std::optional<Location> prefixLocation,
    const Location& nameLocation,
    bool hasParameterList,
    const AstArray<AstTypeOrPack>& parameters,
    AstLocal* prefixLocal
)
    : AstType(ClassIndex(), location)
    , hasParameterList(hasParameterList)
    , prefix(prefix)
    , prefixLocation(prefixLocation)
    , prefixLocal(prefixLocal)
    , name(name)
    , nameLocation(nameLocation)
    , parameters(parameters)
{
}

void AstTypeReference::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        for (const AstTypeReferenceQualifier& qualifier : qualifiers)
            visitTypeOrPackArray(visitor, qualifier.parameters);

        visitTypeOrPackArray(visitor, parameters);
    }
}

std::string AstTypeReference::prefixKey() const
{
    LUAU_ASSERT(prefix);
    std::string key = nestedName.value ? nestedName.value : prefix->value;
    for (size_t i = 1; i < qualifiers.size; ++i)
    {
        key += '.';
        key += qualifiers.data[i].name.value;
    }

    return key;
}

AstArray<AstTypeOrPack> AstTypeReference::allParameters(std::vector<AstTypeOrPack>& storage) const
{
    if (qualifiers.size == 0)
        return parameters;

    storage.clear();
    for (const AstTypeReferenceQualifier& qualifier : qualifiers)
        storage.insert(storage.end(), qualifier.parameters.begin(), qualifier.parameters.end());

    storage.insert(storage.end(), parameters.begin(), parameters.end());
    return AstArray<AstTypeOrPack>{storage.data(), storage.size()};
}

bool AstTypeReference::hasAnyParameterList() const
{
    for (const AstTypeReferenceQualifier& qualifier : qualifiers)
    {
        if (qualifier.hasParameterList)
            return true;
    }

    return hasParameterList;
}

AstTypeTable::AstTypeTable(const Location& location, const AstArray<AstTableProp>& props, AstTableIndexer* indexer)
    : AstType(ClassIndex(), location)
    , props(props)
    , indexer(indexer)
{
}

void AstTypeTable::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        for (const AstTableProp& prop : props)
        {
            visitAttributes(prop.attributes, visitor);
            prop.type->visit(visitor);
        }

        if (indexer)
        {
            visitAttributes(indexer->attributes, visitor);
            indexer->indexType->visit(visitor);
            indexer->resultType->visit(visitor);
        }

        for (AstStatTypeAlias* declaration : declarations)
            declaration->visit(visitor);
    }
}

AstTypeFunction::AstTypeFunction(
    const Location& location,
    const AstArray<AstGenericType*>& generics,
    const AstArray<AstGenericTypePack*>& genericPacks,
    const AstTypeList& argTypes,
    const AstArray<std::optional<AstArgumentName>>& argNames,
    AstTypePack* returnTypes
)
    : AstType(ClassIndex(), location)
    , attributes()
    , generics(generics)
    , genericPacks(genericPacks)
    , argTypes(argTypes)
    , argNames(argNames)
    , returnTypes(returnTypes)
{
    LUAU_ASSERT(argNames.size == 0 || argNames.size == argTypes.types.size);
}

AstTypeFunction::AstTypeFunction(
    const Location& location,
    const AstArray<AstAttr*>& attributes,
    const AstArray<AstGenericType*>& generics,
    const AstArray<AstGenericTypePack*>& genericPacks,
    const AstTypeList& argTypes,
    const AstArray<std::optional<AstArgumentName>>& argNames,
    AstTypePack* returnTypes
)
    : AstType(ClassIndex(), location)
    , attributes(attributes)
    , generics(generics)
    , genericPacks(genericPacks)
    , argTypes(argTypes)
    , argNames(argNames)
    , returnTypes(returnTypes)
{
    LUAU_ASSERT(argNames.size == 0 || argNames.size == argTypes.types.size);
}

void AstTypeFunction::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        visitAttributes(attributes, visitor);
        visitGenerics(generics, genericPacks, visitor);

        visitTypeList(visitor, argTypes);
        returnTypes->visit(visitor);
        if (errorHint)
            errorHint->visit(visitor);
    }
}

bool AstTypeFunction::isCheckedFunction() const
{
    for (const AstAttr* attr : attributes)
    {
        if (attr->type == AstAttr::Type::Checked)
            return true;
    }

    return false;
}

bool AstTypeFunction::hasAttribute(AstAttr::Type attributeType) const
{
    return hasAttributeInArray(attributes, attributeType);
}

AstAttr* AstTypeFunction::getAttribute(AstAttr::Type attributeType) const
{
    return findAttributeInArray(attributes, attributeType);
}

AstTypeTypeof::AstTypeTypeof(const Location& location, AstExpr* expr)
    : AstType(ClassIndex(), location)
    , expr(expr)
{
}

void AstTypeTypeof::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
        expr->visit(visitor);
}

AstTypeOptional::AstTypeOptional(const Location& location)
    : AstType(ClassIndex(), location)
{
}

void AstTypeOptional::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    visitor->visit(this);
}

AstTypeUnion::AstTypeUnion(const Location& location, const AstArray<AstType*>& types)
    : AstType(ClassIndex(), location)
    , types(types)
{
}

void AstTypeUnion::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        for (AstType* type : types)
            type->visit(visitor);
    }
}

AstTypeIntersection::AstTypeIntersection(const Location& location, const AstArray<AstType*>& types)
    : AstType(ClassIndex(), location)
    , types(types)
{
}

void AstTypeIntersection::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        for (AstType* type : types)
            type->visit(visitor);
    }
}

AstTypeNegation::AstTypeNegation(const Location& location, AstType* inner)
    : AstType(ClassIndex(), location)
    , inner(inner)
{
}

void AstTypeNegation::visit(AstVisitor* visitor)
{
    if (visitor->visit(this))
        inner->visit(visitor);
}

AstTypeSingletonBool::AstTypeSingletonBool(const Location& location, bool value)
    : AstType(ClassIndex(), location)
    , value(value)
{
}

void AstTypeSingletonBool::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    visitor->visit(this);
}

AstTypeSingletonString::AstTypeSingletonString(const Location& location, const AstArray<char>& value)
    : AstType(ClassIndex(), location)
    , value(value)
{
}

void AstTypeSingletonString::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    visitor->visit(this);
}

AstTypeGroup::AstTypeGroup(const Location& location, AstType* type)
    : AstType(ClassIndex(), location)
    , type(type)
{
}

void AstTypeGroup::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
        type->visit(visitor);
}

AstTypeError::AstTypeError(const Location& location, const AstArray<AstType*>& types, bool isMissing, unsigned messageIndex)
    : AstType(ClassIndex(), location)
    , types(types)
    , isMissing(isMissing)
    , messageIndex(messageIndex)
{
}

void AstTypeError::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        for (AstType* type : types)
            type->visit(visitor);
    }
}

AstTypePackExplicit::AstTypePackExplicit(const Location& location, AstTypeList typeList)
    : AstTypePack(ClassIndex(), location)
    , typeList(typeList)
{
}

void AstTypePackExplicit::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
    {
        for (AstType* type : typeList.types)
            type->visit(visitor);

        if (typeList.tailType)
            typeList.tailType->visit(visitor);
    }
}

AstTypePackVariadic::AstTypePackVariadic(const Location& location, AstType* variadicType)
    : AstTypePack(ClassIndex(), location)
    , variadicType(variadicType)
{
}

void AstTypePackVariadic::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    if (visitor->visit(this))
        variadicType->visit(visitor);
}

AstTypePackGeneric::AstTypePackGeneric(const Location& location, AstName name)
    : AstTypePack(ClassIndex(), location)
    , genericName(name)
{
}

void AstTypePackGeneric::visit(AstVisitor* visitor)
{
    AstEndVisitScope endVisit{visitor, this};
    visitor->visit(this);
}

bool isLValue(const AstExpr* expr)
{
    return expr->is<AstExprLocal>() || expr->is<AstExprGlobal>() || expr->is<AstExprIndexName>() || expr->is<AstExprIndexExpr>();
}

bool isConstantLiteral(const AstExpr* expr)
{
    return expr->is<AstExprConstantNil>() || expr->is<AstExprConstantBool>() || expr->is<AstExprConstantNumber>() ||
           expr->is<AstExprConstantString>();
}

bool isLiteralTable(const AstExpr* expr)
{
    if (!expr->is<AstExprTable>())
        return false;

    for (const AstExprTable::Item& item : expr->as<AstExprTable>()->items)
    {
        switch (item.kind)
        {
        case AstExprTable::Item::Kind::General:
            return false;
            break;
        case AstExprTable::Item::Kind::Record:
        case AstExprTable::Item::Kind::List:
            if (!isConstantLiteral(item.value) && !isLiteralTable(item.value))
                return false;
            break;
        }
    }
    return true;
}

AstName getIdentifier(AstExpr* node)
{
    if (AstExprGlobal* expr = node->as<AstExprGlobal>())
        return expr->name;

    if (AstExprLocal* expr = node->as<AstExprLocal>())
        return expr->local->name;

    return AstName();
}

Location getLocation(const AstTypeList& typeList)
{
    Location result;
    if (typeList.types.size)
    {
        result = Location{typeList.types.data[0]->location, typeList.types.data[typeList.types.size - 1]->location};
    }
    if (typeList.tailType)
        result.end = typeList.tailType->location.end;

    return result;
}

std::string toString(AstTableAccess access)
{
    switch (access)
    {
    case AstTableAccess::Read:
        return "read";
    case AstTableAccess::Write:
        return "write";
    case AstTableAccess::ReadWrite:
        return "readwrite";
    default:
        return "unknown";
    }
}

template<>
std::optional<AstTableAccess> fromString<AstTableAccess>(std::string_view s)
{
    if (s == "read")
        return AstTableAccess::Read;
    if (s == "write")
        return AstTableAccess::Write;
    if (s == "readwrite")
        return AstTableAccess::ReadWrite;
    return std::nullopt;
}

} // namespace Luau
