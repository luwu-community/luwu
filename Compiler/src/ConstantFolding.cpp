// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "ConstantFolding.h"

#include "BuiltinFolding.h"
#include "Facts.h"
#include "Utils.h"
#include "Luau/Bytecode.h"
#include "Luau/Lexer.h"

#include <vector>
#include <math.h>


namespace Luau
{
namespace Compile
{

constexpr size_t kConstantFoldStringLimit = 4096;

static bool constantsEqual(const Constant& la, const Constant& ra)
{
    LUAU_ASSERT(la.type != Constant::Type_Unknown && ra.type != Constant::Type_Unknown);

    switch (la.type)
    {
    case Constant::Type_Nil:
        return ra.type == Constant::Type_Nil;

    case Constant::Type_Boolean:
        return ra.type == Constant::Type_Boolean && la.valueBoolean == ra.valueBoolean;

    case Constant::Type_Number:
        return ra.type == Constant::Type_Number && la.valueNumber == ra.valueNumber;

    case Constant::Type_Vectorf:
        return ra.type == Constant::Type_Vectorf && la.valueVectorf[0] == ra.valueVectorf[0] && la.valueVectorf[1] == ra.valueVectorf[1] &&
               la.valueVectorf[2] == ra.valueVectorf[2] && la.valueVectorf[3] == ra.valueVectorf[3];

    case Constant::Type_Vectord:
        return ra.type == Constant::Type_Vectord && la.valueVectord[0] == ra.valueVectord[0] && la.valueVectord[1] == ra.valueVectord[1] &&
               la.valueVectord[2] == ra.valueVectord[2] && la.valueVectord[3] == ra.valueVectord[3];

    case Constant::Type_String:
        return ra.type == Constant::Type_String && la.stringLength == ra.stringLength && memcmp(la.valueString, ra.valueString, la.stringLength) == 0;

    case Constant::Type_Table:
        return ra.type == Constant::Type_Table && la.valueTable == ra.valueTable;

    case Constant::Type_Integer:
        return ra.type == Constant::Type_Integer && la.valueInteger64 == ra.valueInteger64 && la.mode == ra.mode;

    default:
        LUAU_ASSERT(!"Unexpected constant type in comparison");
        return false;
    }
}

// A VM built with LUA_VECTOR_SIZE == 3 doesn't see the 'w' component, so vectors that only differ in 'w' can't be compared
// at compile time
static bool vectorsDifferOnlyInW(const Constant& la, const Constant& ra)
{
    if (la.type == Constant::Type_Vectorf && ra.type == Constant::Type_Vectorf)
        return la.valueVectorf[0] == ra.valueVectorf[0] && la.valueVectorf[1] == ra.valueVectorf[1] && la.valueVectorf[2] == ra.valueVectorf[2] &&
               la.valueVectorf[3] != ra.valueVectorf[3];

    if (la.type == Constant::Type_Vectord && ra.type == Constant::Type_Vectord)
        return la.valueVectord[0] == ra.valueVectord[0] && la.valueVectord[1] == ra.valueVectord[1] && la.valueVectord[2] == ra.valueVectord[2] &&
               la.valueVectord[3] != ra.valueVectord[3];

    return false;
}

static void foldUnary(Constant& result, AstExprUnary::Op op, const Constant& arg)
{
    switch (op)
    {
    case AstExprUnary::Op::Not:
        if (arg.type != Constant::Type_Unknown)
        {
            result.type = Constant::Type_Boolean;
            result.valueBoolean = !arg.isTruthful();
        }
        break;

    case AstExprUnary::Op::Minus:
        if (arg.type == Constant::Type_Number)
        {
            result.type = Constant::Type_Number;
            result.valueNumber = -arg.valueNumber;
        }
        else if (arg.type == Constant::Type_Integer)
        {
            // Luwu Integers (rfcs/integers.md): negating the smallest 64-bit value grows a dynamic integer onto the heap,
            // and negating an unsigned one raises, so only the runtime can do them
            IntegerMode mode = IntegerMode(arg.mode);
            bool growsOntoHeap = mode == IntegerMode_Dynamic && arg.valueInteger64 == INT64_MIN;
            if (!growsOntoHeap && !isUnsignedIntegerMode(mode))
            {
                result.type = Constant::Type_Integer;
                result.valueInteger64 = wrapIntegerToMode(int64_t(~uint64_t(arg.valueInteger64) + 1), mode);
                result.mode = arg.mode;
            }
        }
        else if (arg.type == Constant::Type_Vectorf)
        {
            result.type = Constant::Type_Vectorf;
            result.valueVectorf[0] = -arg.valueVectorf[0];
            result.valueVectorf[1] = -arg.valueVectorf[1];
            result.valueVectorf[2] = -arg.valueVectorf[2];
            result.valueVectorf[3] = -arg.valueVectorf[3];
        }
        else if (arg.type == Constant::Type_Vectord)
        {
            result.type = Constant::Type_Vectord;
            result.valueVectord[0] = -arg.valueVectord[0];
            result.valueVectord[1] = -arg.valueVectord[1];
            result.valueVectord[2] = -arg.valueVectord[2];
            result.valueVectord[3] = -arg.valueVectord[3];
        }
        break;

    case AstExprUnary::Op::Len:
        if (arg.type == Constant::Type_String)
        {
            result.type = Constant::Type_Number;
            result.valueNumber = double(arg.stringLength);
        }
        break;

    default:
        LUAU_ASSERT(!"Unexpected unary operation");
    }
}

static void foldBinary(Constant& result, AstExprBinary::Op op, const Constant& la, const Constant& ra, AstNameTable& stringTable)
{
    switch (op)
    {
    case AstExprBinary::Add:
        if (la.type == Constant::Type_Number && ra.type == Constant::Type_Number)
        {
            result.type = Constant::Type_Number;
            result.valueNumber = la.valueNumber + ra.valueNumber;
        }
        else if (la.type == Constant::Type_Vectorf && ra.type == Constant::Type_Vectorf)
        {
            result.type = Constant::Type_Vectorf;
            result.valueVectorf[0] = la.valueVectorf[0] + ra.valueVectorf[0];
            result.valueVectorf[1] = la.valueVectorf[1] + ra.valueVectorf[1];
            result.valueVectorf[2] = la.valueVectorf[2] + ra.valueVectorf[2];
            result.valueVectorf[3] = la.valueVectorf[3] + ra.valueVectorf[3];
        }
        else if (la.type == Constant::Type_Vectord && ra.type == Constant::Type_Vectord)
        {
            result.type = Constant::Type_Vectord;
            result.valueVectord[0] = la.valueVectord[0] + ra.valueVectord[0];
            result.valueVectord[1] = la.valueVectord[1] + ra.valueVectord[1];
            result.valueVectord[2] = la.valueVectord[2] + ra.valueVectord[2];
            result.valueVectord[3] = la.valueVectord[3] + ra.valueVectord[3];
        }
        break;

    case AstExprBinary::Sub:
        if (la.type == Constant::Type_Number && ra.type == Constant::Type_Number)
        {
            result.type = Constant::Type_Number;
            result.valueNumber = la.valueNumber - ra.valueNumber;
        }
        else if (la.type == Constant::Type_Vectorf && ra.type == Constant::Type_Vectorf)
        {
            result.type = Constant::Type_Vectorf;
            result.valueVectorf[0] = la.valueVectorf[0] - ra.valueVectorf[0];
            result.valueVectorf[1] = la.valueVectorf[1] - ra.valueVectorf[1];
            result.valueVectorf[2] = la.valueVectorf[2] - ra.valueVectorf[2];
            result.valueVectorf[3] = la.valueVectorf[3] - ra.valueVectorf[3];
        }
        else if (la.type == Constant::Type_Vectord && ra.type == Constant::Type_Vectord)
        {
            result.type = Constant::Type_Vectord;
            result.valueVectord[0] = la.valueVectord[0] - ra.valueVectord[0];
            result.valueVectord[1] = la.valueVectord[1] - ra.valueVectord[1];
            result.valueVectord[2] = la.valueVectord[2] - ra.valueVectord[2];
            result.valueVectord[3] = la.valueVectord[3] - ra.valueVectord[3];
        }
        break;

    case AstExprBinary::Mul:
        if (la.type == Constant::Type_Number && ra.type == Constant::Type_Number)
        {
            result.type = Constant::Type_Number;
            result.valueNumber = la.valueNumber * ra.valueNumber;
        }
        else if (la.type == Constant::Type_Vectorf && ra.type == Constant::Type_Vectorf)
        {
            bool hadW = la.valueVectorf[3] != 0.0f || ra.valueVectorf[3] != 0.0f;
            float resultW = la.valueVectorf[3] * ra.valueVectorf[3];

            if (resultW == 0.0f || hadW)
            {
                result.type = Constant::Type_Vectorf;
                result.valueVectorf[0] = la.valueVectorf[0] * ra.valueVectorf[0];
                result.valueVectorf[1] = la.valueVectorf[1] * ra.valueVectorf[1];
                result.valueVectorf[2] = la.valueVectorf[2] * ra.valueVectorf[2];
                result.valueVectorf[3] = resultW;
            }
        }
        else if (la.type == Constant::Type_Number && ra.type == Constant::Type_Vectorf)
        {
            bool hadW = ra.valueVectorf[3] != 0.0f;
            float resultW = float(la.valueNumber) * ra.valueVectorf[3];

            if (resultW == 0.0f || hadW)
            {
                result.type = Constant::Type_Vectorf;
                result.valueVectorf[0] = float(la.valueNumber) * ra.valueVectorf[0];
                result.valueVectorf[1] = float(la.valueNumber) * ra.valueVectorf[1];
                result.valueVectorf[2] = float(la.valueNumber) * ra.valueVectorf[2];
                result.valueVectorf[3] = resultW;
            }
        }
        else if (la.type == Constant::Type_Vectorf && ra.type == Constant::Type_Number)
        {
            bool hadW = la.valueVectorf[3] != 0.0f;
            float resultW = la.valueVectorf[3] * float(ra.valueNumber);

            if (resultW == 0.0f || hadW)
            {
                result.type = Constant::Type_Vectorf;
                result.valueVectorf[0] = la.valueVectorf[0] * float(ra.valueNumber);
                result.valueVectorf[1] = la.valueVectorf[1] * float(ra.valueNumber);
                result.valueVectorf[2] = la.valueVectorf[2] * float(ra.valueNumber);
                result.valueVectorf[3] = resultW;
            }
        }
        else if (la.type == Constant::Type_Vectord && ra.type == Constant::Type_Vectord)
        {
            bool hadW = la.valueVectord[3] != 0.0 || ra.valueVectord[3] != 0.0;
            double resultW = la.valueVectord[3] * ra.valueVectord[3];

            if (resultW == 0.0 || hadW)
            {
                result.type = Constant::Type_Vectord;
                result.valueVectord[0] = la.valueVectord[0] * ra.valueVectord[0];
                result.valueVectord[1] = la.valueVectord[1] * ra.valueVectord[1];
                result.valueVectord[2] = la.valueVectord[2] * ra.valueVectord[2];
                result.valueVectord[3] = resultW;
            }
        }
        else if (la.type == Constant::Type_Number && ra.type == Constant::Type_Vectord)
        {
            bool hadW = ra.valueVectord[3] != 0.0;
            double resultW = la.valueNumber * ra.valueVectord[3];

            if (resultW == 0.0 || hadW)
            {
                result.type = Constant::Type_Vectord;
                result.valueVectord[0] = la.valueNumber * ra.valueVectord[0];
                result.valueVectord[1] = la.valueNumber * ra.valueVectord[1];
                result.valueVectord[2] = la.valueNumber * ra.valueVectord[2];
                result.valueVectord[3] = resultW;
            }
        }
        else if (la.type == Constant::Type_Vectord && ra.type == Constant::Type_Number)
        {
            bool hadW = la.valueVectord[3] != 0.0;
            double resultW = la.valueVectord[3] * ra.valueNumber;

            if (resultW == 0.0 || hadW)
            {
                result.type = Constant::Type_Vectord;
                result.valueVectord[0] = la.valueVectord[0] * ra.valueNumber;
                result.valueVectord[1] = la.valueVectord[1] * ra.valueNumber;
                result.valueVectord[2] = la.valueVectord[2] * ra.valueNumber;
                result.valueVectord[3] = resultW;
            }
        }
        break;

    case AstExprBinary::Div:
        if (la.type == Constant::Type_Number && ra.type == Constant::Type_Number)
        {
            result.type = Constant::Type_Number;
            result.valueNumber = la.valueNumber / ra.valueNumber;
        }
        else if (la.type == Constant::Type_Vectorf && ra.type == Constant::Type_Vectorf)
        {
            bool hadW = la.valueVectorf[3] != 0.0f || ra.valueVectorf[3] != 0.0f;
            float resultW = la.valueVectorf[3] / ra.valueVectorf[3];

            if (resultW == 0.0f || hadW)
            {
                result.type = Constant::Type_Vectorf;
                result.valueVectorf[0] = la.valueVectorf[0] / ra.valueVectorf[0];
                result.valueVectorf[1] = la.valueVectorf[1] / ra.valueVectorf[1];
                result.valueVectorf[2] = la.valueVectorf[2] / ra.valueVectorf[2];
                result.valueVectorf[3] = resultW;
            }
        }
        else if (la.type == Constant::Type_Number && ra.type == Constant::Type_Vectorf)
        {
            bool hadW = ra.valueVectorf[3] != 0.0f;
            float resultW = float(la.valueNumber) / ra.valueVectorf[3];

            if (resultW == 0.0f || hadW)
            {
                result.type = Constant::Type_Vectorf;
                result.valueVectorf[0] = float(la.valueNumber) / ra.valueVectorf[0];
                result.valueVectorf[1] = float(la.valueNumber) / ra.valueVectorf[1];
                result.valueVectorf[2] = float(la.valueNumber) / ra.valueVectorf[2];
                result.valueVectorf[3] = resultW;
            }
        }
        else if (la.type == Constant::Type_Vectorf && ra.type == Constant::Type_Number)
        {
            bool hadW = la.valueVectorf[3] != 0.0f;
            float resultW = la.valueVectorf[3] / float(ra.valueNumber);

            if (resultW == 0.0f || hadW)
            {
                result.type = Constant::Type_Vectorf;
                result.valueVectorf[0] = la.valueVectorf[0] / float(ra.valueNumber);
                result.valueVectorf[1] = la.valueVectorf[1] / float(ra.valueNumber);
                result.valueVectorf[2] = la.valueVectorf[2] / float(ra.valueNumber);
                result.valueVectorf[3] = resultW;
            }
        }
        else if (la.type == Constant::Type_Vectord && ra.type == Constant::Type_Vectord)
        {
            bool hadW = la.valueVectord[3] != 0.0 || ra.valueVectord[3] != 0.0;
            double resultW = la.valueVectord[3] / ra.valueVectord[3];

            if (resultW == 0.0 || hadW)
            {
                result.type = Constant::Type_Vectord;
                result.valueVectord[0] = la.valueVectord[0] / ra.valueVectord[0];
                result.valueVectord[1] = la.valueVectord[1] / ra.valueVectord[1];
                result.valueVectord[2] = la.valueVectord[2] / ra.valueVectord[2];
                result.valueVectord[3] = resultW;
            }
        }
        else if (la.type == Constant::Type_Number && ra.type == Constant::Type_Vectord)
        {
            bool hadW = ra.valueVectord[3] != 0.0;
            double resultW = la.valueNumber / ra.valueVectord[3];

            if (resultW == 0.0 || hadW)
            {
                result.type = Constant::Type_Vectord;
                result.valueVectord[0] = la.valueNumber / ra.valueVectord[0];
                result.valueVectord[1] = la.valueNumber / ra.valueVectord[1];
                result.valueVectord[2] = la.valueNumber / ra.valueVectord[2];
                result.valueVectord[3] = resultW;
            }
        }
        else if (la.type == Constant::Type_Vectord && ra.type == Constant::Type_Number)
        {
            bool hadW = la.valueVectord[3] != 0.0;
            double resultW = la.valueVectord[3] / ra.valueNumber;

            if (resultW == 0.0 || hadW)
            {
                result.type = Constant::Type_Vectord;
                result.valueVectord[0] = la.valueVectord[0] / ra.valueNumber;
                result.valueVectord[1] = la.valueVectord[1] / ra.valueNumber;
                result.valueVectord[2] = la.valueVectord[2] / ra.valueNumber;
                result.valueVectord[3] = resultW;
            }
        }
        break;

    case AstExprBinary::FloorDiv:
        if (la.type == Constant::Type_Number && ra.type == Constant::Type_Number)
        {
            result.type = Constant::Type_Number;
            result.valueNumber = floor(la.valueNumber / ra.valueNumber);
        }
        else if (la.type == Constant::Type_Vectorf && ra.type == Constant::Type_Vectorf)
        {
            bool hadW = la.valueVectorf[3] != 0.0f || ra.valueVectorf[3] != 0.0f;
            float resultW = floor(la.valueVectorf[3] / ra.valueVectorf[3]);

            if (resultW == 0.0f || hadW)
            {
                result.type = Constant::Type_Vectorf;
                result.valueVectorf[0] = floor(la.valueVectorf[0] / ra.valueVectorf[0]);
                result.valueVectorf[1] = floor(la.valueVectorf[1] / ra.valueVectorf[1]);
                result.valueVectorf[2] = floor(la.valueVectorf[2] / ra.valueVectorf[2]);
                result.valueVectorf[3] = resultW;
            }
        }
        else if (la.type == Constant::Type_Number && ra.type == Constant::Type_Vectorf)
        {
            bool hadW = ra.valueVectorf[3] != 0.0f;
            float resultW = floor(float(la.valueNumber) / ra.valueVectorf[3]);

            if (resultW == 0.0f || hadW)
            {
                result.type = Constant::Type_Vectorf;
                result.valueVectorf[0] = floor(float(la.valueNumber) / ra.valueVectorf[0]);
                result.valueVectorf[1] = floor(float(la.valueNumber) / ra.valueVectorf[1]);
                result.valueVectorf[2] = floor(float(la.valueNumber) / ra.valueVectorf[2]);
                result.valueVectorf[3] = resultW;
            }
        }
        else if (la.type == Constant::Type_Vectorf && ra.type == Constant::Type_Number)
        {
            bool hadW = la.valueVectorf[3] != 0.0f;
            float resultW = floor(la.valueVectorf[3] / float(ra.valueNumber));

            if (resultW == 0.0f || hadW)
            {
                result.type = Constant::Type_Vectorf;
                result.valueVectorf[0] = floor(la.valueVectorf[0] / float(ra.valueNumber));
                result.valueVectorf[1] = floor(la.valueVectorf[1] / float(ra.valueNumber));
                result.valueVectorf[2] = floor(la.valueVectorf[2] / float(ra.valueNumber));
                result.valueVectorf[3] = floor(la.valueVectorf[3] / float(ra.valueNumber));
            }
        }
        else if (la.type == Constant::Type_Vectord && ra.type == Constant::Type_Vectord)
        {
            bool hadW = la.valueVectord[3] != 0.0 || ra.valueVectord[3] != 0.0;
            double resultW = floor(la.valueVectord[3] / ra.valueVectord[3]);

            if (resultW == 0.0 || hadW)
            {
                result.type = Constant::Type_Vectord;
                result.valueVectord[0] = floor(la.valueVectord[0] / ra.valueVectord[0]);
                result.valueVectord[1] = floor(la.valueVectord[1] / ra.valueVectord[1]);
                result.valueVectord[2] = floor(la.valueVectord[2] / ra.valueVectord[2]);
                result.valueVectord[3] = resultW;
            }
        }
        else if (la.type == Constant::Type_Number && ra.type == Constant::Type_Vectord)
        {
            bool hadW = ra.valueVectord[3] != 0.0;
            double resultW = floor(la.valueNumber / ra.valueVectord[3]);

            if (resultW == 0.0 || hadW)
            {
                result.type = Constant::Type_Vectord;
                result.valueVectord[0] = floor(la.valueNumber / ra.valueVectord[0]);
                result.valueVectord[1] = floor(la.valueNumber / ra.valueVectord[1]);
                result.valueVectord[2] = floor(la.valueNumber / ra.valueVectord[2]);
                result.valueVectord[3] = resultW;
            }
        }
        else if (la.type == Constant::Type_Vectord && ra.type == Constant::Type_Number)
        {
            bool hadW = la.valueVectord[3] != 0.0;
            double resultW = floor(la.valueVectord[3] / ra.valueNumber);

            if (resultW == 0.0 || hadW)
            {
                result.type = Constant::Type_Vectord;
                result.valueVectord[0] = floor(la.valueVectord[0] / ra.valueNumber);
                result.valueVectord[1] = floor(la.valueVectord[1] / ra.valueNumber);
                result.valueVectord[2] = floor(la.valueVectord[2] / ra.valueNumber);
                result.valueVectord[3] = floor(la.valueVectord[3] / ra.valueNumber);
            }
        }
        break;

    case AstExprBinary::Mod:
        if (la.type == Constant::Type_Number && ra.type == Constant::Type_Number)
        {
            result.type = Constant::Type_Number;
            result.valueNumber = la.valueNumber - floor(la.valueNumber / ra.valueNumber) * ra.valueNumber;
        }
        break;

    case AstExprBinary::Pow:
        if (la.type == Constant::Type_Number && ra.type == Constant::Type_Number)
        {
            result.type = Constant::Type_Number;
            result.valueNumber = pow(la.valueNumber, ra.valueNumber);
        }
        break;

    case AstExprBinary::Concat:
        if (la.type == Constant::Type_String && ra.type == Constant::Type_String && la.stringLength + ra.stringLength <= kConstantFoldStringLimit)
        {
            result.type = Constant::Type_String;
            result.stringLength = la.stringLength + ra.stringLength;
            if (la.stringLength == 0)
                result.valueString = ra.valueString;
            else if (ra.stringLength == 0)
                result.valueString = la.valueString;
            else
            {
                std::string tmp;
                tmp.reserve(result.stringLength + 1);
                tmp.append(la.valueString, la.stringLength);
                tmp.append(ra.valueString, ra.stringLength);
                AstName name = stringTable.getOrAdd(tmp.c_str(), result.stringLength);
                result.valueString = name.value;
            }
        }
        break;

    case AstExprBinary::CompareNe:
        if (la.type != Constant::Type_Unknown && ra.type != Constant::Type_Unknown && !vectorsDifferOnlyInW(la, ra))
        {
            result.type = Constant::Type_Boolean;
            result.valueBoolean = !constantsEqual(la, ra);
        }
        break;

    case AstExprBinary::CompareEq:
        if (la.type != Constant::Type_Unknown && ra.type != Constant::Type_Unknown && !vectorsDifferOnlyInW(la, ra))
        {
            result.type = Constant::Type_Boolean;
            result.valueBoolean = constantsEqual(la, ra);
        }
        break;

    case AstExprBinary::CompareLt:
        if (la.type == Constant::Type_Number && ra.type == Constant::Type_Number)
        {
            result.type = Constant::Type_Boolean;
            result.valueBoolean = la.valueNumber < ra.valueNumber;
        }
        break;

    case AstExprBinary::CompareLe:
        if (la.type == Constant::Type_Number && ra.type == Constant::Type_Number)
        {
            result.type = Constant::Type_Boolean;
            result.valueBoolean = la.valueNumber <= ra.valueNumber;
        }
        break;

    case AstExprBinary::CompareGt:
        if (la.type == Constant::Type_Number && ra.type == Constant::Type_Number)
        {
            result.type = Constant::Type_Boolean;
            result.valueBoolean = la.valueNumber > ra.valueNumber;
        }
        break;

    case AstExprBinary::CompareGe:
        if (la.type == Constant::Type_Number && ra.type == Constant::Type_Number)
        {
            result.type = Constant::Type_Boolean;
            result.valueBoolean = la.valueNumber >= ra.valueNumber;
        }
        break;

    case AstExprBinary::And:
        if (la.type != Constant::Type_Unknown)
        {
            result = la.isTruthful() ? ra : la;
        }
        break;

    case AstExprBinary::Or:
        if (la.type != Constant::Type_Unknown)
        {
            result = la.isTruthful() ? la : ra;
        }
        break;

    default:
        LUAU_ASSERT(!"Unexpected binary operation");
    }
}

static void foldInterpString(Constant& result, AstExprInterpString* expr, NodeMap<AstExpr, Constant>& constants, AstNameTable& stringTable)
{
    LUAU_ASSERT(expr->strings.size == expr->expressions.size + 1);
    size_t resultLength = 0;
    for (size_t index = 0; index < expr->strings.size; ++index)
    {
        resultLength += expr->strings.data[index].size;
        if (index < expr->expressions.size)
        {
            const Constant* c = constants.find(expr->expressions.data[index]);
            LUAU_ASSERT(c != nullptr && c->type == Constant::Type::Type_String);
            resultLength += c->stringLength;
        }
    }

    if (resultLength > kConstantFoldStringLimit)
        return;

    result.type = Constant::Type_String;
    result.stringLength = unsigned(resultLength);

    if (resultLength == 0)
    {
        result.valueString = "";
        return;
    }

    std::string tmp;
    tmp.reserve(resultLength);

    for (size_t index = 0; index < expr->strings.size; ++index)
    {
        AstArray<char> string = expr->strings.data[index];
        tmp.append(string.data, string.size);
        if (index < expr->expressions.size)
        {
            const Constant* c = constants.find(expr->expressions.data[index]);
            tmp.append(c->valueString, c->stringLength);
        }
    }
    result.type = Constant::Type_String;
    result.stringLength = unsigned(resultLength);
    AstName name = stringTable.getOrAdd(tmp.c_str(), resultLength);
    result.valueString = name.value;
}

// Luwu unified AST walk: finds the locals whose table may be mutated or 'escape'. Upstream walks the tree separately
// for this.
struct TableEscapeFacts
{
    static constexpr const char* kName = "TableEscapeFacts";

    using Handles = NodeKinds<
        AstExprBinary,
        AstExprIndexExpr,
        AstExprCall,
        AstExprTable,
        AstStatLocal,
        AstStatAssign,
        AstStatCompoundAssign,
        AstStatFunction,
        AstExprFunction,
        AstStatForIn,
        AstStatReturn,
        AstStatClass,
        AstStatGive,
        AstStatComprehensionItem,
        AstExprTry,
        AstExprGlobDestructure,
        AstStatOkAssign,
        AstStatPush>;
    using Ignores = Concat<
        NodeKinds<AstStatTypeFunction, AstExprGlobal>,
        Without<
            OrdinaryNodeKinds,
            AstStatPush,
            AstStatGive,
            AstStatComprehensionItem,
            AstExprTry,
            AstStatOkAssign,
            AstExprGlobDestructure,
            AstExprBinary,
            AstExprIndexExpr,
            AstExprCall,
            AstExprTable,
            AstStatLocal,
            AstStatAssign,
            AstStatCompoundAssign,
            AstStatFunction,
            AstStatForIn,
            AstStatReturn>>;

    TableEscapes& escapes;

    explicit TableEscapeFacts(TableEscapes& escapes)
        : escapes(escapes)
    {
    }

    // An unknown node might alias or mutate any table local in it. buildTableConstantMap marks them once the walk has
    // numbered the node's subtree.
    void fallback(AstNode* node, WalkContext& context, bool entering)
    {
        if (entering)
            escapes.unknownNodes.push_back(node);
    }

    void markEscaped(AstExpr* expr)
    {
        for (;;)
        {
            if (AstExprLocal* local = expr->as<AstExprLocal>())
            {
                escapes.escaped.insert(local->local);
                return;
            }
            else if (AstExprGroup* group = expr->as<AstExprGroup>())
            {
                expr = group->expr;
            }
            else if (AstExprTypeAssertion* assertion = expr->as<AstExprTypeAssertion>())
            {
                expr = assertion->expr;
            }
            else if (AstExprInstantiate* inst = expr->as<AstExprInstantiate>())
            {
                expr = inst->expr;
            }
            else if (AstExprIfElse* ifElse = expr->as<AstExprIfElse>())
            {
                markEscaped(ifElse->trueExpr); // recurse through true branch
                expr = ifElse->falseExpr;      // continue loop with false branch
            }
            // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): any arm's value can be the result
            else if (AstExprMatch* match = expr->as<AstExprMatch>())
            {
                for (const AstMatchArm& arm : match->arms)
                    markEscaped(arm.value);
                return;
            }
            // Luwu ok operators: `a ? b` gives either side
            else if (AstExprOkCoalesce* coalesce = expr->as<AstExprOkCoalesce>())
            {
                markEscaped(coalesce->left);
                expr = coalesce->right;
            }
            // Luwu Try Expressions: `try t` stores t in the Ok it gives, which aliases it
            else if (AstExprTry* tryExpr = expr->as<AstExprTry>())
            {
                expr = tryExpr->expr;
            }
            else if (AstExprBinary* bin = expr->as<AstExprBinary>())
            {
                if (bin->op == AstExprBinary::And || bin->op == AstExprBinary::Or)
                {
                    markEscaped(bin->left); // recurse through lhs
                    expr = bin->right;      // continue loop with rhs
                }
                else
                {
                    return;
                }
            }
            else
            {
                return;
            }
        }
    }

    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): a given table local is aliased by whatever takes the value
    void enter(AstStatGive* node, WalkContext& context)
    {
        markEscaped(node->value);
    }

    // Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): an item's key and value are stored in the
    // built table, which aliases them
    void enter(AstStatComprehensionItem* node, WalkContext& context)
    {
        if (node->key)
            markEscaped(node->key);
        markEscaped(node->value);
    }

    // The index of an index expression escapes on its own (enter(AstExprIndexExpr*))
    void markEscapedTableIndex(AstExpr* expr)
    {
        if (AstExprIndexName* idx = expr->as<AstExprIndexName>())
            markEscaped(idx->expr);
        else if (AstExprIndexExpr* idx = expr->as<AstExprIndexExpr>())
            markEscaped(idx->expr);
    }

    // Luwu: from upstream's LuauCompileTableFoldFix (0.742). An operand of an operator with a metamethod escapes: `__add` or
    // `__concat` can change the table. Comparisons don't take operands with different metamethods, and `and` and `or` have
    // none.
    void markEscapedBinaryOp(AstExpr* lhs, AstExpr* rhs, AstExprBinary::Op op)
    {
        switch (op)
        {
        case AstExprBinary::CompareLt:
        case AstExprBinary::CompareLe:
        case AstExprBinary::CompareGt:
        case AstExprBinary::CompareGe:
        case AstExprBinary::CompareEq:
        case AstExprBinary::CompareNe:
        case AstExprBinary::And:
        case AstExprBinary::Or:
            return;
        default:
            break;
        }

        markEscaped(lhs);
        markEscaped(rhs);
    }

    void enter(AstExprBinary* node, WalkContext& context)
    {
        markEscapedBinaryOp(node->left, node->right, node->op);
    }

    // Luwu: from upstream's LuauCompileTableFoldFix (0.742), a table used as a key escapes: `__index` or `__newindex` can change it
    void enter(AstExprIndexExpr* node, WalkContext& context)
    {
        markEscaped(node->index);
    }

    // Luwu Destructuring (rfcs/destructuring.md): the error for a `.{ * }` reads the whole table
    void enter(AstExprGlobDestructure* node, WalkContext& context)
    {
        markEscaped(node->value);
    }

    void enter(AstExprCall* node, WalkContext& context)
    {
        // Values passed in as arguments can escape
        for (AstExpr* arg : node->args)
            markEscaped(arg);

        // Table indexed in a self call escapes through 'self'
        if (node->self)
            markEscapedTableIndex(node->func);
    }

    // Luwu Push and Pop Operators (rfcs/push-pop-operators.md): `target <+ values` changes the target and stores the values in it
    void enter(AstStatPush* node, WalkContext& context)
    {
        markEscaped(node->target);
        for (AstExpr* value : node->values)
            markEscaped(value);
    }

    // Luwu Try Expressions: code can take `t` back out of the Ok that `try t` gives (`(try t).value`) and change it
    void enter(AstExprTry* node, WalkContext& context)
    {
        markEscaped(node->expr);
    }

    void enter(AstExprTable* node, WalkContext& context)
    {
        // Values stored inside a table constructor can escape
        for (const AstExprTable::Item& item : node->items)
        {
            if (item.key)
                markEscaped(item.key);

            markEscaped(item.value);
        }
    }

    void enter(AstStatLocal* node, WalkContext& context)
    {
        // Aliasing a table reference marks the source as escaped
        for (size_t i = 0; i < node->values.size && i < node->vars.size; ++i)
            markEscaped(node->values.data[i]);
    }

    void enter(AstStatAssign* node, WalkContext& context)
    {
        // RHS values that are table locals are being aliased
        for (AstExpr* rhs : node->values)
            markEscaped(rhs);

        // LHS index expressions mutate the table being indexed
        for (AstExpr* lhs : node->vars)
            markEscapedTableIndex(lhs);
    }

    void enter(AstStatCompoundAssign* node, WalkContext& context)
    {
        // LHS index expressions mutate the table
        markEscapedTableIndex(node->var);
        markEscapedBinaryOp(node->var, node->value, node->op);
    }

    // Luwu ok operators: `x ?= v` stores v like an assignment, and writing through an index mutates the table
    void enter(AstStatOkAssign* node, WalkContext& context)
    {
        markEscaped(node->value);
        markEscapedTableIndex(node->var);
    }

    // Luwu Classes (rfcs/classes/classes.md): objects store their field defaults, and constructor defaults and trait
    // arguments go to code that can store them, so each one aliases a table local it names
    void enter(AstStatClass* node, WalkContext& context)
    {
        if (node->primaryConstructor)
        {
            for (AstExpr* argDefault : node->primaryConstructor->argsDefaults)
            {
                if (argDefault)
                    markEscaped(argDefault);
            }
        }

        for (const AstClassTraitRef& ref : node->implements)
        {
            for (AstExpr* arg : ref.args)
                markEscaped(arg);
        }

        for (const AstClassMember& member : node->members)
        {
            const AstClassProperty* prop = Luau::get_if<AstClassProperty>(&member);
            if (prop && prop->defaultValue)
                markEscaped(prop->defaultValue);
        }
    }

    void enter(AstStatFunction* node, WalkContext& context)
    {
        // Adding a method on a table mutates it
        markEscapedTableIndex(node->name);
    }

    // Luwu default arguments: a parameter's default is assigned to the parameter, which aliases a table local it names
    void enter(AstExprFunction* node, WalkContext& context)
    {
        for (AstExpr* argDefault : node->argsDefaults)
        {
            if (argDefault)
                markEscaped(argDefault);
        }
    }

    void enter(AstStatForIn* node, WalkContext& context)
    {
        // Iterator state values escape
        for (AstExpr* expr : node->values)
            markEscaped(expr);
    }

    void enter(AstStatReturn* node, WalkContext& context)
    {
        // Returning a table is sometimes safe, but when it's combined with upvalues and local functions, it's very brittle
        for (AstExpr* expr : node->list)
            markEscaped(expr);
    }
};

LUWU_REGISTER_FACT(TableEscapeFacts);

std::unique_ptr<ErasedFact> makeTableEscapeFact(TableEscapes& escapes)
{
    return std::make_unique<ErasedFactOf<TableEscapeFacts>>(escapes);
}

// Luwu unified AST walk: folds constants from the module's numbering instead of walking the tree like upstream. The
// replay goes through the statements, and analyze() folds each expression from its children's numbers. A function's
// body is replayed when analyze() reaches the function.
struct ConstantFolder
{
    const std::vector<bool>& expressionKinds = expressionNodeKinds();
    NodeMap<AstExpr, Constant>& constants;
    DenseHashMap<AstLocal*, Variable>& variables;
    DenseHashMap<AstLocal*, Constant>& locals;

    const DenseHashMap<AstExprCall*, int>* builtins;
    bool foldLibraryK = false;
    bool vectorDoublePrecision;
    LibraryMemberConstantCallback libraryMemberConstantCb;
    AstNameTable& stringTable;
    std::vector<DenseHashMap<AstName, Constant>> constantTables;

    bool wasEmpty = false;

    std::vector<Constant> builtinArgs;

    const DenseHashMap<AstLocal*, TableConstantKind>& constantTableLocals;
    DenseHashMap<AstLocal*, Constant> tableLocals{nullptr};
    const DenseHashMap<AstExprIndexName*, AstExpr*>& classConstants;

    ExprConstantChangeLog* exprChangeLog = nullptr;
    LocalConstantChangeLog* localChangeLog = nullptr;

    ConstantFolder(
        NodeMap<AstExpr, Constant>& constants,
        DenseHashMap<AstLocal*, Variable>& variables,
        DenseHashMap<AstLocal*, Constant>& locals,
        const DenseHashMap<AstExprCall*, int>* builtins,
        bool foldLibraryK,
        bool vectorDoublePrecision,
        LibraryMemberConstantCallback libraryMemberConstantCb,
        AstNameTable& stringTable,
        const DenseHashMap<AstLocal*, TableConstantKind>& constantTableLocals,
        const DenseHashMap<AstExprIndexName*, AstExpr*>& classConstants,
        ExprConstantChangeLog* exprChangeLog = nullptr,
        LocalConstantChangeLog* localChangeLog = nullptr
    )
        : constants(constants)
        , variables(variables)
        , locals(locals)
        , builtins(builtins)
        , foldLibraryK(foldLibraryK)
        , vectorDoublePrecision(vectorDoublePrecision)
        , libraryMemberConstantCb(libraryMemberConstantCb)
        , stringTable(stringTable)
        , constantTableLocals(constantTableLocals)
        , classConstants(classConstants)
        , exprChangeLog(exprChangeLog)
        , localChangeLog(localChangeLog)
    {
        // since we do a single pass over the tree, if the initial state was empty we don't need to clear out old entries
        wasEmpty = constants.empty() && locals.empty();
    }

    Constant analyze(const NodeIndex& index, uint32_t number)
    {
        AstExpr* node = static_cast<AstExpr*>(index.nodeAt(number));
        ChildCursor children{index, number};

        Constant result;
        result.type = Constant::Type_Unknown;

        if (AstExprGroup* expr = node->as<AstExprGroup>())
        {
            result = analyze(index, children.take(expr->expr));
        }
        else if (node->is<AstExprConstantNil>())
        {
            result.type = Constant::Type_Nil;
        }
        else if (AstExprConstantBool* expr = node->as<AstExprConstantBool>())
        {
            result.type = Constant::Type_Boolean;
            result.valueBoolean = expr->value;
        }
        else if (AstExprConstantNumber* expr = node->as<AstExprConstantNumber>())
        {
            result.type = Constant::Type_Number;
            result.valueNumber = expr->value;
        }
        else if (AstExprConstantInteger* expr = node->as<AstExprConstantInteger>())
        {
            if (expr->parseResult != ConstantNumberParseResult::HeapInteger) {
                result.type = Constant::Type_Integer;
                result.valueInteger64 = expr->value;
                result.mode = expr->mode;
            }
        }
        else if (AstExprConstantString* expr = node->as<AstExprConstantString>())
        {
            result.type = Constant::Type_String;
            result.valueString = expr->value.data;
            result.stringLength = unsigned(expr->value.size);
        }
        else if (AstExprLocal* expr = node->as<AstExprLocal>())
        {
            const Constant* value = locals.find(expr->local);
            if (!value)
                value = tableLocals.find(expr->local);

            // Luwu Final Bindings (rfcs/final-bindings.md): a function above the declaration can run while the binding is nil
            if (value && !expr->local->mayBeNilAt(expr->location))
                result = *value;
        }
        else if (node->is<AstExprGlobal>())
        {
            // nope
        }
        else if (node->is<AstExprVarargs>())
        {
            // nope
        }
        else if (AstExprCall* expr = node->as<AstExprCall>())
        {
            analyze(index, children.take(expr->func));

            const int* bfid = builtins ? builtins->find(expr) : nullptr;

            if (bfid && *bfid != LBF_NONE)
            {
                // since recursive calls to analyze() may reuse the vector we need to be careful and preserve existing contents
                size_t offset = builtinArgs.size();
                bool canFold = true;

                builtinArgs.reserve(offset + expr->args.size);

                for (size_t i = 0; i < expr->args.size; ++i)
                {
                    Constant ac = analyze(index, children.take(expr->args.data[i]));

                    if (ac.type == Constant::Type_Unknown || ac.type == Constant::Type_Table)
                        canFold = false;
                    else
                        builtinArgs.push_back(ac);
                }

                if (canFold)
                {
                    LUAU_ASSERT(builtinArgs.size() == offset + expr->args.size);
                    result = foldBuiltin(stringTable, *bfid, builtinArgs.data() + offset, expr->args.size, vectorDoublePrecision);
                }

                builtinArgs.resize(offset);
            }
            else
            {
                for (size_t i = 0; i < expr->args.size; ++i)
                    analyze(index, children.take(expr->args.data[i]));
            }
        }
        else if (AstExprIndexName* expr = node->as<AstExprIndexName>(); expr && expr->qualifiedTrait)
        {
            // Luwu Traits (rfcs/classes/traits.md): `Class:Trait.name` is the class's version of a trait's function
            analyze(index, children.take(expr->expr));
            analyze(index, children.take(expr->qualifiedTrait));
        }
        else if (AstExprIndexName* expr = node->as<AstExprIndexName>())
        {
            Constant value = analyze(index, children.take(expr->expr));
            if (value.type == Constant::Type_Table)
            {
                LUAU_ASSERT(value.valueTable < constantTables.size());
                if (value.valueTable < constantTables.size())
                {
                    const DenseHashMap<AstName, Constant>& props = constantTables[value.valueTable];
                    if (const Constant* prop = props.find(expr->index))
                        result = *prop;
                }
            }
            // Luwu Classes (rfcs/classes): the field's value is folded already because the class's statement is before `Cls.name`
            else if (AstExpr* const* field = classConstants.find(expr))
            {
                const Constant* constant = constants.find(*field);
                if (constant && constant->type != Constant::Type_Table)
                    result = *constant;
            }
            else if (value.type == Constant::Type_Vectorf)
            {
                if (expr->index == "x" || expr->index == "X")
                {
                    result.type = Constant::Type_Number;
                    result.valueNumber = value.valueVectorf[0];
                }
                else if (expr->index == "y" || expr->index == "Y")
                {
                    result.type = Constant::Type_Number;
                    result.valueNumber = value.valueVectorf[1];
                }
                else if (expr->index == "z" || expr->index == "Z")
                {
                    result.type = Constant::Type_Number;
                    result.valueNumber = value.valueVectorf[2];
                }

                // Do not handle 'w' component because it isn't known if the runtime will be configured in 3-wide or 4-wide mode
                // In 3-wide, access to 'w' will call unspecified metamethod or fail
            }
            else if (value.type == Constant::Type_Vectord)
            {
                if (expr->index == "x" || expr->index == "X")
                {
                    result.type = Constant::Type_Number;
                    result.valueNumber = value.valueVectord[0];
                }
                else if (expr->index == "y" || expr->index == "Y")
                {
                    result.type = Constant::Type_Number;
                    result.valueNumber = value.valueVectord[1];
                }
                else if (expr->index == "z" || expr->index == "Z")
                {
                    result.type = Constant::Type_Number;
                    result.valueNumber = value.valueVectord[2];
                }

                // Do not handle 'w' component because it isn't known if the runtime will be configured in 3-wide or 4-wide mode
                // In 3-wide, access to 'w' will call unspecified metamethod or fail
            }
            else if (foldLibraryK)
            {
                if (AstExprGlobal* eg = expr->expr->as<AstExprGlobal>())
                {
                    if (eg->name == "math")
                        result = foldBuiltinMath(expr->index);

                    // if we have a custom handler and the constant hasn't been resolved
                    if (libraryMemberConstantCb && result.type == Constant::Type_Unknown)
                    {
                        libraryMemberConstantCb(eg->name.value, expr->index.value, reinterpret_cast<Luau::CompileConstant*>(&result));

                        if (vectorDoublePrecision && result.type == Constant::Type_Vectorf)
                        {
                            Constant copy = result;
                            result.type = Constant::Type_Vectord;
                            result.valueVectord[0] = double(copy.valueVectorf[0]);
                            result.valueVectord[1] = double(copy.valueVectorf[1]);
                            result.valueVectord[2] = double(copy.valueVectorf[2]);
                            result.valueVectord[3] = double(copy.valueVectorf[3]);
                        }
                        else if (!vectorDoublePrecision && result.type == Constant::Type_Vectord)
                        {
                            Constant copy = result;
                            result.type = Constant::Type_Vectorf;
                            result.valueVectorf[0] = float(copy.valueVectord[0]);
                            result.valueVectorf[1] = float(copy.valueVectord[1]);
                            result.valueVectorf[2] = float(copy.valueVectord[2]);
                            result.valueVectorf[3] = float(copy.valueVectord[3]);
                        }
                    }
                }
            }
        }
        else if (AstExprIndexExpr* expr = node->as<AstExprIndexExpr>())
        {
            Constant indexVal = analyze(index, children.take(expr->index));
            Constant tableVal = analyze(index, children.take(expr->expr));

            if (tableVal.type == Constant::Type_Table && indexVal.type == Constant::Type_String)
            {
                LUAU_ASSERT(tableVal.valueTable < constantTables.size());
                if (tableVal.valueTable < constantTables.size() && indexVal.stringLength != 0)
                {
                    const DenseHashMap<AstName, Constant>& props = constantTables[tableVal.valueTable];
                    AstName indexName = stringTable.getOrAdd(indexVal.valueString, indexVal.stringLength);
                    if (const Constant* prop = props.find(std::move(indexName)))
                        result = *prop;
                }
            }
        }
        else if (AstExprFunction* expr = node->as<AstExprFunction>())
        {
            // this is necessary to propagate constant information in all child functions
            index.replay(expr->body, *this);
        }
        else if (AstExprTable* expr = node->as<AstExprTable>())
        {
            // If expr is a constant table, update result to be a table constant, and insert it into constantTables
            DenseHashMap<AstName, Constant> props{AstName()};
            for (size_t i = 0; i < expr->items.size; ++i)
            {
                const AstExprTable::Item& item = expr->items.data[i];

                Constant valueVal = analyze(index, children.take(item.value));

                if (item.key)
                {
                    Constant keyVal = analyze(index, children.take(item.key));

                    if (keyVal.type == Constant::Type_String && valueVal.type != Constant::Type_Unknown && valueVal.type != Constant::Type_Table &&
                        keyVal.stringLength != 0)
                    {
                        AstName constKey = stringTable.getOrAdd(keyVal.valueString, keyVal.stringLength);

                        props[std::move(constKey)] = std::move(valueVal);
                    }
                    // TODO: Support other types of keys
                }
            }

            if (props.size() == expr->items.size)
            {
                result.type = Constant::Type_Table;
                result.valueTable = constantTables.size();
                constantTables.push_back(std::move(props));
            }
        }
        else if (AstExprUnary* expr = node->as<AstExprUnary>())
        {
            Constant arg = analyze(index, children.take(expr->expr));

            if (arg.type != Constant::Type_Unknown)
                foldUnary(result, expr->op, arg);
        }
        else if (AstExprBinary* expr = node->as<AstExprBinary>())
        {
            Constant la = analyze(index, children.take(expr->left));
            Constant ra = analyze(index, children.take(expr->right));

            // note: ra doesn't need to be constant to fold and/or
            if (la.type != Constant::Type_Unknown)
                foldBinary(result, expr->op, la, ra, stringTable);
        }
        else if (AstExprCompareChain* expr = node->as<AstExprCompareChain>())
        {
            // Every operand is analyzed, so its own constant is recorded
            Constant la = analyze(index, children.take(expr->operands.data[0]));

            bool known = true;
            bool value = true;

            for (size_t i = 0; i < expr->ops.size; ++i)
            {
                Constant ra = analyze(index, children.take(expr->operands.data[i + 1]));

                // Once a comparison is known to be false, the chain is false: the operands after it are never evaluated
                if (known && value)
                {
                    Constant comparison;
                    if (la.type != Constant::Type_Unknown && ra.type != Constant::Type_Unknown)
                        foldBinary(comparison, expr->ops.data[i], la, ra, stringTable);

                    if (comparison.type == Constant::Type_Boolean)
                        value = comparison.valueBoolean;
                    else
                        known = false;
                }

                la = ra;
            }

            if (known)
            {
                result.type = Constant::Type_Boolean;
                result.valueBoolean = value;
            }
        }
        else if (AstExprTypeAssertion* expr = node->as<AstExprTypeAssertion>())
        {
            Constant arg = analyze(index, children.take(expr->expr));

            result = arg;
        }
        else if (AstExprIfElse* expr = node->as<AstExprIfElse>(); expr && expr->clauses.size != 0)
        {
            // Luwu If Local (rfcs/control-flow/if-local.md): a `when` chain isn't folded, even when its first clause is constant
            analyzeIfClauses(index, children, expr->clauses);
            analyze(index, children.take(expr->trueExpr));
            analyze(index, children.take(expr->falseExpr));
        }
        else if (AstExprIfElse* expr = node->as<AstExprIfElse>())
        {
            // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a repeated condition was walked with its owner,
            // so it isn't folded again
            Constant cond;
            if (!expr->repeatsCondition())
                cond = analyze(index, children.take(expr->condition));
            Constant trueExpr = analyze(index, children.take(expr->trueExpr));
            Constant falseExpr = analyze(index, children.take(expr->falseExpr));

            if (cond.type != Constant::Type_Unknown)
                result = cond.isTruthful() ? trueExpr : falseExpr;
        }
        else if (AstExprInterpString* expr = node->as<AstExprInterpString>())
        {
            bool onlyConstantSubExpr = true;
            for (AstExpr* expression : expr->expressions)
                if (analyze(index, children.take(expression)).type != Constant::Type_String)
                    onlyConstantSubExpr = false;

            if (onlyConstantSubExpr)
                foldInterpString(result, expr, constants, stringTable);
        }
        else if (AstExprInstantiate* expr = node->as<AstExprInstantiate>())
        {
            result = analyze(index, children.take(expr->expr));
        }
        else if (AstExprSelfClass* expr = node->as<AstExprSelfClass>())
        {
            analyze(index, children.take(expr->classOf));
        }
        else if (AstExprTableComprehension* expr = node->as<AstExprTableComprehension>())
        {
            // Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): the loop's expressions are folded like any other,
            // and the table is never a constant
            index.replay(expr->loop, *this);
        }
        else if (AstExprDo* expr = node->as<AstExprDo>())
        {
            // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): the block's statements are folded like any other, and the
            // expression itself is never a constant
            index.replay(expr->body, *this);
        }
        else if (AstExprMatch* expr = node->as<AstExprMatch>())
        {
            // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the parts are folded like any other, and the
            // `match` itself is never a constant
            if (expr->subject.declaration)
                index.replay(expr->subject.declaration, *this);
            else
                analyze(index, children.take(expr->subject.value));

            for (const AstMatchArm& arm : expr->arms)
            {
                if (arm.clauses.size != 0)
                    analyzeIfClauses(index, children, arm.clauses);
                else if (arm.condition)
                    analyze(index, children.take(arm.condition));

                analyze(index, children.take(arm.value));
            }
        }
        else if (AstExprGlobDestructure* expr = node->as<AstExprGlobDestructure>())
        {
            analyze(index, children.take(expr->value));
        }
        else if (AstExprPop* expr = node->as<AstExprPop>())
        {
            // Luwu Push and Pop Operators (rfcs/push-pop-operators.md): a pop mutates its container, so it's never a constant
            analyze(index, children.take(expr->expr));
        }
        else if (AstExprTry* expr = node->as<AstExprTry>())
        {
            // Luwu try expressions: a new result object every time, never a constant
            analyze(index, children.take(expr->expr));
        }
        else if (AstExprOkStep* expr = node->as<AstExprOkStep>())
        {
            analyze(index, children.take(expr->expr));
        }
        else if (AstExprOkTest* expr = node->as<AstExprOkTest>())
        {
            analyze(index, children.take(expr->expr));
        }
        else if (AstExprOkChain* expr = node->as<AstExprOkChain>())
        {
            analyze(index, children.take(expr->expr));
        }
        else if (AstExprOkCoalesce* expr = node->as<AstExprOkCoalesce>())
        {
            // Luwu ok operators: only nil isn't ok. No constant has an `__ok`.
            Constant left = analyze(index, children.take(expr->left));
            Constant right = analyze(index, children.take(expr->right));

            if (left.type != Constant::Type_Unknown)
                result = left.type == Constant::Type_Nil ? right : left;
        }
        else
        {
            // An expression kind this pass doesn't know folds to nothing, but the code in it is still folded
            uint32_t exit = index.nodes()[number].exit;
            for (uint32_t child = index.firstChild(number); child < exit; child = index.nextChild(number, child))
            {
                if (expressionKinds[index.nodeAt(child)->classIndex])
                    analyze(index, child);
                else
                    index.replay(index.nodeAt(child), *this);
            }
        }

        recordConstant(index, number, node, result);

        return result;
    }

    // Luwu unified AST walk: `number` is the node's number in `index`, which saves looking the node up
    void recordConstant(const NodeIndex& index, uint32_t number, AstExpr* node, const Constant& value)
    {
        // Upstream 0.749 (LuauCompileConstantRecordFix): table constants are recorded in a separate map, but this map can
        // still hold an older constant for the expression, which the table value replaces
        if (value.type != Constant::Type_Unknown && value.type != Constant::Type_Table)
        {
            if (exprChangeLog)
                logChange(node, constants.findNumbered(index, number, node));
            constants.atNumbered(index, number, node) = value;
        }
        else if (wasEmpty)
        {
            // No need to clear out entries if we started with empty maps
        }
        else if (Constant* old = constants.findNumbered(index, number, node))
        {
            logChange(node, old);
            old->type = Constant::Type_Unknown;
        }
    }

    void recordConstant(DenseHashMap<AstLocal*, Constant>& map, AstLocal* key, const Constant& value)
    {
        // Upstream 0.749 (LuauCompileConstantRecordFix): table constants are recorded in a separate map, but this map can
        // still hold an older constant for the key, which the table value replaces
        if (value.type != Constant::Type_Unknown && value.type != Constant::Type_Table)
        {
            logChange(map, key);
            map[key] = value;
        }
        else if (wasEmpty)
        {
            // No need to clear out entries if we started with empty maps
        }
        else if (Constant* old = map.find(key))
        {
            logChange(map, key, old);
            old->type = Constant::Type_Unknown;
        }
    }

    // Logs the constant the expression has before it changes; `old` is null when it has none
    void logChange(AstExpr* node, const Constant* old)
    {
        if (exprChangeLog)
            exprChangeLog->push_back({node, old ? *old : Constant{}, old == nullptr});
    }

    void logChange(DenseHashMap<AstLocal*, Constant>& map, AstLocal* key, const Constant* existing = nullptr)
    {
        if (!localChangeLog)
            return;

        const Constant* old = existing ? existing : map.find(key);
        localChangeLog->push_back({key, old ? *old : Constant{}, old == nullptr});
    }

    void recordValue(AstLocal* local, const Constant& value)
    {
        // note: we rely on trackValues to have been run before us
        Variable* v = variables.find(local);
        LUAU_ASSERT(v);

        if (!v->written)
        {
            if (localChangeLog)
            {
                LocalConstantChange change;
                change.key = local;
                change.variables = &variables;
                change.wasConstant = v->constant;
                localChangeLog->push_back(change);
            }

            if (value.type == Constant::Type_Table)
            {
                v->constant = false;
                tableLocals[local] = value;
            }
            else
            {
                v->constant = (value.type != Constant::Type_Unknown);
                recordConstant(locals, local, value);
            }
        }
    }

    // Luwu If Local (rfcs/control-flow/if-local.md): a `when` chain inside an expression. Its declarations are replayed,
    // which records their values the same as any `local`.
    void analyzeIfClauses(const NodeIndex& index, ChildCursor& children, const AstArray<AstIfClause>& clauses)
    {
        for (const AstIfClause& clause : clauses)
        {
            if (clause.declaration)
                index.replay(clause.declaration, *this);
            else
                analyze(index, children.take(clause.expr));
        }
    }

    ReplayStep enter(const NodeIndex& index, uint32_t number, AstNode* parent)
    {
        AstNode* node = index.nodeAt(number);

        // note: we short-circuit the traversal through any expression trees by skipping them
        // recursive traversal is happening inside analyze() which makes it easier to get the resulting value of the subexpression
        if (expressionKinds[node->classIndex])
        {
            analyze(index, number);
            return ReplayStep::Skip;
        }

        if (AstStatLocal* local = node->as<AstStatLocal>())
        {
            foldLocal(index, number, local);
            return ReplayStep::Skip;
        }

        return ReplayStep::Descend;
    }

    void exit(const NodeIndex& index, uint32_t number, AstNode* parent) {}

    void foldLocal(const NodeIndex& index, uint32_t number, AstStatLocal* node)
    {
        ChildCursor children{index, number};

        // all values that align wrt indexing are simple - we just match them 1-1
        for (size_t i = 0; i < node->vars.size && i < node->values.size; ++i)
        {
            AstExpr* rhs = node->values.data[i];
            Constant arg = analyze(index, children.take(rhs));

            if (arg.type == Constant::Type_Table)
            {
                AstLocal* local = node->vars.data[i];

                // If this table could be mutated later, record Constant_Unknown instead of Constant_Table
                const TableConstantKind* kind = constantTableLocals.find(local);
                if (kind && *kind == ConstantTable)
                    recordValue(local, arg);
                else
                    recordValue(local, {});
            }
            else
                recordValue(node->vars.data[i], arg);
        }

        if (node->vars.size > node->values.size)
        {
            // if we have trailing variables, then depending on whether the last value is capable of returning multiple values
            // (aka call or varargs), we either don't know anything about these vars, or we know they're nil
            AstExpr* last = node->values.size ? node->values.data[node->values.size - 1] : nullptr;
            bool multRet = last && (last->is<AstExprCall>() || last->is<AstExprVarargs>());

            if (!multRet)
            {
                for (size_t i = node->values.size; i < node->vars.size; ++i)
                {
                    Constant nil = {Constant::Type_Nil};
                    recordValue(node->vars.data[i], nil);
                }
            }
        }
        else
        {
            // we can have more values than variables; in this case we still need to analyze them to make sure we do constant propagation inside
            // them
            for (size_t i = node->vars.size; i < node->values.size; ++i)
                analyze(index, children.take(node->values.data[i]));
        }
    }
};

void buildTableConstantMap(
    DenseHashMap<AstLocal*, TableConstantKind>& result,
    const DenseHashMap<AstLocal*, Variable>& variables,
    TableEscapes& escapes,
    const NodeIndex& index
)
{
    for (AstNode* unknown : escapes.unknownNodes)
    {
        index.forEachIn<AstExprLocal>(
            unknown,
            [&](AstExprLocal* local)
            {
                escapes.escaped.insert(local->local);
            }
        );
    }

    for (auto& [local, var] : variables)
    {
        if (var.written)
            continue;

        if (!var.init || !unwrapExprOfType<AstExprTable>(var.init))
            continue;

        // Luwu Export Values (rfcs/export-values.md): other modules can change an exported table's contents
        if (local->isExported)
            continue;

        if (!escapes.escaped.contains(local))
            result[local] = ConstantTable;
    }
}

void undoChanges(NodeMap<AstExpr, Constant>& constants, ExprConstantChangeLog& changes, size_t offset)
{
    LUAU_ASSERT(offset <= changes.size());

    for (auto it = changes.rbegin(); it != changes.rend() - offset; ++it)
    {
        if (it->wasAbsent)
        {
            if (Constant* old = constants.find(it->key))
                old->type = Constant::Type_Unknown;
        }
        else
        {
            constants[it->key] = it->oldValue;
        }
    }

    changes.resize(offset);
}

void undoChanges(DenseHashMap<AstLocal*, Constant>& locals, LocalConstantChangeLog& changes, size_t offset)
{
    LUAU_ASSERT(offset <= changes.size());

    for (auto it = changes.rbegin(); it != changes.rend() - offset; ++it)
    {
        if (it->variables)
        {
            if (Variable* v = it->variables->find(it->key))
                v->constant = it->wasConstant;
        }
        else if (it->wasAbsent)
        {
            if (Constant* old = locals.find(it->key))
                old->type = Constant::Type_Unknown;
        }
        else
        {
            locals[it->key] = it->oldValue;
        }
    }

    changes.resize(offset);
}

void foldConstants(
    const NodeIndex& index,
    NodeMap<AstExpr, Constant>& constants,
    DenseHashMap<AstLocal*, Variable>& variables,
    DenseHashMap<AstLocal*, Constant>& locals,
    const DenseHashMap<AstExprCall*, int>* builtins,
    bool foldLibraryK,
    bool vectorDoublePrecision,
    LibraryMemberConstantCallback libraryMemberConstantCb,
    AstNode* root,
    AstNameTable& stringTable,
    const DenseHashMap<AstLocal*, TableConstantKind>& tableConstants,
    const DenseHashMap<AstExprIndexName*, AstExpr*>& classConstants,
    ExprConstantChangeLog* exprChangeLog,
    LocalConstantChangeLog* localChangeLog
)
{
    ConstantFolder folder{
        constants,
        variables,
        locals,
        builtins,
        foldLibraryK,
        vectorDoublePrecision,
        libraryMemberConstantCb,
        stringTable,
        tableConstants,
        classConstants,
        exprChangeLog,
        localChangeLog
    };
    index.replay(root, folder);
}

} // namespace Compile
} // namespace Luau
