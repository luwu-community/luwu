// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
// This code is based on Lua 5.x implementation licensed under MIT License; see lua_LICENSE.txt for details
#include "lbuiltins.h"
#include "linteger.h"

#include "lstate.h"
#include "ltag.h"
#include "lstring.h"
#include "ltable.h"
#include "lgc.h"
#include "lnumutils.h"
#include "ldo.h"
#include "lbuffer.h"
#include "lvector.h"
#include "lclass.h"

#include <math.h>
#include <string.h>

#ifdef _MSC_VER
#include <intrin.h>
#endif

#ifdef LUAU_TARGET_SSE41
#include <smmintrin.h>

#ifndef _MSC_VER
#include <cpuid.h> // on MSVC this comes from intrin.h
#endif
#endif

LUAU_FASTFLAG(LuauCIProto)
LUAU_FASTFLAG(LuwuStringExtensions)

// luauF functions implement FASTCALL instruction that performs a direct execution of some builtin functions from the VM
// The rule of thumb is that FASTCALL functions can not call user code, yield, fail, or reallocate stack.
// If types of the arguments mismatch, luauF_* needs to return -1 and the execution will fall back to the usual call path
// If luauF_* succeeds, it needs to return *all* requested arguments, filling results with nil as appropriate.
// On input, nparams refers to the actual number of arguments (0+), whereas nresults contains LUA_MULTRET for arbitrary returns or 0+ for a
// fixed-length return
// Because of this, and the fact that "extra" returned values will be ignored, implementations below typically check that nresults is <= expected
// number, which covers the LUA_MULTRET case.

// Luwu: converting NaN or a double outside int's range to int is undefined behavior, and an optimizing compiler may use it to
// drop the range checks that follow. Upstream casts with int(). Fastcalls fall back to the C implementation instead.
static bool numtoint(double n, int& result)
{
    if (!(n >= -2147483648.0 && n < 2147483648.0))
        return false;

    result = int(n);
    return true;
}

// Luwu: `n` converted to int the way x86-64's cvttsd2si converts it, which is what native code uses: NaN and anything
// outside int's range give INT_MIN. Upstream casts with int(), which is undefined behavior for those values.
static int numtointwrapped(double n)
{
    int result;
    return numtoint(n, result) ? result : INT_MIN;
}

static int luauF_assert(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults == 0 && !l_isfalse(arg0))
    {
        return 0;
    }

    return -1;
}

static int luauF_abs(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisnumber(arg0))
    {
        double a1 = nvalue(arg0);
        setnvalue(res, fabs(a1));
        return 1;
    }

    return -1;
}

static int luauF_acos(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisnumber(arg0))
    {
        double a1 = nvalue(arg0);
        setnvalue(res, acos(a1));
        return 1;
    }

    return -1;
}

static int luauF_asin(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisnumber(arg0))
    {
        double a1 = nvalue(arg0);
        setnvalue(res, asin(a1));
        return 1;
    }

    return -1;
}

static int luauF_atan2(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 2 && nresults <= 1 && ttisnumber(arg0) && ttisnumber(args))
    {
        double a1 = nvalue(arg0);
        double a2 = nvalue(args);
        setnvalue(res, atan2(a1, a2));
        return 1;
    }

    return -1;
}

static int luauF_atan(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisnumber(arg0))
    {
        double a1 = nvalue(arg0);
        setnvalue(res, atan(a1));
        return 1;
    }

    return -1;
}

LUAU_FASTMATH_BEGIN
static int luauF_ceil(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisnumber(arg0))
    {
        double a1 = nvalue(arg0);
        setnvalue(res, ceil(a1));
        return 1;
    }

    return -1;
}
LUAU_FASTMATH_END

static int luauF_cosh(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisnumber(arg0))
    {
        double a1 = nvalue(arg0);
        setnvalue(res, cosh(a1));
        return 1;
    }

    return -1;
}

static int luauF_cos(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisnumber(arg0))
    {
        double a1 = nvalue(arg0);
        setnvalue(res, cos(a1));
        return 1;
    }

    return -1;
}

static int luauF_deg(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisnumber(arg0))
    {
        double a1 = nvalue(arg0);
        const double rpd = (3.14159265358979323846 / 180.0);
        setnvalue(res, a1 / rpd);
        return 1;
    }

    return -1;
}

static int luauF_exp(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisnumber(arg0))
    {
        double a1 = nvalue(arg0);
        setnvalue(res, exp(a1));
        return 1;
    }

    return -1;
}

LUAU_FASTMATH_BEGIN
static int luauF_floor(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisnumber(arg0))
    {
        double a1 = nvalue(arg0);
        setnvalue(res, floor(a1));
        return 1;
    }

    return -1;
}
LUAU_FASTMATH_END

static int luauF_fmod(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 2 && nresults <= 1 && ttisnumber(arg0) && ttisnumber(args))
    {
        double a1 = nvalue(arg0);
        double a2 = nvalue(args);
        setnvalue(res, fmod(a1, a2));
        return 1;
    }

    return -1;
}

static int luauF_frexp(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 2 && ttisnumber(arg0))
    {
        double a1 = nvalue(arg0);
        int e;
        double f = frexp(a1, &e);
        setnvalue(res, f);
        setnvalue(res + 1, double(e));
        return 2;
    }

    return -1;
}

static int luauF_ldexp(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 2 && nresults <= 1 && ttisnumber(arg0) && ttisnumber(args))
    {
        double a1 = nvalue(arg0);
        double a2 = nvalue(args);
        setnvalue(res, ldexp(a1, numtointwrapped(a2)));
        return 1;
    }

    return -1;
}

static int luauF_log10(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisnumber(arg0))
    {
        double a1 = nvalue(arg0);
        setnvalue(res, log10(a1));
        return 1;
    }

    return -1;
}

static int luauF_log(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisnumber(arg0))
    {
        double a1 = nvalue(arg0);

        if (nparams == 1)
        {
            setnvalue(res, log(a1));
            return 1;
        }
        else if (ttisnumber(args))
        {
            double a2 = nvalue(args);

            if (a2 == 2.0)
            {
                setnvalue(res, log2(a1));
                return 1;
            }
            else if (a2 == 10.0)
            {
                setnvalue(res, log10(a1));
                return 1;
            }
            else
            {
                setnvalue(res, log(a1) / log(a2));
                return 1;
            }
        }
    }

    return -1;
}

static int luauF_max(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 2 && nresults <= 1 && ttisnumber(arg0) && ttisnumber(args))
    {
        double a1 = nvalue(arg0);
        double a2 = nvalue(args);

        double r = (a2 > a1) ? a2 : a1;

        for (int i = 3; i <= nparams; ++i)
        {
            if (!ttisnumber(args + (i - 2)))
                return -1;

            double a = nvalue(args + (i - 2));

            r = (a > r) ? a : r;
        }

        setnvalue(res, r);
        return 1;
    }

    return -1;
}

static int luauF_min(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 2 && nresults <= 1 && ttisnumber(arg0) && ttisnumber(args))
    {
        double a1 = nvalue(arg0);
        double a2 = nvalue(args);

        double r = (a2 < a1) ? a2 : a1;

        for (int i = 3; i <= nparams; ++i)
        {
            if (!ttisnumber(args + (i - 2)))
                return -1;

            double a = nvalue(args + (i - 2));

            r = (a < r) ? a : r;
        }

        setnvalue(res, r);
        return 1;
    }

    return -1;
}

static int luauF_modf(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 2 && ttisnumber(arg0))
    {
        double a1 = nvalue(arg0);
        double ip;
        double fp = modf(a1, &ip);
        setnvalue(res, ip);
        setnvalue(res + 1, fp);
        return 2;
    }

    return -1;
}

static int luauF_pow(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 2 && nresults <= 1 && ttisnumber(arg0) && ttisnumber(args))
    {
        double a1 = nvalue(arg0);
        double a2 = nvalue(args);
        setnvalue(res, pow(a1, a2));
        return 1;
    }

    return -1;
}

static int luauF_rad(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisnumber(arg0))
    {
        double a1 = nvalue(arg0);
        const double rpd = (3.14159265358979323846 / 180.0);
        setnvalue(res, a1 * rpd);
        return 1;
    }

    return -1;
}

static int luauF_sinh(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisnumber(arg0))
    {
        double a1 = nvalue(arg0);
        setnvalue(res, sinh(a1));
        return 1;
    }

    return -1;
}

static int luauF_sin(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisnumber(arg0))
    {
        double a1 = nvalue(arg0);
        setnvalue(res, sin(a1));
        return 1;
    }

    return -1;
}

LUAU_FASTMATH_BEGIN
static int luauF_sqrt(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisnumber(arg0))
    {
        double a1 = nvalue(arg0);
        setnvalue(res, sqrt(a1));
        return 1;
    }

    return -1;
}
LUAU_FASTMATH_END

static int luauF_tanh(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisnumber(arg0))
    {
        double a1 = nvalue(arg0);
        setnvalue(res, tanh(a1));
        return 1;
    }

    return -1;
}

static int luauF_tan(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisnumber(arg0))
    {
        double a1 = nvalue(arg0);
        setnvalue(res, tan(a1));
        return 1;
    }

    return -1;
}

static int luauF_arshift(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 2 && nresults <= 1 && ttisnumber(arg0) && ttisnumber(args))
    {
        double a1 = nvalue(arg0);
        double a2 = nvalue(args);

        unsigned u;
        luai_num2unsigned(u, a1);
        int s = numtointwrapped(a2);

        // note: we only specialize fast-path that doesn't require further conditionals (negative shifts and shifts greater or equal to bit width can
        // be handled generically)
        if (unsigned(s) < 32)
        {
            // note: technically right shift of negative values is UB, but this behavior is getting defined in C++20 and all compilers do the right
            // (shift) thing.
            uint32_t r = int32_t(u) >> s;

            setnvalue(res, double(r));
            return 1;
        }
    }

    return -1;
}

static int luauF_band(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 2 && nresults <= 1 && ttisnumber(arg0) && ttisnumber(args))
    {
        double a1 = nvalue(arg0);
        double a2 = nvalue(args);

        unsigned u1, u2;
        luai_num2unsigned(u1, a1);
        luai_num2unsigned(u2, a2);

        uint32_t r = u1 & u2;

        for (int i = 3; i <= nparams; ++i)
        {
            if (!ttisnumber(args + (i - 2)))
                return -1;

            double a = nvalue(args + (i - 2));
            unsigned u;
            luai_num2unsigned(u, a);

            r &= u;
        }

        setnvalue(res, double(r));
        return 1;
    }

    return -1;
}

static int luauF_bnot(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisnumber(arg0))
    {
        double a1 = nvalue(arg0);
        unsigned u;
        luai_num2unsigned(u, a1);

        uint32_t r = ~u;

        setnvalue(res, double(r));
        return 1;
    }

    return -1;
}

static int luauF_bor(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 2 && nresults <= 1 && ttisnumber(arg0) && ttisnumber(args))
    {
        double a1 = nvalue(arg0);
        double a2 = nvalue(args);

        unsigned u1, u2;
        luai_num2unsigned(u1, a1);
        luai_num2unsigned(u2, a2);

        uint32_t r = u1 | u2;

        for (int i = 3; i <= nparams; ++i)
        {
            if (!ttisnumber(args + (i - 2)))
                return -1;

            double a = nvalue(args + (i - 2));
            unsigned u;
            luai_num2unsigned(u, a);

            r |= u;
        }

        setnvalue(res, double(r));
        return 1;
    }

    return -1;
}

static int luauF_bxor(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 2 && nresults <= 1 && ttisnumber(arg0) && ttisnumber(args))
    {
        double a1 = nvalue(arg0);
        double a2 = nvalue(args);

        unsigned u1, u2;
        luai_num2unsigned(u1, a1);
        luai_num2unsigned(u2, a2);

        uint32_t r = u1 ^ u2;

        for (int i = 3; i <= nparams; ++i)
        {
            if (!ttisnumber(args + (i - 2)))
                return -1;

            double a = nvalue(args + (i - 2));
            unsigned u;
            luai_num2unsigned(u, a);

            r ^= u;
        }

        setnvalue(res, double(r));
        return 1;
    }

    return -1;
}

static int luauF_btest(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 2 && nresults <= 1 && ttisnumber(arg0) && ttisnumber(args))
    {
        double a1 = nvalue(arg0);
        double a2 = nvalue(args);

        unsigned u1, u2;
        luai_num2unsigned(u1, a1);
        luai_num2unsigned(u2, a2);

        uint32_t r = u1 & u2;

        for (int i = 3; i <= nparams; ++i)
        {
            if (!ttisnumber(args + (i - 2)))
                return -1;

            double a = nvalue(args + (i - 2));
            unsigned u;
            luai_num2unsigned(u, a);

            r &= u;
        }

        setbvalue(res, r != 0);
        return 1;
    }

    return -1;
}

static int luauF_extract(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 2 && nresults <= 1 && ttisnumber(arg0) && ttisnumber(args))
    {
        double a1 = nvalue(arg0);
        double a2 = nvalue(args);

        unsigned n;
        luai_num2unsigned(n, a1);
        int f = numtointwrapped(a2);

        if (nparams == 2)
        {
            if (unsigned(f) < 32)
            {
                uint32_t m = 1;
                uint32_t r = (n >> f) & m;

                setnvalue(res, double(r));
                return 1;
            }
        }
        else if (ttisnumber(args + 1))
        {
            double a3 = nvalue(args + 1);
            int w = numtointwrapped(a3);

            if (f >= 0 && w > 0 && w <= 32 - f)
            {
                uint32_t m = ~(0xfffffffeu << (w - 1));
                uint32_t r = (n >> f) & m;

                setnvalue(res, double(r));
                return 1;
            }
        }
    }

    return -1;
}

static int luauF_lrotate(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 2 && nresults <= 1 && ttisnumber(arg0) && ttisnumber(args))
    {
        double a1 = nvalue(arg0);
        double a2 = nvalue(args);

        unsigned u;
        luai_num2unsigned(u, a1);
        int s = numtointwrapped(a2);

        // MSVC doesn't recognize the rotate form that is UB-safe
#ifdef _MSC_VER
        uint32_t r = _rotl(u, s);
#else
        uint32_t r = (u << (s & 31)) | (u >> ((32u - unsigned(s)) & 31));
#endif

        setnvalue(res, double(r));
        return 1;
    }

    return -1;
}

static int luauF_lshift(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 2 && nresults <= 1 && ttisnumber(arg0) && ttisnumber(args))
    {
        double a1 = nvalue(arg0);
        double a2 = nvalue(args);

        unsigned u;
        luai_num2unsigned(u, a1);
        int s = numtointwrapped(a2);

        // note: we only specialize fast-path that doesn't require further conditionals (negative shifts and shifts greater or equal to bit width can
        // be handled generically)
        if (unsigned(s) < 32)
        {
            uint32_t r = u << s;

            setnvalue(res, double(r));
            return 1;
        }
    }

    return -1;
}

static int luauF_replace(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 3 && nresults <= 1 && ttisnumber(arg0) && ttisnumber(args) && ttisnumber(args + 1))
    {
        double a1 = nvalue(arg0);
        double a2 = nvalue(args);
        double a3 = nvalue(args + 1);

        unsigned n, v;
        luai_num2unsigned(n, a1);
        luai_num2unsigned(v, a2);
        int f = numtointwrapped(a3);

        if (nparams == 3)
        {
            if (unsigned(f) < 32)
            {
                uint32_t m = 1;
                uint32_t r = (n & ~(m << f)) | ((v & m) << f);

                setnvalue(res, double(r));
                return 1;
            }
        }
        else if (ttisnumber(args + 2))
        {
            double a4 = nvalue(args + 2);
            int w = numtointwrapped(a4);

            if (f >= 0 && w > 0 && w <= 32 - f)
            {
                uint32_t m = ~(0xfffffffeu << (w - 1));
                uint32_t r = (n & ~(m << f)) | ((v & m) << f);

                setnvalue(res, double(r));
                return 1;
            }
        }
    }

    return -1;
}

static int luauF_rrotate(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 2 && nresults <= 1 && ttisnumber(arg0) && ttisnumber(args))
    {
        double a1 = nvalue(arg0);
        double a2 = nvalue(args);

        unsigned u;
        luai_num2unsigned(u, a1);
        int s = numtointwrapped(a2);

        // MSVC doesn't recognize the rotate form that is UB-safe
#ifdef _MSC_VER
        uint32_t r = _rotr(u, s);
#else
        uint32_t r = (u >> (s & 31)) | (u << ((32u - unsigned(s)) & 31));
#endif

        setnvalue(res, double(r));
        return 1;
    }

    return -1;
}

static int luauF_rshift(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 2 && nresults <= 1 && ttisnumber(arg0) && ttisnumber(args))
    {
        double a1 = nvalue(arg0);
        double a2 = nvalue(args);

        unsigned u;
        luai_num2unsigned(u, a1);
        int s = numtointwrapped(a2);

        // note: we only specialize fast-path that doesn't require further conditionals (negative shifts and shifts greater or equal to bit width can
        // be handled generically)
        if (unsigned(s) < 32)
        {
            uint32_t r = u >> s;

            setnvalue(res, double(r));
            return 1;
        }
    }

    return -1;
}

static int luauF_type(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1)
    {
        int tt = ttype(arg0);

        TString* ttname = L->global->ttname[tt];

        // Luwu Traits (rfcs/classes/traits.md): a trait is tagged as a class, but its type is "trait"
        if (tt == LUA_TCLASS && classvalue(arg0)->istrait)
            ttname = L->global->traittypename;

        setsvalue(L, res, ttname);
        return 1;
    }

    return -1;
}

static int luauF_byte(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 2 && ttisstring(arg0) && ttisnumber(args))
    {
        TString* ts = tsvalue(arg0);
        int i;
        if (!numtoint(nvalue(args), i))
            return -1;

        int j = i;
        if (nparams >= 3)
        {
            if (!ttisnumber(args + 1))
                j = 0;
            else if (!numtoint(nvalue(args + 1), j))
                return -1;
        }

        if (i >= 1 && j >= i && j <= int(ts->len))
        {
            int c = j - i + 1;
            const char* s = getstr(ts);

            // for vararg returns, we only support a single result
            // this is because this frees us from concerns about stack space
            if (c == (nresults < 0 ? 1 : nresults))
            {
                for (int k = 0; k < c; ++k)
                {
                    setnvalue(res + k, uint8_t(s[i + k - 1]));
                }

                return c;
            }
        }
    }

    return -1;
}

static int luauF_char(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    char buffer[8];

    if (nparams < int(sizeof(buffer)) && nresults <= 1)
    {
        if (luaC_needsGC(L))
            return -1; // we can't call luaC_checkGC so fall back to C implementation

        if (nparams >= 1)
        {
            if (!ttisnumber(arg0))
                return -1;

            int ch;
            if (!numtoint(nvalue(arg0), ch) || (unsigned char)(ch) != ch)
                return -1;

            buffer[0] = ch;
        }

        for (int i = 2; i <= nparams; ++i)
        {
            if (!ttisnumber(args + (i - 2)))
                return -1;

            int ch;
            if (!numtoint(nvalue(args + (i - 2)), ch) || (unsigned char)(ch) != ch)
                return -1;

            buffer[i - 1] = ch;
        }

        buffer[nparams] = 0;

        setsvalue(L, res, luaS_newlstr(L, buffer, nparams));
        return 1;
    }

    return -1;
}

static int luauF_len(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisstring(arg0))
    {
        TString* ts = tsvalue(arg0);

        setnvalue(res, int(ts->len));
        return 1;
    }

    return -1;
}

static int luauF_typeof(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1)
    {
        const TString* ttname = luaT_objtypenamestr(L, arg0);

        setsvalue(L, res, ttname);
        return 1;
    }

    return -1;
}

static int luauF_sub(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 3 && nresults <= 1 && ttisstring(arg0) && ttisnumber(args) && ttisnumber(args + 1))
    {
        TString* ts = tsvalue(arg0);
        int i, j;
        if (!numtoint(nvalue(args), i) || !numtoint(nvalue(args + 1), j))
            return -1;

        if (luaC_needsGC(L))
            return -1; // we can't call luaC_checkGC so fall back to C implementation

        if (i >= 1 && j >= i && unsigned(j - 1) < unsigned(ts->len))
        {
            setsvalue(L, res, luaS_newlstr(L, getstr(ts) + (i - 1), j - i + 1));
            return 1;
        }
    }

    return -1;
}

static int luauF_clamp(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 3 && nresults <= 1 && ttisnumber(arg0) && ttisnumber(args) && ttisnumber(args + 1))
    {
        double v = nvalue(arg0);
        double min = nvalue(args);
        double max = nvalue(args + 1);

        if (min <= max)
        {
            double r = v < min ? min : v;
            r = r > max ? max : r;

            setnvalue(res, r);
            return 1;
        }
    }

    return -1;
}

static int luauF_sign(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisnumber(arg0))
    {
        double v = nvalue(arg0);
        setnvalue(res, v > 0.0 ? 1.0 : v < 0.0 ? -1.0 : 0.0);
        return 1;
    }

    return -1;
}

LUAU_FASTMATH_BEGIN
static int luauF_round(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisnumber(arg0))
    {
        double v = nvalue(arg0);
        setnvalue(res, round(v));
        return 1;
    }

    return -1;
}
LUAU_FASTMATH_END

static int luauF_rawequal(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 2 && nresults <= 1)
    {
        setbvalue(res, luaO_rawequalObj(arg0, args));
        return 1;
    }

    return -1;
}

// Luwu Classes (rfcs/classes): class.isinstance(value, class) -> value is an instance of class.
// arg0 is the value under test; args[0] is the class. Only fast-pathed when the second argument is
// actually a class; otherwise fall back to the library function to raise the usual argument error.
// Luwu: the longest result luauF_format writes; a longer one goes through string.format's call
static const int kMaxFastFormatLength = 512;

// Luwu: luauF_format's output, which fails (and then the whole format falls back to the call) when it fills up
struct FastFormatBuffer
{
    char data[kMaxFastFormatLength];
    char* end = data;

    bool append(const char* text, size_t length)
    {
        if (length > size_t(data + sizeof(data) - end))
            return false;
        memcpy(end, text, length);
        end += length;
        return true;
    }
};

// Luwu: `value` as `%*` prints it, when that runs no Lua code (no __tostring): nil, booleans, numbers, strings and none
static bool appendPlainValue(FastFormatBuffer& out, const TValue* value)
{
    switch (ttype(value))
    {
    case LUA_TNIL:
        return out.append("nil", 3);
    case LUA_TSYMNONE:
        return out.append("None", 4);
    case LUA_TBOOLEAN:
        return bvalue(value) ? out.append("true", 4) : out.append("false", 5);
    case LUA_TNUMBER:
    {
        char s[LUAI_MAXNUM2STR];
        char* e = luai_num2str(s, nvalue(value));
        return out.append(s, e - s);
    }
    case LUA_TINTEGER:
    {
        // Luwu Integers (rfcs/integers.md): a u64 past INT64_MAX prints as unsigned; a bigint falls back to the call
        char s[LUAI_MAXINT2STR];
        char* e = luaZ_formatinline(value, s);
        return out.append(s, e - s);
    }
    case LUA_TSTRING:
        return out.append(svalue(value), tsvalue(value)->len);
    default:
        return false;
    }
}

// Luwu: one `%d`, `%.Nf` or `%s` item that string.format would print with no flags or width, when its argument can't
// make string.format raise
static bool appendPlainItem(FastFormatBuffer& out, char option, int precision, const TValue* value)
{
    if (option == 's')
        return ttisstring(value) && out.append(svalue(value), tsvalue(value)->len);

    // Luwu Integers (rfcs/integers.md): an inline integer of any mode; a bigint falls back to the call
    if (option == 'd' && ttype(value) == LUA_TINTEGER)
    {
        char s[LUAI_MAXINT2STR];
        char* e = luaZ_formatinline(value, s);
        return out.append(s, e - s);
    }

    // a double outside int64_t's range would be undefined to convert, as string.format converts it
    bool convertible = ttisnumber(value) && fabs(nvalue(value)) < 9.2e18;
    if (option == 'd' && convertible)
    {
        char s[LUAI_MAXINT2STR];
        char* e = luai_int2str(s, int64_t(nvalue(value)));
        return out.append(s, e - s);
    }

    if (option == 'f' && ttisnumber(value))
    {
        char s[LUAI_MAXNUM2STR];
        char* e = luai_fixed2str(s, nvalue(value), precision);
        return e && out.append(s, e - s);
    }

    return false;
}

// Luwu: string.format, and the interpolated strings compiled to it, without a call frame. Only formats that can't raise
// are written here: literal text, `%%`, `%*`, and a plain `%s`, `%d` or `%.Nf` with an argument of the right type.
// So are only arguments that run no Lua code: a value with __tostring falls back to the call, and a __tostring
// metamethod or an error still sees string.format's frame.
static int luauF_format(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams < 1 || nresults > 1 || !ttisstring(arg0) || luaC_needsGC(L))
        return -1;

    const char* p = svalue(arg0);
    const char* formatEnd = p + tsvalue(arg0)->len;
    int nextArg = 0; // args[0] is the second parameter
    FastFormatBuffer out;

    while (p < formatEnd)
    {
        const char* percent = (const char*)memchr(p, '%', formatEnd - p);
        const char* literalEnd = percent ? percent : formatEnd;
        if (!out.append(p, literalEnd - p))
            return -1;
        if (!percent)
            break;

        p = percent + 1;
        if (p < formatEnd && *p == '%')
        {
            if (!out.append("%", 1))
                return -1;
            p++;
            continue;
        }

        // the item's option and precision: `%*`, `%s`, `%d` or `%.Nf`, with nothing else in between
        int precision = -1;
        if (p + 2 < formatEnd && p[0] == '.' && p[1] >= '0' && p[1] <= '9')
        {
            precision = p[1] - '0';
            p += 2;
        }
        if (p >= formatEnd)
            return -1;
        char option = *p++;

        bool hasArg = nextArg < nparams - 1;
        if (!hasArg)
            return -1;
        const TValue* value = args + nextArg++;

        bool plainOption = (option == '*' || option == 's' || option == 'd') && precision < 0;
        bool fixed = option == 'f' && precision >= 0;
        if (!plainOption && !fixed)
            return -1;

        bool written = option == '*' ? appendPlainValue(out, value) : appendPlainItem(out, option, precision, value);
        if (!written)
            return -1;
    }

    setsvalue(L, res, luaS_newlstr(L, out.data, out.end - out.data));
    return 1;
}

static int luauF_class_isinstance(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams < 2 || nresults > 1)
        return -1;

    // Luwu Tags (rfcs/tags.md): a tag can be the value and the type
    bool tags = ttistag(arg0) || ttistag(args);
    if (tags && luaY_istype(args))
    {
        setbvalue(res, luaY_isinstance(arg0, args));
        return 1;
    }

    if (!ttisclass(args))
        return -1;

    setbvalue(res, ttisobject(arg0) && objectvalue(arg0)->lclass == classvalue(args));
    return 1;
}

// Luwu Traits (rfcs/classes/traits.md): class.of(value) -> the class of an object, and nil for any other value
// Luwu Integers (rfcs/integers.md): integer.mode(i), the Mode object of an integer
static int luauF_integermode(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisinteger(arg0))
    {
        if (Object* mode = L->global->integermodes[integermode(arg0)])
        {
            setobjectvalue(L, res, mode);
            return 1;
        }
    }

    return -1;
}

// Luwu Integers (rfcs/integers.md): bit counts of a 64-bit value; `countlz64` and `countrz64` of 0 are 64
static int countlz64(uint64_t bits)
{
#ifdef _MSC_VER
    unsigned long index;
    return _BitScanReverse64(&index, bits) ? 63 - int(index) : 64;
#else
    return bits == 0 ? 64 : __builtin_clzll(bits);
#endif
}

static int countrz64(uint64_t bits)
{
#ifdef _MSC_VER
    unsigned long index;
    return _BitScanForward64(&index, bits) ? int(index) : 64;
#else
    return bits == 0 ? 64 : __builtin_ctzll(bits);
#endif
}

static int popcount64(uint64_t bits)
{
    int count = 0;
    for (; bits != 0; bits &= bits - 1)
        count++;
    return count;
}

// Luwu Integers (rfcs/integers.md): the count an inline integer gives a shift, rotation or field, or -1 when it's negative
// or not an inline integer, which the library function raises for. A u64 count past INT64_MAX is still a count.
static int64_t integercount(const TValue* o)
{
    if (ttype(o) != LUA_TINTEGER)
        return -1;
    if (integermode(o) == IntegerMode_U64 && o->value.l < 0)
        return INT64_MAX;
    return o->value.l;
}

/**
 * Luwu Integers (rfcs/integers.md): `integer.band(a, b)` and the other bit functions, and the same methods of integers
 * (`a:band(b)`). This handles inline integers; a bigint, an error, or an `int` that grows past 64 bits takes the call.
 * A sized integer's bits within its width are `bits`; its value is them sign- or zero-extended (wrapIntegerToMode).
 */
template<int Bfid>
static int luauF_integerbits(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams < 1 || nresults > 1 || ttype(arg0) != LUA_TINTEGER)
        return -1;

    IntegerMode mode = integermode(arg0);
    int64_t value = arg0->value.l;
    int width = luaZ_modewidth(mode);
    bool sized = mode != IntegerMode_Dynamic;
    uint64_t mask = width == 64 || !sized ? UINT64_MAX : (uint64_t(1) << width) - 1;
    uint64_t bits = uint64_t(value) & mask;
    int64_t count = nparams >= 2 ? integercount(args) : 0;

    int64_t result = 0;
    switch (Bfid)
    {
    case LBF_INTEGER_BAND:
    case LBF_INTEGER_BOR:
    case LBF_INTEGER_BXOR:
    case LBF_INTEGER_BTEST:
    {
        // the extended values combine into the extended result
        result = value;
        for (int i = 1; i < nparams; i++)
        {
            const TValue* o = args + (i - 1);
            if (ttype(o) != LUA_TINTEGER || integermode(o) != mode)
                return -1;
            if (Bfid == LBF_INTEGER_BOR)
                result |= o->value.l;
            else if (Bfid == LBF_INTEGER_BXOR)
                result ^= o->value.l;
            else
                result &= o->value.l;
        }

        if (Bfid == LBF_INTEGER_BTEST)
        {
            setbvalue(res, result != 0);
            return 1;
        }
        break;
    }
    case LBF_INTEGER_BNOT:
        // with infinitely many sign bits, an `int`'s ~ is the int64 one
        result = wrapIntegerToMode(~value, mode);
        break;
    case LBF_INTEGER_LSHIFT:
        if (nparams < 2 || count < 0)
            return -1;
        if (sized)
        {
            result = count >= width ? 0 : wrapIntegerToMode(int64_t(uint64_t(value) << count), mode);
            break;
        }

        // an `int` that would grow past 64 bits takes the call, which makes a bigint
        result = count >= 63 ? 0 : int64_t(uint64_t(value) << count);
        if (count >= 63 || (result >> count) != value)
            return -1;
        break;
    case LBF_INTEGER_RSHIFT:
        if (nparams < 2 || count < 0)
            return -1;
        // a signed or dynamically-sized integer shifts arithmetically, and an unsigned one logically
        if (isUnsignedIntegerMode(mode))
            result = count >= width ? 0 : int64_t(bits >> count);
        else
            result = count >= (sized ? width : 64) ? (value < 0 ? -1 : 0) : value >> count;
        break;
    case LBF_INTEGER_LROTATE:
    case LBF_INTEGER_RROTATE:
    {
        if (!sized || nparams < 2 || count < 0)
            return -1;
        // the count's bits, since integercount caps a u64 count past INT64_MAX, which changes the remainder
        int left = int(uint64_t(args->value.l) % uint64_t(width));
        if (Bfid == LBF_INTEGER_RROTATE)
            left = (width - left) % width;
        uint64_t rotated = left == 0 ? bits : ((bits << left) | (bits >> (width - left))) & mask;
        result = wrapIntegerToMode(int64_t(rotated), mode);
        break;
    }
    case LBF_INTEGER_EXTRACT:
    {
        int64_t fieldwidth = nparams >= 3 ? integercount(args + 1) : 1;
        bool fits = nparams >= 2 && count >= 0 && fieldwidth >= 1 && count < width && fieldwidth <= width - count;
        if (!sized || !fits)
            return -1;
        uint64_t fieldmask = fieldwidth >= 64 ? UINT64_MAX : (uint64_t(1) << fieldwidth) - 1;
        result = wrapIntegerToMode(int64_t((bits >> count) & fieldmask), mode);
        break;
    }
    case LBF_INTEGER_COUNTLZ:
        if (!sized)
            return -1;
        result = countlz64(bits) - (64 - width);
        break;
    case LBF_INTEGER_COUNTRZ:
        // a sized zero counts its width, and a dynamically-sized one raises; a negative `int` counts like its absolute value
        if (bits == 0 && !sized)
            return -1;
        result = bits == 0 ? width : countrz64(bits);
        break;
    case LBF_INTEGER_POPCOUNT:
        if (!sized && value < 0)
            return -1;
        result = popcount64(bits);
        break;
    case LBF_INTEGER_BSWAP:
    {
        if (!sized)
            return -1;
        uint64_t swapped = 0;
        for (int byte = 0; byte < width / 8; byte++)
            swapped = (swapped << 8) | ((bits >> (byte * 8)) & 0xff);
        result = wrapIntegerToMode(int64_t(swapped), mode);
        break;
    }
    default:
        LUAU_ASSERT(!"not an integer bit builtin");
        return -1;
    }

    setintegersmi(res, result, mode);
    return 1;
}

// Luwu Integers (rfcs/integers.md): whether `value` is in the range of `mode`
static bool fitsintegermode(int64_t value, IntegerMode mode)
{
    bool negativeUnsigned = isUnsignedIntegerMode(mode) && value < 0;
    return wrapIntegerToMode(value, mode) == value && !negativeUnsigned;
}

// Luwu Integers (rfcs/integers.md): integer.cast(from, mode) for a whole number or an inline integer that fits the mode.
// Anything else (a string, a fraction, a bigint, a cast that raises) takes the call.
static int luauF_integercast(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams < 1 || nresults > 1)
        return -1;

    int mode = nparams >= 2 ? luaZ_modeof(L, args) : int(IntegerMode_Dynamic);
    if (mode < 0)
        return -1;

    if (ttisinteger(arg0) && integermode(arg0) == mode)
    {
        setobj2s(L, res, arg0);
        return 1;
    }

    // a u64 past INT64_MAX holds its bits, which read as a negative int64_t
    if (ttype(arg0) == LUA_TINTEGER)
    {
        int64_t value = arg0->value.l;
        bool pastInt64 = integermode(arg0) == IntegerMode_U64 && value < 0;
        if (pastInt64 || !fitsintegermode(value, IntegerMode(mode)))
            return -1;

        luaZ_setint(res, value, IntegerMode(mode));
        return 1;
    }

    if (!ttisnumber(arg0))
        return -1;

    // 2^63: a number inside it converts to int64_t exactly when it's whole, and NaN and the infinities never pass. A u64
    // past INT64_MAX takes the call.
    const double kTwoTo63 = 9223372036854775808.0;
    double n = nvalue(arg0);
    if (!(n >= -kTwoTo63 && n < kTwoTo63))
        return -1;

    int64_t value = int64_t(n);
    bool whole = double(value) == n;
    if (!whole || !fitsintegermode(value, IntegerMode(mode)))
        return -1;

    luaZ_setint(res, value, IntegerMode(mode));
    return 1;
}

static int luauF_class_of(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    // Luwu Tags (rfcs/tags.md): tags take the library's path (luaY_pushdeclaration)
    if (nparams >= 1 && nresults <= 1 && !ttistag(arg0))
    {
        if (ttisobject(arg0))
        {
            setclassvalue(L, res, objectvalue(arg0)->lclass);
        }
        else
        {
            setnilvalue(res);
        }
        return 1;
    }

    return -1;
}

// Luwu try expressions: a new object of the builtin class `classdef` in `res`, its members set from the arguments in
// order and nil past them. The caller has checked that the collector doesn't need a step.
static void buildnative(lua_State* L, StkId res, Class* classdef, TValue* arg0, StkId args, int nparams)
{
    // A new object is white, so storing into it needs no barrier
    Object* object = luaR_newobjectuninit(L, classdef);
    TValue* members = luaR_members(object);
    int count = int(object->numberofmembers);
    if (count >= 1 && nparams >= 1)
        setobj(L, &members[0], arg0);
    for (int i = 1; i < count && i < nparams; i++)
        setobj(L, &members[i], &args[i - 1]);
    for (int i = nparams; i < count; i++)
        setnilvalue(&members[i]);

    setobjectvalue(L, res, object);
}

// Luwu try expressions: builds a `Some`, `Ok` or `Err` the way its `__init` would, without a call frame. A member with
// no argument for it is nil. A call without arguments falls back to the constructor.
template<LuwuBuiltinClass Kind>
static int luauF_payloadconstruct(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    Class* classdef = L->global->builtinclasses[Kind];
    if (!classdef || nresults > 1 || nparams < 1)
        return -1;

    // Luwu Tags (rfcs/tags.md): `Some` and `Ok` make tags that hold the first argument
    int id = luaY_builtinid(L->global, Kind);
    if (id >= 0)
    {
        if (LUAU_LIKELY(!luaY_needsbox(ttype(arg0))))
            luaY_settagdirect(res, id, arg0);
        else
            luaY_settag(L, res, id, arg0);
        return 1;
    }

    if (luaC_needsGC(L))
        return -1; // we can't call luaC_checkGC so fall back to C implementation

    buildnative(L, res, classdef, arg0, args, nparams);
    return 1;
}

// Luwu bundles: `bundle.pack(...)` without a call frame. Past the bundle limit, or without the library, it falls back to
// the function, which raises.
static int luauF_bundlepack(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    bool opened = L->global->builtinclasses[LUWU_BUILTIN_BUNDLE0] != NULL;
    if (nresults > 1 || nparams > LUWU_BUNDLE_LIMIT || !opened || luaC_needsGC(L))
        return -1;

    // A new object is white, so storing into it needs no barrier
    Object* bundle = luaR_newbundleuninit(L, nparams, "bundle.pack");
    TValue* values = luaR_members(bundle);
    if (nparams >= 1)
        setobj(L, &values[0], arg0);
    for (int i = 1; i < nparams; i++)
        setobj(L, &values[i], &args[i - 1]);
    luaR_sealbundle(bundle);

    setobjectvalue(L, res, bundle);
    return 1;
}

// Luwu bundles: `bundle.unpack(b)` without a call frame. A range, or anything but a bundle, falls back to the function.
static int luauF_bundleunpack(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    int size = luaR_bundlesize(arg0);
    if (nparams != 1 || size < 0)
        return -1;

    int count = nresults < 0 ? size : nresults;
    if (cast_int(L->stack_last - res) < count)
        return -1;

    // the values stay put while the results overwrite the arguments: they're on the heap
    const TValue* values = luaR_members(objectvalue(arg0));
    for (int i = 0; i < count; i++)
    {
        if (i < size)
        {
            setobj2s(L, res + i, &values[i]);
        }
        else
        {
            setnilvalue(res + i);
        }
    }
    expandstacklimit(L, res + count);
    return count;
}

// Luwu collections: a `Vec` or `VecDeque` method on any receiver (luaR_collectionfastcall)
template<int Bfid>
static int luauF_collectionmethod(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    return luaR_collectionfastcall(L, Bfid, res, arg0, nresults, args, nparams);
}

static int luauF_rawget(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 2 && nresults <= 1 && ttistable(arg0))
    {
        setobj2s(L, res, luaH_get(hvalue(arg0), args));
        return 1;
    }

    return -1;
}

static int luauF_rawset(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 3 && nresults <= 1 && ttistable(arg0))
    {
        const TValue* key = args;
        if (ttisnil(key))
            return -1;
        else if (ttisnumber(key) && luai_numisnan(nvalue(key)))
            return -1;
        else if (ttisvector(key) && luai_vecisnan(vvalue(key)))
            return -1;

        LuaTable* t = hvalue(arg0);
        if (t->readonly)
            return -1;

        setobj2s(L, res, arg0);
        setobj2t(L, luaH_set(L, t, args), args + 1);
        luaC_barriert(L, t, args + 1);
        return 1;
    }

    return -1;
}

static int luauF_tinsert(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams == 2 && nresults <= 0 && ttistable(arg0))
    {
        LuaTable* t = hvalue(arg0);
        if (t->readonly)
            return -1;

        int pos = luaH_getn(t) + 1;
        setobj2t(L, luaH_setnum(L, t, pos), args);
        luaC_barriert(L, t, args);
        return 0;
    }

    return -1;
}

static int luauF_tunpack(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults < 0 && ttistable(arg0))
    {
        LuaTable* t = hvalue(arg0);
        int n = -1;

        if (nparams == 1)
            n = luaH_getn(t);
        else if (nparams == 3 && ttisnumber(args) && ttisnumber(args + 1) && nvalue(args) == 1.0)
        {
            if (!numtoint(nvalue(args + 1), n))
                return -1;
        }

        if (n >= 0 && n <= t->sizearray && cast_int(L->stack_last - res) >= n && n + nparams <= LUAI_MAXCSTACK)
        {
            TValue* array = t->array;
            for (int i = 0; i < n; ++i)
                setobj2s(L, res + i, array + i);
            expandstacklimit(L, res + n);
            return n;
        }
    }

    return -1;
}

static int luauF_vector(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 2 && nresults <= 1 && ttisnumber(arg0) && ttisnumber(args))
    {
        LUA_VECTOR_TYPE x = LUA_VECTOR_TYPE(nvalue(arg0));
        LUA_VECTOR_TYPE y = LUA_VECTOR_TYPE(nvalue(args));
        LUA_VECTOR_TYPE z = LUA_VECTOR_TYPE(0.0);

        if (nparams >= 3)
        {
            if (!ttisnumber(args + 1))
                return -1;
            z = LUA_VECTOR_TYPE(nvalue(args + 1));
        }

#if LUA_VECTOR_SIZE == 4
        LUA_VECTOR_TYPE w = LUA_VECTOR_TYPE(0.0);
        if (nparams >= 4)
        {
            if (!ttisnumber(args + 2))
                return -1;
            w = LUA_VECTOR_TYPE(nvalue(args + 2));
        }
        setvvalue(L, res, x, y, z, w);
#else
        setvvalue(L, res, x, y, z, 0.0);
#endif

        return 1;
    }

    return -1;
}

static int luauF_countlz(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisnumber(arg0))
    {
        double a1 = nvalue(arg0);

        unsigned n;
        luai_num2unsigned(n, a1);

#ifdef _MSC_VER
        unsigned long rl;
        int r = _BitScanReverse(&rl, n) ? 31 - int(rl) : 32;
#else
        int r = n == 0 ? 32 : __builtin_clz(n);
#endif

        setnvalue(res, double(r));
        return 1;
    }

    return -1;
}

static int luauF_countrz(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisnumber(arg0))
    {
        double a1 = nvalue(arg0);

        unsigned n;
        luai_num2unsigned(n, a1);

#ifdef _MSC_VER
        unsigned long rl;
        int r = _BitScanForward(&rl, n) ? int(rl) : 32;
#else
        int r = n == 0 ? 32 : __builtin_ctz(n);
#endif

        setnvalue(res, double(r));
        return 1;
    }

    return -1;
}

static int luauF_select(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams == 1 && nresults == 1)
    {
        int n = cast_int(L->base - L->ci->func) - (FFlag::LuauCIProto ? L->ci->p : clvalue(L->ci->func)->l.p)->numparams - 1;

        if (ttisnumber(arg0))
        {
            int i;
            if (!numtoint(nvalue(arg0), i))
                return -1;

            // i >= 1 && i <= n
            if (unsigned(i) - 1 < unsigned(n))
            {
                setobj2s(L, res, L->base - n + (i - 1));
                return 1;
            }
            // note: for now we don't handle negative case (wrap around) and defer to fallback
        }
        else if (ttisstring(arg0) && *svalue(arg0) == '#')
        {
            setnvalue(res, double(n));
            return 1;
        }
    }

    return -1;
}

static int luauF_rawlen(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1)
    {
        if (ttistable(arg0))
        {
            LuaTable* h = hvalue(arg0);
            setnvalue(res, double(luaH_getn(h)));
            return 1;
        }
        else if (ttisstring(arg0))
        {
            TString* ts = tsvalue(arg0);
            setnvalue(res, double(ts->len));
            return 1;
        }
    }

    return -1;
}

static int luauF_extractk(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    // args is known to contain a number constant with packed in-range f/w
    if (nparams >= 2 && nresults <= 1 && ttisnumber(arg0))
    {
        double a1 = nvalue(arg0);
        double a2 = nvalue(args);

        unsigned n;
        luai_num2unsigned(n, a1);
        int fw = int(a2);

        int f = fw & 31;
        int w1 = fw >> 5;

        uint32_t m = ~(0xfffffffeu << w1);
        uint32_t r = (n >> f) & m;

        setnvalue(res, double(r));
        return 1;
    }

    return -1;
}

static int luauF_getmetatable(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1)
    {
        LuaTable* mt = NULL;
        if (ttistable(arg0))
            mt = hvalue(arg0)->metatable;
        else if (ttisuserdata(arg0))
            mt = uvalue(arg0)->metatable;
        else if (ttisobject(arg0) || ttisclass(arg0))
            // Luwu Classes (rfcs/classes): never exposed, see lua_getmetatable; upstream reads the type's global metatable
            mt = NULL;
        else
            mt = L->global->mt[ttype(arg0)];

        const TValue* mtv = mt ? luaH_getstr(mt, L->global->tmname[TM_METATABLE]) : luaO_nilobject;
        if (!ttisnil(mtv))
        {
            setobj2s(L, res, mtv);
            return 1;
        }

        if (mt)
        {
            sethvalue(L, res, mt);
            return 1;
        }
        else
        {
            setnilvalue(res);
            return 1;
        }
    }

    return -1;
}

static int luauF_setmetatable(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    // note: setmetatable(_, nil) is rare so we use fallback for it to optimize the fast path
    if (nparams >= 2 && nresults <= 1 && ttistable(arg0) && ttistable(args))
    {
        LuaTable* t = hvalue(arg0);
        if (t->readonly || t->metatable != NULL)
            return -1; // note: overwriting non-null metatable is very rare but it requires __metatable check

        LuaTable* mt = hvalue(args);
        t->metatable = mt;
        luaC_objbarrier(L, t, mt);

        sethvalue(L, res, t);
        return 1;
    }

    return -1;
}

static int luauF_tonumber(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams == 1 && nresults <= 1)
    {
        double num;

        if (ttisnumber(arg0))
        {
            setnvalue(res, nvalue(arg0));
            return 1;
        }
        else if (ttisstring(arg0) && luaO_str2d(svalue(arg0), &num))
        {
            setnvalue(res, num);
            return 1;
        }
        // Luwu Integers (rfcs/integers.md): an integer converts only when a number holds it exactly
        else if (ttisinteger(arg0) && luaZ_tonumber(arg0, &num))
        {
            setnvalue(res, num);
            return 1;
        }
        else
        {
            setnilvalue(res);
            return 1;
        }
    }

    return -1;
}

static int luauF_tostring(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1)
    {
        switch (ttype(arg0))
        {
        case LUA_TNIL:
        {
            TString* s = L->global->ttname[LUA_TNIL];
            setsvalue(L, res, s);
            return 1;
        }
        case LUA_TSYMNONE:
        {
            TString* s = luaS_newliteral(L, "None");
            setsvalue(L, res, s);
            return 1;
        }
        case LUA_TBOOLEAN:
        {
            TString* s = bvalue(arg0) ? luaS_newliteral(L, "true") : luaS_newliteral(L, "false");
            setsvalue(L, res, s);
            return 1;
        }
        case LUA_TNUMBER:
        {
            if (luaC_needsGC(L))
                return -1; // we can't call luaC_checkGC so fall back to C implementation

            char s[LUAI_MAXNUM2STR];
            char* e = luai_num2str(s, nvalue(arg0));
            setsvalue(L, res, luaS_newlstr(L, s, e - s));
            return 1;
        }
        case LUA_TSTRING:
        {
            setsvalue(L, res, tsvalue(arg0));
            return 1;
        }
        case LUA_TINTEGER:
        {
            if (luaC_needsGC(L))
                return -1; // we can't call luaC_checkGC so fall back to C implementation

            // Luwu Integers (rfcs/integers.md): an inline integer of any mode; a bigint takes the C implementation
            char s[LUAI_MAXINT2STR];
            char* e = luaZ_formatinline(arg0, s);
            setsvalue(L, res, luaS_newlstr(L, s, e - s));
            return 1;
        }
        }

        // fall back to generic C implementation
    }

    return -1;
}

static int luauF_byteswap(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisnumber(arg0))
    {
        double a1 = nvalue(arg0);
        unsigned n;
        luai_num2unsigned(n, a1);

        n = (n << 24) | ((n << 8) & 0xff0000) | ((n >> 8) & 0xff00) | (n >> 24);

        setnvalue(res, double(n));
        return 1;
    }

    return -1;
}

// because offset is limited to an integer, a single 64bit comparison can be used and will not overflow
#define checkoutofbounds(offset, len, accessize) (uint64_t(unsigned(offset)) + (accessize - 1) >= uint64_t(len))

template<typename T>
static int luauF_readinteger(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
#if !defined(LUAU_BIG_ENDIAN)
    if (nparams >= 2 && nresults <= 1 && ttisbuffer(arg0) && ttisnumber(args))
    {
        // NaN and anything outside int's range can't be a valid offset, and converting it with luai_num2int is
        // undefined behavior; such an offset is never in-bounds anyway
        double offsetd = nvalue(args);
        if (!(offsetd >= -2147483648.0 && offsetd < 2147483648.0))
            return -1;

        int offset;
        luai_num2int(offset, offsetd);
        if (checkoutofbounds(offset, bufvalue(arg0)->len, sizeof(T)))
            return -1;

        T val;
        memcpy(&val, (char*)bufvalue(arg0)->data + unsigned(offset), sizeof(T));
        setnvalue(res, double(val));
        return 1;
    }
#endif

    return -1;
}

template<typename T>
static int luauF_writeinteger(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
#if !defined(LUAU_BIG_ENDIAN)
    if (nparams >= 3 && nresults <= 0 && ttisbuffer(arg0) && ttisnumber(args) && ttisnumber(args + 1) && bufvalue(arg0)->mode != LUA_BHOST_IMMUTABLE)
    {
        // NaN and anything outside int's range can't be a valid offset, and converting it with luai_num2int is
        // undefined behavior; such an offset is never in-bounds anyway
        double offsetd = nvalue(args);
        if (!(offsetd >= -2147483648.0 && offsetd < 2147483648.0))
            return -1;

        int offset;
        luai_num2int(offset, offsetd);
        if (checkoutofbounds(offset, bufvalue(arg0)->len, sizeof(T)))
            return -1;

        unsigned value;
        double incoming = nvalue(args + 1);
        luai_num2unsigned(value, incoming);

        T val = T(value);
        memcpy((char*)bufvalue(arg0)->data + unsigned(offset), &val, sizeof(T));
        return 0;
    }
#endif

    return -1;
}

template<typename T>
static int luauF_readfp(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
#if !defined(LUAU_BIG_ENDIAN)
    if (nparams >= 2 && nresults <= 1 && ttisbuffer(arg0) && ttisnumber(args))
    {
        // NaN and anything outside int's range can't be a valid offset, and converting it with luai_num2int is
        // undefined behavior; such an offset is never in-bounds anyway
        double offsetd = nvalue(args);
        if (!(offsetd >= -2147483648.0 && offsetd < 2147483648.0))
            return -1;

        int offset;
        luai_num2int(offset, offsetd);
        if (checkoutofbounds(offset, bufvalue(arg0)->len, sizeof(T)))
            return -1;

        T val;
#ifdef _MSC_VER
        // avoid memcpy path on MSVC because it results in integer stack copy + floating-point ops on stack
        val = *(T*)((char*)bufvalue(arg0)->data + unsigned(offset));
#else
        memcpy(&val, (char*)bufvalue(arg0)->data + unsigned(offset), sizeof(T));
#endif
        setnvalue(res, double(val));
        return 1;
    }
#endif

    return -1;
}

template<typename T>
static int luauF_writefp(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
#if !defined(LUAU_BIG_ENDIAN)
    if (nparams >= 3 && nresults <= 0 && ttisbuffer(arg0) && ttisnumber(args) && ttisnumber(args + 1) && bufvalue(arg0)->mode != LUA_BHOST_IMMUTABLE)
    {
        // NaN and anything outside int's range can't be a valid offset, and converting it with luai_num2int is
        // undefined behavior; such an offset is never in-bounds anyway
        double offsetd = nvalue(args);
        if (!(offsetd >= -2147483648.0 && offsetd < 2147483648.0))
            return -1;

        int offset;
        luai_num2int(offset, offsetd);
        if (checkoutofbounds(offset, bufvalue(arg0)->len, sizeof(T)))
            return -1;

        T val = T(nvalue(args + 1));
#ifdef _MSC_VER
        // avoid memcpy path on MSVC because it results in integer stack copy + floating-point ops on stack
        *(T*)((char*)bufvalue(arg0)->data + unsigned(offset)) = val;
#else
        memcpy((char*)bufvalue(arg0)->data + unsigned(offset), &val, sizeof(T));
#endif
        return 0;
    }
#endif

    return -1;
}

static int luauF_vectormagnitude(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisvector(arg0))
    {
        const LUA_VECTOR_TYPE* v = vvalue(arg0);

#if LUA_VECTOR_SIZE == 4
        setnvalue(res, luai_sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2] + v[3] * v[3]));
#else
        setnvalue(res, luai_sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]));
#endif

        return 1;
    }

    return -1;
}

static int luauF_vectornormalize(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisvector(arg0))
    {
        const LUA_VECTOR_TYPE* v = vvalue(arg0);

#if LUA_VECTOR_SIZE == 4
        LUA_VECTOR_TYPE invSqrt = LUA_VECTOR_TYPE(1.0) / luai_sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2] + v[3] * v[3]);

        setvvalue(L, res, v[0] * invSqrt, v[1] * invSqrt, v[2] * invSqrt, v[3] * invSqrt);
#else
        LUA_VECTOR_TYPE invSqrt = LUA_VECTOR_TYPE(1.0) / luai_sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);

        setvvalue(L, res, v[0] * invSqrt, v[1] * invSqrt, v[2] * invSqrt, 0.0);
#endif

        return 1;
    }

    return -1;
}

static int luauF_vectorcross(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 2 && nresults <= 1 && ttisvector(arg0) && ttisvector(args))
    {
        const LUA_VECTOR_TYPE* a = vvalue(arg0);
        const LUA_VECTOR_TYPE* b = vvalue(args);

        // same for 3- and 4- wide vectors
        setvvalue(L, res, a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0], 0.0);
        return 1;
    }

    return -1;
}

static int luauF_vectordot(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 2 && nresults <= 1 && ttisvector(arg0) && ttisvector(args))
    {
        const LUA_VECTOR_TYPE* a = vvalue(arg0);
        const LUA_VECTOR_TYPE* b = vvalue(args);

#if LUA_VECTOR_SIZE == 4
        setnvalue(res, a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]);
#else
        setnvalue(res, a[0] * b[0] + a[1] * b[1] + a[2] * b[2]);
#endif

        return 1;
    }

    return -1;
}

static int luauF_vectorfloor(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisvector(arg0))
    {
        const LUA_VECTOR_TYPE* v = vvalue(arg0);

#if LUA_VECTOR_SIZE == 4
        setvvalue(L, res, luai_floor(v[0]), luai_floor(v[1]), luai_floor(v[2]), luai_floor(v[3]));
#else
        setvvalue(L, res, luai_floor(v[0]), luai_floor(v[1]), luai_floor(v[2]), 0.0);
#endif

        return 1;
    }

    return -1;
}

static int luauF_vectorceil(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisvector(arg0))
    {
        const LUA_VECTOR_TYPE* v = vvalue(arg0);

#if LUA_VECTOR_SIZE == 4
        setvvalue(L, res, luai_ceil(v[0]), luai_ceil(v[1]), luai_ceil(v[2]), luai_ceil(v[3]));
#else
        setvvalue(L, res, luai_ceil(v[0]), luai_ceil(v[1]), luai_ceil(v[2]), 0.0);
#endif

        return 1;
    }

    return -1;
}

static int luauF_vectorabs(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisvector(arg0))
    {
        const LUA_VECTOR_TYPE* v = vvalue(arg0);

#if LUA_VECTOR_SIZE == 4
        setvvalue(L, res, luai_fabs(v[0]), luai_fabs(v[1]), luai_fabs(v[2]), luai_fabs(v[3]));
#else
        setvvalue(L, res, luai_fabs(v[0]), luai_fabs(v[1]), luai_fabs(v[2]), 0.0);
#endif

        return 1;
    }

    return -1;
}

static int luauF_vectorsign(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisvector(arg0))
    {
        const LUA_VECTOR_TYPE* v = vvalue(arg0);

#if LUA_VECTOR_SIZE == 4
        setvvalue(L, res, luai_sign(v[0]), luai_sign(v[1]), luai_sign(v[2]), luai_sign(v[3]));
#else
        setvvalue(L, res, luai_sign(v[0]), luai_sign(v[1]), luai_sign(v[2]), 0.0);
#endif

        return 1;
    }

    return -1;
}

static int luauF_vectorclamp(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 3 && nresults <= 1 && ttisvector(arg0) && ttisvector(args) && ttisvector(args + 1))
    {
        const LUA_VECTOR_TYPE* v = vvalue(arg0);
        const LUA_VECTOR_TYPE* min = vvalue(args);
        const LUA_VECTOR_TYPE* max = vvalue(args + 1);

        if (min[0] <= max[0] && min[1] <= max[1] && min[2] <= max[2])
        {
#if LUA_VECTOR_SIZE == 4
            setvvalue(
                L,
                res,
                luai_clamp(v[0], min[0], max[0]),
                luai_clamp(v[1], min[1], max[1]),
                luai_clamp(v[2], min[2], max[2]),
                luai_clamp(v[3], min[3], max[3])
            );
#else
            setvvalue(L, res, luai_clamp(v[0], min[0], max[0]), luai_clamp(v[1], min[1], max[1]), luai_clamp(v[2], min[2], max[2]), 0.0);
#endif

            return 1;
        }
    }

    return -1;
}

static int luauF_vectormin(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 2 && nresults <= 1 && ttisvector(arg0) && ttisvector(args))
    {
        const LUA_VECTOR_TYPE* a = vvalue(arg0);
        const LUA_VECTOR_TYPE* b = vvalue(args);

        LUA_VECTOR_TYPE result[4];

        result[0] = (b[0] < a[0]) ? b[0] : a[0];
        result[1] = (b[1] < a[1]) ? b[1] : a[1];
        result[2] = (b[2] < a[2]) ? b[2] : a[2];

#if LUA_VECTOR_SIZE == 4
        result[3] = (b[3] < a[3]) ? b[3] : a[3];
#else
        result[3] = 0.0;
#endif

        for (int i = 3; i <= nparams; ++i)
        {
            if (!ttisvector(args + (i - 2)))
                return -1;

            const LUA_VECTOR_TYPE* c = vvalue(args + (i - 2));

            result[0] = (c[0] < result[0]) ? c[0] : result[0];
            result[1] = (c[1] < result[1]) ? c[1] : result[1];
            result[2] = (c[2] < result[2]) ? c[2] : result[2];
#if LUA_VECTOR_SIZE == 4
            result[3] = (c[3] < result[3]) ? c[3] : result[3];
#endif
        }

        setvvalue(L, res, result[0], result[1], result[2], result[3]);
        return 1;
    }

    return -1;
}

static int luauF_vectormax(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 2 && nresults <= 1 && ttisvector(arg0) && ttisvector(args))
    {
        const LUA_VECTOR_TYPE* a = vvalue(arg0);
        const LUA_VECTOR_TYPE* b = vvalue(args);

        LUA_VECTOR_TYPE result[4];

        result[0] = (b[0] > a[0]) ? b[0] : a[0];
        result[1] = (b[1] > a[1]) ? b[1] : a[1];
        result[2] = (b[2] > a[2]) ? b[2] : a[2];

#if LUA_VECTOR_SIZE == 4
        result[3] = (b[3] > a[3]) ? b[3] : a[3];
#else
        result[3] = 0.0;
#endif

        for (int i = 3; i <= nparams; ++i)
        {
            if (!ttisvector(args + (i - 2)))
                return -1;

            const LUA_VECTOR_TYPE* c = vvalue(args + (i - 2));

            result[0] = (c[0] > result[0]) ? c[0] : result[0];
            result[1] = (c[1] > result[1]) ? c[1] : result[1];
            result[2] = (c[2] > result[2]) ? c[2] : result[2];
#if LUA_VECTOR_SIZE == 4
            result[3] = (c[3] > result[3]) ? c[3] : result[3];
#endif
        }

        setvvalue(L, res, result[0], result[1], result[2], result[3]);
        return 1;
    }

    return -1;
}

static int luauF_vectorlerp(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 3 && nresults <= 1 && ttisvector(arg0) && ttisvector(args) && ttisnumber(args + 1))
    {
        const LUA_VECTOR_TYPE* a = vvalue(arg0);
        const LUA_VECTOR_TYPE* b = vvalue(args);
        const LUA_VECTOR_TYPE t = LUA_VECTOR_TYPE(nvalue(args + 1));

#if LUA_VECTOR_SIZE == 4
        setvvalue(L, res, luai_lerp(a[0], b[0], t), luai_lerp(a[1], b[1], t), luai_lerp(a[2], b[2], t), luai_lerp(a[3], b[3], t));
#else
        setvvalue(L, res, luai_lerp(a[0], b[0], t), luai_lerp(a[1], b[1], t), luai_lerp(a[2], b[2], t), 0.0);
#endif

        return 1;
    }

    return -1;
}

static int luauF_lerp(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 3 && nresults <= 1 && ttisnumber(arg0) && ttisnumber(args) && ttisnumber(args + 1))
    {
        double a = nvalue(arg0);
        double b = nvalue(args);
        double t = nvalue(args + 1);

        double r = (t == 1.0) ? b : a + (b - a) * t;

        setnvalue(res, r);
        return 1;
    }

    return -1;
}

static int luauF_isnan(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisnumber(arg0))
    {
        double x = nvalue(arg0);

        setbvalue(res, isnan(x));
        return 1;
    }

    return -1;
}

static int luauF_isinf(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisnumber(arg0))
    {
        double x = nvalue(arg0);

        setbvalue(res, isinf(x));
        return 1;
    }

    return -1;
}

static int luauF_isfinite(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisnumber(arg0))
    {
        double x = nvalue(arg0);

        setbvalue(res, isfinite(x));
        return 1;
    }

    return -1;
}

static int luauF_bufferisfrozen(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisbuffer(arg0))
    {
        setbvalue(res, bufvalue(arg0)->mode == LUA_BHOST_IMMUTABLE);
        return 1;
    }

    return -1;
}

// Luwu String Extensions (rfcs/string-extensions.md): string.startswith, string.endswith and string.contains. A needle
// that isn't a string (the library coerces numbers) falls back to the library function. So does the flag being off,
// which leaves those functions nil.
static int stringNeedleTest(
    lua_State* L,
    StkId res,
    TValue* arg0,
    int nresults,
    StkId args,
    int nparams,
    NeedleTest test
)
{
    if (!FFlag::LuwuStringExtensions || nparams < 2 || nresults > 1 || !ttisstring(arg0))
        return -1;

    for (int i = 0; i < nparams - 1; i++)
    {
        if (!ttisstring(args + i))
            return -1;
    }

    const TString* s = tsvalue(arg0);
    for (int i = 0; i < nparams - 1; i++)
    {
        const TString* needle = tsvalue(args + i);
        if (test(getstr(s), s->len, getstr(needle), needle->len))
        {
            setbvalue(res, true);
            return 1;
        }
    }

    setbvalue(res, false);
    return 1;
}

static int luauF_startswith(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    return stringNeedleTest(L, res, arg0, nresults, args, nparams, luaS_startswith);
}

static int luauF_endswith(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    return stringNeedleTest(L, res, arg0, nresults, args, nparams, luaS_endswith);
}

static int luauF_contains(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    return stringNeedleTest(L, res, arg0, nresults, args, nparams, luaS_contains);
}

static int luauF_missing(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    return -1;
}

#ifdef LUAU_TARGET_SSE41
template<int Rounding>
LUAU_TARGET_SSE41 inline double roundsd_sse41(double v)
{
    __m128d av = _mm_set_sd(v);
    __m128d rv = _mm_round_sd(av, av, Rounding | _MM_FROUND_NO_EXC);
    return _mm_cvtsd_f64(rv);
}

LUAU_TARGET_SSE41 static int luauF_floor_sse41(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisnumber(arg0))
    {
        double a1 = nvalue(arg0);
        setnvalue(res, roundsd_sse41<_MM_FROUND_TO_NEG_INF>(a1));
        return 1;
    }

    return -1;
}

LUAU_TARGET_SSE41 static int luauF_ceil_sse41(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisnumber(arg0))
    {
        double a1 = nvalue(arg0);
        setnvalue(res, roundsd_sse41<_MM_FROUND_TO_POS_INF>(a1));
        return 1;
    }

    return -1;
}

LUAU_TARGET_SSE41 static int luauF_round_sse41(lua_State* L, StkId res, TValue* arg0, int nresults, StkId args, int nparams)
{
    if (nparams >= 1 && nresults <= 1 && ttisnumber(arg0))
    {
        double a1 = nvalue(arg0);
        // roundsd only supports bankers rounding natively, so we need to emulate rounding by using truncation
        // offset is prevfloat(0.5), which is important so that we round prevfloat(0.5) to 0.
        const double offset = 0.49999999999999994;

        __m128d va1 = _mm_set_sd(a1);
        __m128d sign = _mm_and_pd(va1, _mm_set_sd(-0.0));
        __m128d off = _mm_or_pd(_mm_set_sd(offset), sign);
        __m128d sum = _mm_add_sd(va1, off);
        __m128d result = _mm_round_sd(sum, sum, _MM_FROUND_TO_ZERO | _MM_FROUND_NO_EXC);
        setnvalue(res, _mm_cvtsd_f64(result));
        return 1;
    }

    return -1;
}

static bool luau_hassse41()
{
    int cpuinfo[4] = {};
#ifdef _MSC_VER
    __cpuid(cpuinfo, 1);
#else
    __cpuid(1, cpuinfo[0], cpuinfo[1], cpuinfo[2], cpuinfo[3]);
#endif

    // We require SSE4.1 support for ROUNDSD
    // https://en.wikipedia.org/wiki/CPUID#EAX=1:_Processor_Info_and_Feature_Bits
    return (cpuinfo[2] & (1 << 19)) != 0;
}
#endif

const luau_FastFunction luauF_table[256] = {
    NULL,
    luauF_assert,

    luauF_abs,
    luauF_acos,
    luauF_asin,
    luauF_atan2,
    luauF_atan,

#ifdef LUAU_TARGET_SSE41
    luau_hassse41() ? luauF_ceil_sse41 : luauF_ceil,
#else
    luauF_ceil,
#endif

    luauF_cosh,
    luauF_cos,
    luauF_deg,
    luauF_exp,

#ifdef LUAU_TARGET_SSE41
    luau_hassse41() ? luauF_floor_sse41 : luauF_floor,
#else
    luauF_floor,
#endif

    luauF_fmod,
    luauF_frexp,
    luauF_ldexp,
    luauF_log10,
    luauF_log,
    luauF_max,
    luauF_min,
    luauF_modf,
    luauF_pow,
    luauF_rad,
    luauF_sinh,
    luauF_sin,
    luauF_sqrt,
    luauF_tanh,
    luauF_tan,

    luauF_arshift,
    luauF_band,
    luauF_bnot,
    luauF_bor,
    luauF_bxor,
    luauF_btest,
    luauF_extract,
    luauF_lrotate,
    luauF_lshift,
    luauF_replace,
    luauF_rrotate,
    luauF_rshift,

    luauF_type,

    luauF_byte,
    luauF_char,
    luauF_len,

    luauF_typeof,

    luauF_sub,

    luauF_clamp,
    luauF_sign,

#ifdef LUAU_TARGET_SSE41
    luau_hassse41() ? luauF_round_sse41 : luauF_round,
#else
    luauF_round,
#endif

    luauF_rawset,
    luauF_rawget,
    luauF_rawequal,

    luauF_tinsert,
    luauF_tunpack,

    luauF_vector,

    luauF_countlz,
    luauF_countrz,

    luauF_select,

    luauF_rawlen,

    luauF_extractk,

    luauF_getmetatable,
    luauF_setmetatable,

    luauF_tonumber,
    luauF_tostring,

    luauF_byteswap,

    luauF_readinteger<int8_t>,
    luauF_readinteger<uint8_t>,
    luauF_writeinteger<uint8_t>,
    luauF_readinteger<int16_t>,
    luauF_readinteger<uint16_t>,
    luauF_writeinteger<uint16_t>,
    luauF_readinteger<int32_t>,
    luauF_readinteger<uint32_t>,
    luauF_writeinteger<uint32_t>,
    luauF_readfp<float>,
    luauF_writefp<float>,
    luauF_readfp<double>,
    luauF_writefp<double>,

    luauF_vectormagnitude,
    luauF_vectornormalize,
    luauF_vectorcross,
    luauF_vectordot,
    luauF_vectorfloor,
    luauF_vectorceil,
    luauF_vectorabs,
    luauF_vectorsign,
    luauF_vectorclamp,
    luauF_vectormin,
    luauF_vectormax,

    luauF_lerp,

    luauF_vectorlerp,

    luauF_isnan,
    luauF_isinf,
    luauF_isfinite,

    // Luwu Integers (rfcs/integers.md): upstream's integer builtins, never emitted (see LBF_BUFFER_ISFROZEN)
    luauF_missing, luauF_missing, luauF_missing, luauF_missing, luauF_missing, luauF_missing, luauF_missing, luauF_missing,
    luauF_missing, luauF_missing, luauF_missing, luauF_missing, luauF_missing, luauF_missing, luauF_missing, luauF_missing,
    luauF_missing, luauF_missing, luauF_missing, luauF_missing, luauF_missing, luauF_missing, luauF_missing, luauF_missing,
    luauF_missing, luauF_missing, luauF_missing, luauF_missing, luauF_missing, luauF_missing, luauF_missing, luauF_missing,
    luauF_missing, luauF_missing, luauF_missing, luauF_missing, luauF_missing, luauF_missing, luauF_missing,

    luauF_bufferisfrozen,

    luauF_class_isinstance,

    luauF_class_of,

    luauF_startswith,
    luauF_endswith,
    luauF_contains,

    luauF_payloadconstruct<LUWU_BUILTIN_SOME>,
    luauF_payloadconstruct<LUWU_BUILTIN_OK>,
    luauF_payloadconstruct<LUWU_BUILTIN_ERR>,

    luauF_bundlepack,
    luauF_bundleunpack,

    // Luwu: string.format
    luauF_format,

    luauF_collectionmethod<LBF_VEC_PUSH>,
    luauF_collectionmethod<LBF_VEC_POP>,
    luauF_collectionmethod<LBF_COLLECTION_AT>,
    luauF_collectionmethod<LBF_COLLECTION_GET>,
    luauF_collectionmethod<LBF_COLLECTION_SET>,
    luauF_collectionmethod<LBF_VECDEQUE_PUSHBACK>,
    luauF_collectionmethod<LBF_VECDEQUE_PUSHFRONT>,
    luauF_collectionmethod<LBF_VECDEQUE_POPBACK>,
    luauF_collectionmethod<LBF_VECDEQUE_POPFRONT>,
    luauF_collectionmethod<LBF_COLLECTION_FRONT>,
    luauF_collectionmethod<LBF_COLLECTION_BACK>,

    luauF_integermode,
    luauF_integercast,

    luauF_integerbits<LBF_INTEGER_BAND>,
    luauF_integerbits<LBF_INTEGER_BOR>,
    luauF_integerbits<LBF_INTEGER_BXOR>,
    luauF_integerbits<LBF_INTEGER_BNOT>,
    luauF_integerbits<LBF_INTEGER_LSHIFT>,
    luauF_integerbits<LBF_INTEGER_RSHIFT>,
    luauF_integerbits<LBF_INTEGER_LROTATE>,
    luauF_integerbits<LBF_INTEGER_RROTATE>,
    luauF_integerbits<LBF_INTEGER_BTEST>,
    luauF_integerbits<LBF_INTEGER_EXTRACT>,
    luauF_integerbits<LBF_INTEGER_COUNTLZ>,
    luauF_integerbits<LBF_INTEGER_COUNTRZ>,
    luauF_integerbits<LBF_INTEGER_POPCOUNT>,
    luauF_integerbits<LBF_INTEGER_BSWAP>,

// When adding builtins, add them above this line; what follows is 64 "dummy" entries with luauF_missing fallback.
// This is important so that older versions of the runtime that don't support newer builtins automatically fall back via luauF_missing.
// Given the builtin addition velocity this should always provide a larger compatibility window than bytecode versions suggest.
#define MISSING8 luauF_missing, luauF_missing, luauF_missing, luauF_missing, luauF_missing, luauF_missing, luauF_missing, luauF_missing

    MISSING8,
    MISSING8,
    MISSING8,
    MISSING8,
    MISSING8,
    MISSING8,
    MISSING8,
    MISSING8,

#undef MISSING8
};
