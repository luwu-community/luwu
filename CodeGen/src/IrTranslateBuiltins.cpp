// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "IrTranslateBuiltins.h"

#include "Luau/Bytecode.h"
#include "Luau/IrBuilder.h"

#include "Luau/IrData.h"
#include "lstate.h"

#include <math.h>
#include <optional>
#include <string.h>

LUAU_FASTFLAG(DebugLuwuTags)
LUAU_FASTFLAGVARIABLE(LuauCodegenBufferInteger)

// TODO: when nresults is less than our actual result count, we can skip computing/writing unused results

static const int kMinMaxUnrolledParams = 5;
static const int kBit32BinaryOpUnrolledParams = 5;

namespace Luau
{
namespace CodeGen
{

static bool isCompatibleConstant(IrBuilder& build, IrOp arg, IrConstKind expected)
{
    return arg.kind != IrOpKind::Constant || build.function.constOp(arg).kind == expected;
}

static void builtinCheckDouble(IrBuilder& build, IrOp arg, int pcpos)
{
    if (arg.kind == IrOpKind::Constant)
        CODEGEN_ASSERT(build.function.constOp(arg).kind == IrConstKind::Double);
    else
        build.loadAndCheckTag(arg, LUA_TNUMBER, build.vmExit(pcpos));
}

static IrOp builtinLoadDouble(IrBuilder& build, IrOp arg)
{
    if (arg.kind == IrOpKind::Constant)
        return arg;

    return build.inst(IrCmd::LOAD_DOUBLE, arg);
}

static void builtinCheckInt64(IrBuilder& build, IrOp arg, int pcpos)
{
    if (arg.kind == IrOpKind::Constant)
        CODEGEN_ASSERT(build.function.constOp(arg).kind == IrConstKind::Int64);
    else
        build.loadAndCheckTag(arg, LUA_TINTEGER, build.vmExit(pcpos));
}

static IrOp builtinLoadInt64(IrBuilder& build, IrOp arg)
{
    if (arg.kind == IrOpKind::Constant)
        return arg;

    return build.inst(IrCmd::LOAD_INT64, arg);
}

// Wrapper code for all builtins with a fixed signature and manual assembly lowering of the body

static BuiltinImplResult translateBuiltinNumberToNumberLibm(
    IrBuilder& build,
    LuauBuiltinFunction bfid,
    int nparams,
    int ra,
    int arg,
    int nresults,
    int pcpos
)
{
    if (nparams < 1 || nresults > 1)
        return {BuiltinImplType::None, -1};

    builtinCheckDouble(build, build.vmReg(arg), pcpos);
    IrOp va = builtinLoadDouble(build, build.vmReg(arg));

    IrOp res = build.inst(IrCmd::INVOKE_LIBM, build.constUint(bfid), va);

    build.inst(IrCmd::STORE_DOUBLE, build.vmReg(ra), res);

    if (ra != arg)
        build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TNUMBER));

    return {BuiltinImplType::Full, 1};
}

static BuiltinImplResult translateBuiltin2NumberToNumberLibm(
    IrBuilder& build,
    LuauBuiltinFunction bfid,
    int nparams,
    int ra,
    int arg,
    IrOp args,
    int nresults,
    int pcpos
)
{
    if (nparams < 2 || nresults > 1)
        return {BuiltinImplType::None, -1};

    builtinCheckDouble(build, build.vmReg(arg), pcpos);
    builtinCheckDouble(build, args, pcpos);

    IrOp va = builtinLoadDouble(build, build.vmReg(arg));
    IrOp vb = builtinLoadDouble(build, args);

    if (bfid == LBF_MATH_LDEXP)
        vb = build.inst(IrCmd::NUM_TO_INT, vb);

    IrOp res = build.inst(IrCmd::INVOKE_LIBM, build.constUint(bfid), va, vb);

    build.inst(IrCmd::STORE_DOUBLE, build.vmReg(ra), res);

    if (ra != arg)
        build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TNUMBER));

    return {BuiltinImplType::Full, 1};
}

// (number, ...) -> (number, number)
static BuiltinImplResult translateBuiltinNumberTo2Number(
    IrBuilder& build,
    LuauBuiltinFunction bfid,
    int nparams,
    int ra,
    int arg,
    IrOp args,
    int nresults,
    int pcpos
)
{
    if (nparams < 1 || nresults > 2)
        return {BuiltinImplType::None, -1};

    builtinCheckDouble(build, build.vmReg(arg), pcpos);

    build.inst(IrCmd::FASTCALL, build.constUint(bfid), build.vmReg(ra), build.vmReg(arg), build.constInt(nresults == 1 ? 1 : 2));

    return {BuiltinImplType::Full, 2};
}

static BuiltinImplResult translateBuiltinAssert(IrBuilder& build, int nparams, int ra, int arg, IrOp args, int nresults, int pcpos)
{
    if (nparams < 1 || nresults != 0)
        return {BuiltinImplType::None, -1};

    IrOp tag = build.inst(IrCmd::LOAD_TAG, build.vmReg(arg));

    // We don't know if it's really a boolean at this point, but we will only check this value if it is
    IrOp value = build.inst(IrCmd::LOAD_INT, build.vmReg(arg));

    build.inst(IrCmd::CHECK_TRUTHY, tag, value, build.vmExit(pcpos));

    return {BuiltinImplType::UsesFallback, 0};
}

static BuiltinImplResult translateBuiltinMathDegRad(IrBuilder& build, IrCmd cmd, int nparams, int ra, int arg, IrOp args, int nresults, int pcpos)
{
    if (nparams < 1 || nresults > 1)
        return {BuiltinImplType::None, -1};

    builtinCheckDouble(build, build.vmReg(arg), pcpos);

    const double rpd = (3.14159265358979323846 / 180.0);

    IrOp varg = builtinLoadDouble(build, build.vmReg(arg));
    IrOp value = build.inst(cmd, varg, build.constDouble(rpd));
    build.inst(IrCmd::STORE_DOUBLE, build.vmReg(ra), value);

    if (ra != arg)
        build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TNUMBER));

    return {BuiltinImplType::Full, 1};
}

static BuiltinImplResult translateBuiltinMathLog(IrBuilder& build, int nparams, int ra, int arg, IrOp args, int nresults, int pcpos)
{
    if (nparams < 1 || nresults > 1)
        return {BuiltinImplType::None, -1};

    int libmId = LBF_MATH_LOG;
    std::optional<double> denom;

    if (nparams != 1)
    {
        std::optional<double> y = build.function.asDoubleOp(args);

        if (!y)
            return {BuiltinImplType::None, -1};

        if (*y == 2.0)
            libmId = LBF_IR_MATH_LOG2;
        else if (*y == 10.0)
            libmId = LBF_MATH_LOG10;
        else
            denom = log(*y);
    }

    builtinCheckDouble(build, build.vmReg(arg), pcpos);

    IrOp va = builtinLoadDouble(build, build.vmReg(arg));

    IrOp res = build.inst(IrCmd::INVOKE_LIBM, build.constUint(libmId), va);

    if (denom)
        res = build.inst(IrCmd::DIV_NUM, res, build.constDouble(*denom));

    build.inst(IrCmd::STORE_DOUBLE, build.vmReg(ra), res);

    if (ra != arg)
        build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TNUMBER));

    return {BuiltinImplType::Full, 1};
}

static BuiltinImplResult translateBuiltinMathMinMax(
    IrBuilder& build,
    IrCmd cmd,
    int nparams,
    int ra,
    int arg,
    IrOp args,
    IrOp arg3,
    int nresults,
    int pcpos
)
{
    if (nparams < 2 || nparams > kMinMaxUnrolledParams || nresults > 1)
        return {BuiltinImplType::None, -1};

    builtinCheckDouble(build, build.vmReg(arg), pcpos);
    builtinCheckDouble(build, args, pcpos);

    if (nparams >= 3)
        builtinCheckDouble(build, arg3, pcpos);

    for (int i = 4; i <= nparams; ++i)
        builtinCheckDouble(build, build.vmReg(vmRegOp(args) + (i - 2)), pcpos);

    IrOp varg1 = builtinLoadDouble(build, build.vmReg(arg));
    IrOp varg2 = builtinLoadDouble(build, args);

    IrOp res = build.inst(cmd, varg2, varg1); // Swapped arguments are required for consistency with VM builtins

    if (nparams >= 3)
    {
        IrOp arg = builtinLoadDouble(build, arg3);
        res = build.inst(cmd, arg, res);
    }

    for (int i = 4; i <= nparams; ++i)
    {
        IrOp arg = builtinLoadDouble(build, build.vmReg(vmRegOp(args) + (i - 2)));
        res = build.inst(cmd, arg, res);
    }

    build.inst(IrCmd::STORE_DOUBLE, build.vmReg(ra), res);

    if (ra != arg)
        build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TNUMBER));

    return {BuiltinImplType::Full, 1};
}

static BuiltinImplResult translateBuiltinMathClamp(
    IrBuilder& build,
    int nparams,
    int ra,
    int arg,
    IrOp args,
    IrOp arg3,
    int nresults,
    IrOp fallback,
    int pcpos
)
{
    if (nparams < 3 || nresults > 1)
        return {BuiltinImplType::None, -1};

    CODEGEN_ASSERT(args.kind == IrOpKind::VmReg);

    builtinCheckDouble(build, build.vmReg(arg), pcpos);
    builtinCheckDouble(build, args, pcpos);
    builtinCheckDouble(build, arg3, pcpos);

    IrOp min = builtinLoadDouble(build, args);
    IrOp max = builtinLoadDouble(build, arg3);

    // Luwu: from luau-lang/luau#3187, which upstream hasn't taken yet. The fallback call reads its arguments from the stack, so a
    // guard keeps their stores alive: a block terminator's jump to a fallback block isn't part of the block's live-outs, so
    // dead store elimination removed a constant argument the fast path never reads.
    build.inst(IrCmd::CHECK_CMP_NUM, min, max, build.cond(IrCondition::LessEqual), fallback);

    IrOp v = builtinLoadDouble(build, build.vmReg(arg));
    IrOp r = build.inst(IrCmd::MAX_NUM, min, v);
    IrOp clamped = build.inst(IrCmd::MIN_NUM, max, r);

    build.inst(IrCmd::STORE_DOUBLE, build.vmReg(ra), clamped);

    if (ra != arg)
        build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TNUMBER));

    return {BuiltinImplType::UsesFallback, 1};
}

static BuiltinImplResult translateBuiltinVectorLerp(IrBuilder& build, int nparams, int ra, int arg, IrOp args, IrOp arg3, int nresults, int pcpos)
{
    if (nparams < 3 || nresults > 1)
        return {BuiltinImplType::None, -1};

    IrOp arg1 = build.vmReg(arg);
    build.loadAndCheckTag(arg1, LUA_TVECTOR, build.vmExit(pcpos));
    build.loadAndCheckTag(args, LUA_TVECTOR, build.vmExit(pcpos));
    builtinCheckDouble(build, arg3, pcpos);

    if constexpr (LUA_VECTOR_DOUBLE == 1)
    {
        IrOp aptr = build.inst(IrCmd::LOAD_POINTER, arg1);
        IrOp ax = build.inst(IrCmd::BUFFER_READF64, aptr, build.constInt(0), build.constTag(LUA_TVECTOR));
        IrOp ay = build.inst(IrCmd::BUFFER_READF64, aptr, build.constInt(8), build.constTag(LUA_TVECTOR));
        IrOp az = build.inst(IrCmd::BUFFER_READF64, aptr, build.constInt(16), build.constTag(LUA_TVECTOR));

        IrOp bptr = build.inst(IrCmd::LOAD_POINTER, args);
        IrOp bx = build.inst(IrCmd::BUFFER_READF64, bptr, build.constInt(0), build.constTag(LUA_TVECTOR));
        IrOp by = build.inst(IrCmd::BUFFER_READF64, bptr, build.constInt(8), build.constTag(LUA_TVECTOR));
        IrOp bz = build.inst(IrCmd::BUFFER_READF64, bptr, build.constInt(16), build.constTag(LUA_TVECTOR));

        IrOp t = builtinLoadDouble(build, arg3);

        IrOp dx = build.inst(IrCmd::SUB_NUM, bx, ax);
        IrOp dy = build.inst(IrCmd::SUB_NUM, by, ay);
        IrOp dz = build.inst(IrCmd::SUB_NUM, bz, az);

        IrOp lx = build.inst(IrCmd::ADD_NUM, build.inst(IrCmd::MUL_NUM, dx, t), ax);
        IrOp ly = build.inst(IrCmd::ADD_NUM, build.inst(IrCmd::MUL_NUM, dy, t), ay);
        IrOp lz = build.inst(IrCmd::ADD_NUM, build.inst(IrCmd::MUL_NUM, dz, t), az);

        IrOp one = build.constDouble(1.0);
        IrOp rx = build.inst(IrCmd::SELECT_NUM, lx, bx, t, one);
        IrOp ry = build.inst(IrCmd::SELECT_NUM, ly, by, t, one);
        IrOp rz = build.inst(IrCmd::SELECT_NUM, lz, bz, t, one);

        build.inst(IrCmd::STORE_POINTER, build.vmReg(ra), build.inst(IrCmd::NEW_VECTOR, rx, ry, rz));
        build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TVECTOR));
    }
    else
    {
        IrOp a = build.inst(IrCmd::LOAD_TVALUE, arg1);
        IrOp b = build.inst(IrCmd::LOAD_TVALUE, args);
        IrOp t = builtinLoadDouble(build, arg3);

        IrOp tvec = build.inst(IrCmd::FLOAT_TO_VEC, build.inst(IrCmd::NUM_TO_FLOAT, t));
        IrOp one = build.inst(IrCmd::FLOAT_TO_VEC, build.constDouble(1.0));
        IrOp diff = build.inst(IrCmd::SUB_VEC, b, a);

        IrOp res = build.inst(IrCmd::ADD_VEC, build.inst(IrCmd::MUL_VEC, diff, tvec), a);
        IrOp ret = build.inst(IrCmd::SELECT_VEC, res, b, tvec, one);
        build.inst(IrCmd::STORE_TVALUE, build.vmReg(ra), build.inst(IrCmd::TAG_VECTOR, ret));
    }

    return {BuiltinImplType::Full, 1};
}

static BuiltinImplResult translateBuiltinMathLerp(
    IrBuilder& build,
    int nparams,
    int ra,
    int arg,
    IrOp args,
    IrOp arg3,
    int nresults,
    IrOp fallback,
    int pcpos
)
{
    if (nparams < 3 || nresults > 1)
        return {BuiltinImplType::None, -1};

    builtinCheckDouble(build, build.vmReg(arg), pcpos);
    builtinCheckDouble(build, args, pcpos);
    builtinCheckDouble(build, arg3, pcpos);

    IrOp a = builtinLoadDouble(build, build.vmReg(arg));
    IrOp b = builtinLoadDouble(build, args);
    IrOp t = builtinLoadDouble(build, arg3);

    IrOp l = build.inst(IrCmd::ADD_NUM, build.inst(IrCmd::MUL_NUM, build.inst(IrCmd::SUB_NUM, b, a), t), a);
    IrOp r = build.inst(IrCmd::SELECT_NUM, l, b, t, build.constDouble(1.0)); // select on t==1.0

    build.inst(IrCmd::STORE_DOUBLE, build.vmReg(ra), r);

    if (ra != arg)
        build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TNUMBER));

    return {BuiltinImplType::Full, 1};
}

static BuiltinImplResult translateBuiltinMathUnary(IrBuilder& build, IrCmd cmd, int nparams, int ra, int arg, int nresults, int pcpos)
{
    if (nparams < 1 || nresults > 1)
        return {BuiltinImplType::None, -1};

    builtinCheckDouble(build, build.vmReg(arg), pcpos);

    IrOp varg = builtinLoadDouble(build, build.vmReg(arg));
    IrOp result = build.inst(cmd, varg);

    build.inst(IrCmd::STORE_DOUBLE, build.vmReg(ra), result);

    if (ra != arg)
        build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TNUMBER));

    return {BuiltinImplType::Full, 1};
}

static BuiltinImplResult translateBuiltinMathIsNan(IrBuilder& build, int nparams, int ra, int arg, IrOp args, int nresults, int pcpos)
{
    if (nparams < 1 || nresults > 1)
        return {BuiltinImplType::None, -1};

    builtinCheckDouble(build, build.vmReg(arg), pcpos);

    IrOp varg = builtinLoadDouble(build, build.vmReg(arg));

    IrOp result =
        build.inst(IrCmd::CMP_SPLIT_TVALUE, build.constTag(LUA_TNUMBER), build.constTag(LUA_TNUMBER), varg, varg, build.cond(IrCondition::NotEqual));

    build.inst(IrCmd::STORE_INT, build.vmReg(ra), result);
    build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TBOOLEAN));

    return {BuiltinImplType::Full, 1};
}

static BuiltinImplResult translateBuiltinType(IrBuilder& build, int nparams, int ra, int arg, IrOp args, int nresults)
{
    if (nparams < 1 || nresults > 1)
        return {BuiltinImplType::None, -1};

    IrOp tag = build.inst(IrCmd::LOAD_TAG, build.vmReg(arg));
    IrOp name = build.inst(IrCmd::GET_TYPE, tag, build.vmReg(arg));

    build.inst(IrCmd::STORE_POINTER, build.vmReg(ra), name);
    build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TSTRING));

    return {BuiltinImplType::Full, 1};
}

static BuiltinImplResult translateBuiltinTypeof(IrBuilder& build, int nparams, int ra, int arg, IrOp args, int nresults)
{
    if (nparams < 1 || nresults > 1)
        return {BuiltinImplType::None, -1};

    IrOp name = build.inst(IrCmd::GET_TYPEOF, build.vmReg(arg));

    build.inst(IrCmd::STORE_POINTER, build.vmReg(ra), name);
    build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TSTRING));

    return {BuiltinImplType::Full, 1};
}

static BuiltinImplResult translateBuiltinBit32MultiargOp(
    IrBuilder& build,
    IrCmd cmd,
    bool btest,
    int nparams,
    int ra,
    int arg,
    IrOp args,
    IrOp arg3,
    int nresults,
    int pcpos
)
{
    if (nparams < 1 || nparams > kBit32BinaryOpUnrolledParams || nresults > 1)
        return {BuiltinImplType::None, -1};

    builtinCheckDouble(build, build.vmReg(arg), pcpos);

    if (nparams >= 2)
        builtinCheckDouble(build, args, pcpos);

    if (nparams >= 3)
        builtinCheckDouble(build, arg3, pcpos);

    for (int i = 4; i <= nparams; ++i)
        builtinCheckDouble(build, build.vmReg(vmRegOp(args) + (i - 2)), pcpos);

    IrOp va = builtinLoadDouble(build, build.vmReg(arg));
    IrOp res = build.inst(IrCmd::NUM_TO_UINT, va);

    if (nparams >= 2)
    {
        IrOp vb = builtinLoadDouble(build, args);
        IrOp arg = build.inst(IrCmd::NUM_TO_UINT, vb);

        res = build.inst(cmd, res, arg);
    }

    if (nparams >= 3)
    {
        IrOp vc = builtinLoadDouble(build, arg3);
        IrOp arg = build.inst(IrCmd::NUM_TO_UINT, vc);

        res = build.inst(cmd, res, arg);
    }

    for (int i = 4; i <= nparams; ++i)
    {
        IrOp vc = builtinLoadDouble(build, build.vmReg(vmRegOp(args) + (i - 2)));
        IrOp arg = build.inst(IrCmd::NUM_TO_UINT, vc);

        res = build.inst(cmd, res, arg);
    }

    if (btest)
    {
        IrOp value = build.inst(IrCmd::CMP_INT, res, build.constInt(0), build.cond(IrCondition::NotEqual));
        build.inst(IrCmd::STORE_INT, build.vmReg(ra), value);
        build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TBOOLEAN));
    }
    else
    {
        IrOp value = build.inst(IrCmd::UINT_TO_NUM, res);
        build.inst(IrCmd::STORE_DOUBLE, build.vmReg(ra), value);

        if (ra != arg)
            build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TNUMBER));
    }

    return {BuiltinImplType::Full, 1};
}

static BuiltinImplResult translateBuiltinBit32Bnot(IrBuilder& build, int nparams, int ra, int arg, IrOp args, int nresults, int pcpos)
{
    if (nparams < 1 || nresults > 1)
        return {BuiltinImplType::None, -1};

    builtinCheckDouble(build, build.vmReg(arg), pcpos);
    IrOp va = builtinLoadDouble(build, build.vmReg(arg));

    IrOp vaui = build.inst(IrCmd::NUM_TO_UINT, va);
    IrOp not_ = build.inst(IrCmd::BITNOT_UINT, vaui);
    IrOp value = build.inst(IrCmd::UINT_TO_NUM, not_);

    build.inst(IrCmd::STORE_DOUBLE, build.vmReg(ra), value);

    if (ra != arg)
        build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TNUMBER));

    return {BuiltinImplType::Full, 1};
}

static BuiltinImplResult translateBuiltinBit32Shift(IrBuilder& build, IrCmd cmd, int nparams, int ra, int arg, IrOp args, int nresults, int pcpos)
{
    if (nparams < 2 || nresults > 1)
        return {BuiltinImplType::None, -1};

    builtinCheckDouble(build, build.vmReg(arg), pcpos);
    builtinCheckDouble(build, args, pcpos);

    IrOp va = builtinLoadDouble(build, build.vmReg(arg));
    IrOp vb = builtinLoadDouble(build, args);

    IrOp vaui = build.inst(IrCmd::NUM_TO_UINT, va);

    IrOp vbi;

    if (std::optional<double> vbd = build.function.asDoubleOp(vb); vbd && *vbd >= INT_MIN && *vbd <= INT_MAX)
        vbi = build.constInt(int(*vbd));
    else
        vbi = build.inst(IrCmd::NUM_TO_INT, vb);

    bool knownGoodShift = unsigned(build.function.asIntOp(vbi).value_or(-1)) < 32u;

    if (!knownGoodShift)
    {
        // unsigned(s) < 32
        build.inst(IrCmd::CHECK_CMP_INT, vbi, build.constInt(32), build.cond(IrCondition::UnsignedLess), build.vmExit(pcpos));
    }

    IrOp shift = build.inst(cmd, vaui, vbi);

    IrOp value = build.inst(IrCmd::UINT_TO_NUM, shift);
    build.inst(IrCmd::STORE_DOUBLE, build.vmReg(ra), value);

    if (ra != arg)
        build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TNUMBER));

    return {BuiltinImplType::Full, 1};
}

static BuiltinImplResult translateBuiltinBit32Rotate(IrBuilder& build, IrCmd cmd, int nparams, int ra, int arg, IrOp args, int nresults, int pcpos)
{
    if (nparams < 2 || nresults > 1)
        return {BuiltinImplType::None, -1};

    builtinCheckDouble(build, build.vmReg(arg), pcpos);
    builtinCheckDouble(build, args, pcpos);

    IrOp va = builtinLoadDouble(build, build.vmReg(arg));
    IrOp vb = builtinLoadDouble(build, args);

    IrOp vaui = build.inst(IrCmd::NUM_TO_UINT, va);
    IrOp vbi = build.inst(IrCmd::NUM_TO_INT, vb);

    IrOp shift = build.inst(cmd, vaui, vbi);

    IrOp value = build.inst(IrCmd::UINT_TO_NUM, shift);
    build.inst(IrCmd::STORE_DOUBLE, build.vmReg(ra), value);

    if (ra != arg)
        build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TNUMBER));

    return {BuiltinImplType::Full, 1};
}

static BuiltinImplResult translateBuiltinBit32Extract(IrBuilder& build, int nparams, int ra, int arg, IrOp args, IrOp arg3, int nresults, int pcpos)
{
    if (nparams < 2 || nresults > 1)
        return {BuiltinImplType::None, -1};

    // Luwu: a constant field must truncate to [0, 32). It's compared as a double: casting NaN or a number outside int's
    // range is undefined behavior.
    if (nparams == 2 && args.kind == IrOpKind::Constant && !(build.function.doubleOp(args) > -1.0 && build.function.doubleOp(args) < 32.0))
        return {BuiltinImplType::None, -1};

    builtinCheckDouble(build, build.vmReg(arg), pcpos);
    builtinCheckDouble(build, args, pcpos);

    IrOp va = builtinLoadDouble(build, build.vmReg(arg));
    IrOp vb = builtinLoadDouble(build, args);

    IrOp n = build.inst(IrCmd::NUM_TO_UINT, va);

    IrOp value;
    if (nparams == 2)
    {
        if (vb.kind == IrOpKind::Constant)
        {
            int f = int(build.function.doubleOp(vb));
            CODEGEN_ASSERT(unsigned(f) < 32); // checked above

            value = n;

            if (f)
                value = build.inst(IrCmd::BITRSHIFT_UINT, value, build.constInt(f));

            if (f + 1 < 32)
                value = build.inst(IrCmd::BITAND_UINT, value, build.constInt(1));
        }
        else
        {
            IrOp f = build.inst(IrCmd::NUM_TO_INT, vb);

            // unsigned(f) < 32
            build.inst(IrCmd::CHECK_CMP_INT, f, build.constInt(32), build.cond(IrCondition::UnsignedLess), build.vmExit(pcpos));

            IrOp shift = build.inst(IrCmd::BITRSHIFT_UINT, n, f);
            value = build.inst(IrCmd::BITAND_UINT, shift, build.constInt(1));
        }
    }
    else
    {
        IrOp f = build.inst(IrCmd::NUM_TO_INT, vb);

        builtinCheckDouble(build, arg3, pcpos);
        IrOp vc = builtinLoadDouble(build, arg3);

        IrOp w = build.inst(IrCmd::NUM_TO_INT, vc);
        IrOp fw = build.inst(IrCmd::ADD_INT, f, w);

        // f >= 0 && w > 0 && f + w <= 32. Luwu: f and w are also checked to be at most 32 (f as unsigned, which covers f >= 0),
        // so f + w can't wrap around past INT_MAX and pass the last check.
        build.inst(IrCmd::CHECK_CMP_INT, f, build.constInt(32), build.cond(IrCondition::UnsignedLessEqual), build.vmExit(pcpos));
        build.inst(IrCmd::CHECK_CMP_INT, w, build.constInt(0), build.cond(IrCondition::Greater), build.vmExit(pcpos));
        build.inst(IrCmd::CHECK_CMP_INT, w, build.constInt(32), build.cond(IrCondition::UnsignedLessEqual), build.vmExit(pcpos));
        build.inst(IrCmd::CHECK_CMP_INT, fw, build.constInt(32), build.cond(IrCondition::LessEqual), build.vmExit(pcpos));

        IrOp shift = build.inst(IrCmd::BITLSHIFT_UINT, build.constInt(0xfffffffe), build.inst(IrCmd::SUB_INT, w, build.constInt(1)));
        IrOp m = build.inst(IrCmd::BITNOT_UINT, shift);

        IrOp nf = build.inst(IrCmd::BITRSHIFT_UINT, n, f);
        value = build.inst(IrCmd::BITAND_UINT, nf, m);
    }

    build.inst(IrCmd::STORE_DOUBLE, build.vmReg(ra), build.inst(IrCmd::UINT_TO_NUM, value));

    if (ra != arg)
        build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TNUMBER));

    return {BuiltinImplType::Full, 1};
}

static BuiltinImplResult translateBuiltinBit32ExtractK(IrBuilder& build, int nparams, int ra, int arg, IrOp args, int nresults, int pcpos)
{
    if (nparams < 2 || nresults > 1)
        return {BuiltinImplType::None, -1};

    builtinCheckDouble(build, build.vmReg(arg), pcpos);

    IrOp va = builtinLoadDouble(build, build.vmReg(arg));
    IrOp n = build.inst(IrCmd::NUM_TO_UINT, va);

    double a2 = build.function.doubleOp(args);
    int fw = int(a2);

    int f = fw & 31;
    int w1 = fw >> 5;

    uint32_t m = ~(0xfffffffeu << w1);

    IrOp result = n;

    if (f)
        result = build.inst(IrCmd::BITRSHIFT_UINT, result, build.constInt(f));

    if ((f + w1 + 1) < 32)
        result = build.inst(IrCmd::BITAND_UINT, result, build.constInt(m));

    IrOp value = build.inst(IrCmd::UINT_TO_NUM, result);
    build.inst(IrCmd::STORE_DOUBLE, build.vmReg(ra), value);

    if (ra != arg)
        build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TNUMBER));

    return {BuiltinImplType::Full, 1};
}

static BuiltinImplResult translateBuiltinBit32Unary(IrBuilder& build, IrCmd cmd, int nparams, int ra, int arg, IrOp args, int nresults, int pcpos)
{
    if (nparams < 1 || nresults > 1)
        return {BuiltinImplType::None, -1};

    builtinCheckDouble(build, build.vmReg(arg), pcpos);
    IrOp va = builtinLoadDouble(build, build.vmReg(arg));

    IrOp vaui = build.inst(IrCmd::NUM_TO_UINT, va);

    IrOp bin = build.inst(cmd, vaui);

    IrOp value = build.inst(IrCmd::UINT_TO_NUM, bin);

    build.inst(IrCmd::STORE_DOUBLE, build.vmReg(ra), value);

    if (ra != arg)
        build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TNUMBER));

    return {BuiltinImplType::Full, 1};
}

static BuiltinImplResult translateBuiltinBit32Replace(IrBuilder& build, int nparams, int ra, int arg, IrOp args, IrOp arg3, int nresults, int pcpos)
{
    if (nparams < 3 || nresults > 1)
        return {BuiltinImplType::None, -1};

    builtinCheckDouble(build, build.vmReg(arg), pcpos);
    builtinCheckDouble(build, args, pcpos);
    builtinCheckDouble(build, arg3, pcpos);

    IrOp va = builtinLoadDouble(build, build.vmReg(arg));
    IrOp vb = builtinLoadDouble(build, args);
    IrOp vc = builtinLoadDouble(build, arg3);

    IrOp n = build.inst(IrCmd::NUM_TO_UINT, va);
    IrOp v = build.inst(IrCmd::NUM_TO_UINT, vb);
    IrOp f = build.inst(IrCmd::NUM_TO_INT, vc);

    IrOp value;
    if (nparams == 3)
    {
        // unsigned(f) < 32
        build.inst(IrCmd::CHECK_CMP_INT, f, build.constInt(32), build.cond(IrCondition::UnsignedLess), build.vmExit(pcpos));

        IrOp m = build.constInt(1);
        IrOp shift = build.inst(IrCmd::BITLSHIFT_UINT, m, f);
        IrOp not_ = build.inst(IrCmd::BITNOT_UINT, shift);
        IrOp lhs = build.inst(IrCmd::BITAND_UINT, n, not_);

        IrOp vm = build.inst(IrCmd::BITAND_UINT, v, m);
        IrOp rhs = build.inst(IrCmd::BITLSHIFT_UINT, vm, f);

        value = build.inst(IrCmd::BITOR_UINT, lhs, rhs);
    }
    else
    {
        builtinCheckDouble(build, build.vmReg(vmRegOp(args) + 2), pcpos);
        IrOp vd = builtinLoadDouble(build, build.vmReg(vmRegOp(args) + 2));

        IrOp w = build.inst(IrCmd::NUM_TO_INT, vd);
        IrOp fw = build.inst(IrCmd::ADD_INT, f, w);

        // f >= 0 && w > 0 && f + w <= 32. Luwu: f and w are also checked to be at most 32 (f as unsigned, which covers f >= 0),
        // so f + w can't wrap around past INT_MAX and pass the last check.
        build.inst(IrCmd::CHECK_CMP_INT, f, build.constInt(32), build.cond(IrCondition::UnsignedLessEqual), build.vmExit(pcpos));
        build.inst(IrCmd::CHECK_CMP_INT, w, build.constInt(0), build.cond(IrCondition::Greater), build.vmExit(pcpos));
        build.inst(IrCmd::CHECK_CMP_INT, w, build.constInt(32), build.cond(IrCondition::UnsignedLessEqual), build.vmExit(pcpos));
        build.inst(IrCmd::CHECK_CMP_INT, fw, build.constInt(32), build.cond(IrCondition::LessEqual), build.vmExit(pcpos));

        IrOp shift1 = build.inst(IrCmd::BITLSHIFT_UINT, build.constInt(0xfffffffe), build.inst(IrCmd::SUB_INT, w, build.constInt(1)));
        IrOp m = build.inst(IrCmd::BITNOT_UINT, shift1);

        IrOp shift2 = build.inst(IrCmd::BITLSHIFT_UINT, m, f);
        IrOp not_ = build.inst(IrCmd::BITNOT_UINT, shift2);
        IrOp lhs = build.inst(IrCmd::BITAND_UINT, n, not_);

        IrOp vm = build.inst(IrCmd::BITAND_UINT, v, m);
        IrOp rhs = build.inst(IrCmd::BITLSHIFT_UINT, vm, f);

        value = build.inst(IrCmd::BITOR_UINT, lhs, rhs);
    }

    build.inst(IrCmd::STORE_DOUBLE, build.vmReg(ra), build.inst(IrCmd::UINT_TO_NUM, value));

    if (ra != arg)
        build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TNUMBER));

    return {BuiltinImplType::Full, 1};
}

static BuiltinImplResult translateBuiltinVector(IrBuilder& build, int nparams, int ra, int arg, IrOp args, IrOp arg3, int nresults, int pcpos)
{
    if (nparams < 2 || nresults > 1)
        return {BuiltinImplType::None, -1};

    CODEGEN_ASSERT(LUA_VECTOR_SIZE == 3);

    if (nparams == 2)
    {
        builtinCheckDouble(build, build.vmReg(arg), pcpos);
        builtinCheckDouble(build, args, pcpos);

        IrOp x = builtinLoadDouble(build, build.vmReg(arg));
        IrOp y = builtinLoadDouble(build, args);

        if constexpr (LUA_VECTOR_DOUBLE == 1)
        {
            build.inst(IrCmd::STORE_POINTER, build.vmReg(ra), build.inst(IrCmd::NEW_VECTOR, x, y, build.constDouble(0.0)));
        }
        else
        {
            IrOp xf = build.inst(IrCmd::NUM_TO_FLOAT, x);
            IrOp yf = build.inst(IrCmd::NUM_TO_FLOAT, y);

            build.inst(IrCmd::STORE_VECTOR, build.vmReg(ra), xf, yf, build.constDouble(0.0));
        }
    }
    else
    {
        builtinCheckDouble(build, build.vmReg(arg), pcpos);
        builtinCheckDouble(build, args, pcpos);
        builtinCheckDouble(build, arg3, pcpos);

        IrOp x = builtinLoadDouble(build, build.vmReg(arg));
        IrOp y = builtinLoadDouble(build, args);
        IrOp z = builtinLoadDouble(build, arg3);

        if constexpr (LUA_VECTOR_DOUBLE == 1)
        {
            build.inst(IrCmd::STORE_POINTER, build.vmReg(ra), build.inst(IrCmd::NEW_VECTOR, x, y, z));
        }
        else
        {

            IrOp xf = build.inst(IrCmd::NUM_TO_FLOAT, x);
            IrOp yf = build.inst(IrCmd::NUM_TO_FLOAT, y);
            IrOp zf = build.inst(IrCmd::NUM_TO_FLOAT, z);

            build.inst(IrCmd::STORE_VECTOR, build.vmReg(ra), xf, yf, zf);
        }
    }

    build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TVECTOR));

    return {BuiltinImplType::Full, 1};
}

static BuiltinImplResult translateBuiltinTableInsert(IrBuilder& build, int nparams, int ra, int arg, IrOp args, int nresults, int pcpos)
{
    if (nparams != 2 || nresults > 0)
        return {BuiltinImplType::None, -1};

    build.loadAndCheckTag(build.vmReg(arg), LUA_TTABLE, build.vmExit(pcpos));

    IrOp table = build.inst(IrCmd::LOAD_POINTER, build.vmReg(arg));
    build.inst(IrCmd::CHECK_READONLY, table, build.vmExit(pcpos));

    IrOp pos = build.inst(IrCmd::ADD_INT, build.inst(IrCmd::TABLE_LEN, table), build.constInt(1));

    IrOp setnum = build.inst(IrCmd::TABLE_SETNUM, table, pos);

    if (args.kind == IrOpKind::Constant)
    {
        CODEGEN_ASSERT(build.function.constOp(args).kind == IrConstKind::Double);

        // No barrier necessary since numbers aren't collectable
        build.inst(IrCmd::STORE_DOUBLE, setnum, args);
        build.inst(IrCmd::STORE_TAG, setnum, build.constTag(LUA_TNUMBER));
    }
    else
    {
        IrOp va = build.inst(IrCmd::LOAD_TVALUE, args);
        build.inst(IrCmd::STORE_TVALUE, setnum, va);

        // Compiler only generates FASTCALL*K for source-level constants, so dynamic imports are not affected
        CODEGEN_ASSERT(build.function.proto);
        IrOp argstag = args.kind == IrOpKind::VmConst ? build.constTag(build.function.proto->k[vmConstOp(args)].tt) : build.undef();

        build.inst(IrCmd::BARRIER_TABLE_FORWARD, table, args, argstag);
    }

    return {BuiltinImplType::Full, 0};
}

static BuiltinImplResult translateBuiltinStringLen(IrBuilder& build, int nparams, int ra, int arg, IrOp args, int nresults, int pcpos)
{
    if (nparams < 1 || nresults > 1)
        return {BuiltinImplType::None, -1};

    build.loadAndCheckTag(build.vmReg(arg), LUA_TSTRING, build.vmExit(pcpos));

    IrOp ts = build.inst(IrCmd::LOAD_POINTER, build.vmReg(arg));

    IrOp len = build.inst(IrCmd::STRING_LEN, ts);

    build.inst(IrCmd::STORE_DOUBLE, build.vmReg(ra), build.inst(IrCmd::INT_TO_NUM, len));
    build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TNUMBER));

    return {BuiltinImplType::Full, 1};
}

static void translateBufferArgsAndCheckBounds(
    IrBuilder& build,
    int nparams,
    int arg,
    IrOp args,
    IrOp arg3,
    int size,
    int pcpos,
    IrOp& buf,
    IrOp& intIndex,
    bool loadInt64 = false
)
{
    build.loadAndCheckTag(build.vmReg(arg), LUA_TBUFFER, build.vmExit(pcpos));
    builtinCheckDouble(build, args, pcpos);

    // Luwu: from upstream's LuauCodegenStoreTagCheck (0.733). The value's type is checked even when the call passes extra
    // arguments.
    if (nparams >= 3)
    {
        if (loadInt64)
            builtinCheckInt64(build, arg3, pcpos);
        else
            builtinCheckDouble(build, arg3, pcpos);
    }

    buf = build.inst(IrCmd::LOAD_POINTER, build.vmReg(arg));

    IrOp numIndex = builtinLoadDouble(build, args);
    intIndex = build.inst(IrCmd::NUM_TO_INT, numIndex);

    build.inst(IrCmd::CHECK_BUFFER_LEN, buf, intIndex, build.constInt(0), build.constInt(size), build.undef(), build.vmExit(pcpos));
}

static BuiltinImplResult translateBuiltinBufferIsFrozen(IrBuilder& build, int nparams, int ra, int arg, IrOp args, int nresults, int pcpos)
{
    if (nparams < 1 || nresults > 1)
        return {BuiltinImplType::None, -1};

    build.loadAndCheckTag(build.vmReg(arg), LUA_TBUFFER, build.vmExit(pcpos));

    IrOp buf = build.inst(IrCmd::LOAD_POINTER, build.vmReg(arg));
    IrOp isfrozen = build.inst(IrCmd::BUFFER_ISFROZEN, buf);

    build.inst(IrCmd::STORE_INT, build.vmReg(ra), isfrozen);
    build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TBOOLEAN));

    return {BuiltinImplType::Full, 1};
}

// Luwu Classes (rfcs/classes): class.isinstance(value, class) -> boolean, inlined as a tag-guarded
// class-pointer comparison instead of a call into the class library.
static BuiltinImplResult translateBuiltinClassIsinstance(IrBuilder& build, int nparams, int ra, int arg, IrOp args, int nresults, int pcpos)
{
    // FASTCALL2K passes a number constant as an IR constant, which has no tag or pointer to load, and is never a class
    bool loadable = args.kind == IrOpKind::VmReg || args.kind == IrOpKind::VmConst;
    if (nparams < 2 || nresults > 1 || !loadable)
        return {BuiltinImplType::None, -1};

    // the second argument must be a class; deopt to the interpreter (which raises the argument error) otherwise
    build.loadAndCheckTag(args, LUA_TCLASS, build.vmExit(pcpos));

    IrOp valueTag = build.inst(IrCmd::LOAD_TAG, build.vmReg(arg));

    // Luwu Tags (rfcs/tags.md): CLASS_ISINSTANCE only reads an object's class. The blocks below store the answer for a tag.
    IrOp matched, unmatched, done;
    if (FFlag::DebugLuwuTags)
    {
        matched = build.block(IrBlockKind::Internal);
        unmatched = build.block(IrBlockKind::Internal);
        done = build.block(IrBlockKind::Internal);
        build.jumpIfTagValue(valueTag, build.vmReg(arg), args, matched, unmatched, pcpos);
    }

    IrOp valuePtr = build.inst(IrCmd::LOAD_POINTER, build.vmReg(arg));
    IrOp classPtr = build.inst(IrCmd::LOAD_POINTER, args);

    IrOp isInstance = build.inst(IrCmd::CLASS_ISINSTANCE, valueTag, valuePtr, classPtr);

    build.inst(IrCmd::STORE_INT, build.vmReg(ra), isInstance);
    build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TBOOLEAN));

    if (FFlag::DebugLuwuTags)
    {
        build.inst(IrCmd::JUMP, done);

        for (IrOp answer : {matched, unmatched})
        {
            build.beginBlock(answer);
            build.inst(IrCmd::STORE_INT, build.vmReg(ra), build.constInt(answer == matched ? 1 : 0));
            build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TBOOLEAN));
            build.inst(IrCmd::JUMP, done);
        }

        build.beginBlock(done);
    }

    return {BuiltinImplType::Full, 1};
}

static BuiltinImplResult translateBuiltinBufferRead(
    IrBuilder& build,
    int nparams,
    int ra,
    int arg,
    IrOp args,
    IrOp arg3,
    int nresults,
    int pcpos,
    IrCmd readCmd,
    int size,
    IrCmd convCmd,
    IrCmd storeCmd = IrCmd::STORE_DOUBLE,
    uint8_t storeTag = LUA_TNUMBER
)
{
    if (nparams < 2 || nresults > 1)
        return {BuiltinImplType::None, -1};

    IrOp buf, intIndex;
    translateBufferArgsAndCheckBounds(build, nparams, arg, args, arg3, size, pcpos, buf, intIndex, false);

    IrOp bufData = build.inst(IrCmd::LOAD_BUFFER_DATA, buf);
    IrOp result = build.inst(readCmd, bufData, intIndex, build.constTag(LUA_TBUFFER));

    build.inst(storeCmd, build.vmReg(ra), convCmd == IrCmd::NOP ? result : build.inst(convCmd, result));
    build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(storeTag));

    return {BuiltinImplType::Full, 1};
}

static BuiltinImplResult translateBuiltinBufferWrite(
    IrBuilder& build,
    int nparams,
    int ra,
    int arg,
    IrOp args,
    IrOp arg3,
    int nresults,
    int pcpos,
    IrCmd writeCmd,
    int size,
    IrCmd convCmd,
    bool loadInt64 = false
)
{
    if (nparams < 3 || nresults > 0)
        return {BuiltinImplType::None, -1};

    IrOp buf, intIndex;
    translateBufferArgsAndCheckBounds(build, nparams, arg, args, arg3, size, pcpos, buf, intIndex, loadInt64);

    build.inst(IrCmd::CHECK_BUFFER_MUTABLE, buf, build.vmExit(pcpos));
    
    IrOp bufData = build.inst(IrCmd::LOAD_BUFFER_DATA, buf);
    IrOp numValue = loadInt64 ? builtinLoadInt64(build, arg3) : builtinLoadDouble(build, arg3);

    build.inst(writeCmd, bufData, intIndex, convCmd == IrCmd::NOP ? numValue : build.inst(convCmd, numValue), build.constTag(LUA_TBUFFER));

    return {BuiltinImplType::Full, 0};
}

static BuiltinImplResult translateBuiltinVectorMagnitude(
    IrBuilder& build,
    int nparams,
    int ra,
    int arg,
    IrOp args,
    IrOp arg3,
    int nresults,
    int pcpos
)
{
    IrOp arg1 = build.vmReg(arg);

    if (nparams != 1 || nresults > 1 || arg1.kind == IrOpKind::Constant)
        return {BuiltinImplType::None, -1};

    build.loadAndCheckTag(arg1, LUA_TVECTOR, build.vmExit(pcpos));

    if constexpr (LUA_VECTOR_DOUBLE == 1)
    {
        IrOp aptr = build.inst(IrCmd::LOAD_POINTER, arg1);
        IrOp ax = build.inst(IrCmd::BUFFER_READF64, aptr, build.constInt(0), build.constTag(LUA_TVECTOR));
        IrOp ay = build.inst(IrCmd::BUFFER_READF64, aptr, build.constInt(8), build.constTag(LUA_TVECTOR));
        IrOp az = build.inst(IrCmd::BUFFER_READF64, aptr, build.constInt(16), build.constTag(LUA_TVECTOR));

        IrOp xx = build.inst(IrCmd::MUL_NUM, ax, ax);
        IrOp yy = build.inst(IrCmd::MUL_NUM, ay, ay);
        IrOp zz = build.inst(IrCmd::MUL_NUM, az, az);
        IrOp sum = build.inst(IrCmd::ADD_NUM, xx, build.inst(IrCmd::ADD_NUM, yy, zz));

        IrOp mag = build.inst(IrCmd::SQRT_NUM, sum);

        build.inst(IrCmd::STORE_DOUBLE, build.vmReg(ra), mag);
        build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TNUMBER));
    }
    else
    {
        IrOp a = build.inst(IrCmd::LOAD_TVALUE, arg1, build.constInt(0));

        IrOp sum = build.inst(IrCmd::DOT_VEC, a, a);
        IrOp mag = build.inst(IrCmd::SQRT_FLOAT, sum);

        mag = build.inst(IrCmd::FLOAT_TO_NUM, mag);

        build.inst(IrCmd::STORE_DOUBLE, build.vmReg(ra), mag);
        build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TNUMBER));
    }

    return {BuiltinImplType::Full, 1};
}

static BuiltinImplResult translateBuiltinVectorNormalize(
    IrBuilder& build,
    int nparams,
    int ra,
    int arg,
    IrOp args,
    IrOp arg3,
    int nresults,
    int pcpos
)
{
    IrOp arg1 = build.vmReg(arg);

    if (nparams != 1 || nresults > 1 || arg1.kind == IrOpKind::Constant)
        return {BuiltinImplType::None, -1};

    build.loadAndCheckTag(arg1, LUA_TVECTOR, build.vmExit(pcpos));

    if constexpr (LUA_VECTOR_DOUBLE == 1)
    {
        IrOp aptr = build.inst(IrCmd::LOAD_POINTER, arg1);
        IrOp ax = build.inst(IrCmd::BUFFER_READF64, aptr, build.constInt(0), build.constTag(LUA_TVECTOR));
        IrOp ay = build.inst(IrCmd::BUFFER_READF64, aptr, build.constInt(8), build.constTag(LUA_TVECTOR));
        IrOp az = build.inst(IrCmd::BUFFER_READF64, aptr, build.constInt(16), build.constTag(LUA_TVECTOR));

        IrOp xx = build.inst(IrCmd::MUL_NUM, ax, ax);
        IrOp yy = build.inst(IrCmd::MUL_NUM, ay, ay);
        IrOp zz = build.inst(IrCmd::MUL_NUM, az, az);
        IrOp sum = build.inst(IrCmd::ADD_NUM, xx, build.inst(IrCmd::ADD_NUM, yy, zz));

        IrOp mag = build.inst(IrCmd::SQRT_NUM, sum);
        IrOp inv = build.inst(IrCmd::DIV_NUM, build.constDouble(1.0), mag);

        IrOp rx = build.inst(IrCmd::MUL_NUM, ax, inv);
        IrOp ry = build.inst(IrCmd::MUL_NUM, ay, inv);
        IrOp rz = build.inst(IrCmd::MUL_NUM, az, inv);

        build.inst(IrCmd::STORE_POINTER, build.vmReg(ra), build.inst(IrCmd::NEW_VECTOR, rx, ry, rz));
        build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TVECTOR));
    }
    else
    {
        IrOp a = build.inst(IrCmd::LOAD_TVALUE, arg1, build.constInt(0));
        IrOp sum = build.inst(IrCmd::DOT_VEC, a, a);

        IrOp mag = build.inst(IrCmd::SQRT_FLOAT, sum);
        IrOp inv = build.inst(IrCmd::DIV_FLOAT, build.constDouble(1.0f), mag);
        IrOp invvec = build.inst(IrCmd::FLOAT_TO_VEC, inv);

        IrOp result = build.inst(IrCmd::MUL_VEC, a, invvec);

        result = build.inst(IrCmd::TAG_VECTOR, result);

        build.inst(IrCmd::STORE_TVALUE, build.vmReg(ra), result);
    }

    return {BuiltinImplType::Full, 1};
}

static BuiltinImplResult translateBuiltinVectorCross(IrBuilder& build, int nparams, int ra, int arg, IrOp args, IrOp arg3, int nresults, int pcpos)
{
    IrOp arg1 = build.vmReg(arg);

    if (nparams != 2 || nresults > 1 || arg1.kind == IrOpKind::Constant || args.kind == IrOpKind::Constant)
        return {BuiltinImplType::None, -1};

    build.loadAndCheckTag(arg1, LUA_TVECTOR, build.vmExit(pcpos));
    build.loadAndCheckTag(args, LUA_TVECTOR, build.vmExit(pcpos));

    if constexpr (LUA_VECTOR_DOUBLE == 1)
    {
        IrOp aptr = build.inst(IrCmd::LOAD_POINTER, arg1);
        IrOp bptr = build.inst(IrCmd::LOAD_POINTER, args);

        IrOp x1 = build.inst(IrCmd::BUFFER_READF64, aptr, build.constInt(0), build.constTag(LUA_TVECTOR));
        IrOp x2 = build.inst(IrCmd::BUFFER_READF64, bptr, build.constInt(0), build.constTag(LUA_TVECTOR));

        IrOp y1 = build.inst(IrCmd::BUFFER_READF64, aptr, build.constInt(8), build.constTag(LUA_TVECTOR));
        IrOp y2 = build.inst(IrCmd::BUFFER_READF64, bptr, build.constInt(8), build.constTag(LUA_TVECTOR));

        IrOp z1 = build.inst(IrCmd::BUFFER_READF64, aptr, build.constInt(16), build.constTag(LUA_TVECTOR));
        IrOp z2 = build.inst(IrCmd::BUFFER_READF64, bptr, build.constInt(16), build.constTag(LUA_TVECTOR));

        IrOp y1z2 = build.inst(IrCmd::MUL_NUM, y1, z2);
        IrOp z1y2 = build.inst(IrCmd::MUL_NUM, z1, y2);
        IrOp xr = build.inst(IrCmd::SUB_NUM, y1z2, z1y2);

        IrOp z1x2 = build.inst(IrCmd::MUL_NUM, z1, x2);
        IrOp x1z2 = build.inst(IrCmd::MUL_NUM, x1, z2);
        IrOp yr = build.inst(IrCmd::SUB_NUM, z1x2, x1z2);

        IrOp x1y2 = build.inst(IrCmd::MUL_NUM, x1, y2);
        IrOp y1x2 = build.inst(IrCmd::MUL_NUM, y1, x2);
        IrOp zr = build.inst(IrCmd::SUB_NUM, x1y2, y1x2);

        build.inst(IrCmd::STORE_POINTER, build.vmReg(ra), build.inst(IrCmd::NEW_VECTOR, xr, yr, zr));
    }
    else
    {
        IrOp x1 = build.inst(IrCmd::LOAD_FLOAT, arg1, build.constInt(0));
        IrOp x2 = build.inst(IrCmd::LOAD_FLOAT, args, build.constInt(0));

        IrOp y1 = build.inst(IrCmd::LOAD_FLOAT, arg1, build.constInt(4));
        IrOp y2 = build.inst(IrCmd::LOAD_FLOAT, args, build.constInt(4));

        IrOp z1 = build.inst(IrCmd::LOAD_FLOAT, arg1, build.constInt(8));
        IrOp z2 = build.inst(IrCmd::LOAD_FLOAT, args, build.constInt(8));

        IrOp y1z2 = build.inst(IrCmd::MUL_FLOAT, y1, z2);
        IrOp z1y2 = build.inst(IrCmd::MUL_FLOAT, z1, y2);
        IrOp xr = build.inst(IrCmd::SUB_FLOAT, y1z2, z1y2);

        IrOp z1x2 = build.inst(IrCmd::MUL_FLOAT, z1, x2);
        IrOp x1z2 = build.inst(IrCmd::MUL_FLOAT, x1, z2);
        IrOp yr = build.inst(IrCmd::SUB_FLOAT, z1x2, x1z2);

        IrOp x1y2 = build.inst(IrCmd::MUL_FLOAT, x1, y2);
        IrOp y1x2 = build.inst(IrCmd::MUL_FLOAT, y1, x2);
        IrOp zr = build.inst(IrCmd::SUB_FLOAT, x1y2, y1x2);

        build.inst(IrCmd::STORE_VECTOR, build.vmReg(ra), xr, yr, zr);
    }

    build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TVECTOR));

    return {BuiltinImplType::Full, 1};
}

static BuiltinImplResult translateBuiltinVectorDot(IrBuilder& build, int nparams, int ra, int arg, IrOp args, IrOp arg3, int nresults, int pcpos)
{
    IrOp arg1 = build.vmReg(arg);

    if (nparams != 2 || nresults > 1 || arg1.kind == IrOpKind::Constant || args.kind == IrOpKind::Constant)
        return {BuiltinImplType::None, -1};

    build.loadAndCheckTag(arg1, LUA_TVECTOR, build.vmExit(pcpos));
    build.loadAndCheckTag(args, LUA_TVECTOR, build.vmExit(pcpos));

    if constexpr (LUA_VECTOR_DOUBLE == 1)
    {
        IrOp aptr = build.inst(IrCmd::LOAD_POINTER, arg1);
        IrOp ax = build.inst(IrCmd::BUFFER_READF64, aptr, build.constInt(0), build.constTag(LUA_TVECTOR));
        IrOp ay = build.inst(IrCmd::BUFFER_READF64, aptr, build.constInt(8), build.constTag(LUA_TVECTOR));
        IrOp az = build.inst(IrCmd::BUFFER_READF64, aptr, build.constInt(16), build.constTag(LUA_TVECTOR));

        IrOp bptr = build.inst(IrCmd::LOAD_POINTER, args);
        IrOp bx = build.inst(IrCmd::BUFFER_READF64, bptr, build.constInt(0), build.constTag(LUA_TVECTOR));
        IrOp by = build.inst(IrCmd::BUFFER_READF64, bptr, build.constInt(8), build.constTag(LUA_TVECTOR));
        IrOp bz = build.inst(IrCmd::BUFFER_READF64, bptr, build.constInt(16), build.constTag(LUA_TVECTOR));

        IrOp xx = build.inst(IrCmd::MUL_NUM, ax, bx);
        IrOp yy = build.inst(IrCmd::MUL_NUM, ay, by);
        IrOp zz = build.inst(IrCmd::MUL_NUM, az, bz);

        IrOp sum = build.inst(IrCmd::ADD_NUM, xx, build.inst(IrCmd::ADD_NUM, yy, zz));

        build.inst(IrCmd::STORE_DOUBLE, build.vmReg(ra), sum);
        build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TNUMBER));
    }
    else
    {
        IrOp a = build.inst(IrCmd::LOAD_TVALUE, arg1, build.constInt(0));
        IrOp b = build.inst(IrCmd::LOAD_TVALUE, args, build.constInt(0));

        IrOp sum = build.inst(IrCmd::DOT_VEC, a, b);

        sum = build.inst(IrCmd::FLOAT_TO_NUM, sum);

        build.inst(IrCmd::STORE_DOUBLE, build.vmReg(ra), sum);
        build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TNUMBER));
    }

    return {BuiltinImplType::Full, 1};
}

static BuiltinImplResult translateBuiltinVectorMap1x4(
    IrBuilder& build,
    IrCmd cmd,
    int nparams,
    int ra,
    int arg,
    IrOp args,
    IrOp arg3,
    int nresults,
    int pcpos
)
{
    IrOp arg1 = build.vmReg(arg);

    if (nparams != 1 || nresults > 1 || arg1.kind == IrOpKind::Constant)
        return {BuiltinImplType::None, -1};

    build.loadAndCheckTag(arg1, LUA_TVECTOR, build.vmExit(pcpos));

    if constexpr (LUA_VECTOR_DOUBLE == 1)
    {
        IrOp aptr = build.inst(IrCmd::LOAD_POINTER, arg1);
        IrOp ax = build.inst(IrCmd::BUFFER_READF64, aptr, build.constInt(0), build.constTag(LUA_TVECTOR));
        IrOp ay = build.inst(IrCmd::BUFFER_READF64, aptr, build.constInt(8), build.constTag(LUA_TVECTOR));
        IrOp az = build.inst(IrCmd::BUFFER_READF64, aptr, build.constInt(16), build.constTag(LUA_TVECTOR));

        IrOp rx = build.inst(cmd, ax);
        IrOp ry = build.inst(cmd, ay);
        IrOp rz = build.inst(cmd, az);

        build.inst(IrCmd::STORE_POINTER, build.vmReg(ra), build.inst(IrCmd::NEW_VECTOR, rx, ry, rz));
        build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TVECTOR));
    }
    else
    {
        IrOp value = build.inst(IrCmd::LOAD_TVALUE, arg1);
        IrOp ret = build.inst(cmd, value);

        build.inst(IrCmd::STORE_TVALUE, build.vmReg(ra), build.inst(IrCmd::TAG_VECTOR, ret));
    }

    return {BuiltinImplType::Full, 1};
}

static BuiltinImplResult translateBuiltinVectorMap1(
    IrBuilder& build,
    IrCmd cmd,
    int nparams,
    int ra,
    int arg,
    IrOp args,
    IrOp arg3,
    int nresults,
    int pcpos
)
{
    IrOp arg1 = build.vmReg(arg);

    if (nparams != 1 || nresults > 1 || arg1.kind == IrOpKind::Constant)
        return {BuiltinImplType::None, -1};

    build.loadAndCheckTag(arg1, LUA_TVECTOR, build.vmExit(pcpos));

    if constexpr (LUA_VECTOR_DOUBLE == 1)
    {
        IrOp aptr = build.inst(IrCmd::LOAD_POINTER, arg1);
        IrOp x1 = build.inst(IrCmd::BUFFER_READF64, aptr, build.constInt(0), build.constTag(LUA_TVECTOR));
        IrOp y1 = build.inst(IrCmd::BUFFER_READF64, aptr, build.constInt(8), build.constTag(LUA_TVECTOR));
        IrOp z1 = build.inst(IrCmd::BUFFER_READF64, aptr, build.constInt(16), build.constTag(LUA_TVECTOR));

        IrOp xr = build.inst(cmd, x1);
        IrOp yr = build.inst(cmd, y1);
        IrOp zr = build.inst(cmd, z1);

        build.inst(IrCmd::STORE_POINTER, build.vmReg(ra), build.inst(IrCmd::NEW_VECTOR, xr, yr, zr));
    }
    else
    {
        IrOp x1 = build.inst(IrCmd::LOAD_FLOAT, arg1, build.constInt(0));
        IrOp y1 = build.inst(IrCmd::LOAD_FLOAT, arg1, build.constInt(4));
        IrOp z1 = build.inst(IrCmd::LOAD_FLOAT, arg1, build.constInt(8));

        IrOp xr = build.inst(cmd, x1);
        IrOp yr = build.inst(cmd, y1);
        IrOp zr = build.inst(cmd, z1);

        build.inst(IrCmd::STORE_VECTOR, build.vmReg(ra), xr, yr, zr);
    }

    build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TVECTOR));

    return {BuiltinImplType::Full, 1};
}

static BuiltinImplResult translateBuiltinVectorClamp(
    IrBuilder& build,
    int nparams,
    int ra,
    int arg,
    IrOp args,
    IrOp arg3,
    int nresults,
    IrOp fallback,
    int pcpos
)
{
    IrOp arg1 = build.vmReg(arg);

    if (nparams != 3 || nresults > 1 || arg1.kind == IrOpKind::Constant || args.kind == IrOpKind::Constant || arg3.kind == IrOpKind::Constant)
        return {BuiltinImplType::None, -1};

    build.loadAndCheckTag(arg1, LUA_TVECTOR, build.vmExit(pcpos));
    build.loadAndCheckTag(args, LUA_TVECTOR, build.vmExit(pcpos));
    build.loadAndCheckTag(arg3, LUA_TVECTOR, build.vmExit(pcpos));

    IrOp block1 = build.block(IrBlockKind::Internal);
    IrOp block2 = build.block(IrBlockKind::Internal);
    IrOp block3 = build.block(IrBlockKind::Internal);

    if constexpr (LUA_VECTOR_DOUBLE == 1)
    {
        IrOp valptr = build.inst(IrCmd::LOAD_POINTER, arg1);
        IrOp vminptr = build.inst(IrCmd::LOAD_POINTER, args);
        IrOp vmaxptr = build.inst(IrCmd::LOAD_POINTER, arg3);

        IrOp x = build.inst(IrCmd::BUFFER_READF64, valptr, build.constInt(0), build.constTag(LUA_TVECTOR));
        IrOp xmin = build.inst(IrCmd::BUFFER_READF64, vminptr, build.constInt(0), build.constTag(LUA_TVECTOR));
        IrOp xmax = build.inst(IrCmd::BUFFER_READF64, vmaxptr, build.constInt(0), build.constTag(LUA_TVECTOR));

        build.inst(IrCmd::JUMP_CMP_NUM, xmin, xmax, build.cond(IrCondition::NotLessEqual), fallback, block1);

        build.beginBlock(block1);

        IrOp y = build.inst(IrCmd::BUFFER_READF64, valptr, build.constInt(8), build.constTag(LUA_TVECTOR));
        IrOp ymin = build.inst(IrCmd::BUFFER_READF64, vminptr, build.constInt(8), build.constTag(LUA_TVECTOR));
        IrOp ymax = build.inst(IrCmd::BUFFER_READF64, vmaxptr, build.constInt(8), build.constTag(LUA_TVECTOR));

        build.inst(IrCmd::JUMP_CMP_NUM, ymin, ymax, build.cond(IrCondition::NotLessEqual), fallback, block2);

        build.beginBlock(block2);

        IrOp z = build.inst(IrCmd::BUFFER_READF64, valptr, build.constInt(16), build.constTag(LUA_TVECTOR));
        IrOp zmin = build.inst(IrCmd::BUFFER_READF64, vminptr, build.constInt(16), build.constTag(LUA_TVECTOR));
        IrOp zmax = build.inst(IrCmd::BUFFER_READF64, vmaxptr, build.constInt(16), build.constTag(LUA_TVECTOR));

        build.inst(IrCmd::JUMP_CMP_NUM, zmin, zmax, build.cond(IrCondition::NotLessEqual), fallback, block3);

        build.beginBlock(block3);

        IrOp xtemp = build.inst(IrCmd::MAX_NUM, xmin, x);
        IrOp xclamped = build.inst(IrCmd::MIN_NUM, xmax, xtemp);

        IrOp ytemp = build.inst(IrCmd::MAX_NUM, ymin, y);
        IrOp yclamped = build.inst(IrCmd::MIN_NUM, ymax, ytemp);

        IrOp ztemp = build.inst(IrCmd::MAX_NUM, zmin, z);
        IrOp zclamped = build.inst(IrCmd::MIN_NUM, zmax, ztemp);

        build.inst(IrCmd::STORE_POINTER, build.vmReg(ra), build.inst(IrCmd::NEW_VECTOR, xclamped, yclamped, zclamped));
    }
    else
    {
        IrOp x = build.inst(IrCmd::LOAD_FLOAT, arg1, build.constInt(0));
        IrOp xmin = build.inst(IrCmd::LOAD_FLOAT, args, build.constInt(0));
        IrOp xmax = build.inst(IrCmd::LOAD_FLOAT, arg3, build.constInt(0));

        build.inst(IrCmd::JUMP_CMP_FLOAT, xmin, xmax, build.cond(IrCondition::NotLessEqual), fallback, block1);

        build.beginBlock(block1);

        IrOp y = build.inst(IrCmd::LOAD_FLOAT, arg1, build.constInt(4));
        IrOp ymin = build.inst(IrCmd::LOAD_FLOAT, args, build.constInt(4));
        IrOp ymax = build.inst(IrCmd::LOAD_FLOAT, arg3, build.constInt(4));

        build.inst(IrCmd::JUMP_CMP_FLOAT, ymin, ymax, build.cond(IrCondition::NotLessEqual), fallback, block2);

        build.beginBlock(block2);

        IrOp z = build.inst(IrCmd::LOAD_FLOAT, arg1, build.constInt(8));
        IrOp zmin = build.inst(IrCmd::LOAD_FLOAT, args, build.constInt(8));
        IrOp zmax = build.inst(IrCmd::LOAD_FLOAT, arg3, build.constInt(8));

        build.inst(IrCmd::JUMP_CMP_FLOAT, zmin, zmax, build.cond(IrCondition::NotLessEqual), fallback, block3);

        build.beginBlock(block3);

        IrOp xtemp = build.inst(IrCmd::MAX_FLOAT, xmin, x);
        IrOp xclamped = build.inst(IrCmd::MIN_FLOAT, xmax, xtemp);

        IrOp ytemp = build.inst(IrCmd::MAX_FLOAT, ymin, y);
        IrOp yclamped = build.inst(IrCmd::MIN_FLOAT, ymax, ytemp);

        IrOp ztemp = build.inst(IrCmd::MAX_FLOAT, zmin, z);
        IrOp zclamped = build.inst(IrCmd::MIN_FLOAT, zmax, ztemp);

        build.inst(IrCmd::STORE_VECTOR, build.vmReg(ra), xclamped, yclamped, zclamped);
    }

    build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TVECTOR));

    return {BuiltinImplType::UsesFallback, 1};
}

static BuiltinImplResult translateBuiltinVectorMinMax(
    IrBuilder& build,
    IrCmd cmd,
    int nparams,
    int ra,
    int arg,
    IrOp args,
    IrOp arg3,
    int nresults,
    int pcpos
)
{
    IrOp arg1 = build.vmReg(arg);

    if (nparams != 2 || nresults > 1 || arg1.kind == IrOpKind::Constant || args.kind == IrOpKind::Constant)
        return {BuiltinImplType::None, -1};

    build.loadAndCheckTag(arg1, LUA_TVECTOR, build.vmExit(pcpos));
    build.loadAndCheckTag(args, LUA_TVECTOR, build.vmExit(pcpos));

    if constexpr (LUA_VECTOR_DOUBLE == 1)
    {
        IrOp aptr = build.inst(IrCmd::LOAD_POINTER, arg1);
        IrOp ax = build.inst(IrCmd::BUFFER_READF64, aptr, build.constInt(0), build.constTag(LUA_TVECTOR));
        IrOp ay = build.inst(IrCmd::BUFFER_READF64, aptr, build.constInt(8), build.constTag(LUA_TVECTOR));
        IrOp az = build.inst(IrCmd::BUFFER_READF64, aptr, build.constInt(16), build.constTag(LUA_TVECTOR));

        IrOp bptr = build.inst(IrCmd::LOAD_POINTER, args);
        IrOp bx = build.inst(IrCmd::BUFFER_READF64, bptr, build.constInt(0), build.constTag(LUA_TVECTOR));
        IrOp by = build.inst(IrCmd::BUFFER_READF64, bptr, build.constInt(8), build.constTag(LUA_TVECTOR));
        IrOp bz = build.inst(IrCmd::BUFFER_READF64, bptr, build.constInt(16), build.constTag(LUA_TVECTOR));

        // Swapped arguments are required for consistency with VM builtins
        IrOp rx = build.inst(cmd, bx, ax);
        IrOp ry = build.inst(cmd, by, ay);
        IrOp rz = build.inst(cmd, bz, az);

        build.inst(IrCmd::STORE_POINTER, build.vmReg(ra), build.inst(IrCmd::NEW_VECTOR, rx, ry, rz));
        build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TVECTOR));
    }
    else
    {
        IrOp value1 = build.inst(IrCmd::LOAD_TVALUE, arg1);
        IrOp value2 = build.inst(IrCmd::LOAD_TVALUE, args);

        // Swapped arguments are required for consistency with VM builtins
        IrOp ret = build.inst(cmd, value2, value1);

        build.inst(IrCmd::STORE_TVALUE, build.vmReg(ra), build.inst(IrCmd::TAG_VECTOR, ret));
    }

    return {BuiltinImplType::Full, 1};
}

enum class Int64Binary
{
    Add,
    Sub,
    Mul,
    Div,
    Idiv,
    Udiv,
    Rem,
    Urem,
    Mod,
};

// Luwu Integers (rfcs/integers.md): the mode of `integer.<mode>` when the instruction right before the FASTCALL at
// `fastcallPos`, in the same block, imports it into register `reg`. The compiler puts that import there for a mode it
// resolves (compileIntegerModeImport); for any other mode the cast stays a fastcall.
static std::optional<IntegerMode> importedIntegerMode(IrBuilder& build, int fastcallPos, int reg)
{
    // GETIMPORT and its import id
    constexpr int kImportLength = 2;
    constexpr uint32_t kNoBlock = ~0u;
    constexpr uint32_t kNotAnInstruction = ~0u;

    const Proto* proto = build.function.proto;
    int importPos = fastcallPos - kImportLength;
    if (!proto || importPos < 0)
        return std::nullopt;

    // the position has to start an instruction rather than be an aux word, and nothing may jump to the FASTCALL
    bool startsInstruction = build.function.bcMapping[importPos].irLocation != kNotAnInstruction;
    bool sameBlock = build.instIndexToBlock[fastcallPos] == kNoBlock;
    if (!startsInstruction || !sameBlock)
        return std::nullopt;

    Instruction insn = proto->code[importPos];
    if (LUAU_INSN_OP(insn) != LOP_GETIMPORT || LUAU_INSN_A(insn) != reg)
        return std::nullopt;

    // an import id is a path length in the top 2 bits, then constant indices of 10 bits each
    uint32_t id = proto->code[importPos + 1];
    if ((id >> 30) != 2)
        return std::nullopt;

    const TValue* library = &proto->k[(id >> 20) & 1023];
    const TValue* field = &proto->k[(id >> 10) & 1023];
    if (!ttisstring(library) || !ttisstring(field) || strcmp(svalue(library), "integer") != 0)
        return std::nullopt;

    if (strcmp(svalue(field), "dynamic") == 0)
        return IntegerMode_Dynamic;

    for (int mode = IntegerMode_I8; mode <= IntegerMode_U64; mode++)
    {
        if (strcmp(svalue(field), integerModeSuffix(IntegerMode(mode))) == 0)
            return IntegerMode(mode);
    }
    return std::nullopt;
}

// Luwu Integers (rfcs/integers.md): stores the int64 `value` in register `ra` as an integer of `mode`, taking `fallback`
// when the mode can't hold it
static void storeIntegerOfMode(IrBuilder& build, int ra, IrOp value, IntegerMode mode, IrOp fallback)
{
    // an `int` and an `i64` hold every int64, and a u64 every one that isn't negative
    if (mode == IntegerMode_U64)
    {
        build.inst(IrCmd::CHECK_CMP_INT64, value, build.constInt64(0), build.cond(IrCondition::GreaterEqual), fallback);
    }
    else if (mode != IntegerMode_Dynamic && mode != IntegerMode_I64)
    {
        int width = 0;
        switch (mode)
        {
        case IntegerMode_I8:
        case IntegerMode_U8:
            width = 8;
            break;
        case IntegerMode_I16:
        case IntegerMode_U16:
            width = 16;
            break;
        default:
            width = 32;
            break;
        }

        bool isUnsigned = isUnsignedIntegerMode(mode);
        int64_t smallest = isUnsigned ? 0 : -(int64_t(1) << (width - 1));
        int64_t largest = isUnsigned ? (int64_t(1) << width) - 1 : (int64_t(1) << (width - 1)) - 1;
        build.inst(IrCmd::CHECK_CMP_INT64, value, build.constInt64(smallest), build.cond(IrCondition::GreaterEqual), fallback);
        build.inst(IrCmd::CHECK_CMP_INT64, value, build.constInt64(largest), build.cond(IrCondition::LessEqual), fallback);
    }

    build.inst(IrCmd::STORE_INT64, build.vmReg(ra), value);
    build.inst(IrCmd::STORE_EXTRA, build.vmReg(ra), build.constInt(mode));
    build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TINTEGER));
}

// Luwu Integers (rfcs/integers.md): the count of a shift or rotation in `count`, a register or a constant, when it's from
// 0 to 63. Anything else goes to `exit`: the call raises for a negative count and handles a larger one. A u64 past
// INT64_MAX reads as negative and fails the same unsigned compare.
static IrOp checkIntegerShiftCount(IrBuilder& build, IrOp count, IrOp exit)
{
    // a constant count in range is an immediate, whatever its mode
    if (count.kind == IrOpKind::VmConst)
    {
        const TValue& constant = build.function.proto->k[vmConstOp(count)];
        if (constant.tt == LUA_TINTEGER && uint64_t(constant.value.l) < 64)
            return build.constInt64(constant.value.l);
    }

    build.loadAndCheckTag(count, LUA_TINTEGER, exit);
    IrOp value = build.inst(IrCmd::LOAD_INT64, count);
    build.inst(IrCmd::CHECK_CMP_INT64, value, build.constInt64(64), build.cond(IrCondition::UnsignedLess), exit);
    return value;
}

// Luwu Integers (rfcs/integers.md): `integer.band(a, b)` and the other hot bit functions, and the same methods, on two
// inline integers of one mode. A sized value is sign- or zero-extended to 64 bits, so AND, OR and XOR of two of them is
// already one of its mode, and NOT, a left shift and a right shift only need wrapping or the right fill. Shifting by the
// width or more and wrapping gives 0, as the library does, so the IR only checks the count is below 64. Bigints, mixed
// modes, an `int` shifted left (which may grow), a count past 63 and everything else exit to the VM, which makes the
// call.
static BuiltinImplResult translateBuiltinIntegerBits(
    IrBuilder& build,
    int bfid,
    int nparams,
    int ra,
    int arg,
    IrOp args,
    int nresults,
    int pcpos
)
{
    bool unary = bfid == LBF_INTEGER_BNOT;
    if (nresults > 1 || nparams != (unary ? 1 : 2))
        return {BuiltinImplType::None, -1};

    // The second operand is a register, or FASTCALL2K's constant (IR loads its value and mode like a register's)
    bool loadable = args.kind == IrOpKind::VmReg || args.kind == IrOpKind::VmConst;
    if (!unary && !loadable)
        return {BuiltinImplType::None, -1};

    // Like the number builtins, anything this doesn't handle exits to the VM at the call instead of joining a fallback, so
    // the code after the call still knows the result it stored
    IrOp exit = build.vmExit(pcpos);
    build.loadAndCheckTag(build.vmReg(arg), LUA_TINTEGER, exit);
    IrOp mode = build.inst(IrCmd::LOAD_EXTRA, build.vmReg(arg));
    IrOp value = build.inst(IrCmd::LOAD_INT64, build.vmReg(arg));

    IrOp result;
    switch (bfid)
    {
    case LBF_INTEGER_BNOT:
        result = build.inst(IrCmd::BITXOR_INT64, value, build.constInt64(-1), mode);
        break;
    case LBF_INTEGER_LSHIFT:
    {
        build.inst(IrCmd::CHECK_CMP_INT, mode, build.constInt(IntegerMode_Dynamic), build.cond(IrCondition::NotEqual), exit);
        IrOp count = checkIntegerShiftCount(build, args, exit);
        result = build.inst(IrCmd::BITLSHIFT_INT64, value, count, mode);
        break;
    }
    case LBF_INTEGER_RSHIFT:
        result = build.inst(IrCmd::BITRSHIFT_INT64, value, checkIntegerShiftCount(build, args, exit), mode);
        break;
    case LBF_INTEGER_LROTATE:
    case LBF_INTEGER_RROTATE:
    {
        // an `int` has no width to rotate within, and the library raises
        build.inst(IrCmd::CHECK_CMP_INT, mode, build.constInt(IntegerMode_Dynamic), build.cond(IrCondition::NotEqual), exit);
        IrOp count = checkIntegerShiftCount(build, args, exit);
        IrOp right = build.constInt(bfid == LBF_INTEGER_RROTATE ? 1 : 0);
        result = build.inst(IrCmd::BITROTATE_INT64, value, count, mode, right);
        break;
    }
    default:
    {
        build.loadAndCheckTag(args, LUA_TINTEGER, exit);
        IrOp otherMode = build.inst(IrCmd::LOAD_EXTRA, args);
        build.inst(IrCmd::CHECK_CMP_INT, mode, otherMode, build.cond(IrCondition::Equal), exit);
        IrOp other = build.inst(IrCmd::LOAD_INT64, args);
        IrCmd cmd = bfid == LBF_INTEGER_BOR ? IrCmd::BITOR_INT64 : bfid == LBF_INTEGER_BXOR ? IrCmd::BITXOR_INT64 : IrCmd::BITAND_INT64;
        result = build.inst(cmd, value, other);

        if (bfid == LBF_INTEGER_BTEST)
        {
            IrOp nonzero = build.inst(IrCmd::CMP_INT64, result, build.constInt64(0), build.cond(IrCondition::NotEqual));
            build.inst(IrCmd::STORE_INT, build.vmReg(ra), nonzero);
            build.inst(IrCmd::STORE_TAG, build.vmReg(ra), build.constTag(LUA_TBOOLEAN));
            return {BuiltinImplType::Full, 1};
        }
        break;
    }
    }

    build.inst(IrCmd::STORE_INTEGER, build.vmReg(ra), result, mode);
    return {BuiltinImplType::Full, 1};
}

// Luwu Integers (rfcs/integers.md): integer.cast(from, mode) with a mode the compiler resolved, for a whole number or an
// inline integer the mode holds. Everything else takes the fallback call, which converts or raises.
static BuiltinImplResult translateBuiltinIntegerCast(
    IrBuilder& build,
    int nparams,
    int ra,
    int arg,
    IrOp args,
    int nresults,
    IrOp fallback,
    int pcpos
)
{
    if (nparams != 2 || nresults > 1 || args.kind != IrOpKind::VmReg)
        return {BuiltinImplType::None, -1};

    // `pcpos` is the instruction after FASTCALL2 and its aux word
    constexpr int kFastcall2Length = 2;
    std::optional<IntegerMode> found = importedIntegerMode(build, pcpos - kFastcall2Length, vmRegOp(args));
    if (!found)
        return {BuiltinImplType::None, -1};

    IntegerMode mode = *found;
    IrOp fromNumber = build.block(IrBlockKind::Internal);
    IrOp notNumber = build.block(IrBlockKind::Internal);
    IrOp fromInteger = build.block(IrBlockKind::Internal);
    IrOp next = build.block(IrBlockKind::Internal);

    IrOp tag = build.inst(IrCmd::LOAD_TAG, build.vmReg(arg));
    build.inst(IrCmd::JUMP_EQ_TAG, tag, build.constTag(LUA_TNUMBER), fromNumber, notNumber);

    // a number inside [-2^63, 2^63) converts to int64 exactly when it's whole, and NaN fails both bounds
    const double kTwoTo63 = 9223372036854775808.0;
    build.beginBlock(fromNumber);
    IrOp aboveSmallest = build.block(IrBlockKind::Internal);
    IrOp inRange = build.block(IrBlockKind::Internal);
    IrOp whole = build.block(IrBlockKind::Internal);
    IrOp n = build.inst(IrCmd::LOAD_DOUBLE, build.vmReg(arg));
    build.inst(IrCmd::JUMP_CMP_NUM, n, build.constDouble(-kTwoTo63), build.cond(IrCondition::GreaterEqual), aboveSmallest, fallback);

    build.beginBlock(aboveSmallest);
    build.inst(IrCmd::JUMP_CMP_NUM, n, build.constDouble(kTwoTo63), build.cond(IrCondition::Less), inRange, fallback);

    build.beginBlock(inRange);
    IrOp converted = build.inst(IrCmd::NUM_TO_INT64, n);
    IrOp back = build.inst(IrCmd::INT64_TO_NUM, converted);
    build.inst(IrCmd::JUMP_CMP_NUM, back, n, build.cond(IrCondition::NotEqual), fallback, whole);

    build.beginBlock(whole);
    storeIntegerOfMode(build, ra, converted, mode, fallback);
    build.inst(IrCmd::JUMP, next);

    // an inline integer: the same mode is a copy, and another is converted by value
    build.beginBlock(notNumber);
    build.inst(IrCmd::JUMP_EQ_TAG, tag, build.constTag(LUA_TINTEGER), fromInteger, fallback);

    build.beginBlock(fromInteger);
    IrOp sameMode = build.block(IrBlockKind::Internal);
    IrOp otherMode = build.block(IrBlockKind::Internal);
    IrOp sourceMode = build.inst(IrCmd::LOAD_EXTRA, build.vmReg(arg));
    build.inst(IrCmd::JUMP_CMP_INT, sourceMode, build.constInt(mode), build.cond(IrCondition::Equal), sameMode, otherMode);

    build.beginBlock(sameMode);
    build.inst(IrCmd::STORE_TVALUE, build.vmReg(ra), build.inst(IrCmd::LOAD_TVALUE, build.vmReg(arg)));
    build.inst(IrCmd::JUMP, next);

    // a u64 past INT64_MAX holds its bits, which read as a negative int64
    build.beginBlock(otherMode);
    IrOp fromU64 = build.block(IrBlockKind::Internal);
    IrOp byValue = build.block(IrBlockKind::Internal);
    IrOp value = build.inst(IrCmd::LOAD_INT64, build.vmReg(arg));
    build.inst(IrCmd::JUMP_CMP_INT, sourceMode, build.constInt(IntegerMode_U64), build.cond(IrCondition::Equal), fromU64, byValue);

    build.beginBlock(fromU64);
    build.inst(IrCmd::CHECK_CMP_INT64, value, build.constInt64(0), build.cond(IrCondition::GreaterEqual), fallback);
    build.inst(IrCmd::JUMP, byValue);

    build.beginBlock(byValue);
    storeIntegerOfMode(build, ra, value, mode, fallback);
    build.inst(IrCmd::JUMP, next);

    build.beginBlock(next);
    return {BuiltinImplType::UsesFallback, 1};
}

int builtinFirstArgumentTag(int bfid)
{
    switch (bfid)
    {
    case LBF_STRING_BYTE:
    case LBF_STRING_LEN:
    case LBF_STRING_SUB:
    case LBF_STRING_STARTSWITH:
    case LBF_STRING_ENDSWITH:
    case LBF_STRING_CONTAINS:
        return LUA_TSTRING;
    default:
        return -1;
    }
}

BuiltinImplResult translateBuiltin(
    IrBuilder& build,
    int bfid,
    int ra,
    int arg,
    IrOp args,
    IrOp arg3,
    int nparams,
    int nresults,
    IrOp fallback,
    int pcpos
)
{
    // Builtins are not allowed to handle variadic arguments
    if (nparams == LUA_MULTRET)
        return {BuiltinImplType::None, -1};

    if (args.kind == IrOpKind::Constant || arg3.kind == IrOpKind::Constant)
    {
        switch (bfid)
        {
        case LBF_MATH_MIN:
        case LBF_MATH_MAX:
        case LBF_MATH_POW:
        case LBF_MATH_FMOD:
        case LBF_MATH_ATAN2:
        case LBF_MATH_LDEXP:
        case LBF_MATH_LERP:
        case LBF_MATH_CLAMP:
        case LBF_BIT32_BAND:
        case LBF_BIT32_BOR:
        case LBF_BIT32_BXOR:
        case LBF_BIT32_BTEST:
        case LBF_BIT32_LSHIFT:
        case LBF_BIT32_RSHIFT:
        case LBF_BIT32_ARSHIFT:
        case LBF_BIT32_LROTATE:
        case LBF_BIT32_RROTATE:
        case LBF_BIT32_EXTRACT:
        case LBF_BIT32_EXTRACTK:
        case LBF_BIT32_REPLACE:
        case LBF_VECTOR:
        case LBF_TABLE_INSERT:
        case LBF_BUFFER_READI8:
        case LBF_BUFFER_READU8:
        case LBF_BUFFER_WRITEU8:
        case LBF_BUFFER_READI16:
        case LBF_BUFFER_READU16:
        case LBF_BUFFER_WRITEU16:
        case LBF_BUFFER_READI32:
        case LBF_BUFFER_READU32:
        case LBF_BUFFER_WRITEU32:
        case LBF_BUFFER_READF32:
        case LBF_BUFFER_WRITEF32:
        case LBF_BUFFER_READF64:
        case LBF_BUFFER_WRITEF64:
            if (!isCompatibleConstant(build, args, IrConstKind::Double))
                return {BuiltinImplType::None, -1};

            if (!isCompatibleConstant(build, arg3, IrConstKind::Double))
                return {BuiltinImplType::None, -1};

            break;
        }
    }

    switch (bfid)
    {
    case LBF_ASSERT:
        return translateBuiltinAssert(build, nparams, ra, arg, args, nresults, pcpos);
    case LBF_MATH_DEG:
        return translateBuiltinMathDegRad(build, IrCmd::DIV_NUM, nparams, ra, arg, args, nresults, pcpos);
    case LBF_MATH_RAD:
        return translateBuiltinMathDegRad(build, IrCmd::MUL_NUM, nparams, ra, arg, args, nresults, pcpos);
    case LBF_MATH_LOG:
        return translateBuiltinMathLog(build, nparams, ra, arg, args, nresults, pcpos);
    case LBF_MATH_MIN:
        return translateBuiltinMathMinMax(build, IrCmd::MIN_NUM, nparams, ra, arg, args, arg3, nresults, pcpos);
    case LBF_MATH_MAX:
        return translateBuiltinMathMinMax(build, IrCmd::MAX_NUM, nparams, ra, arg, args, arg3, nresults, pcpos);
    case LBF_MATH_CLAMP:
        return translateBuiltinMathClamp(build, nparams, ra, arg, args, arg3, nresults, fallback, pcpos);
    case LBF_MATH_FLOOR:
        return translateBuiltinMathUnary(build, IrCmd::FLOOR_NUM, nparams, ra, arg, nresults, pcpos);
    case LBF_MATH_CEIL:
        return translateBuiltinMathUnary(build, IrCmd::CEIL_NUM, nparams, ra, arg, nresults, pcpos);
    case LBF_MATH_SQRT:
        return translateBuiltinMathUnary(build, IrCmd::SQRT_NUM, nparams, ra, arg, nresults, pcpos);
    case LBF_MATH_ABS:
        return translateBuiltinMathUnary(build, IrCmd::ABS_NUM, nparams, ra, arg, nresults, pcpos);
    case LBF_MATH_ROUND:
        return translateBuiltinMathUnary(build, IrCmd::ROUND_NUM, nparams, ra, arg, nresults, pcpos);
    case LBF_MATH_EXP:
    case LBF_MATH_ASIN:
    case LBF_MATH_SIN:
    case LBF_MATH_SINH:
    case LBF_MATH_ACOS:
    case LBF_MATH_COS:
    case LBF_MATH_COSH:
    case LBF_MATH_ATAN:
    case LBF_MATH_TAN:
    case LBF_MATH_TANH:
    case LBF_MATH_LOG10:
        return translateBuiltinNumberToNumberLibm(build, LuauBuiltinFunction(bfid), nparams, ra, arg, nresults, pcpos);
    case LBF_MATH_SIGN:
        return translateBuiltinMathUnary(build, IrCmd::SIGN_NUM, nparams, ra, arg, nresults, pcpos);
    case LBF_MATH_POW:
    case LBF_MATH_FMOD:
    case LBF_MATH_ATAN2:
    case LBF_MATH_LDEXP:
        return translateBuiltin2NumberToNumberLibm(build, LuauBuiltinFunction(bfid), nparams, ra, arg, args, nresults, pcpos);
    case LBF_MATH_FREXP:
    case LBF_MATH_MODF:
        return translateBuiltinNumberTo2Number(build, LuauBuiltinFunction(bfid), nparams, ra, arg, args, nresults, pcpos);
    case LBF_BIT32_BAND:
        return translateBuiltinBit32MultiargOp(build, IrCmd::BITAND_UINT, /* btest= */ false, nparams, ra, arg, args, arg3, nresults, pcpos);
    case LBF_BIT32_BOR:
        return translateBuiltinBit32MultiargOp(build, IrCmd::BITOR_UINT, /* btest= */ false, nparams, ra, arg, args, arg3, nresults, pcpos);
    case LBF_BIT32_BXOR:
        return translateBuiltinBit32MultiargOp(build, IrCmd::BITXOR_UINT, /* btest= */ false, nparams, ra, arg, args, arg3, nresults, pcpos);
    case LBF_BIT32_BTEST:
        return translateBuiltinBit32MultiargOp(build, IrCmd::BITAND_UINT, /* btest= */ true, nparams, ra, arg, args, arg3, nresults, pcpos);
    case LBF_BIT32_BNOT:
        return translateBuiltinBit32Bnot(build, nparams, ra, arg, args, nresults, pcpos);
    case LBF_BIT32_LSHIFT:
        return translateBuiltinBit32Shift(build, IrCmd::BITLSHIFT_UINT, nparams, ra, arg, args, nresults, pcpos);
    case LBF_BIT32_RSHIFT:
        return translateBuiltinBit32Shift(build, IrCmd::BITRSHIFT_UINT, nparams, ra, arg, args, nresults, pcpos);
    case LBF_BIT32_ARSHIFT:
        return translateBuiltinBit32Shift(build, IrCmd::BITARSHIFT_UINT, nparams, ra, arg, args, nresults, pcpos);
    case LBF_BIT32_LROTATE:
        return translateBuiltinBit32Rotate(build, IrCmd::BITLROTATE_UINT, nparams, ra, arg, args, nresults, pcpos);
    case LBF_BIT32_RROTATE:
        return translateBuiltinBit32Rotate(build, IrCmd::BITRROTATE_UINT, nparams, ra, arg, args, nresults, pcpos);
    case LBF_BIT32_EXTRACT:
        return translateBuiltinBit32Extract(build, nparams, ra, arg, args, arg3, nresults, pcpos);
    case LBF_BIT32_EXTRACTK:
        return translateBuiltinBit32ExtractK(build, nparams, ra, arg, args, nresults, pcpos);
    case LBF_BIT32_COUNTLZ:
        return translateBuiltinBit32Unary(build, IrCmd::BITCOUNTLZ_UINT, nparams, ra, arg, args, nresults, pcpos);
    case LBF_BIT32_COUNTRZ:
        return translateBuiltinBit32Unary(build, IrCmd::BITCOUNTRZ_UINT, nparams, ra, arg, args, nresults, pcpos);
    case LBF_BIT32_REPLACE:
        return translateBuiltinBit32Replace(build, nparams, ra, arg, args, arg3, nresults, pcpos);
    case LBF_TYPE:
        return translateBuiltinType(build, nparams, ra, arg, args, nresults);
    case LBF_TYPEOF:
        return translateBuiltinTypeof(build, nparams, ra, arg, args, nresults);
    case LBF_VECTOR:
        return translateBuiltinVector(build, nparams, ra, arg, args, arg3, nresults, pcpos);
    case LBF_TABLE_INSERT:
        return translateBuiltinTableInsert(build, nparams, ra, arg, args, nresults, pcpos);
    case LBF_STRING_LEN:
        return translateBuiltinStringLen(build, nparams, ra, arg, args, nresults, pcpos);
    case LBF_BIT32_BYTESWAP:
        return translateBuiltinBit32Unary(build, IrCmd::BYTESWAP_UINT, nparams, ra, arg, args, nresults, pcpos);
    case LBF_BUFFER_READI8:
        return translateBuiltinBufferRead(build, nparams, ra, arg, args, arg3, nresults, pcpos, IrCmd::BUFFER_READI8, 1, IrCmd::INT_TO_NUM);
    case LBF_BUFFER_READU8:
        return translateBuiltinBufferRead(build, nparams, ra, arg, args, arg3, nresults, pcpos, IrCmd::BUFFER_READU8, 1, IrCmd::INT_TO_NUM);
    case LBF_BUFFER_WRITEU8:
        return translateBuiltinBufferWrite(build, nparams, ra, arg, args, arg3, nresults, pcpos, IrCmd::BUFFER_WRITEI8, 1, IrCmd::NUM_TO_UINT);
    case LBF_BUFFER_READI16:
        return translateBuiltinBufferRead(build, nparams, ra, arg, args, arg3, nresults, pcpos, IrCmd::BUFFER_READI16, 2, IrCmd::INT_TO_NUM);
    case LBF_BUFFER_READU16:
        return translateBuiltinBufferRead(build, nparams, ra, arg, args, arg3, nresults, pcpos, IrCmd::BUFFER_READU16, 2, IrCmd::INT_TO_NUM);
    case LBF_BUFFER_WRITEU16:
        return translateBuiltinBufferWrite(build, nparams, ra, arg, args, arg3, nresults, pcpos, IrCmd::BUFFER_WRITEI16, 2, IrCmd::NUM_TO_UINT);
    case LBF_BUFFER_READI32:
        return translateBuiltinBufferRead(build, nparams, ra, arg, args, arg3, nresults, pcpos, IrCmd::BUFFER_READI32, 4, IrCmd::INT_TO_NUM);
    case LBF_BUFFER_READU32:
        return translateBuiltinBufferRead(build, nparams, ra, arg, args, arg3, nresults, pcpos, IrCmd::BUFFER_READI32, 4, IrCmd::UINT_TO_NUM);
    case LBF_BUFFER_WRITEU32:
        return translateBuiltinBufferWrite(build, nparams, ra, arg, args, arg3, nresults, pcpos, IrCmd::BUFFER_WRITEI32, 4, IrCmd::NUM_TO_UINT);
    case LBF_BUFFER_READF32:
        return translateBuiltinBufferRead(build, nparams, ra, arg, args, arg3, nresults, pcpos, IrCmd::BUFFER_READF32, 4, IrCmd::FLOAT_TO_NUM);
    case LBF_BUFFER_WRITEF32:
        return translateBuiltinBufferWrite(build, nparams, ra, arg, args, arg3, nresults, pcpos, IrCmd::BUFFER_WRITEF32, 4, IrCmd::NUM_TO_FLOAT);
    case LBF_BUFFER_READF64:
        return translateBuiltinBufferRead(build, nparams, ra, arg, args, arg3, nresults, pcpos, IrCmd::BUFFER_READF64, 8, IrCmd::NOP);
    case LBF_BUFFER_WRITEF64:
        return translateBuiltinBufferWrite(build, nparams, ra, arg, args, arg3, nresults, pcpos, IrCmd::BUFFER_WRITEF64, 8, IrCmd::NOP);
    case LBF_BUFFER_ISFROZEN:
        return translateBuiltinBufferIsFrozen(build, nparams, ra, arg, args, nresults, pcpos);
    case LBF_CLASS_ISINSTANCE:
        return translateBuiltinClassIsinstance(build, nparams, ra, arg, args, nresults, pcpos);
    case LBF_VECTOR_MAGNITUDE:
        return translateBuiltinVectorMagnitude(build, nparams, ra, arg, args, arg3, nresults, pcpos);
    case LBF_VECTOR_NORMALIZE:
        return translateBuiltinVectorNormalize(build, nparams, ra, arg, args, arg3, nresults, pcpos);
    case LBF_VECTOR_CROSS:
        return translateBuiltinVectorCross(build, nparams, ra, arg, args, arg3, nresults, pcpos);
    case LBF_VECTOR_DOT:
        return translateBuiltinVectorDot(build, nparams, ra, arg, args, arg3, nresults, pcpos);
    case LBF_VECTOR_FLOOR:
        return translateBuiltinVectorMap1x4(
            build, condvectordouble(IrCmd::FLOOR_NUM, IrCmd::FLOOR_VEC), nparams, ra, arg, args, arg3, nresults, pcpos
        );
    case LBF_VECTOR_CEIL:
        return translateBuiltinVectorMap1x4(build, condvectordouble(IrCmd::CEIL_NUM, IrCmd::CEIL_VEC), nparams, ra, arg, args, arg3, nresults, pcpos);
    case LBF_VECTOR_ABS:
        return translateBuiltinVectorMap1x4(build, condvectordouble(IrCmd::ABS_NUM, IrCmd::ABS_VEC), nparams, ra, arg, args, arg3, nresults, pcpos);
    case LBF_VECTOR_SIGN:
        return translateBuiltinVectorMap1(build, condvectordouble(IrCmd::SIGN_NUM, IrCmd::SIGN_FLOAT), nparams, ra, arg, args, arg3, nresults, pcpos);
    case LBF_VECTOR_CLAMP:
        return translateBuiltinVectorClamp(build, nparams, ra, arg, args, arg3, nresults, fallback, pcpos);
    case LBF_VECTOR_MIN:
        return translateBuiltinVectorMinMax(build, condvectordouble(IrCmd::MIN_NUM, IrCmd::MIN_VEC), nparams, ra, arg, args, arg3, nresults, pcpos);
    case LBF_VECTOR_MAX:
        return translateBuiltinVectorMinMax(build, condvectordouble(IrCmd::MAX_NUM, IrCmd::MAX_VEC), nparams, ra, arg, args, arg3, nresults, pcpos);
    case LBF_VECTOR_LERP:
        return translateBuiltinVectorLerp(build, nparams, ra, arg, args, arg3, nresults, pcpos);
    case LBF_MATH_LERP:
        return translateBuiltinMathLerp(build, nparams, ra, arg, args, arg3, nresults, fallback, pcpos);
    case LBF_MATH_ISNAN:
        return translateBuiltinMathIsNan(build, nparams, ra, arg, args, nresults, pcpos);
    case LBF_INTEGER_CAST:
        return translateBuiltinIntegerCast(build, nparams, ra, arg, args, nresults, fallback, pcpos);
    case LBF_INTEGER_BAND:
    case LBF_INTEGER_BOR:
    case LBF_INTEGER_BXOR:
    case LBF_INTEGER_BTEST:
    case LBF_INTEGER_BNOT:
    case LBF_INTEGER_LSHIFT:
    case LBF_INTEGER_RSHIFT:
    case LBF_INTEGER_LROTATE:
    case LBF_INTEGER_RROTATE:
        return translateBuiltinIntegerBits(build, bfid, nparams, ra, arg, args, nresults, pcpos);
    case LBF_VEC_PUSH:
    case LBF_VEC_POP:
    case LBF_COLLECTION_AT:
    case LBF_COLLECTION_GET:
    case LBF_COLLECTION_SET:
    case LBF_VECDEQUE_PUSHBACK:
    case LBF_VECDEQUE_PUSHFRONT:
    case LBF_VECDEQUE_POPBACK:
    case LBF_VECDEQUE_POPFRONT:
    case LBF_COLLECTION_FRONT:
    case LBF_COLLECTION_BACK:
        return translateCollectionBuiltin(build, bfid, ra, arg, args, arg3, nresults, fallback, pcpos);
    default:
        return {BuiltinImplType::None, -1};
    }
}

} // namespace CodeGen
} // namespace Luau
