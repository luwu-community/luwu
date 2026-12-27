// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/IntegerModes.h"

#include "Luau/PrettyPrinter.h"
#include "Luau/Scope.h"
#include "Luau/StringUtils.h"
#include "Luau/ToString.h"
#include "Luau/Type.h"
#include "Luau/TypeArena.h"

#include <cmath>

LUAU_FASTFLAG(DebugLuwuIntegers)

namespace Luau
{

// How a mode's value is written in a suggested fix: `integer.u8`, or `integer.dynamic` for `int`
static std::string modeValueName(IntegerMode mode)
{
    return mode == IntegerMode_Dynamic ? "integer.dynamic" : std::string("integer.") + integerModeName(mode);
}

bool isIntegerWithMode(NotNull<BuiltinTypes> builtinTypes, const Scope& scope, const AstTypeReference* ref)
{
    if (!FFlag::DebugLuwuIntegers || ref->prefix || ref->name != "integer" || !ref->hasParameterList)
        return false;

    // `integer` can be shadowed by a type of the same name
    std::optional<TypeFun> integerAlias = scope.lookupType("integer");
    return integerAlias && integerAlias->type == builtinTypes->integerType;
}

const char* integerModeName(IntegerMode mode)
{
    LUAU_ASSERT(int(mode) < kIntegerModeCount);
    return integerModeSuffix(mode);
}

std::optional<IntegerMode> integerModeNamed(std::string_view name)
{
    for (int mode = 0; mode < kIntegerModeCount; ++mode)
    {
        if (name == integerModeSuffix(IntegerMode(mode)))
            return IntegerMode(mode);
    }
    return std::nullopt;
}

// How deep a mode's unions and intersections are read. A mode is written by hand, so this is far deeper than any real one.
static constexpr int kMaxModeDepth = 16;

static std::optional<IntegerModeSet> modesNamedBy(TypeId modeTy, int depth)
{
    modeTy = follow(modeTy);
    if (depth > kMaxModeDepth)
        return std::nullopt;

    if (const StringSingleton* name = get<StringSingleton>(get<SingletonType>(modeTy)))
    {
        std::optional<IntegerMode> mode = integerModeNamed(name->value);
        if (!mode)
            return std::nullopt;
        return IntegerModeSet(1 << *mode);
    }

    // A generic mode nothing solved, like `integer.cast(text)`'s, is any mode
    if (get<UnknownType>(modeTy))
        return kEveryIntegerMode;
    if (get<NeverType>(modeTy))
        return IntegerModeSet(0);

    if (const UnionType* names = get<UnionType>(modeTy))
    {
        IntegerModeSet modes = 0;
        for (TypeId option : names)
        {
            std::optional<IntegerModeSet> optionModes = modesNamedBy(option, depth + 1);
            if (!optionModes)
                return std::nullopt;
            modes |= *optionModes;
        }
        return modes;
    }

    if (const IntersectionType* parts = get<IntersectionType>(modeTy))
    {
        IntegerModeSet modes = kEveryIntegerMode;
        for (TypeId part : parts)
        {
            std::optional<IntegerModeSet> partModes = modesNamedBy(part, depth + 1);
            if (!partModes)
                return std::nullopt;
            modes &= *partModes;
        }
        return modes;
    }

    return std::nullopt;
}

std::optional<IntegerModeSet> integerModesNamedBy(TypeId modeTy)
{
    return modesNamedBy(modeTy, 0);
}

bool isIntegerModeClass(const ExternType* type)
{
    return type->name == "Mode" && type->definitionModuleName == "@luau/integer";
}

std::optional<IntegerModeSet> integerModesOf(TypeId ty)
{
    const PrimitiveType* integer = get<PrimitiveType>(follow(ty));
    if (!integer || integer->type != PrimitiveType::Integer)
        return std::nullopt;

    if (!integer->mode)
        return kEveryIntegerMode;

    return integerModesNamedBy(*integer->mode);
}

// The mode of an integer type, the union of every mode's name for plain `integer`
static TypeId modeOf(NotNull<BuiltinTypes> builtinTypes, TypeId integerTy)
{
    const PrimitiveType* integer = get<PrimitiveType>(follow(integerTy));
    LUAU_ASSERT(integer && integer->type == PrimitiveType::Integer);
    return integer->mode ? *integer->mode : builtinTypes->everyIntegerModeName;
}

// An integer type of `modeTy`, with the methods every integer has
static TypeId makeIntegerType(NotNull<BuiltinTypes> builtinTypes, TypeArena& arena, TypeId modeTy)
{
    PrimitiveType integer{PrimitiveType::Integer};
    integer.metatable = get<PrimitiveType>(builtinTypes->integerType)->metatable;
    integer.mode = modeTy;
    return arena.addType(std::move(integer));
}

TypeId integerTypeOf(NotNull<BuiltinTypes> builtinTypes, TypeArena& arena, IntegerModeSet modes)
{
    if (modes == 0)
        return builtinTypes->neverType;
    if (modes == kEveryIntegerMode)
        return builtinTypes->integerType;

    std::vector<TypeId> names;
    int lastMode = 0;
    for (int mode = 0; mode < kIntegerModeCount; ++mode)
    {
        if (modes & (1 << mode))
        {
            names.push_back(builtinTypes->integerModeNames[mode]);
            lastMode = mode;
        }
    }

    if (names.size() == 1)
        return builtinTypes->integerModeTypes[lastMode];

    return makeIntegerType(builtinTypes, arena, arena.addType(UnionType{std::move(names)}));
}

// The mode `integer<modeTy>` has, before its modes are counted: a mode's name, a union, or a generic
static std::optional<TypeId> modeArgument(NotNull<BuiltinTypes> builtinTypes, TypeArena& arena, TypeId modeTy, int depth)
{
    modeTy = follow(modeTy);
    if (depth > kMaxModeDepth)
        return std::nullopt;

    if (get<GenericType>(modeTy) || get<FreeType>(modeTy))
        return modeTy;

    if (const StringSingleton* name = get<StringSingleton>(get<SingletonType>(modeTy)))
    {
        std::optional<IntegerMode> mode = integerModeNamed(name->value);
        if (!mode)
            return std::nullopt;
        return builtinTypes->integerModeNames[*mode];
    }

    // `integer<integer.u8>`, where the type `integer.u8` is the mode's type itself
    if (const PrimitiveType* integer = get<PrimitiveType>(modeTy); integer && integer->type == PrimitiveType::Integer)
        return modeOf(builtinTypes, modeTy);

    // The type of an `integer.Mode` object, `Mode<"u8">`
    const ExternType* modeObject = get<ExternType>(modeTy);
    if (modeObject && isIntegerModeClass(modeObject) && modeObject->instantiatedTypeParams.size() == 1)
        return modeArgument(builtinTypes, arena, modeObject->instantiatedTypeParams[0], depth + 1);

    if (const UnionType* options = get<UnionType>(modeTy))
    {
        std::vector<TypeId> modes;
        for (TypeId option : options)
        {
            std::optional<TypeId> mode = modeArgument(builtinTypes, arena, option, depth + 1);
            if (!mode)
                return std::nullopt;
            modes.push_back(*mode);
        }
        return arena.addType(UnionType{std::move(modes)});
    }

    return std::nullopt;
}

std::optional<TypeId> integerTypeWithMode(NotNull<BuiltinTypes> builtinTypes, TypeArena& arena, TypeId modeTy)
{
    std::optional<TypeId> mode = modeArgument(builtinTypes, arena, modeTy, 0);
    if (!mode)
        return std::nullopt;

    if (std::optional<IntegerModeSet> modes = integerModesNamedBy(*mode))
        return integerTypeOf(builtinTypes, arena, *modes);

    return makeIntegerType(builtinTypes, arena, *mode);
}

TypeId unionOfIntegers(NotNull<BuiltinTypes> builtinTypes, TypeArena& arena, TypeId here, TypeId there)
{
    if (get<NeverType>(follow(here)))
        return there;
    if (get<NeverType>(follow(there)) || follow(here) == follow(there))
        return here;

    std::optional<IntegerModeSet> hereModes = integerModesOf(here);
    std::optional<IntegerModeSet> thereModes = integerModesOf(there);
    if (hereModes && thereModes)
        return integerTypeOf(builtinTypes, arena, *hereModes | *thereModes);

    if (hereModes == kEveryIntegerMode || thereModes == kEveryIntegerMode)
        return builtinTypes->integerType;

    return makeIntegerType(builtinTypes, arena, arena.addType(UnionType{{modeOf(builtinTypes, here), modeOf(builtinTypes, there)}}));
}

TypeId intersectionOfIntegers(NotNull<BuiltinTypes> builtinTypes, TypeArena& arena, TypeId here, TypeId there)
{
    if (get<NeverType>(follow(here)) || follow(here) == follow(there))
        return here;
    if (get<NeverType>(follow(there)))
        return there;

    std::optional<IntegerModeSet> hereModes = integerModesOf(here);
    std::optional<IntegerModeSet> thereModes = integerModesOf(there);
    if (hereModes && thereModes)
        return integerTypeOf(builtinTypes, arena, *hereModes & *thereModes);

    if (hereModes == kEveryIntegerMode)
        return there;
    if (thereModes == kEveryIntegerMode)
        return here;

    return makeIntegerType(builtinTypes, arena, arena.addType(IntersectionType{{modeOf(builtinTypes, here), modeOf(builtinTypes, there)}}));
}

TypeId complementOfIntegers(NotNull<BuiltinTypes> builtinTypes, TypeArena& arena, TypeId here)
{
    if (get<NeverType>(follow(here)))
        return builtinTypes->integerType;

    // A generic mode's complement can't be written as an integer type, so it's widened to every integer
    std::optional<IntegerModeSet> modes = integerModesOf(here);
    if (!modes)
        return builtinTypes->integerType;

    return integerTypeOf(builtinTypes, arena, IntegerModeSet(kEveryIntegerMode & ~*modes));
}

static bool sameMode(TypeId lhs, TypeId rhs)
{
    const PrimitiveType* left = get<PrimitiveType>(follow(lhs));
    const PrimitiveType* right = get<PrimitiveType>(follow(rhs));
    return left && right && left->mode && right->mode && follow(*left->mode) == follow(*right->mode);
}

TypeId collapseIntegerUnion(NotNull<BuiltinTypes> builtinTypes, TypeArena& arena, TypeId ty)
{
    const UnionType* options = get<UnionType>(follow(ty));
    if (!options)
        return ty;

    TypeId result = builtinTypes->neverType;
    for (TypeId option : options)
    {
        if (!isInteger(option))
            return ty;
        result = unionOfIntegers(builtinTypes, arena, result, option);
    }
    return result;
}

bool isIntegerArithmetic(TypeId lhs, TypeId rhs)
{
    bool lhsInteger = isInteger(lhs);
    bool rhsInteger = isInteger(rhs);
    return (lhsInteger && (rhsInteger || isNumber(rhs))) || (rhsInteger && isNumber(lhs));
}

TypeId integerArithmeticResult(NotNull<BuiltinTypes> builtinTypes, TypeArena& arena, TypeId lhs, TypeId rhs, bool power)
{
    if (power && isInteger(lhs) && isInteger(rhs))
        return lhs;

    std::optional<IntegerModeSet> lhsModes = integerModesOf(lhs);
    std::optional<IntegerModeSet> rhsModes = integerModesOf(rhs);

    if (!isInteger(rhs) || sameMode(lhs, rhs))
        return lhs;
    if (!isInteger(lhs))
        return rhs;

    // The operation only succeeds when both operands have the same mode, so the result's modes are those both have
    if (lhsModes && rhsModes)
    {
        IntegerModeSet shared = *lhsModes & *rhsModes;
        return shared ? integerTypeOf(builtinTypes, arena, shared) : lhs;
    }

    return lhsModes == kEveryIntegerMode ? rhs : lhs;
}

// The single mode of `ty`, if it has exactly one
static std::optional<IntegerMode> singleModeOf(TypeId ty)
{
    std::optional<IntegerModeSet> modes = integerModesOf(ty);
    if (!modes)
        return std::nullopt;

    for (int mode = 0; mode < kIntegerModeCount; ++mode)
    {
        if (*modes == IntegerModeSet(1 << mode))
            return IntegerMode(mode);
    }
    return std::nullopt;
}

std::optional<std::string> integerOperandsError(AstExprBinary::Op op, TypeId lhs, TypeId rhs)
{
    bool lhsInteger = isInteger(lhs);
    bool rhsInteger = isInteger(rhs);
    if (!lhsInteger && !rhsInteger)
        return std::nullopt;

    // `^` takes an exponent of any mode
    if (op == AstExprBinary::Op::Pow && lhsInteger && rhsInteger)
        return std::nullopt;

    // an integer and a number get integerNumberMixError, which can quote the operands
    std::string opName = toString(op);
    if (!lhsInteger || !rhsInteger)
        return format("Operator '%s' can't mix %s and %s", opName.c_str(), toString(lhs).c_str(), toString(rhs).c_str());

    std::optional<IntegerModeSet> lhsModes = integerModesOf(lhs);
    std::optional<IntegerModeSet> rhsModes = integerModesOf(rhs);
    bool disjoint = lhsModes && rhsModes && (*lhsModes & *rhsModes) == 0;
    if (!disjoint)
        return std::nullopt;

    std::string message =
        format("Operator '%s' can't mix integers of modes %s and %s", opName.c_str(), toString(lhs).c_str(), toString(rhs).c_str());
    if (std::optional<IntegerMode> mode = singleModeOf(lhs))
        message += format("; convert one side with ':cast(%s)'", modeValueName(*mode).c_str());
    return message;
}

// The value of a number literal, `-` included, when it's a whole number the integers of `mode` hold
static std::optional<int64_t> wholeLiteralIn(const AstExpr* expr, IntegerMode mode)
{
    double sign = 1;
    if (const AstExprUnary* unary = expr->as<AstExprUnary>(); unary && unary->op == AstExprUnary::Op::Minus)
    {
        sign = -1;
        expr = unary->expr;
    }

    const AstExprConstantNumber* literal = expr->as<AstExprConstantNumber>();
    if (!literal)
        return std::nullopt;

    // past 2^53 a double isn't exact, so the literal as written may not be the value
    constexpr double kExactLimit = 9007199254740992.0;
    double value = sign * literal->value;
    bool whole = std::floor(value) == value && std::fabs(value) < kExactLimit;
    if (!whole)
        return std::nullopt;

    int64_t integer = int64_t(value);
    bool fits = wrapIntegerToMode(integer, mode) == integer && !(isUnsignedIntegerMode(mode) && integer < 0);
    if (!fits)
        return std::nullopt;
    return integer;
}

std::optional<std::string> integerNumberMixError(const AstExprBinary* expr, TypeId lhs, TypeId rhs)
{
    bool lhsInteger = isInteger(lhs);
    TypeId integerTy = lhsInteger ? lhs : rhs;
    TypeId otherTy = lhsInteger ? rhs : lhs;
    if (lhsInteger == isInteger(rhs) || !isNumber(otherTy))
        return std::nullopt;

    // the types in the order they're written: `n < 0` is an int and a number, `0 == n` a number and an int
    std::string integerName = toString(integerTy);
    std::string leftType = lhsInteger ? integerName : "number";
    std::string rightType = lhsInteger ? "number" : integerName;
    std::string op = toString(expr->op);

    bool compares = expr->op == AstExprBinary::CompareEq || expr->op == AstExprBinary::CompareNe || expr->op == AstExprBinary::CompareLt ||
                    expr->op == AstExprBinary::CompareLe || expr->op == AstExprBinary::CompareGt || expr->op == AstExprBinary::CompareGe;
    std::string problem;
    if (compares)
        problem = format("Can't compare %s with %s", leftType.c_str(), rightType.c_str());
    else
        problem = format("Can't mix %s and %s with '%s'", leftType.c_str(), rightType.c_str(), op.c_str());

    const char* const reason = "Luwu doesn't implicitly convert numbers to integers";
    AstExpr* integerExpr = lhsInteger ? expr->left : expr->right;
    AstExpr* numberExpr = lhsInteger ? expr->right : expr->left;

    // a whole number literal the mode holds only needs its suffix
    std::optional<IntegerMode> mode = singleModeOf(integerTy);
    if (mode && wholeLiteralIn(numberExpr, *mode))
    {
        std::string suffixed = toString(numberExpr) + integerModeName(*mode);
        std::string left = lhsInteger ? toString(expr->left) : suffixed;
        std::string right = lhsInteger ? suffixed : toString(expr->right);
        return format(
            "%s. %s; use an integer literal instead: '%s %s %s'",
            problem.c_str(),
            reason,
            left.c_str(),
            op.c_str(),
            right.c_str()
        );
    }

    std::string integerText = toString(integerExpr);
    std::string numberText = toString(numberExpr);
    return format(
        "%s. %s; convert one side with 'integer.cast(%s, integer.mode(%s))' or 'integer.tonumber(%s)'",
        problem.c_str(),
        reason,
        numberText.c_str(),
        integerText.c_str(),
        integerText.c_str()
    );
}

// The largest value of a sized `mode`
static uint64_t largestOf(IntegerMode mode)
{
    LUAU_ASSERT(mode != IntegerMode_Dynamic);
    uint64_t largest = 0;
    switch (mode)
    {
    case IntegerMode_I8:
        largest = INT8_MAX;
        break;
    case IntegerMode_U8:
        largest = UINT8_MAX;
        break;
    case IntegerMode_I16:
        largest = INT16_MAX;
        break;
    case IntegerMode_U16:
        largest = UINT16_MAX;
        break;
    case IntegerMode_I32:
        largest = INT32_MAX;
        break;
    case IntegerMode_U32:
        largest = UINT32_MAX;
        break;
    case IntegerMode_I64:
        largest = INT64_MAX;
        break;
    default:
        largest = UINT64_MAX;
        break;
    }
    return largest;
}

std::optional<std::string> integerPowerOverflowError(const AstExprBinary* expr)
{
    const AstExprConstantInteger* base = expr->left->as<AstExprConstantInteger>();
    const AstExprConstantInteger* exponent = expr->right->as<AstExprConstantInteger>();
    bool literals = base && exponent && base->parseResult != ConstantNumberParseResult::HeapInteger &&
                    exponent->parseResult != ConstantNumberParseResult::HeapInteger;
    if (expr->op != AstExprBinary::Pow || !literals || base->mode == IntegerMode_Dynamic)
        return std::nullopt;

    // a literal is never negative (`-2i8 ^ 3i8` is `-(2i8 ^ 3i8)`), and a u64 past INT64_MAX holds its bits
    IntegerMode mode = IntegerMode(base->mode);
    uint64_t largest = largestOf(mode);
    uint64_t value = uint64_t(base->value);
    uint64_t result = 1;
    for (uint64_t step = 0; step < uint64_t(exponent->value) && value > 1; ++step)
    {
        if (result > largest / value)
        {
            std::string written = toString(expr->left) + " ^ " + toString(expr->right);
            return format("'%s' doesn't fit in %s and would wrap; use a wider mode", written.c_str(), integerModeName(mode));
        }
        result *= value;
    }
    return std::nullopt;
}

std::optional<std::string> integerNegationError(TypeId operand, const std::optional<std::string>& name)
{
    std::optional<IntegerModeSet> modes = integerModesOf(operand);
    if (!modes || *modes == 0)
        return std::nullopt;

    for (int mode = 0; mode < kIntegerModeCount; ++mode)
    {
        bool signedModePossible = (*modes & (1 << mode)) && !isUnsignedIntegerMode(IntegerMode(mode));
        if (signedModePossible)
            return std::nullopt;
    }

    std::optional<IntegerMode> mode = singleModeOf(operand);
    std::string zero = mode ? format("0%s", integerModeName(*mode)) : "0";
    std::string fix = format("'%s - %s'", zero.c_str(), name ? name->c_str() : "value");
    return format("Subtract from zero to negate an unsigned %s: %s. Unary '-' raises an error on unsigned integers",
        toString(operand).c_str(), fix.c_str());
}

} // namespace Luau
