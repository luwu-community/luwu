// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/Common.h"
#include "Luau/Type.h"
#include "lua.h"
#include "lapix.h"
#include "lstate.h"
#include "lgc.h"
#include "lobject.h"
#include "lstate.h"
#include "lclass.h"
#include "lgc.h"
#include "ldo.h"
#include "ldebug.h"
#include "lualib.h"
#include "luacode.h"
#include "luacodegen.h"
#include "luaruntimeinliner.h"
#include "luwuserialization.h"
#include "luaast.h"

#include "Luau/BuiltinDefinitions.h"
#include "Luau/DenseHash.h"
#include "Luau/ModuleResolver.h"
#include "Luau/TypeInfer.h"
#include "Luau/BytecodeBuilder.h"
#include "Luau/BytecodeUtils.h"
#include "Luau/Frontend.h"
#include "Luau/Compiler.h"
#include "Luau/Parser.h"
#include "Luau/CodeGen.h"
#include "Luau/BytecodeSummary.h"
#include "Luau/Unicode.h"
#include "Luau/StringHash.h"

#include "doctest.h"
#include "ScopedFlags.h"
#include "ConformanceIrHooks.h"
#include "Luau/FileUtils.h"
#include "../Compiler/src/Facts.h"

#include <cstdlib>
#include <fstream>
#include <sstream>
#include <chrono>
#include <functional>
#include <algorithm>
#include <set>
#include <tuple>
#include <thread>
#include <string>
#include <unordered_map>
#include <cmath>
#include <limits>
#include <vector>
#include <math.h>

#ifndef __has_feature
#define __has_feature(x) 0
#endif

#if __has_feature(address_sanitizer) || defined(__SANITIZE_ADDRESS__) || defined(LUAU_ENABLE_ASAN)
#include <sanitizer/asan_interface.h>
#define LUWU_TESTS_HAVE_ASAN 1
#else
#define LUWU_TESTS_HAVE_ASAN 0
#endif

#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#define getCwd _getcwd
#else
#include <unistd.h>
#include <sys/wait.h>
#define getCwd getcwd
#endif

extern bool verbose;
extern bool codegen;
extern bool runtimeInlining;
extern int optimizationLevel;

// internal functions, declared in lgc.h - not exposed via lua.h
void luaC_validate(lua_State* L);

#if LUA_VECTOR_SIZE == 4
#define lua_pushvector3(L, x, y, z) lua_pushvector(L, x, y, z, 0.0)
#else
#define lua_pushvector3(L, x, y, z) lua_pushvector(L, x, y, z)
#endif

LUAU_FASTFLAG(DebugLuwuLuauClassCompat)
LUAU_FASTFLAG(LuauCodegenDseRestoreHints)
LUAU_FASTFLAG(DebugLuauAbortingChecks)
LUAU_FASTFLAG(LuwuFastStringHash)
LUAU_FASTFLAG(LuauBytecodeFold)
LUAU_FASTFLAG(LuauBytecodeSlotAlloc)
LUAU_FASTFLAG(LuauCIProto)
LUAU_FASTFLAG(DebugLuwuEncourageInline)
LUAU_FASTINT(LuauInlineHitsThreshold)
LUAU_FASTINT(LuauCompileInlineDepth)
LUAU_FASTFLAG(LuauPromoteProto)
LUAU_FASTINT(CodegenHeuristicsInstructionLimit)
LUAU_FASTFLAG(DebugLuwuIntegers)
LUAU_FASTFLAG(DebugLuwuTags)
LUAU_FASTFLAG(DebugLuwuClassesInFunctions)
LUAU_FASTFLAG(LuwuManagedReferences2)
LUAU_FASTFLAG(LuauIntegerType2)
LUAU_FASTFLAG(DebugLuauForceOldSolver)
LUAU_FASTFLAG(LuauCodegenBufferInteger)
LUAU_FASTFLAG(LuwuClasses)
LUAU_FASTFLAG(LuwuTraits)
LUAU_FASTFLAG(LuwuIfLocal)
LUAU_FASTFLAG(LuwuDoExpr)
LUAU_FASTFLAG(LuwuTableComprehensions)
LUAU_FASTFLAG(DebugLuwuPoperators)
LUAU_FASTFLAG(LuwuTableFunctionFields)
LUAU_FASTFLAG(DebugLuwuMatchExpressions)
LUAU_FASTFLAG(LuauAllowGlobalDeclarationToBeCalledClass)
LUAU_FASTFLAG(LuwuAttributesEverywhere)
LUAU_FASTFLAG(LuwuDestructuring)
LUAU_FASTFLAG(LuwuStringFormatFastcall)
LUAU_FASTFLAG(DebugLuwuNamelessFields)
LUAU_FASTFLAG(DebugLuwuCompilerTrustsTypeAnnotations)
LUAU_FASTFLAG(LuauExportValueSyntax)
LUAU_FASTFLAG(LuwuExportedClassIsNilWorkaround)
LUAU_FASTFLAG(LuwuTableDiscard)
LUAU_FASTFLAG(LuwuStringExtensions)
LUAU_FASTFLAG(DebugLuwuUnicodeText)
LUAU_FASTFLAG(LuauUdataMetatablePinned)
LUAU_FASTFLAG(LuauGcTraceUdata)
LUAU_FASTFLAG(DebugLuwuFinalBindings)
LUAU_FASTFLAG(LuwuDefaultArguments)
LUAU_FASTFLAG(LuwuNonePrimitive)
LUAU_FASTFLAG(DebugLuwuBuiltinClasses)
LUAU_FASTFLAG(DebugLuwuTryExpressions)
LUAU_FASTFLAG(DebugLuwuSerialization)
LUAU_FASTFLAG(LuwuGenericNominals)
LUAU_FASTFLAG(DebugLuwuAstLibrary)
LUAU_FASTFLAG(DebugLuwuBundles)
LUAU_FASTFLAG(DebugLuwuOkOperators)
LUAU_FASTFLAG(LuwuDeclareStatements)
LUAU_FASTFLAG(LuwuBufferIsFrozen)
LUAU_FASTFLAG(DebugLuwuBufferComparison)
LUAU_FASTFLAG(DebugLuwuBufferBatched)
LUAU_FASTFLAG(LuwuMathExtensions)
LUAU_FASTFLAG(LuauDirectFieldGet)
LUAU_FASTFLAG(LuwuPcallMulti)
LUAU_FASTFLAG(DebugLuwuNestedDeclarations)
LUAU_FASTFLAG(DebugLuwuRuntimeTypesLibrary)
LUAU_FASTFLAG(LuauCIProto)
LUAU_FASTFLAG(LuauPromoteProto)
LUAU_FASTFLAG(LuwuNoFenv)
LUAU_FASTFLAG(DebugLuwuProperTailCalls)

#ifndef LUAU_CONFORMANCE_SOURCE_DIR
// Walks up from the current directory looking for the Client folder,
// replicating the logic from base unittest library.
static std::string findConformanceSourceDir()
{
    char cwd[4096];
    if (!getCwd(cwd, sizeof(cwd)))
        return {};

    std::string dir = cwd;
    for (int i = 0; i < 20; ++i)
    {
        struct stat st;
        if (stat((dir + "/Client/content").c_str(), &st) == 0 && (st.st_mode & S_IFDIR))
            return dir + "/Client/Luau/tests/conformance";

        size_t pos = dir.find_last_of("\\/");
        if (pos == std::string::npos || pos == 0)
            break;
        dir.erase(pos);
    }
    return {};
}
#endif

static luwu_CompileOptions defaultOptions()
{
    luwu_CompileOptions copts = {};
    copts.optimizationLevel = optimizationLevel;
    copts.debugLevel = 1;
    copts.typeInfoLevel = 1;
    copts.vectorPrecision = LUA_VECTOR_DOUBLE;

    return copts;
}

// Runtime inlining only runs in code compiled at -O2. Tests of it also set LuauCompileInlineDepth to 0, so that the compiler leaves the
// calls for it to inline.
static luwu_CompileOptions runtimeInliningOptions()
{
    luwu_CompileOptions copts = defaultOptions();
    copts.optimizationLevel = 2;
    return copts;
}

static Luau::CodeGen::CompilationOptions defaultCodegenOptions()
{
    Luau::CodeGen::CompilationOptions opts = {};
    opts.flags = Luau::CodeGen::CodeGen_ColdFunctions;
    return opts;
}

static int lua_collectgarbage(lua_State* L)
{
    static const char* const opts[] = {"stop", "restart", "collect", "count", "isrunning", "step", "setgoal", "setstepmul", "setstepsize", nullptr};
    static const int optsnum[] = {
        LUA_GCSTOP, LUA_GCRESTART, LUA_GCCOLLECT, LUA_GCCOUNT, LUA_GCISRUNNING, LUA_GCSTEP, LUA_GCSETGOAL, LUA_GCSETSTEPMUL, LUA_GCSETSTEPSIZE
    };

    int o = luaL_checkoption(L, 1, "collect", opts);
    int ex = luaL_optinteger(L, 2, 0);
    int res = lua_gc(L, optsnum[o], ex);
    switch (optsnum[o])
    {
    case LUA_GCSTEP:
    case LUA_GCISRUNNING:
    {
        lua_pushboolean(L, res);
        return 1;
    }
    default:
    {
        lua_pushnumber(L, res);
        return 1;
    }
    }
}

static int lua_loadstring(lua_State* L)
{
    size_t l = 0;
    const char* s = luaL_checklstring(L, 1, &l);
    const char* chunkname = luaL_optstring(L, 2, s);

    lua_setsafeenv(L, LUA_ENVIRONINDEX, false);

    size_t bytecodeSize = 0;
    char* bytecode = luwu_compile(s, l, nullptr, &bytecodeSize);
    int result = luau_load(L, chunkname, bytecode, bytecodeSize, 0);
    free(bytecode);

    if (result == 0)
        return 1;

    lua_pushnil(L);
    lua_insert(L, -2); // put before error message
    return 2;          // return nil plus error message
}

static int lua_vector_dot(lua_State* L)
{
    const LUA_VECTOR_TYPE* a = luaL_checkvector(L, 1);
    const LUA_VECTOR_TYPE* b = luaL_checkvector(L, 2);

    lua_pushnumber(L, a[0] * b[0] + a[1] * b[1] + a[2] * b[2]);
    return 1;
}

static int lua_vector_cross(lua_State* L)
{
    const LUA_VECTOR_TYPE* a = luaL_checkvector(L, 1);
    const LUA_VECTOR_TYPE* b = luaL_checkvector(L, 2);

#if LUA_VECTOR_SIZE == 4
    lua_pushvector(L, a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0], 0.0f);
#else
    lua_pushvector(L, a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]);
#endif

    return 1;
}

static int lua_vector_index(lua_State* L)
{
    const LUA_VECTOR_TYPE* v = luaL_checkvector(L, 1);
    const char* name = luaL_checkstring(L, 2);

    if (strcmp(name, "Magnitude") == 0)
    {
#if LUA_VECTOR_SIZE == 4
        lua_pushnumber(L, sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2] + v[3] * v[3]));
#else
        lua_pushnumber(L, sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]));
#endif
        return 1;
    }

    if (strcmp(name, "Unit") == 0)
    {
#if LUA_VECTOR_SIZE == 4
        float invSqrt = 1.0f / sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2] + v[3] * v[3]);

        lua_pushvector(L, v[0] * invSqrt, v[1] * invSqrt, v[2] * invSqrt, v[3] * invSqrt);
#else
        float invSqrt = 1.0f / sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);

        lua_pushvector(L, v[0] * invSqrt, v[1] * invSqrt, v[2] * invSqrt);
#endif
        return 1;
    }

    if (strcmp(name, "Dot") == 0)
    {
        lua_pushcfunction(L, lua_vector_dot, "Dot");
        return 1;
    }

    luaL_error(L, "%s is not a valid member of vector", name);
}

static int lua_vector_namecall(lua_State* L)
{
    if (const char* str = lua_namecallatom(L, nullptr))
    {
        if (strcmp(str, "Dot") == 0)
            return lua_vector_dot(L);

        if (strcmp(str, "Cross") == 0)
            return lua_vector_cross(L);
    }

    luaL_error(L, "%s is not a valid method of vector", luaL_checkstring(L, 1));
}

int lua_silence(lua_State* L)
{
    return 0;
}

using StateRef = std::unique_ptr<lua_State, void (*)(lua_State*)>;

static std::string conformanceSourceDir()
{
#ifdef LUAU_CONFORMANCE_SOURCE_DIR
    return LUAU_CONFORMANCE_SOURCE_DIR;
#else
    std::string path = findConformanceSourceDir();
    if (!path.empty())
        return path;
    if (const char* envDir = std::getenv("LUAU_CONFORMANCE_SOURCE_DIR"))
        return envDir;
    return "Client/Luau/tests/conformance";
#endif
}

// The path of a file in tests/conformance.
static std::string conformanceSourcePath(const char* name)
{
    return conformanceSourceDir() + "/" + name;
}

static StateRef runConformance(
    const char* name,
    void (*setup)(lua_State* L) = nullptr,
    bool (*yield)(lua_State* L) = nullptr,
    lua_State* initialLuaState = nullptr,
    luwu_CompileOptions* options = nullptr,
    bool skipCodegen = false,
    Luau::CodeGen::CompilationOptions* codegenOptions = nullptr
)
{
    std::string path = conformanceSourcePath(name);

    std::fstream stream(path, std::ios::in | std::ios::binary);
    INFO(path);
    if (!stream)
    {
        std::string message = "File " + path + " is not found. " +
                              "Make sure you run tests from the root or specify custom directory using LUAU_CONFORMANCE_SOURCE_DIR env variable";
        throw message;
    }

    std::string source(std::istreambuf_iterator<char>(stream), {});

    stream.close();

    ScopedFastFlag sff{FFlag::LuwuNoFenv, false};

    if (!initialLuaState)
        initialLuaState = luaL_newstate();
    StateRef globalState(initialLuaState, lua_close);
    lua_State* L = globalState.get();

    if (codegen && !skipCodegen && luau_codegen_supported())
        luau_codegen_create(L);

    if (!runtimeInlining)
        luwu_disable_runtime_inlining(L);

    if (codegen && !skipCodegen && luau_codegen_supported())
        Luau::CodeGen::setRuntimeCompilationOptions(L, codegenOptions ? *codegenOptions : defaultCodegenOptions());

    luaL_openlibs(L);

    // Register a few global functions for conformance tests
    std::vector<luaL_Reg> funcs = {
        {"collectgarbage", lua_collectgarbage},
        {"loadstring", lua_loadstring},
    };

    if (!verbose)
    {
        funcs.push_back({"print", lua_silence});
    }

    // "null" terminate the list of functions to register
    funcs.push_back({nullptr, nullptr});

    lua_pushvalue(L, LUA_GLOBALSINDEX);
    luaL_register(L, nullptr, funcs.data());
    lua_pop(L, 1);

    // In some configurations we have a larger C stack consumption which trips some conformance tests.
    // On Android, process memory limits are tight enough that deep-recursion stress tests cause OOM kills.
#if defined(LUAU_ENABLE_ASAN) || defined(_NOOPT) || defined(_DEBUG) || defined(__ANDROID__)
    lua_pushboolean(L, true);
    lua_setglobal(L, "limitedstack");
#endif

    lua_pushinteger(L, LUAI_MAXCSTACK);
    lua_setglobal(L, "maxcstack");

    // Extra test-specific setup
    if (setup)
        setup(L);

    // Protect core libraries and metatables from modification
    luaL_sandbox(L);

    // Create a new writable global table for current thread
    luaL_sandboxthread(L);

    // Lua conformance tests treat _G synonymously with getfenv(); for now cater to them
    lua_pushvalue(L, LUA_GLOBALSINDEX);
    lua_setfield(L, -1, "_G");

    std::string chunkname = "=" + std::string(name);

    // note: luau_compile supports nullptr options, but we need to customize our defaults to improve test coverage
    luwu_CompileOptions opts = options ? *options : defaultOptions();

    size_t bytecodeSize = 0;
    char* bytecode = luwu_compile(source.data(), source.size(), &opts, &bytecodeSize);
    int result = luau_load(L, chunkname.c_str(), bytecode, bytecodeSize, 0);
    free(bytecode);

    Luau::CodeGen::CompilationOptions nativeOpts = codegenOptions ? *codegenOptions : defaultCodegenOptions();

    if (result == 0 && codegen && !skipCodegen && luau_codegen_supported())
    {
        Luau::CodeGen::CompilationResult result = Luau::CodeGen::compile(L, -1, nativeOpts);

        CHECK(result.result == Luau::CodeGen::CodeGenCompilationResult::Success);

        if (result.hasErrors())
        {
            for (const Luau::CodeGen::ProtoCompilationFailure& protoFailure : result.protoFailures)
            {
                switch (protoFailure.result)
                {
                case Luau::CodeGen::CodeGenCompilationResult::Success:
                case Luau::CodeGen::CodeGenCompilationResult::NothingToCompile:
                case Luau::CodeGen::CodeGenCompilationResult::NotNativeModule:
                case Luau::CodeGen::CodeGenCompilationResult::CodeGenNotInitialized:
                case Luau::CodeGen::CodeGenCompilationResult::CodeGenAssemblerFinalizationFailure:
                case Luau::CodeGen::CodeGenCompilationResult::AllocationFailed:
                    // These cases cannot be the Proto failure reason
                    FAIL("Unexpected main code generation failure result");
                    break;

                case Luau::CodeGen::CodeGenCompilationResult::CodeGenOverflowInstructionLimit:
                    MESSAGE(
                        "Function '",
                        protoFailure.debugname.empty() ? "(anonymous)" : protoFailure.debugname,
                        "':",
                        protoFailure.line,
                        " exceeded total module instruction limit"
                    );
                    break;
                case Luau::CodeGen::CodeGenCompilationResult::CodeGenOverflowBlockLimit:
                    MESSAGE(
                        "Function '",
                        protoFailure.debugname.empty() ? "(anonymous)" : protoFailure.debugname,
                        "':",
                        protoFailure.line,
                        " exceeded function code block limit"
                    );
                    break;
                case Luau::CodeGen::CodeGenCompilationResult::CodeGenOverflowBlockInstructionLimit:
                    MESSAGE(
                        "Function '",
                        protoFailure.debugname.empty() ? "(anonymous)" : protoFailure.debugname,
                        "':",
                        protoFailure.line,
                        " exceeded single code block instruction limit"
                    );
                    break;
                case Luau::CodeGen::CodeGenCompilationResult::CodeGenLoweringFailure:
                    MESSAGE(
                        "Function '",
                        protoFailure.debugname.empty() ? "(anonymous)" : protoFailure.debugname,
                        "':",
                        protoFailure.line,
                        " encountered an internal lowering failure"
                    );
                    break;
                case Luau::CodeGen::CodeGenCompilationResult::Count:
                    LUAU_ASSERT(false);
                }
            }
        }
    }

    // Extra test for lowering on both platforms with assembly generation
    if (result == 0 && luau_codegen_supported())
    {
        Luau::CodeGen::AssemblyOptions assemblyOptions;
        assemblyOptions.compilationOptions = nativeOpts;

        assemblyOptions.includeAssembly = true;
        assemblyOptions.includeIr = true;
        assemblyOptions.includeOutlinedCode = true;
        assemblyOptions.includeIrTypes = true;

        Luau::CodeGen::LoweringStats stats;
        stats.functionStatsFlags = Luau::CodeGen::FunctionStatsFlags::FunctionStats_Enable;

        assemblyOptions.target = Luau::CodeGen::AssemblyOptions::A64;
        std::string a64 = Luau::CodeGen::getAssembly(L, -1, assemblyOptions, &stats);
        CHECK(!a64.empty());

        CHECK(stats.regAllocErrors == 0);
        CHECK(stats.loweringErrors == 0);

        assemblyOptions.target = Luau::CodeGen::AssemblyOptions::X64_SystemV;
        std::string x64 = Luau::CodeGen::getAssembly(L, -1, assemblyOptions, &stats);
        CHECK(!x64.empty());

        CHECK(stats.regAllocErrors == 0);
        CHECK(stats.loweringErrors == 0);
    }

    int status = (result == 0) ? lua_resume(L, nullptr, 0) : LUA_ERRSYNTAX;

    while (yield && (status == LUA_YIELD || status == LUA_BREAK))
    {
        bool resumeError = yield(L);

        if (resumeError)
            status = lua_resumeerror(L, nullptr);
        else
            status = lua_resume(L, nullptr, 0);
    }

    luaC_validate(L);

    if (status == 0)
    {
        REQUIRE(lua_isstring(L, -1));
        CHECK(std::string(lua_tostring(L, -1)) == "OK");
        lua_pop(L, 1);
    }
    else
    {
        std::string error = (status == LUA_YIELD) ? "thread yielded unexpectedly" : lua_tostring(L, -1);
        error += "\nstacktrace:\n";
        error += lua_debugtrace(L);

        FAIL(error);
    }

    return globalState;
}

static unsigned reallocSizeLimit = 0;

static void* limitedRealloc(void* ud, void* ptr, size_t osize, size_t nsize)
{
    if (nsize == 0)
    {
        free(ptr);
        return nullptr;
    }
    else if (nsize > (reallocSizeLimit == 0 ? 8 * 1024 * 1024 : reallocSizeLimit))
    {
        // For testing purposes return null for large (or custom) allocations so we can generate errors related to memory allocation failures
        return nullptr;
    }
    else
    {
        return realloc(ptr, nsize);
    }
}

void setupVectorHelpers(lua_State* L)
{
#if LUA_VECTOR_SIZE == 4
    lua_pushvector(L, 0.0f, 0.0f, 0.0f, 0.0f);
#else
    lua_pushvector(L, 0.0f, 0.0f, 0.0f);
#endif
    luaL_newmetatable(L, "vector");

    lua_pushstring(L, "__index");
    lua_pushcfunction(L, lua_vector_index, nullptr);
    lua_settable(L, -3);

    lua_pushstring(L, "__namecall");
    lua_pushcfunction(L, lua_vector_namecall, nullptr);
    lua_settable(L, -3);

    lua_setreadonly(L, -1, true);
    lua_setmetatable(L, -2);
    lua_pop(L, 1);
}

Vec2* lua_vec2_push(lua_State* L)
{
    Vec2* data = (Vec2*)lua_newuserdatatagged(L, sizeof(Vec2), kTagVec2);

    lua_getuserdatametatable(L, kTagVec2);
    lua_setmetatable(L, -2);

    return data;
}

Vec2* lua_vec2_get(lua_State* L, int idx)
{
    return (Vec2*)luaL_checkudatatagged(L, idx, kTagVec2);
}

static int lua_vec2(lua_State* L)
{
    double x = luaL_checknumber(L, 1);
    double y = luaL_checknumber(L, 2);

    Vec2* data = lua_vec2_push(L);

    data->x = float(x);
    data->y = float(y);

    return 1;
}

static int lua_vec2_dot(lua_State* L, Vec2* self)
{
    Vec2* b = lua_vec2_get(L, 2);

    lua_pushnumber(L, self->x * b->x + self->y * b->y);
    return 1;
}

static int lua_vec2_min(lua_State* L, Vec2* self)
{
    Vec2* b = lua_vec2_get(L, 2);

    Vec2* data = lua_vec2_push(L);

    data->x = self->x < b->x ? self->x : b->x;
    data->y = self->y < b->y ? self->y : b->y;

    return 1;
}

static int lua_vec2_clone(lua_State* L, Vec2* self)
{
    Vec2* r = lua_vec2_push(L);
    r->x = self->x;
    r->y = self->y;
    return 1;
}

static int lua_vec2_reenter(lua_State* L, Vec2* self)
{
    lua_getglobal(L, "reenterCallback");
    REQUIRE(lua_isfunction(L, -1));
    lua_pcall(L, 0, 0, 0);

    lua_pushnumber(L, self->x + self->y);
    return 1;
}

static int lua_vec2_index(lua_State* L)
{
    Vec2* v = lua_vec2_get(L, 1);
    const char* name = luaL_checkstring(L, 2);

    if (strcmp(name, "X") == 0)
    {
        lua_pushnumber(L, v->x);
        return 1;
    }

    if (strcmp(name, "Y") == 0)
    {
        lua_pushnumber(L, v->y);
        return 1;
    }

    if (strcmp(name, "Magnitude") == 0)
    {
        lua_pushnumber(L, sqrtf(v->x * v->x + v->y * v->y));
        return 1;
    }

    if (strcmp(name, "Unit") == 0)
    {
        float invSqrt = 1.0f / sqrtf(v->x * v->x + v->y * v->y);

        Vec2* data = lua_vec2_push(L);

        data->x = v->x * invSqrt;
        data->y = v->y * invSqrt;
        return 1;
    }

    if (strcmp(name, "sizeof") == 0)
    {
        lua_pushnumber(L, sizeof(Vec2));
        return 1;
    }

    luaL_error(L, "%s is not a valid member of vector", name);
}

static int lua_vec2_newindex(lua_State* L)
{
    Vec2* v = lua_vec2_get(L, 1);
    const char* name = luaL_checkstring(L, 2);
    double value = luaL_checknumber(L, 3);

    if (strcmp(name, "X") == 0)
        v->x = float(value);
    else if (strcmp(name, "Y") == 0)
        v->y = float(value);
    else
        luaL_error(L, "%s is not a writable member of vec2", name);

    return 0;
}

static int lua_vec2_namecall(lua_State* L)
{
    if (const char* str = lua_namecallatom(L, nullptr))
    {
        Vec2* self = lua_vec2_get(L, 1);

        if (strcmp(str, "Dot") == 0)
            return lua_vec2_dot(L, self);

        if (strcmp(str, "Min") == 0)
            return lua_vec2_min(L, self);

        if (strcmp(str, "Clone") == 0)
            return lua_vec2_clone(L, self);

        if (strcmp(str, "Reenter") == 0)
            return lua_vec2_reenter(L, self);
    }

    luaL_error(L, "%s is not a valid method of vector", luaL_checkstring(L, 1));
}

Vertex* lua_vertex_push(lua_State* L)
{
    Vertex* data = (Vertex*)lua_newuserdatatagged(L, sizeof(Vertex), kTagVertex);

    lua_getuserdatametatable(L, kTagVertex);
    lua_setmetatable(L, -2);

    return data;
}

Vertex* lua_vertex_get(lua_State* L, int idx)
{
    // Intentionally not using `luaL_checkudatatagged` for coverage
    Vertex* a = (Vertex*)lua_touserdatatagged(L, idx, kTagVertex);

    if (a)
        return a;

    luaL_typeerror(L, idx, "vertex");
}

static int lua_vertex(lua_State* L)
{
    const LUA_VECTOR_TYPE* pos = luaL_checkvector(L, 1);
    const LUA_VECTOR_TYPE* normal = luaL_checkvector(L, 2);
    Vec2* uv = lua_vec2_get(L, 3);

    Vertex* data = lua_vertex_push(L);

    data->pos[0] = float(pos[0]);
    data->pos[1] = float(pos[1]);
    data->pos[2] = float(pos[2]);
    data->normal[0] = float(normal[0]);
    data->normal[1] = float(normal[1]);
    data->normal[2] = float(normal[2]);
    data->uv[0] = uv->x;
    data->uv[1] = uv->y;

    return 1;
}

static int lua_vertex_clone(lua_State* L, Vertex* self)
{
    Vertex* r = lua_vertex_push(L);
    *r = *self;
    return 1;
}

static int lua_vertex_index(lua_State* L)
{
    Vertex* v = lua_vertex_get(L, 1);
    const char* name = luaL_checkstring(L, 2);

    if (strcmp(name, "pos") == 0)
    {
        lua_pushvector3(L, v->pos[0], v->pos[1], v->pos[2]);
        return 1;
    }

    if (strcmp(name, "normal") == 0)
    {
        lua_pushvector3(L, v->normal[0], v->normal[1], v->normal[2]);
        return 1;
    }

    if (strcmp(name, "uv") == 0)
    {
        Vec2* uv = lua_vec2_push(L);
        uv->x = v->uv[0];
        uv->y = v->uv[1];
        return 1;
    }

    if (strcmp(name, "sizeof") == 0)
    {
        lua_pushnumber(L, sizeof(Vertex));
        return 1;
    }

    luaL_error(L, "%s is not a valid member of vertex", name);
}

static int lua_vertex_newindex(lua_State* L)
{
    Vertex* v = lua_vertex_get(L, 1);
    const char* name = luaL_checkstring(L, 2);

    if (strcmp(name, "pos") == 0)
    {
        const LUA_VECTOR_TYPE* pos = luaL_checkvector(L, 3);
        v->pos[0] = float(pos[0]);
        v->pos[1] = float(pos[1]);
        v->pos[2] = float(pos[2]);
    }
    else if (strcmp(name, "normal") == 0)
    {
        const LUA_VECTOR_TYPE* normal = luaL_checkvector(L, 3);
        v->normal[0] = float(normal[0]);
        v->normal[1] = float(normal[1]);
        v->normal[2] = float(normal[2]);
    }
    else if (strcmp(name, "uv") == 0)
    {
        Vec2* uv = lua_vec2_get(L, 3);
        v->uv[0] = uv->x;
        v->uv[1] = uv->y;
    }
    else
    {
        luaL_error(L, "%s is not a writable member of vertex", name);
    }

    return 0;
}

static int lua_vertex_namecall(lua_State* L)
{
    if (const char* str = lua_namecallatom(L, nullptr))
    {
        Vertex* self = lua_vertex_get(L, 1);

        if (strcmp(str, "Clone") == 0)
            return lua_vertex_clone(L, self);
    }

    luaL_error(L, "%s is not a valid method of vertex", luaL_checkstring(L, 1));
}

void setupUserdataHelpers(lua_State* L)
{
    // create metatable with all the metamethods
    if (FFlag::LuauUdataMetatablePinned)
        lua_newtable(L);
    else
        luaL_newmetatable(L, "vec2");

    lua_pushvalue(L, -1);
    lua_setuserdatametatable(L, kTagVec2);

    lua_pushliteral(L, "vec2");
    lua_setfield(L, -2, "__type");

    lua_pushcfunction(L, lua_vec2_index, nullptr);
    lua_setfield(L, -2, "__index");

    lua_pushcfunction(L, lua_vec2_newindex, nullptr);
    lua_setfield(L, -2, "__newindex");

    lua_pushcfunction(L, lua_vec2_namecall, nullptr);
    lua_setfield(L, -2, "__namecall");

    lua_pushcclosurek(
        L,
        [](lua_State* L)
        {
            Vec2* a = lua_vec2_get(L, 1);
            Vec2* b = lua_vec2_get(L, 2);
            Vec2* data = lua_vec2_push(L);

            data->x = a->x + b->x;
            data->y = a->y + b->y;

            return 1;
        },
        nullptr,
        0,
        nullptr
    );
    lua_setfield(L, -2, "__add");

    lua_pushcclosurek(
        L,
        [](lua_State* L)
        {
            Vec2* a = lua_vec2_get(L, 1);
            Vec2* b = lua_vec2_get(L, 2);
            Vec2* data = lua_vec2_push(L);

            data->x = a->x - b->x;
            data->y = a->y - b->y;

            return 1;
        },
        nullptr,
        0,
        nullptr
    );
    lua_setfield(L, -2, "__sub");

    lua_pushcclosurek(
        L,
        [](lua_State* L)
        {
            Vec2* a = lua_vec2_get(L, 1);
            Vec2* b = lua_vec2_get(L, 2);
            Vec2* data = lua_vec2_push(L);

            data->x = a->x * b->x;
            data->y = a->y * b->y;

            return 1;
        },
        nullptr,
        0,
        nullptr
    );
    lua_setfield(L, -2, "__mul");

    lua_pushcclosurek(
        L,
        [](lua_State* L)
        {
            Vec2* a = lua_vec2_get(L, 1);
            Vec2* b = lua_vec2_get(L, 2);
            Vec2* data = lua_vec2_push(L);

            data->x = a->x / b->x;
            data->y = a->y / b->y;

            return 1;
        },
        nullptr,
        0,
        nullptr
    );
    lua_setfield(L, -2, "__div");

    lua_pushcclosurek(
        L,
        [](lua_State* L)
        {
            Vec2* a = lua_vec2_get(L, 1);
            Vec2* data = lua_vec2_push(L);

            data->x = -a->x;
            data->y = -a->y;

            return 1;
        },
        nullptr,
        0,
        nullptr
    );
    lua_setfield(L, -2, "__unm");

    lua_setreadonly(L, -1, true);

    // ctor
    lua_pushcfunction(L, lua_vec2, "vec2");
    lua_setglobal(L, "vec2");

    lua_pop(L, 1);

    // register vertex as well
    if (FFlag::LuauUdataMetatablePinned)
        lua_newtable(L);
    else
        luaL_newmetatable(L, "vertex");

    lua_pushvalue(L, -1);
    lua_setuserdatametatable(L, kTagVertex);

    lua_pushcfunction(L, lua_vertex_index, nullptr);
    lua_setfield(L, -2, "__index");

    lua_pushcfunction(L, lua_vertex_newindex, nullptr);
    lua_setfield(L, -2, "__newindex");

    lua_pushcfunction(L, lua_vertex_namecall, nullptr);
    lua_setfield(L, -2, "__namecall");

    lua_setreadonly(L, -1, true);

    // ctor
    lua_pushcfunction(L, lua_vertex, "vertex");
    lua_setglobal(L, "vertex");

    lua_pop(L, 1);

    // check that metatables are correctly pinned
    lua_gc(L, LUA_GCCOLLECT, 0);
    luaC_validate(L);
}

enum class DirectSlot : uint16_t
{
    X = 1,
    Y,
    Magnitude,
    Unit,
    Dot,
    Min,
    Clone,
    Reenter,
    Pos,
    Normal,
    UV,
    Sizeof,
};

const std::unordered_map<std::string, DirectSlot> nameToDirectSlot = {
    {"X", DirectSlot::X},
    {"Y", DirectSlot::Y},
    {"Magnitude", DirectSlot::Magnitude},
    {"Unit", DirectSlot::Unit},
    {"Dot", DirectSlot::Dot},
    {"Min", DirectSlot::Min},
    {"Clone", DirectSlot::Clone},
    {"Reenter", DirectSlot::Reenter},
    {"pos", DirectSlot::Pos},
    {"normal", DirectSlot::Normal},
    {"uv", DirectSlot::UV},
    {"sizeof", DirectSlot::Sizeof}
};

static std::unordered_map<std::string, int16_t> nameToAtom = {};
static int16_t nextAtomId = 1;
static std::unordered_map<int16_t, DirectSlot> atomToDirectSlot;

static int16_t getOrCreateAtom(const std::string& name)
{
    if (auto it = nameToAtom.find(name); it != nameToAtom.end())
        return it->second;

    if (auto it = nameToDirectSlot.find(name); it != nameToDirectSlot.end())
    {
        nameToAtom[name] = nextAtomId;
        atomToDirectSlot[nextAtomId] = it->second;

        return nextAtomId++;
    }

    return -1;
}

static void updateDirectSlot(int atom, uint16_t* cachedslot)
{
    if (auto it = atomToDirectSlot.find(atom); it != atomToDirectSlot.end())
        *cachedslot = uint16_t(it->second);
}

static void vec2DirectIndex(lua_State* L, void* data, int atom, uint16_t* cachedslot, int utag)
{
    Vec2* self = (Vec2*)data;

    if (*cachedslot == 0)
        updateDirectSlot(atom, cachedslot);

    switch (DirectSlot(*cachedslot))
    {
    case DirectSlot::X:
        lua_pushnumber(L, self->x);
        break;
    case DirectSlot::Y:
        lua_pushnumber(L, self->y);
        break;
    case DirectSlot::Magnitude:
        lua_pushnumber(L, sqrtf(self->x * self->x + self->y * self->y));
        break;
    case DirectSlot::Unit:
    {
        float inv = 1.0f / sqrtf(self->x * self->x + self->y * self->y);
        Vec2* r = lua_vec2_push(L);
        r->x = self->x * inv;
        r->y = self->y * inv;
        break;
    }
    case DirectSlot::Sizeof:
        lua_pushnumber(L, sizeof(Vec2));
        break;
    default:
        luaL_error(L, "%s is not a valid member of vec2", luaL_checkstring(L, 2));
    }
}

static void vec2DirectNewindex(lua_State* L, void* data, int atom, uint16_t* cachedslot, int utag)
{
    Vec2* self = (Vec2*)data;

    if (*cachedslot == 0)
        updateDirectSlot(atom, cachedslot);

    switch (DirectSlot(*cachedslot))
    {
    case DirectSlot::X:
        self->x = float(luaL_checknumber(L, 3));
        break;
    case DirectSlot::Y:
        self->y = float(luaL_checknumber(L, 3));
        break;
    default:
        luaL_error(L, "%s is not a writable member of vec2", luaL_checkstring(L, 2));
    }
}

static int vec2DirectNamecall(lua_State* L, void* data, int atom, uint16_t* cachedslot, int utag)
{
    Vec2* self = (Vec2*)data;

    if (*cachedslot == 0)
        updateDirectSlot(atom, cachedslot);

    switch (DirectSlot(*cachedslot))
    {
    case DirectSlot::Dot:
        return lua_vec2_dot(L, self);
    case DirectSlot::Min:
        return lua_vec2_min(L, self);
    case DirectSlot::Clone:
        return lua_vec2_clone(L, self);
    case DirectSlot::Reenter:
        return lua_vec2_reenter(L, self);
    default:
        luaL_error(L, "%s is not a valid method of vec2", lua_namecallatom(L, nullptr));
    }
}

static void vertexDirectIndex(lua_State* L, void* data, int atom, uint16_t* cachedslot, int utag)
{
    Vertex* self = (Vertex*)data;

    if (*cachedslot == 0)
        updateDirectSlot(atom, cachedslot);

    switch (DirectSlot(*cachedslot))
    {
    case DirectSlot::Pos:
        lua_pushvector3(L, self->pos[0], self->pos[1], self->pos[2]);
        break;
    case DirectSlot::Normal:
        lua_pushvector3(L, self->normal[0], self->normal[1], self->normal[2]);
        break;
    case DirectSlot::UV:
    {
        Vec2* uv = lua_vec2_push(L);
        uv->x = self->uv[0];
        uv->y = self->uv[1];
        break;
    }
    case DirectSlot::Sizeof:
        lua_pushnumber(L, sizeof(Vertex));
        break;
    default:
        luaL_error(L, "%s is not a valid member of vertex", luaL_checkstring(L, 2));
    }
}

static void vertexDirectNewindex(lua_State* L, void* data, int atom, uint16_t* cachedslot, int utag)
{
    Vertex* self = (Vertex*)data;

    if (*cachedslot == 0)
        updateDirectSlot(atom, cachedslot);

    switch (DirectSlot(*cachedslot))
    {
    case DirectSlot::Pos:
    {
        const LUA_VECTOR_TYPE* pos = luaL_checkvector(L, 3);
        self->pos[0] = float(pos[0]);
        self->pos[1] = float(pos[1]);
        self->pos[2] = float(pos[2]);
        break;
    }
    case DirectSlot::Normal:
    {
        const LUA_VECTOR_TYPE* normal = luaL_checkvector(L, 3);
        self->normal[0] = float(normal[0]);
        self->normal[1] = float(normal[1]);
        self->normal[2] = float(normal[2]);
        break;
    }
    case DirectSlot::UV:
    {
        Vec2* uv = lua_vec2_get(L, 3);
        self->uv[0] = uv->x;
        self->uv[1] = uv->y;
        break;
    }
    default:
        luaL_error(L, "%s is not a writable member of vertex", luaL_checkstring(L, 2));
    }
}

static int vertexDirectNamecall(lua_State* L, void* data, int atom, uint16_t* cachedslot, int utag)
{
    Vertex* self = (Vertex*)data;

    if (*cachedslot == 0)
        updateDirectSlot(atom, cachedslot);

    switch (DirectSlot(*cachedslot))
    {
    case DirectSlot::Clone:
        return lua_vertex_clone(L, self);
    default:
        luaL_error(L, "%s is not a valid method of vertex", lua_namecallatom(L, nullptr));
    }
}

static void setupNativeHelpers(lua_State* L)
{
    extern int luaG_isnative(lua_State * L, int level);

    lua_pushcclosurek(
        L,
        [](lua_State* L) -> int
        {
            lua_pushboolean(L, luaG_isnative(L, 1));
            return 1;
        },
        "is_native",
        0,
        nullptr
    );
    lua_setglobal(L, "is_native");

    lua_pushcclosurek(
        L,
        [](lua_State* L) -> int
        {
            if (!codegen || !luau_codegen_supported())
                lua_pushboolean(L, 1);
            else
                lua_pushboolean(L, luaG_isnative(L, 1));

            return 1;
        },
        "is_native_if_supported",
        0,
        nullptr
    );
    lua_setglobal(L, "is_native_if_supported");
}

static std::vector<Luau::CodeGen::FunctionBytecodeSummary> analyzeFile(const char* source, const unsigned nestingLimit, const unsigned optLevel)
{
    Luau::BytecodeBuilder bcb;

    Luau::CompileOptions options;
    options.optimizationLevel = optLevel;
    options.debugLevel = 1;
    options.typeInfoLevel = 1;

    compileOrThrow(bcb, source, options);

    const std::string& bytecode = bcb.getBytecode();

    std::unique_ptr<lua_State, void (*)(lua_State*)> globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    int result = luau_load(L, "source", bytecode.data(), bytecode.size(), 0);
    REQUIRE(result == 0);

    return Luau::CodeGen::summarizeBytecode(L, -1, nestingLimit);
}

TEST_SUITE_BEGIN("Conformance");

TEST_CASE("CodegenSupported")
{
    if (codegen && !luau_codegen_supported())
        MESSAGE("Native code generation is not supported by the current configuration and will be disabled");
}

LUAU_FASTFLAG(LuwuComparisonChaining)

TEST_CASE("ComparisonChaining")
{
    ScopedFastFlag sff{FFlag::LuwuComparisonChaining, true};

    runConformance("comparisonchain.luwu");
}

TEST_CASE("Assert")
{
    runConformance("assert.luau");
}

TEST_CASE("Basic")
{
    runConformance("basic.luau");
}

TEST_CASE("Buffers")
{
    ScopedFastFlag debugBufferComparisonFlag{FFlag::DebugLuwuBufferComparison, true};

    runConformance(
        "buffers.luau",
        [](lua_State* L)
        {
            setupNativeHelpers(L);
        }
    );
}

// Luwu Batched Buffer Read/Write (rfcs/buffer-batched.md)
TEST_CASE("BufferBatched")
{
    ScopedFastFlag bufferBatched{FFlag::DebugLuwuBufferBatched, true};

    runConformance(
        "buffer_batched.luwu",
        [](lua_State* L)
        {
            setupNativeHelpers(L);
        }
    );
}

// the whole library addition disappears with the flag off, so an embedder that turns it off gets upstream shapes
TEST_CASE("BufferBatchedFlagDisabled")
{
    ScopedFastFlag bufferBatched{FFlag::DebugLuwuBufferBatched, false};

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    static const char* const kBatchedFunctions[] = {
        "unpacki8",
        "unpacku8",
        "unpacki16",
        "unpacku16",
        "unpacki32",
        "unpacku32",
        "unpackf32",
        "unpackf64",
        "packi8",
        "packu8",
        "packi16",
        "packu16",
        "packi32",
        "packu32",
        "packf32",
        "packf64",
    };

    lua_getglobal(L, "buffer");

    for (const char* name : kBatchedFunctions)
    {
        lua_getfield(L, -1, name);
        CHECK_MESSAGE(lua_isnil(L, -1), name);
        lua_pop(L, 1);
    }
}

TEST_CASE("Math")
{
    runConformance("math.luau");
}

TEST_CASE("MathExtensions")
{
    ScopedFastFlag mathExtensions{FFlag::LuwuMathExtensions, true};

    luwu_CompileOptions copts = defaultOptions();

    SUBCASE("O0")
    {
        copts.optimizationLevel = 0;
    }
    SUBCASE("O1")
    {
        copts.optimizationLevel = 1;
    }
    SUBCASE("O2")
    {
        copts.optimizationLevel = 2;
    }

    runConformance("math_extensions.luau", nullptr, nullptr, nullptr, &copts);
}

TEST_CASE("Tables")
{
    ScopedFastFlag tableDiscardFlag{FFlag::LuwuTableDiscard, true};
    reallocSizeLimit = 0;

    runConformance(
        "tables.luau",
        [](lua_State* L)
        {
            lua_pushcfunction(
                L,
                [](lua_State* L)
                {
                    if (lua_type(L, 1) == LUA_TNUMBER)
                    {
                        unsigned v = luaL_checkunsigned(L, 1);
                        lua_pushlightuserdata(L, reinterpret_cast<void*>(uintptr_t(v)));
                    }
                    else
                    {
                        const void* p = lua_topointer(L, 1);
                        LUAU_ASSERT(p); // we expect the test call to only pass GC values here
                        lua_pushlightuserdata(L, const_cast<void*>(p));
                    }
                    return 1;
                },
                "makelud"
            );
            lua_setglobal(L, "makelud");

            lua_pushcclosurek(
                L,
                [](lua_State* L)
                {
                    reallocSizeLimit = luaL_checkunsigned(L, 1);
                    return 0;
                },
                "setallocationlimit",
                0,
                nullptr
            );
            lua_setglobal(L, "setallocationlimit");
        },
        nullptr,
        lua_newstate(limitedRealloc, nullptr)
    );
}

TEST_CASE("TableDiscardFlagDisabled")
{
    ScopedFastFlag tableDiscardFlag{FFlag::LuwuTableDiscard, false};

    lua_State* L = luaL_newstate();
    luaL_openlibs(L);

    lua_getglobal(L, "table");
    lua_getfield(L, -1, "discard");
    CHECK(lua_isnil(L, -1));

    lua_close(L);
}

TEST_CASE("DebugBufferComparisonFlagDisabled")
{
    ScopedFastFlag debugBufferComparisonFlag{FFlag::DebugLuwuBufferComparison, false};

    lua_State* L = luaL_newstate();
    luaL_openlibs(L);

    lua_getglobal(L, "buffer");
    lua_getfield(L, -1, "order");
    CHECK(lua_isnil(L, -1));

    lua_getglobal(L, "buffer");
    lua_getfield(L, -1, "equals");
    CHECK(lua_isnil(L, -1));

    lua_close(L);
}

TEST_CASE("PatternMatch")
{
    runConformance("pm.luau");
}

TEST_CASE("Sort")
{
    runConformance("sort.luau");
}

TEST_CASE("Move")
{
    runConformance("move.luau");
}

// table.move over a huge range of a sparse table walks the keys it has. Looping over the range runs 2^31 steps in one C
// call, which interrupts can't stop.
TEST_CASE("MoveSparseRange" * doctest::timeout(4.0))
{
    const char* source = "local a = table.move({[1] = 'first', [2^31 - 2] = 'last'}, 1, 2^31 - 2, 2, {})\n"
                         "assert(a[2] == 'first' and a[2^31 - 1] == 'last')\n";

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    size_t bytecodeSize = 0;
    char* bytecode = luau_compile(source, strlen(source), nullptr, &bytecodeSize);
    int result = luau_load(L, "=MoveSparseRange", bytecode, bytecodeSize, 0);
    free(bytecode);
    REQUIRE(result == 0);

    CHECK(lua_pcall(L, 0, 0, 0) == LUA_OK);
}

TEST_CASE("Clear")
{
    runConformance("clear.luau");
}

TEST_CASE("Strings")
{
    runConformance("strings.luau");
}

TEST_CASE("StringExtensions")
{
    ScopedFastFlag stringExtensions{FFlag::LuwuStringExtensions, true};

    runConformance("string_extensions.luau");
}

TEST_CASE("UnicodeText")
{
    ScopedFastFlag unicodeText{FFlag::DebugLuwuUnicodeText, true};

    runConformance("unicode_text.luau");
}

TEST_CASE("UnicodeTextFlagDisabled")
{
    ScopedFastFlag unicodeText{FFlag::DebugLuwuUnicodeText, false};

    lua_State* L = luaL_newstate();
    luaL_openlibs(L);

    lua_getglobal(L, "string");
    for (const char* name : {"lowercase", "uppercase", "casefold", "encoding", "transcode", "textlen", "textsub"})
    {
        lua_getfield(L, -1, name);
        CHECK_MESSAGE(lua_isnil(L, -1), name);
        lua_pop(L, 1);
    }
    lua_pop(L, 1);

    lua_getglobal(L, "utf8");
    for (const char* name : {"graphemes", "normalize", "sub", "reverse", "unicodeversion"})
    {
        lua_getfield(L, -1, name);
        CHECK_MESSAGE(lua_isnil(L, -1), name);
        lua_pop(L, 1);
    }
    lua_pop(L, 1);

    lua_close(L);
}

// The fields of each line of a Unicode test file, without its comment. Lines with no fields are skipped.
static std::vector<std::vector<std::string>> readUnicodeTestFile(const char* name, char separator)
{
    std::string path = conformanceSourcePath(name);
    std::ifstream stream(path);
    INFO(path);
    REQUIRE(stream);

    std::vector<std::vector<std::string>> lines;
    std::string line;
    while (std::getline(stream, line))
    {
        line = line.substr(0, line.find('#'));
        bool blank = line.find_first_not_of(" \t\r") == std::string::npos;
        if (blank || line[0] == '@')
            continue;

        std::vector<std::string> fields;
        std::istringstream fieldStream(line);
        std::string field;
        while (std::getline(fieldStream, field, separator))
            fields.push_back(field);
        lines.push_back(fields);
    }
    return lines;
}

// UTF-8 text from space-separated hex codepoints, like `0044 0307`.
static std::string textFromCodepoints(const std::string& hex)
{
    std::istringstream stream(hex);
    std::string text;
    std::string codepoint;
    while (stream >> codepoint)
        Luau::Unicode::appendUtf8(text, int32_t(std::stoul(codepoint, nullptr, 16)));
    return text;
}

TEST_CASE("UnicodeGraphemeBreakTest")
{
    // each line is codepoints with ÷ (a boundary) or × (none) between them, like `÷ 0020 × 0308 ÷`
    for (const std::vector<std::string>& fields : readUnicodeTestFile("unicode/GraphemeBreakTest.txt", '\t'))
    {
        std::istringstream tokens(fields[0]);
        std::string token;
        std::string text;
        std::vector<size_t> expected;
        while (tokens >> token)
        {
            if (token == "\xC3\xB7" && !text.empty())
                expected.push_back(text.size());
            else if (token != "\xC3\xB7" && token != "\xC3\x97")
                Luau::Unicode::appendUtf8(text, int32_t(std::stoul(token, nullptr, 16)));
        }

        std::vector<size_t> boundaries;
        for (size_t pos = 0; pos < text.size();)
        {
            pos = Luau::Unicode::nextGraphemeBoundary(text.data(), text.size(), pos);
            boundaries.push_back(pos);
        }
        INFO(fields[0]);
        CHECK(boundaries == expected);
    }
}

TEST_CASE("UnicodeWordBreakTest")
{
    for (const std::vector<std::string>& fields : readUnicodeTestFile("unicode/WordBreakTest.txt", '\t'))
    {
        std::istringstream tokens(fields[0]);
        std::string token;
        std::string text;
        std::vector<size_t> expected;
        while (tokens >> token)
        {
            if (token == "\xC3\xB7" && !text.empty())
                expected.push_back(text.size());
            else if (token != "\xC3\xB7" && token != "\xC3\x97")
                Luau::Unicode::appendUtf8(text, int32_t(std::stoul(token, nullptr, 16)));
        }

        std::vector<size_t> boundaries;
        for (size_t pos = 0; pos < text.size();)
        {
            pos = Luau::Unicode::nextWordBoundary(text.data(), text.size(), pos);
            boundaries.push_back(pos);
        }
        INFO(fields[0]);
        CHECK(boundaries == expected);
    }
}

TEST_CASE("UnicodeWordLike")
{
    auto wordLike = [](const char* text)
    {
        return Luau::Unicode::isWordLike(text, strlen(text));
    };

    CHECK(wordLike("can't"));
    CHECK(wordLike("3.14"));
    CHECK(wordLike("\xE6\x97\xA5")); // 日
    CHECK(!wordLike(" "));
    CHECK(!wordLike(","));
    CHECK(!wordLike("\xF0\x9F\x90\xB1")); // 🐱
}

TEST_CASE("UnicodeNormalizationTest")
{
    using Luau::Unicode::NormalizationForm;

    auto normalize = [](const std::string& text, NormalizationForm form)
    {
        std::string result;
        Luau::Unicode::normalize(result, text.data(), text.size(), form);
        return result;
    };
    auto isNormalized = [](const std::string& text, NormalizationForm form)
    {
        return Luau::Unicode::isNormalized(text.data(), text.size(), form);
    };

    // each line is five columns c1;c2;c3;c4;c5 with the invariants listed at the top of NormalizationTest.txt
    for (const std::vector<std::string>& fields : readUnicodeTestFile("unicode/NormalizationTest.txt", ';'))
    {
        REQUIRE(fields.size() >= 5);
        std::string c[6];
        for (int i = 1; i <= 5; i++)
            c[i] = textFromCodepoints(fields[i - 1]);
        INFO(fields[0]);

        for (int i = 1; i <= 3; i++)
        {
            CHECK(normalize(c[i], NormalizationForm::Nfc) == c[2]);
            CHECK(normalize(c[i], NormalizationForm::Nfd) == c[3]);
        }
        for (int i = 4; i <= 5; i++)
        {
            CHECK(normalize(c[i], NormalizationForm::Nfc) == c[4]);
            CHECK(normalize(c[i], NormalizationForm::Nfd) == c[5]);
        }
        for (int i = 1; i <= 5; i++)
        {
            CHECK(normalize(c[i], NormalizationForm::Nfkc) == c[4]);
            CHECK(normalize(c[i], NormalizationForm::Nfkd) == c[5]);
        }

        CHECK(isNormalized(c[2], NormalizationForm::Nfc));
        CHECK(isNormalized(c[3], NormalizationForm::Nfd));
        CHECK(isNormalized(c[4], NormalizationForm::Nfkc));
        CHECK(isNormalized(c[5], NormalizationForm::Nfkd));
        if (c[1] != c[2])
            CHECK(!isNormalized(c[1], NormalizationForm::Nfc));
    }
}

TEST_CASE("StringExtensionsFlagDisabled")
{
    ScopedFastFlag stringExtensions{FFlag::LuwuStringExtensions, false};

    lua_State* L = luaL_newstate();
    luaL_openlibs(L);

    lua_getglobal(L, "string");
    for (const char* name : {"trim", "trimstart", "trimend", "cutstart", "cutend", "startswith", "endswith", "contains", "replace"})
    {
        lua_getfield(L, -1, name);
        CHECK_MESSAGE(lua_isnil(L, -1), name);
        lua_pop(L, 1);
    }
    lua_pop(L, 1);

    // split ignores a third argument, as upstream's does
    const char* source = "return #string.split('a,b,c', ',', 2)";
    size_t bytecodeSize = 0;
    char* bytecode = luwu_compile(source, strlen(source), nullptr, &bytecodeSize);
    REQUIRE(luau_load(L, "=split", bytecode, bytecodeSize, 0) == 0);
    free(bytecode);
    REQUIRE(lua_pcall(L, 0, 1, 0) == LUA_OK);
    CHECK(lua_tonumber(L, -1) == 3);
    lua_pop(L, 1);

    // bytecode compiled with the fastcalls still raises: string.startswith is nil, so the fastcall falls back to calling it
    std::string fastcallSource = "return string.startswith('abc', 'a')";
    char* fastcallBytecode = nullptr;
    {
        ScopedFastFlag compileWithExtensions{FFlag::LuwuStringExtensions, true};
        fastcallBytecode = luwu_compile(fastcallSource.data(), fastcallSource.size(), nullptr, &bytecodeSize);
    }
    REQUIRE(luau_load(L, "=fastcall", fastcallBytecode, bytecodeSize, 0) == 0);
    free(fastcallBytecode);
    CHECK(lua_pcall(L, 0, 1, 0) != LUA_OK);

    lua_close(L);
}

// Luwu: string.format prints a plain `%.Nf` and `%d` without snprintf. Its output has to match snprintf's for every
// value: halfway values, negatives that round to zero, values too large for the fast path, NaN and infinity.
TEST_CASE("StringFormatNumbersMatchSnprintf")
{
    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    auto luaFormat = [L](const char* format, double value) -> std::string
    {
        lua_getglobal(L, "string");
        lua_getfield(L, -1, "format");
        lua_pushstring(L, format);
        lua_pushnumber(L, value);
        lua_call(L, 2, 1);
        std::string result = lua_tostring(L, -1);
        lua_pop(L, 2);
        return result;
    };

    std::vector<double> values = {
        0.0, -0.0, 0.5, 1.5, 2.5, -2.5, 0.125, 0.375, 382.255, 1.005, -0.001, -0.004, 9.999, 99.995, 1023.99999,
        1e9, 1e10, 123456789.123, 1e-12, -1e-12, 3.0, 1e300, -1e300, std::numeric_limits<double>::infinity(),
        -std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN(),
    };
    uint64_t seed = 0x9E3779B97F4A7C15ull;
    for (int i = 0; i < 200000; i++)
    {
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        double unit = double(seed >> 11) / double(1ull << 53);
        double magnitude = std::pow(10.0, double(int(seed % 12)) - 4.0);
        double value = (unit - 0.5) * 2 * magnitude;
        // every eighth value is a multiple of 1/8, which ends on a tie at one or two decimals
        if (i % 8 == 0)
            value = std::floor(value * 8) / 8;
        values.push_back(value);
    }

    const char* formats[] = {"%.0f", "%.1f", "%.2f", "%.3f", "%.4f", "%.9f"};
    char expected[512];
    for (double value : values)
    {
        for (const char* format : formats)
        {
            snprintf(expected, sizeof(expected), format, value);
            REQUIRE_MESSAGE(luaFormat(format, value) == expected, format << " of " << value);
        }

        bool integral = std::isfinite(value) && std::fabs(value) < 9e18;
        if (integral)
        {
            snprintf(expected, sizeof(expected), "%lld", (long long)value);
            REQUIRE_MESSAGE(luaFormat("%d", value) == expected, "%d of " << value);
        }
    }
}

// Luwu: string.format and interpolated strings through the LBF_STRING_FORMAT fastcall give what the call gives, and
// anything the fastcall can't write exactly (a __tostring, an error, a long result) still runs the call
TEST_CASE("StringFormatFastcall")
{
    ScopedFastFlag stringFormatFastcall{FFlag::LuwuStringFormatFastcall, true};
    runConformance("string_format_fastcall.luau");
}

TEST_CASE("StringInterp")
{
    runConformance("stringinterp.luau");
}

TEST_CASE("VarArg")
{
    runConformance("vararg.luau");
}

TEST_CASE("Locals")
{
    runConformance("locals.luau");
}

TEST_CASE("Literals")
{
    runConformance("literals.luau");
}

TEST_CASE("Errors")
{
    runConformance("errors.luau");
}

TEST_CASE("Events")
{
    runConformance("events.luau");
}

TEST_CASE("Constructs")
{
    runConformance("constructs.luau");
}

TEST_CASE("Closure")
{
    runConformance("closure.luau");
}

TEST_CASE("Calls")
{
    runConformance("calls.luau");
}

TEST_CASE("Attrib")
{
    runConformance("attrib.luau");
}

// Exercises runtime inlining with constant folding
// Initially designed to catch pointer ASAN issues with TempTValueBacking
TEST_CASE("RuntimeInlining")
{
    // inlined code runs only with LuauCIProto and LuauPromoteProto on
    ScopedFastFlag luauCIProto{FFlag::LuauCIProto, true};
    ScopedFastFlag luauPromoteProto{FFlag::LuauPromoteProto, true};
    ScopedFastFlag luauBytecodeFold{FFlag::LuauBytecodeFold, true};
    ScopedFastFlag luauBytecodeSlotAlloc{FFlag::LuauBytecodeSlotAlloc, true};
    ScopedFastInt noCompilerInlining{FInt::LuauCompileInlineDepth, 0};
    luwu_CompileOptions copts = runtimeInliningOptions();

    bool wasEnabled = runtimeInlining;
    runtimeInlining = true;
    runConformance("runtime_inlining.luau", nullptr, nullptr, nullptr, &copts);
    runtimeInlining = wasEnabled;
}

TEST_CASE("RuntimeInliningNative")
{
    if (!luau_codegen_supported())
        return;

    ScopedFastFlag luauCIProto{FFlag::LuauCIProto, true};
    ScopedFastFlag luauPromoteProto{FFlag::LuauPromoteProto, true};
    ScopedFastFlag luauBytecodeFold{FFlag::LuauBytecodeFold, true};
    ScopedFastInt noCompilerInlining{FInt::LuauCompileInlineDepth, 0};
    luwu_CompileOptions copts = runtimeInliningOptions();

    Luau::CodeGen::CompilationOptions nativeOpts = defaultCodegenOptions();

    SUBCASE("NoIrHooks") {}
    SUBCASE("IrHooks")
    {
        nativeOpts.hooks.vectorNamecallBytecodeType = vectorNamecallBytecodeType;
        nativeOpts.hooks.vectorNamecall = vectorNamecall;
    }

    bool wasInlining = runtimeInlining;
    bool wasCodegen = codegen;
    runtimeInlining = true;
    codegen = true;

    runConformance(
        "runtime_inlining_native.luau",
        [](lua_State* L)
        {
            setupVectorHelpers(L);
            setupNativeHelpers(L);

            lua_pushcfunction(
                L,
                [](lua_State* L)
                {
                    const Proto* inlined = static_cast<const Closure*>(lua_topointer(L, 1))->l.p;
                    lua_pushboolean(L, inlined->deoptimized != nullptr && inlined->execdata != nullptr);
                    return 1;
                },
                "has_native_inlined_version"
            );
            lua_setglobal(L, "has_native_inlined_version");
        },
        nullptr,
        nullptr,
        &copts,
        false,
        &nativeOpts
    );

    runtimeInlining = wasInlining;
    codegen = wasCodegen;
}

static double runRuntimeInliningLongJump(const std::string& source)
{
    ScopedFastInt noCompilerInlining{FInt::LuauCompileInlineDepth, 0};
    bool wasEnabled = runtimeInlining;
    runtimeInlining = true;

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    luaL_openlibs(L);
    luaL_sandbox(L);
    luaL_sandboxthread(L);

    luwu_CompileOptions copts = runtimeInliningOptions();

    size_t bytecodeSize = 0;
    char* bytecode = luwu_compile(source.data(), source.size(), &copts, &bytecodeSize);
    int result = luau_load(L, "=RuntimeInliningLongJump", bytecode, bytecodeSize, 0);
    free(bytecode);

    runtimeInlining = wasEnabled;

    REQUIRE(result == 0);
    REQUIRE(lua_resume(L, nullptr, 0) == 0);
    return lua_tonumber(L, -1);
}

static std::string repeatLine(const char* line, int count)
{
    std::string result;
    for (int i = 0; i < count; i++)
        result += line;
    return result;
}

TEST_CASE("RuntimeInliningUpvalues")
{
    ScopedFastInt noCompilerInlining{FInt::LuauCompileInlineDepth, 0};
    luwu_CompileOptions copts = runtimeInliningOptions();
    ScopedFastFlag luauCIProto{FFlag::LuauCIProto, true};
    ScopedFastFlag luauPromoteProto{FFlag::LuauPromoteProto, true};

    bool wasInlining = runtimeInlining;
    bool wasCodegen = codegen;
    runtimeInlining = true;

    SUBCASE("Interpreted")
    {
        codegen = false;
    }
    SUBCASE("Native")
    {
        codegen = true;
    }

    runConformance(
        "runtime_inlining_upvalues.luau",
        [](lua_State* L)
        {
            lua_pushcfunction(
                L,
                [](lua_State* L)
                {
                    lua_pushboolean(L, static_cast<const Closure*>(lua_topointer(L, 1))->l.p->deoptimized != nullptr);
                    return 1;
                },
                "has_inlined_version"
            );
            lua_setglobal(L, "has_inlined_version");
        },
        nullptr,
        nullptr,
        &copts
    );

    runtimeInlining = wasInlining;
    codegen = wasCodegen;
}

static void setcatchbugs(lua_State* L);

// Adds two globals: has_inlined_version(f) tells whether calls in f were inlined. load_module(name, source) runs source as a separate module.
static void setupCallStackHelpers(lua_State* L)
{
    lua_pushcfunction(
        L,
        [](lua_State* L)
        {
            lua_pushboolean(L, static_cast<const Closure*>(lua_topointer(L, 1))->l.p->deoptimized != nullptr);
            return 1;
        },
        "has_inlined_version"
    );
    lua_setglobal(L, "has_inlined_version");

    lua_pushcfunction(
        L,
        [](lua_State* L)
        {
            std::string name = std::string("=") + luaL_checkstring(L, 1);
            const char* source = luaL_checkstring(L, 2);

            size_t bytecodeSize = 0;
            luwu_CompileOptions options = runtimeInliningOptions();
            char* bytecode = luwu_compile(source, strlen(source), &options, &bytecodeSize);
            int result = luau_load(L, name.c_str(), bytecode, bytecodeSize, 0);
            free(bytecode);
            REQUIRE(result == 0);

            if (codegen && luau_codegen_supported())
                luau_codegen_compile(L, -1);

            lua_call(L, 0, 1);
            return 1;
        },
        "load_module"
    );
    lua_setglobal(L, "load_module");
}

TEST_CASE("RuntimeInliningCallStack")
{
    ScopedFastFlag luauCIProto{FFlag::LuauCIProto, true};
    ScopedFastFlag luauPromoteProto{FFlag::LuauPromoteProto, true};

    bool wasInlining = runtimeInlining;
    bool wasCodegen = codegen;
    runtimeInlining = true;

    SUBCASE("Interpreted")
    {
        codegen = false;
    }
    SUBCASE("Native")
    {
        codegen = true;
    }

    ScopedFastInt noCompilerInlining{FInt::LuauCompileInlineDepth, 0};
    luwu_CompileOptions copts = runtimeInliningOptions();

    runConformance("runtime_inlining_call_stack.luau", setupCallStackHelpers, nullptr, nullptr, &copts);

    runtimeInlining = wasInlining;
    codegen = wasCodegen;
}

TEST_CASE("RuntimeInliningTryTraceback")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuauCIProto, true},
        {FFlag::LuauPromoteProto, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
    };

    bool wasInlining = runtimeInlining;
    bool wasCodegen = codegen;
    runtimeInlining = true;

    SUBCASE("Interpreted")
    {
        codegen = false;
    }
    SUBCASE("Native")
    {
        codegen = true;
    }

    ScopedFastInt noCompilerInlining{FInt::LuauCompileInlineDepth, 0};
    luwu_CompileOptions copts = runtimeInliningOptions();

    auto setup = [](lua_State* L)
    {
        setupCallStackHelpers(L);
        setcatchbugs(L);
    };
    runConformance("runtime_inlining_try.luwu", setup, nullptr, nullptr, &copts);

    runtimeInlining = wasInlining;
    codegen = wasCodegen;
}

TEST_CASE("RuntimeInliningNames")
{
    bool optimize = false;
    bool useCodegen = false;

    SUBCASE("Interpreted") {}
    SUBCASE("InterpretedOptimized")
    {
        optimize = true;
    }
    SUBCASE("Native")
    {
        useCodegen = true;
    }
    SUBCASE("NativeOptimized")
    {
        optimize = true;
        useCodegen = true;
    }

    // both passes can move a local to another register or remove the instruction that wrote it
    ScopedFastFlag sffs[] = {
        {FFlag::LuauCIProto, true},
        {FFlag::LuauPromoteProto, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuauBytecodeFold, optimize},
        {FFlag::LuauBytecodeSlotAlloc, optimize},
    };

    bool wasInlining = runtimeInlining;
    bool wasCodegen = codegen;
    runtimeInlining = true;
    codegen = useCodegen;

    luwu_CompileOptions copts = runtimeInliningOptions();
    runConformance("runtime_inlining_names.luwu", setupCallStackHelpers, nullptr, nullptr, &copts);

    runtimeInlining = wasInlining;
    codegen = wasCodegen;
}

// Compiles `source`, whose main chunk returns a function f(x), and tells whether calls in f were inlined after `calls` calls of f(1).
static bool isInlinedAfter(const std::string& source, int calls, int level = 2)
{
    ScopedFastInt noCompilerInlining{FInt::LuauCompileInlineDepth, 0};
    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);
    luaL_sandbox(L);
    luaL_sandboxthread(L);

    size_t bytecodeSize = 0;
    luwu_CompileOptions options = defaultOptions();
    options.optimizationLevel = level;
    char* bytecode = luwu_compile(source.data(), source.size(), &options, &bytecodeSize);
    int result = luau_load(L, "=RuntimeInliningEncouraged", bytecode, bytecodeSize, 0);
    free(bytecode);
    REQUIRE_MESSAGE(result == 0, lua_tostring(L, -1));
    REQUIRE(lua_pcall(L, 0, 1, 0) == LUA_OK);

    const Proto* caller = static_cast<const Closure*>(lua_topointer(L, -1))->l.p;
    double first = 0;
    for (int i = 0; i < calls; i++)
    {
        lua_pushvalue(L, -1);
        lua_pushnumber(L, 1);
        REQUIRE(lua_pcall(L, 1, 1, 0) == LUA_OK);
        if (i == 0)
            first = lua_tonumber(L, -1);
        CHECK(lua_tonumber(L, -1) == first);
        lua_pop(L, 1);
    }

    return caller->optimized != nullptr;
}

// Counts the bytes in use and fails the allocation that brings failAfter to zero.
struct FailingAllocator
{
    size_t liveBytes = 0;
    int failAfter = 0;
    bool failed = false;

    static void* reallocate(void* ud, void* ptr, size_t osize, size_t nsize)
    {
        FailingAllocator& self = *static_cast<FailingAllocator*>(ud);

        if (nsize > osize && self.failAfter > 0 && --self.failAfter == 0)
        {
            self.failed = true;
            return nullptr;
        }

        self.liveBytes = self.liveBytes - osize + nsize;

        if (nsize == 0)
        {
            free(ptr);
            return nullptr;
        }

        return realloc(ptr, nsize);
    }
};

TEST_CASE("RuntimeInliningOutOfMemory")
{
    ScopedFastFlag luauCIProto{FFlag::LuauCIProto, true};
    ScopedFastFlag luauPromoteProto{FFlag::LuauPromoteProto, true};
    ScopedFastInt hitsThreshold{FInt::LuauInlineHitsThreshold, 32};
    ScopedFastInt noCompilerInlining{FInt::LuauCompileInlineDepth, 0};

    // the caller is long so that each array of its inlined copy is a separate allocation instead of part of a shared page
    const std::string source = "local called\ncalled = function(a) return a + 1 end\nlocal function caller(x)\n  local r = called(x)\n" +
                               repeatLine("  r = r / x + 1\n", 1000) + "  return r\nend\nreturn caller\n";
    size_t bytecodeSize = 0;
    luwu_CompileOptions options = runtimeInliningOptions();
    std::unique_ptr<char, decltype(&free)> bytecode(luwu_compile(source.data(), source.size(), &options, &bytecodeSize), free);

    int failures = 0;
    for (int failAfter = 1;; failAfter++)
    {
        FailingAllocator allocator;
        bool inlined = false;
        {
            StateRef globalState(lua_newstate(FailingAllocator::reallocate, &allocator), lua_close);
            lua_State* L = globalState.get();
            luaL_openlibs(L);
            luaL_sandbox(L);
            luaL_sandboxthread(L);
            REQUIRE(luau_load(L, "=RuntimeInliningOutOfMemory", bytecode.get(), bytecodeSize, 0) == 0);
            REQUIRE(lua_pcall(L, 0, 1, 0) == LUA_OK);

            const Proto* caller = static_cast<const Closure*>(lua_topointer(L, -1))->l.p;
            for (int i = 1; i <= 32; i++)
            {
                // the last call makes the inlined copy
                if (i == 32)
                    allocator.failAfter = failAfter;

                lua_pushvalue(L, -1);
                lua_pushnumber(L, 1);
                int status = lua_pcall(L, 1, 1, 0);
                CHECK(status == (allocator.failed ? LUA_ERRMEM : LUA_OK));
                lua_pop(L, 1);
            }
            allocator.failAfter = 0;
            inlined = caller->optimized != nullptr;
        }

        CHECK(allocator.liveBytes == 0);

        if (!allocator.failed)
        {
            CHECK(inlined);
            break;
        }

        failures++;
    }

    // at least the code and the line table
    CHECK(failures >= 2);
}

// A closure the collector has already marked can be pointed at an inlined copy it hasn't marked yet. The heap check must accept
// that while the original function waits to be marked, and the copy must be marked by the time the cycle ends.
TEST_CASE("RuntimeInliningDuringMarking")
{
    // internal function, declared in lgc.h - not exposed via lua.h
    extern void luaC_validate(lua_State * L);

    ScopedFastFlag luauCIProto{FFlag::LuauCIProto, true};
    ScopedFastFlag luauPromoteProto{FFlag::LuauPromoteProto, true};
    ScopedFastInt hitsThreshold{FInt::LuauInlineHitsThreshold, 32};
    ScopedFastInt noCompilerInlining{FInt::LuauCompileInlineDepth, 0};

    // the function stays gray while the collector walks the long list, because a closure's upvalues are marked first
    const std::string source = R"(
        local list = {}
        for i = 1, 1000 do
            list = { list }
        end
        local function called(a)
            return a + 1
        end
        local function caller(x)
            if x == 0 then
                return list
            end
            return called(x)
        end
        return caller
    )";
    size_t bytecodeSize = 0;
    luwu_CompileOptions options = runtimeInliningOptions();
    std::unique_ptr<char, decltype(&free)> bytecode(luwu_compile(source.data(), source.size(), &options, &bytecodeSize), free);

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    // runtime inlining needs a sandboxed environment
    luaL_openlibs(L);
    luaL_sandbox(L);
    luaL_sandboxthread(L);
    REQUIRE(luau_load(L, "=RuntimeInliningDuringMarking", bytecode.get(), bytecodeSize, 0) == 0);
    REQUIRE(lua_pcall(L, 0, 1, 0) == LUA_OK);

    const Closure* caller = static_cast<const Closure*>(lua_topointer(L, -1));
    const Proto* original = caller->l.p;

    // one object is marked in each step
    lua_gc(L, LUA_GCCOLLECT, 0);
    lua_gc(L, LUA_GCSETSTEPMUL, 1);

    while (!isblack(obj2gco(caller)))
        lua_gc(L, LUA_GCSTEP, 0);

    REQUIRE(isgray(obj2gco(original)));

    // the last call enters the inlined copy
    for (int i = 0; i <= 32; i++)
    {
        lua_pushvalue(L, -1);
        lua_pushnumber(L, 1);
        REQUIRE(lua_pcall(L, 1, 1, 0) == LUA_OK);
        lua_pop(L, 1);
    }

    REQUIRE(caller->l.p != original);
    REQUIRE(isblack(obj2gco(caller)));
    REQUIRE(iswhite(obj2gco(caller->l.p)));
    luaC_validate(L);

    while (keepinvariant(L->global))
    {
        lua_gc(L, LUA_GCSTEP, 0);
        luaC_validate(L);
    }

    CHECK(!isdead(L->global, obj2gco(caller->l.p)));
}

TEST_CASE("RuntimeInliningEncouraged")
{
    ScopedFastFlag luauCIProto{FFlag::LuauCIProto, true};
    ScopedFastFlag luauPromoteProto{FFlag::LuauPromoteProto, true};
    ScopedFastFlag encourageInline{FFlag::DebugLuwuEncourageInline, true};
    ScopedFastInt hitsThreshold{FInt::LuauInlineHitsThreshold, 32};

    const std::string mark = "@[inline(\"hot in the test\")]\n";
    // the compiler can't tell which function `called` holds, so it leaves the call for the runtime inliner
    const std::string caller =
        "local called\ncalled = target\nlocal function caller(x) local r = called(x, 2) return r end\nreturn caller\n";

    auto target = [](int lines)
    {
        return "local function target(a, b)\n  local r = a\n" + repeatLine("  r = r / b + a\n", lines) + "  return r\nend\n";
    };
    auto targetWithUpvalue = [](const std::string& mark, int lines)
    {
        return "local up = 1\nup = 2\n" + mark + "local function target(a, b)\n  local r = a + up\n" + repeatLine("  r = r / b + a\n", lines) +
               "  return r\nend\n";
    };

    // marked and unmarked functions are inlined after the same number of calls
    CHECK(!isInlinedAfter(target(1) + caller, 31));
    CHECK(isInlinedAfter(target(1) + caller, 32));
    CHECK(!isInlinedAfter(mark + target(1) + caller, 31));
    CHECK(isInlinedAfter(mark + target(1) + caller, 32));

    // a marked function is inlined at sizes where an unmarked one is not, up to 768 instructions
    CHECK(!isInlinedAfter(target(200) + caller, 100));
    CHECK(isInlinedAfter(mark + target(200) + caller, 100));
    CHECK(!isInlinedAfter(targetWithUpvalue("", 200) + caller, 100));
    CHECK(isInlinedAfter(targetWithUpvalue(mark, 200) + caller, 100));
    CHECK(!isInlinedAfter(mark + target(400) + caller, 100));
}

// Runtime inlining needs no setup and only happens in code compiled at -O2
TEST_CASE("RuntimeInliningLevels")
{
    ScopedFastFlag luauCIProto{FFlag::LuauCIProto, true};
    ScopedFastFlag luauPromoteProto{FFlag::LuauPromoteProto, true};

    const std::string source = "local function target(x) return x + 1 end\n"
                               "local function caller(x) local r = target(x) return r end\n"
                               "return caller\n";

    CHECK(!isInlinedAfter(source, 100, 0));
    CHECK(!isInlinedAfter(source, 100, 1));
    CHECK(isInlinedAfter(source, 100, 2));
}

TEST_CASE("RuntimeInliningBreakpoint")
{
    ScopedFastInt noCompilerInlining{FInt::LuauCompileInlineDepth, 0};
    ScopedFastFlag luauCIProto{FFlag::LuauCIProto, true};
    ScopedFastFlag luauPromoteProto{FFlag::LuauPromoteProto, true};

    const std::string source = "local function target(x)\n"
                               "  local y = x + 1\n"
                               "  return y\n"
                               "end\n"
                               "function caller(x)\n"
                               "  local z = target(x)\n"
                               "  return z\n"
                               "end\n"
                               "for i = 1, 100 do caller(i) end\n"
                               "exposed_target = target\n";

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);
    luaL_sandbox(L);
    luaL_sandboxthread(L);

    size_t bytecodeSize = 0;
    luwu_CompileOptions options = runtimeInliningOptions();
    char* bytecode = luwu_compile(source.data(), source.size(), &options, &bytecodeSize);
    int result = luau_load(L, "=RuntimeInliningBreakpoint", bytecode, bytecodeSize, 0);
    free(bytecode);
    REQUIRE(result == 0);
    REQUIRE(lua_pcall(L, 0, 0, 0) == LUA_OK);

    static std::vector<std::string> hits;
    hits.clear();
    lua_callbacks(L)->debugbreak = [](lua_State* L, lua_Debug* ar)
    {
        hits.push_back(std::to_string(ar->currentline) + "\n" + lua_debugtrace(L));
    };

    auto callCaller = [&]
    {
        lua_getglobal(L, "caller");
        lua_pushinteger(L, 1);
        REQUIRE(lua_pcall(L, 1, 1, 0) == LUA_OK);
        CHECK(lua_tointeger(L, -1) == 2);
        lua_pop(L, 1);
    };

    lua_getglobal(L, "caller");
    REQUIRE(static_cast<const Closure*>(lua_topointer(L, -1))->l.p->deoptimized != nullptr);
    lua_getglobal(L, "exposed_target");

    // a breakpoint in the inlined function stops in the code inlined into its caller
    CHECK(lua_breakpoint(L, -1, 2, true) == 2);
    callCaller();
    REQUIRE(hits.size() == 1);
    CHECK(hits[0] == "2\nRuntimeInliningBreakpoint:2 function target\nRuntimeInliningBreakpoint:6 function caller\n");

    CHECK(lua_breakpoint(L, -1, 2, false) == 2);
    callCaller();
    CHECK(hits.size() == 1);

    // lines of the inlined function aren't lines of the caller
    CHECK(lua_breakpoint(L, -2, 2, true) == 6);
    callCaller();
    REQUIRE(hits.size() == 2);
    CHECK(hits[1] == "6\nRuntimeInliningBreakpoint:6 function caller\n");
}

TEST_CASE("RuntimeInliningLongJump")
{
    ScopedFastFlag luauCIProto{FFlag::LuauCIProto, true};
    ScopedFastFlag luauPromoteProto{FFlag::LuauPromoteProto, true};

    const std::string header = "local function target(x) return x + 1 end\n"
                               "local function caller(f, n, c)\n";
    const std::string footer = "  for j = 1, 32 do n = f(n) end\n"
                               "  return n\n"
                               "end\n"
                               "local s = 0\n"
                               "for i = 1, 1000 do s = s + caller(target, i, i % 100 == 0) end\n"
                               "return s\n";
    const std::string body = repeatLine("    n = n + 1\n", 40000);
    // sum of i, plus 32 target calls each, plus the long body on 10 of the 1000 calls
    const double expected = 500500 + 1000 * 32 + 10 * 40000;

    CHECK(runRuntimeInliningLongJump(header + "  if c then\n" + body + "  end\n" + footer) == expected);

    CHECK(runRuntimeInliningLongJump(header + "  while c do\n" + body + "    c = false\n  end\n" + footer) == expected);

    CHECK(runRuntimeInliningLongJump(header + "  if n % 2 == 0 then n = n + 1 end\n  if c then\n" + body + "  end\n" + footer) == expected + 500);

    CHECK(runRuntimeInliningLongJump(header + "  for j = 1, c and 1 or 0 do\n" + body + "  end\n" + footer) == expected);

    CHECK(runRuntimeInliningLongJump(header + "  for _ in ipairs(c and {1} or {}) do\n" + body + "  end\n" + footer) == expected);
}

// Two modules run in their own global tables. A function that reads a global must keep reading its own module's table.
TEST_CASE("RuntimeInliningOtherEnvironment")
{
    ScopedFastInt noCompilerInlining{FInt::LuauCompileInlineDepth, 0};
    ScopedFastFlag luauCIProto{FFlag::LuauCIProto, true};
    ScopedFastFlag luauPromoteProto{FFlag::LuauPromoteProto, true};

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    luaL_openlibs(L);
    luaL_sandbox(L);

    auto loadModule = [&](const char* source)
    {
        lua_State* module = lua_newthread(L);
        luaL_sandboxthread(module);

        luwu_CompileOptions copts = runtimeInliningOptions();
        size_t bytecodeSize = 0;
        char* bytecode = luwu_compile(source, strlen(source), &copts, &bytecodeSize);
        int result = luau_load(module, "=module", bytecode, bytecodeSize, 0);
        free(bytecode);
        REQUIRE(result == 0);
        return module;
    };

    lua_State* library = loadModule("marker = 'library' return function() return marker end");
    REQUIRE(lua_resume(library, nullptr, 0) == 0);

    lua_State* user = loadModule(R"(
        local read = ...
        marker = 'user'
        local function caller(f)
            local result = f()
            return result
        end
        for i = 1, 100 do
            assert(caller(read) == 'library')
        end
    )");
    lua_xmove(library, user, 1);
    int status = lua_resume(user, nullptr, 1);
    INFO((status == 0 ? "" : lua_tostring(user, -1)));
    CHECK(status == 0);
}

TEST_CASE("RuntimeInliningEndlessLoop")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuauBytecodeFold, true},
        {FFlag::LuauCIProto, true},
        {FFlag::LuauPromoteProto, true},
    };

    bool wasEnabled = runtimeInlining;
    runtimeInlining = true;
    runConformance("jit_inliner_endless_loop.luau", nullptr, nullptr, nullptr, nullptr, /*skipCodegen=*/true);
    runtimeInlining = wasEnabled;
}

static bool blockableReallocAllowed = true;

static void* blockableRealloc(void* ud, void* ptr, size_t osize, size_t nsize)
{
    if (nsize == 0)
    {
        free(ptr);
        return nullptr;
    }
    else
    {
        if (!blockableReallocAllowed)
            return nullptr;

        return realloc(ptr, nsize);
    }
}

// luau_load resolves imports by reading the globals, which can run an __index that collects garbage. The protos and
// strings it has built so far are reachable only from the C++ stack, so the collection has to wait until the load ends.
TEST_CASE("GCDuringLoad")
{
    std::string source;
    for (int i = 0; i < 200; i++)
        source += "local function f" + std::to_string(i) + "() return missing" + std::to_string(i) + ", 'constant " +
                  std::to_string(i) + "' end\n";
    source += "return {";
    for (int i = 0; i < 200; i++)
        source += "f" + std::to_string(i) + ",";
    source += "}\n";

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    lua_newtable(L);
    lua_pushcfunction(
        L,
        [](lua_State* L)
        {
            lua_gc(L, LUA_GCCOLLECT, 0);
            lua_gc(L, LUA_GCSTEP, 1000);
            return 0;
        },
        "collectingIndex"
    );
    lua_setfield(L, -2, "__index");
    lua_setmetatable(L, LUA_GLOBALSINDEX);
    lua_setsafeenv(L, LUA_GLOBALSINDEX, true);

    size_t bytecodeSize = 0;
    char* bytecode = luau_compile(source.data(), source.size(), nullptr, &bytecodeSize);
    int result = luau_load(L, "=GCDuringLoad", bytecode, bytecodeSize, 0);
    free(bytecode);
    REQUIRE(result == 0);

    lua_call(L, 0, 1);
    lua_gc(L, LUA_GCCOLLECT, 0);

    for (int i = 0; i < 200; i++)
    {
        lua_rawgeti(L, -1, i + 1);
        lua_call(L, 0, 2);
        std::string expected = "constant " + std::to_string(i);
        REQUIRE(lua_isstring(L, -1));
        CHECK_EQ(std::string(lua_tostring(L, -1)), expected);
        lua_pop(L, 2);
    }
}

// At O2 a loop unrolls and folds its body once per iteration. A local that held a constant and then gets a table has to
// lose the constant, or later code reads the first iteration's value.
TEST_CASE("UnrolledLoopReplacesConstantWithTable")
{
    const char* sources[] = {
        "local r\nfor i = 1, 2 do\n    r = if i == 1 then 123 else {}\nend\nreturn type(r)\n",
        "local r\nfor i = 1, 2 do\n    r = if i == 2 then {} else nil\nend\nreturn type(r)\n",
        "local function f(o) return o end\nlocal r\nfor i = 1, 2 do\n    r = f(if i == 2 then {} else 5)\nend\nreturn type(r)\n",
    };

    for (const char* source : sources)
    {
        INFO(source);

        StateRef globalState(luaL_newstate(), lua_close);
        lua_State* L = globalState.get();
        luaL_openlibs(L);

        lua_CompileOptions options = {};
        options.optimizationLevel = 2;

        size_t bytecodeSize = 0;
        char* bytecode = luau_compile(source, strlen(source), &options, &bytecodeSize);
        int result = luau_load(L, "=UnrolledLoopReplacesConstantWithTable", bytecode, bytecodeSize, 0);
        free(bytecode);
        REQUIRE(result == 0);

        REQUIRE(lua_pcall(L, 0, 1, 0) == LUA_OK);
        CHECK_EQ(std::string(lua_tostring(L, -1)), "table");
    }
}

TEST_CASE("GC")
{
    runConformance(
        "gc.luau",
        [](lua_State* L)
        {
            lua_pushcclosurek(
                L,
                [](lua_State* L)
                {
                    blockableReallocAllowed = !luaL_checkboolean(L, 1);
                    return 0;
                },
                "setblockallocations",
                0,
                nullptr
            );
            lua_setglobal(L, "setblockallocations");
        },
        nullptr,
        lua_newstate(blockableRealloc, nullptr)
    );
}

TEST_CASE("Bitwise")
{
    runConformance("bitwise.luau");
}

TEST_CASE("UTF8")
{
    runConformance("utf8.luau");
}

TEST_CASE("Coroutine")
{
    runConformance("coroutine.luau");
}

static int runFinalizers(lua_State* L, bool toclose)
{
    lua_State* co = lua_tothread(L, 1);
    lua_State* NL = lua_newthread(L);
    lua_pushfinalizerfunction(NL, co, toclose ? 1 : 0);

    int status = lua_resume(NL, nullptr, 0);
    int results = status == LUA_OK ? lua_gettop(NL) : 1;

    lua_pushboolean(L, status == LUA_OK ? 1 : 0);
    lua_xmove(NL, L, results);
    return results + 1;
}

TEST_CASE("CoroutineHost")
{
    runConformance(
        "coroutinehost.luau",
        [](lua_State* L)
        {
            lua_pushcclosurek(
                L,
                [](lua_State* L) -> int
                {
                    luaL_checktype(L, 1, LUA_TTHREAD);
                    lua_State* co = lua_tothread(L, 1);

                    int status = lua_resume(co, nullptr, 0);

                    if (status == LUA_YIELD || status == LUA_BREAK)
                        return 0;

                    if (lua_hasfinalizers(co))
                        return runFinalizers(L, /* toclose */ false);

                    // no need to handle 'co' results here, test cases here all use finalizers
                    return 0;
                },
                "hostresume",
                0,
                nullptr
            );
            lua_setglobal(L, "hostresume");

            lua_pushcclosurek(
                L,
                [](lua_State* L) -> int
                {
                    luaL_checktype(L, 1, LUA_TTHREAD);
                    lua_State* co = lua_tothread(L, 1);

                    if (lua_hasfinalizers(co))
                        return runFinalizers(L, true);

                    lua_resetthread(co);
                    lua_pushboolean(L, true);
                    return 1;
                },
                "hostcancel",
                0,
                nullptr
            );
            lua_setglobal(L, "hostcancel");
        }
    );
}

static int cxxthrow(lua_State* L)
{
#if LUA_USE_LONGJMP
    luaL_error(L, "oops");
#else
    throw std::runtime_error("oops");
#endif
}

// Raises its second argument into the coroutine in its first
static int resumeerror(lua_State* L)
{
    lua_State* co = lua_tothread(L, 1);
    lua_xmove(L, co, 1);
    lua_resumeerror(co, L);
    return 0;
}

static void catchbugsin(Proto* p)
{
    for (int i = 0; i < p->sizetryranges; i++)
        p->tryranges[i].flags &= uint8_t(~LBC_TRYRANGE_FAILURESONLY);
    for (int i = 0; i < p->sizep; i++)
        catchbugsin(p->p[i]);
}

// Makes every `try` in the calling function and the functions in it catch misuses and defects too, like a `try` with arms.
// The tests of what an `Err` holds use it to look at errors that a plain `try` doesn't catch.
static int catchbugs(lua_State* L)
{
    catchbugsin(clvalue((L->ci - 1)->func)->l.p);
    return 0;
}

static void setcatchbugs(lua_State* L)
{
    lua_pushcfunction(L, catchbugs, "catchbugs");
    lua_setglobal(L, "catchbugs");
}

// Raises the value it is given with lua_raise
static int raisevalue(lua_State* L)
{
    luaL_checkany(L, 1);
    lua_settop(L, 1);
    return lua_raise(L);
}

// Yields, then raises the value it is resumed with
static int yieldthenraise(lua_State* L)
{
    return lua_yield(L, 0);
}

static int yieldthenraisecont(lua_State* L, int status)
{
    return lua_raise(L);
}

// Calls a function from C. The local's destructor has to run when the call raises an error
static int destroyed = 0;

static int callwithlocal(lua_State* L)
{
    struct Local
    {
        ~Local()
        {
            destroyed++;
        }
    } local;

    lua_call(L, 0, 0);
    return 0;
}

// Its destructor calls a Luau function while the C function leaves with an error
struct CallsCleanup
{
    lua_State* L;

    ~CallsCleanup()
    {
        lua_getglobal(L, "cleanup");
        lua_call(L, 0, 0);
    }
};

static int raisewithcleanup(lua_State* L)
{
    CallsCleanup cleanup{L};
    lua_settop(L, 1);
    return lua_raise(L);
}

// The error that's thrown replaces the one lua_raise was going to raise
static int raisethenthrow(lua_State* L)
{
    lua_settop(L, 1);
    int result = lua_raise(L);
    luaL_errorL(L, "thrown after lua_raise");
    return result;
}

// An object whose metamethods are all C functions that raise. The VM calls these without a way to yield
static int raisingobject(lua_State* L)
{
    lua_newuserdata(L, 4);
    lua_createtable(L, 0, 0);
    for (const char* name : {"__index", "__newindex", "__namecall", "__call", "__add", "__sub", "__mul", "__div", "__idiv", "__mod", "__pow", "__unm",
             "__len", "__concat", "__eq", "__lt", "__le", "__iter"})
    {
        lua_pushcfunction(L, raisevalue, name);
        lua_setfield(L, -2, name);
    }
    lua_pushvalue(L, -1);
    lua_insert(L, -3);
    lua_setmetatable(L, -2);
    lua_newuserdata(L, 4);
    lua_pushvalue(L, -3);
    lua_setmetatable(L, -2);
    return 2;
}

static int destroyedcount(lua_State* L)
{
    lua_pushinteger(L, destroyed);
    return 1;
}

TEST_CASE("RaiseByReturn")
{
    destroyed = 0;
    runConformance(
        "raise_by_return.luau",
        [](lua_State* L)
        {
            lua_pushcfunction(L, raisevalue, "raisevalue");
            lua_setglobal(L, "raisevalue");

            lua_pushcclosurek(L, yieldthenraise, "yieldthenraise", 0, yieldthenraisecont);
            lua_setglobal(L, "yieldthenraise");

            lua_pushcfunction(L, raisingobject, "raisingobject");
            lua_setglobal(L, "raisingobject");

#if !LUA_USE_LONGJMP
            lua_pushcfunction(L, callwithlocal, "callwithlocal");
            lua_setglobal(L, "callwithlocal");

            lua_pushcfunction(L, destroyedcount, "destroyedcount");
            lua_setglobal(L, "destroyedcount");

            lua_pushcfunction(L, raisewithcleanup, "raisewithcleanup");
            lua_setglobal(L, "raisewithcleanup");

            lua_pushcfunction(L, raisethenthrow, "raisethenthrow");
            lua_setglobal(L, "raisethenthrow");
#endif
        }
    );
}

// lua_pcall and lua_resume from the embedder's side
TEST_CASE("RaiseByReturnFromEmbedder")
{
    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    for (int i = 0; i < 3; i++)
    {
        lua_pushcfunction(L, raisevalue, "raisevalue");
        lua_pushinteger(L, 42);
        CHECK(lua_pcall(L, 1, 1, 0) == LUA_ERRRUN);
        CHECK(lua_tointeger(L, -1) == 42);
        CHECK(lua_gettop(L) == 1);
        CHECK(lua_status(L) == LUA_OK);
        lua_pop(L, 1);
    }

    lua_State* co = lua_newthread(L);
    lua_pushcfunction(co, raisevalue, "raisevalue");
    lua_pushinteger(co, 7);
    CHECK(lua_resume(co, L, 1) == LUA_ERRRUN);
    CHECK(lua_status(co) == LUA_ERRRUN);
    CHECK(lua_tointeger(co, -1) == 7);

    lua_State* yielding = lua_newthread(L);
    lua_pushcclosurek(yielding, yieldthenraise, "yieldthenraise", 0, yieldthenraisecont);
    CHECK(lua_resume(yielding, L, 0) == LUA_YIELD);
    lua_pushinteger(yielding, 9);
    CHECK(lua_resume(yielding, L, 1) == LUA_ERRRUN);
    CHECK(lua_tointeger(yielding, -1) == 9);
}

TEST_CASE("PCall")
{
    runConformance(
        "pcall.luau",
        [](lua_State* L)
        {
            lua_pushcfunction(L, cxxthrow, "cxxthrow");
            lua_setglobal(L, "cxxthrow");

            lua_pushcfunction(L, resumeerror, "resumeerror");
            lua_setglobal(L, "resumeerror");
        },
        nullptr,
        lua_newstate(limitedRealloc, nullptr)
    );
}

TEST_CASE("Pack")
{
    runConformance("tpack.luau");
}

TEST_CASE("ExplicitTypeInstantiations")
{
    runConformance("explicit_type_instantiations.luau");
}

// Stands in for a native plugin (a cdylib registered as an ordinary global) reading a member with the
// C API. It is called *from* Luwu code, but the access is its own, so it is trusted like the embedder
// (see luaR_checkprivateaccess).
int pluginReadMember(lua_State* L)
{
    luaL_checkany(L, 1);
    const char* field = luaL_checkstring(L, 2);

    lua_getfield(L, 1, field);
    return 1;
}

// The same read, done on a freshly created thread so that no Lua frame is on the stack when the access
// happens. Apart from being called from Luwu code, this looks exactly like the embedder calling in.
int pluginReadMemberOnNewThread(lua_State* L)
{
    luaL_checkany(L, 1);
    const char* field = luaL_checkstring(L, 2);

    lua_State* T = lua_newthread(L);

    lua_pushvalue(L, 1);
    lua_xmove(L, T, 1);
    lua_getfield(T, -1, field);
    lua_xmove(T, L, 1);

    return 1;
}

// Stand-ins for a native plugin exercising the rest of the C API for classes (rfcs/classes).
int pluginWriteMember(lua_State* L)
{
    luaL_checkany(L, 1);
    const char* field = luaL_checkstring(L, 2);
    luaL_checkany(L, 3);

    lua_settop(L, 3);
    lua_setfield(L, 1, field);
    return 0;
}

int pluginSetMetatable(lua_State* L)
{
    luaL_checkany(L, 1);

    lua_newtable(L);
    lua_setmetatable(L, 1);
    return 0;
}

int pluginGetMetatable(lua_State* L)
{
    luaL_checkany(L, 1);

    int top = lua_gettop(L);
    int has = lua_getmetatable(L, 1);
    // nothing may be pushed when there is no metatable
    if (lua_gettop(L) != top + has)
        luaL_error(L, "lua_getmetatable returned %d but pushed %d values", has, lua_gettop(L) - top);
    lua_pushboolean(L, has);
    return 1;
}

int pluginNewObject(lua_State* L)
{
    luaL_checkany(L, 1);

    // leave a sentinel below the class so the stack effect is observable: the class and every argument
    // must be replaced by exactly one object
    lua_pushliteral(L, "sentinel");
    lua_insert(L, 1);

    lua_newobject(L, 2);

    if (lua_gettop(L) != 2 || !lua_isobject(L, 2) || !lua_isstring(L, 1) || strcmp(lua_tostring(L, 1), "sentinel") != 0)
        luaL_error(L, "lua_newobject left an unexpected stack");
    return 1;
}

int pluginMemberAccess(lua_State* L)
{
    luaL_checkany(L, 1);
    const char* member = luaL_checkstring(L, 2);

    switch (lua_getmemberaccess(L, 1, member))
    {
    case LUA_MEMBERMISSING:
        lua_pushliteral(L, "missing");
        break;
    case LUA_MEMBERPUBLIC:
        lua_pushliteral(L, "public");
        break;
    case LUA_MEMBERPRIVATE:
        lua_pushliteral(L, "private");
        break;
    default:
        luaL_error(L, "unexpected member access");
    }
    return 1;
}

int pluginIsMemberConst(lua_State* L)
{
    luaL_checkany(L, 1);
    const char* member = luaL_checkstring(L, 2);

    int isconst = lua_ismemberconst(L, 1, member);
    if (isconst != 0 && isconst != 1)
        luaL_error(L, "lua_ismemberconst returned %d", isconst);
    lua_pushboolean(L, isconst);
    return 1;
}

int pluginClassName(lua_State* L)
{
    luaL_checkany(L, 1);

    if (const char* name = lua_getclassname(L, 1))
        lua_pushstring(L, name);
    else
        lua_pushnil(L);
    return 1;
}

int singleYield(lua_State* L)
{
    lua_pushnumber(L, 2);

    return lua_yield(L, 1);
}

int singleYieldContinuation(lua_State* L, int status)
{
    lua_pushnumber(L, 4);
    return 1;
}

int multipleYields(lua_State* L)
{
    lua_settop(L, 1); // Only 1 argument expected
    int base = luaL_checkinteger(L, 1);

    // current state
    int pos = 1;
    lua_pushinteger(L, pos);

    // return value
    lua_pushinteger(L, base + pos);
    return lua_yield(L, 1);
}

int multipleYieldsContinuation(lua_State* L, int status)
{
    // function arguments are still alive
    int base = luaL_checkinteger(L, 1);

    // function state is still alive
    int pos = luaL_checkinteger(L, 2) + 1;
    lua_pushinteger(L, pos);
    lua_replace(L, 2);

    if (pos < 4)
    {
        lua_pushinteger(L, base + pos);
        return lua_yield(L, 1);
    }
    else
    {
        lua_pushinteger(L, base + pos);
        return 1;
    }
}

int nestedMultipleYieldHelper(lua_State* L)
{
    int context = luaL_checkinteger(L, lua_upvalueindex(1));

    lua_pushinteger(L, 100 + context);
    return lua_yield(L, 1);
}

int nestedMultipleYieldHelperContinuation(lua_State* L, int status)
{
    int context = luaL_checkinteger(L, lua_upvalueindex(1));
    lua_pushinteger(L, 110 + context);
    return 1;
}

int nestedMultipleYieldHelperNonYielding(lua_State* L)
{
    int context = luaL_checkinteger(L, lua_upvalueindex(1));
    lua_pushinteger(L, 105 + context);
    return 1;
}

int multipleYieldsWithNestedCall(lua_State* L)
{
    lua_settop(L, 2); // Only 2 arguments expected
    bool nestedShouldYield = luaL_checkboolean(L, 2);

    lua_pushinteger(L, 0); // state

    lua_pushnumber(L, 5);
    if (nestedShouldYield)
        lua_pushcclosurek(L, nestedMultipleYieldHelper, nullptr, 1, nestedMultipleYieldHelperContinuation);
    else
        lua_pushcclosurek(L, nestedMultipleYieldHelperNonYielding, nullptr, 1, nullptr);

    return luaL_callyieldable(L, 0, 1);
}

int multipleYieldsWithNestedCallContinuation(lua_State* L, int status)
{
    int state = luaL_checkinteger(L, 3);
    lua_pushinteger(L, state + 1);
    lua_replace(L, 3);

    if (state == 0)
    {
        return lua_yield(L, lua_gettop(L) - 3);
    }
    else if (state == 1)
    {
        lua_pushnumber(L, luaL_checkinteger(L, 1) + 200);
        return lua_yield(L, 1);
    }
    else
    {
        lua_pushnumber(L, luaL_checkinteger(L, 1) + 210);
        return 1;
    }
}

int passthroughCall(lua_State* L)
{
    lua_pushvalue(L, 1);
    lua_pushvalue(L, 2);
    lua_pushvalue(L, 3);
    return luaL_callyieldable(L, 2, 1);
}

int passthroughCallContinuation(lua_State* L, int status)
{
    LUAU_ASSERT(lua_gettop(L) == 4); // 3 original arguments and the return value
    LUAU_ASSERT(lua_tonumber(L, -1) == 0.5);
    return 1;
}

int passthroughCallMoreResults(lua_State* L)
{
    lua_pushvalue(L, 1);
    lua_pushvalue(L, 2);
    lua_pushvalue(L, 3);
    return luaL_callyieldable(L, 2, 10);
}

int passthroughCallMoreResultsContinuation(lua_State* L, int status)
{
    LUAU_ASSERT(lua_gettop(L) == 13); // 3 original arguments and 10 requested return values

    for (int i = 0; i < 9; i++)
    {
        LUAU_ASSERT(lua_isnil(L, -1));
        lua_pop(L, 1);
    }

    LUAU_ASSERT(lua_tonumber(L, -1) == 0.5);
    return 1;
}

int passthroughCallArgReuse(lua_State* L)
{
    return luaL_callyieldable(L, 2, 1);
}

int passthroughCallArgReuseContinuation(lua_State* L, int status)
{
    LUAU_ASSERT(lua_gettop(L) == 1); // Original arguments were consumed, only return remains
    LUAU_ASSERT(lua_tonumber(L, -1) == 0.5);
    return 1;
}

int passthroughCallVaradic(lua_State* L)
{
    luaL_checkany(L, 1);
    return luaL_callyieldable(L, lua_gettop(L) - 1, LUA_MULTRET);
}

int passthroughCallVaradicContinuation(lua_State* L, int status)
{
    return lua_gettop(L);
}

int passthroughCallWithState(lua_State* L)
{
    luaL_checkany(L, 1);
    int args = lua_gettop(L) - 1;

    lua_pushnumber(L, 42);
    lua_insert(L, 1);

    return luaL_callyieldable(L, args, LUA_MULTRET);
}

int passthroughCallWithStateContinuation(lua_State* L, int status)
{
    LUAU_ASSERT(luaL_checkinteger(L, 1) == 42);

    return lua_gettop(L) - 1;
}

int pcallThenXCall(lua_State* L)
{
    luaL_checkany(L, 1);
    luaL_checkany(L, 2);

    luaL_checkstack(L, 3, "pcallThenCall");
    lua_pushinteger(L, 0); // state
    lua_pushinteger(L, 0); // multiplier

    lua_pushvalue(L, 1); // call first function
    return luaL_pcallyieldable(L, 0, 1, 0);
}

int pcallThenXCallContinuation(lua_State* L, int status)
{
    luaL_checkstack(L, 1, "pcallThenCallContinuation");

    int pcallVariant = lua_tointeger(L, lua_upvalueindex(1));
    int state = luaL_checkinteger(L, 3);

    if (state == 0)
    {
        if (status != LUA_OK)
        {
            lua_pushinteger(L, -1);
            lua_replace(L, 4);
        }
        else
        {
            lua_replace(L, 4);
        }

        lua_pushinteger(L, 1);
        lua_replace(L, 3);

        lua_pushvalue(L, 2); // call second function
        return pcallVariant ? luaL_pcallyieldable(L, 0, LUA_MULTRET, 0) : luaL_callyieldable(L, 0, LUA_MULTRET);
    }

    int multiplier = luaL_checkinteger(L, 4);
    int value = -1;

    if (status != LUA_OK)
        LUAU_ASSERT(pcallVariant);
    else
        value = lua_tointeger(L, -1);

    lua_pushinteger(L, multiplier * value);
    return 1;
}

TEST_CASE("CYield")
{
    runConformance(
        "cyield.luau",
        [](lua_State* L)
        {
            lua_pushcclosurek(L, singleYield, "singleYield", 0, singleYieldContinuation);
            lua_setglobal(L, "singleYield");

            lua_pushcclosurek(L, multipleYields, "multipleYields", 0, multipleYieldsContinuation);
            lua_setglobal(L, "multipleYields");

            lua_pushcclosurek(L, multipleYieldsWithNestedCall, "multipleYieldsWithNestedCall", 0, multipleYieldsWithNestedCallContinuation);
            lua_setglobal(L, "multipleYieldsWithNestedCall");

            lua_pushcclosurek(L, passthroughCall, "passthroughCall", 0, passthroughCallContinuation);
            lua_setglobal(L, "passthroughCall");

            lua_pushcclosurek(L, passthroughCallMoreResults, "passthroughCallMoreResults", 0, passthroughCallMoreResultsContinuation);
            lua_setglobal(L, "passthroughCallMoreResults");

            lua_pushcclosurek(L, passthroughCallArgReuse, "passthroughCallArgReuse", 0, passthroughCallArgReuseContinuation);
            lua_setglobal(L, "passthroughCallArgReuse");

            lua_pushcclosurek(L, passthroughCallVaradic, "passthroughCallVaradic", 0, passthroughCallVaradicContinuation);
            lua_setglobal(L, "passthroughCallVaradic");

            lua_pushcclosurek(L, passthroughCallWithState, "passthroughCallWithState", 0, passthroughCallWithStateContinuation);
            lua_setglobal(L, "passthroughCallWithState");

            lua_pushinteger(L, 0);
            lua_pushcclosurek(L, pcallThenXCall, "pcallThenCall", 1, pcallThenXCallContinuation);
            lua_setglobal(L, "pcallThenCall");

            lua_pushinteger(L, 1);
            lua_pushcclosurek(L, pcallThenXCall, "pcallThenPcall", 1, pcallThenXCallContinuation);
            lua_setglobal(L, "pcallThenPcall");
        }
    );
}

TEST_CASE("Vector")
{
    luwu_CompileOptions copts = defaultOptions();
    Luau::CodeGen::CompilationOptions nativeOpts = defaultCodegenOptions();

    SUBCASE("NoIrHooks")
    {
        SUBCASE("O0")
        {
            copts.optimizationLevel = 0;
        }
        SUBCASE("O1")
        {
            copts.optimizationLevel = 1;
        }
        SUBCASE("O2")
        {
            copts.optimizationLevel = 2;
        }
    }
    SUBCASE("IrHooks")
    {
        nativeOpts.hooks.vectorAccessBytecodeType = vectorAccessBytecodeType;
        nativeOpts.hooks.vectorNamecallBytecodeType = vectorNamecallBytecodeType;
        nativeOpts.hooks.vectorAccess = vectorAccess;
        nativeOpts.hooks.vectorNamecall = vectorNamecall;

        SUBCASE("O0")
        {
            copts.optimizationLevel = 0;
        }
        SUBCASE("O1")
        {
            copts.optimizationLevel = 1;
        }
        SUBCASE("O2")
        {
            copts.optimizationLevel = 2;
        }
    }

    runConformance(
        "vector.luau",
        [](lua_State* L)
        {
            setupVectorHelpers(L);
            setupNativeHelpers(L);
        },
        nullptr,
        nullptr,
        &copts,
        false,
        &nativeOpts
    );
}

TEST_CASE("VectorLibrary")
{
    luwu_CompileOptions copts = defaultOptions();

    SUBCASE("O0")
    {
        copts.optimizationLevel = 0;
    }
    SUBCASE("O1")
    {
        copts.optimizationLevel = 1;
    }
    SUBCASE("O2")
    {
        copts.optimizationLevel = 2;
    }

    runConformance(
        "vector_library.luau",
        [](lua_State* L)
        {
            setupNativeHelpers(L);
        },
        nullptr,
        nullptr,
        &copts
    );
}

static void populateRTTI(lua_State* L, Luau::TypeId type)
{
    if (auto p = Luau::get<Luau::PrimitiveType>(type))
    {
        switch (p->type)
        {
        case Luau::PrimitiveType::Boolean:
            lua_pushstring(L, "boolean");
            break;

        case Luau::PrimitiveType::NilType:
            lua_pushstring(L, "nil");
            break;

        case Luau::PrimitiveType::Number:
            lua_pushstring(L, "number");
            break;

        case Luau::PrimitiveType::Integer:
            if (FFlag::LuauIntegerType2)
                lua_pushstring(L, "integer");
            break;

        case Luau::PrimitiveType::String:
            lua_pushstring(L, "string");
            break;

        case Luau::PrimitiveType::Thread:
            lua_pushstring(L, "thread");
            break;

        case Luau::PrimitiveType::Buffer:
            lua_pushstring(L, "buffer");
            break;

        case Luau::PrimitiveType::NoneType:
            lua_pushstring(L, "none");
            break;

        default:
            LUAU_ASSERT(!"Unknown primitive type");
        }
    }
    else if (auto t = Luau::get<Luau::TableType>(type))
    {
        lua_newtable(L);

        for (const auto& [name, prop] : t->props)
        {
            if (prop.readTy)
                populateRTTI(L, *prop.readTy);
            else if (prop.writeTy)
                populateRTTI(L, *prop.writeTy);

            lua_setfield(L, -2, name.c_str());
        }
    }
    else if (Luau::get<Luau::FunctionType>(type))
    {
        lua_pushstring(L, "function");
    }
    else if (Luau::get<Luau::AnyType>(type))
    {
        lua_pushstring(L, "any");
    }
    else if (auto i = Luau::get<Luau::IntersectionType>(type))
    {
        for (const auto& part : i->parts)
            LUAU_ASSERT(Luau::get<Luau::FunctionType>(part));

        lua_pushstring(L, "function");
    }
    else if (auto c = Luau::get<Luau::ExternType>(type))
    {
        // Luwu Classes (rfcs/classes): a class or trait value's type descends from the `class` or `trait` root, which is what
        // `type` gives at runtime
        const char* name = c->name.c_str();
        for (const Luau::ExternType* ancestor = c; ancestor; ancestor = ancestor->parent ? Luau::get<Luau::ExternType>(*ancestor->parent) : nullptr)
        {
            if (ancestor->name == "class" || ancestor->name == "trait")
                name = ancestor->name.c_str();
        }
        lua_pushstring(L, name);
    }
    else
    {
        LUAU_ASSERT(!"Unknown type");
    }
}

TEST_CASE("Types")
{
    ScopedFastFlag integerType{FFlag::LuauIntegerType2, true};
    ScopedFastFlag nonePrimitive{FFlag::LuwuNonePrimitive, true};
    ScopedFastFlag tableDiscardFlag{FFlag::LuwuTableDiscard, true};
    ScopedFastFlag debugBufferComparisonFlag{FFlag::DebugLuwuBufferComparison, true};

    runConformance(
        "types.luau",
        [](lua_State* L)
        {
            Luau::NullModuleResolver moduleResolver;
            Luau::NullFileResolver fileResolver;
            Luau::NullConfigResolver configResolver;
            Luau::Frontend frontend{!FFlag::DebugLuauForceOldSolver ? Luau::SolverMode::New : Luau::SolverMode::Old, &fileResolver, &configResolver};
            Luau::registerBuiltinGlobals(frontend, frontend.globals);
            Luau::freeze(frontend.globals.globalTypes);

            lua_newtable(L);

            for (const auto& [name, binding] : frontend.globals.globalScope->bindings)
            {
                populateRTTI(L, binding.typeId);
                lua_setfield(L, -2, toString(name).c_str());
            }

            lua_setglobal(L, "RTTI");
        }
    );
}

TEST_CASE("DateTime")
{
    runConformance("datetime.luau");
}

TEST_CASE("Debug")
{
    runConformance("debug.luau");
}

TEST_CASE("SandboxBoundary")
{
    runConformance(
        "sandboxboundary.luau",
        [](lua_State* L)
        {
            // bounded(f, ...) calls f with every frame under it hidden from level walks
            lua_pushcfunction(
                L,
                [](lua_State* L) -> int
                {
                    luaL_checktype(L, 1, LUA_TFUNCTION);

                    int oldboundary = L->sandboxboundary;
                    L->sandboxboundary = int(L->ci - L->base_ci);
                    int status = lua_pcall(L, lua_gettop(L) - 1, LUA_MULTRET, 0);
                    L->sandboxboundary = oldboundary;

                    if (status != LUA_OK)
                        lua_error(L);

                    return lua_gettop(L);
                },
                "bounded"
            );
            lua_setglobal(L, "bounded");
        }
    );
}

TEST_CASE("DebuggerReadsAnArgumentWhenTheStackGrows")
{
    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    lua_pushcfunction(
        L,
        [](lua_State* L) -> int
        {
            // enough values to move the stack several times
            for (int i = 0; i < 2000; i++)
            {
                REQUIRE(lua_getargument(L, 1, 1) == 1);
                REQUIRE(lua_tonumber(L, -1) == 50);
                REQUIRE(lua_getlocal(L, 1, 1) != nullptr);
                REQUIRE(lua_tonumber(L, -1) == 50);
            }
            return 0;
        },
        "readargument"
    );
    lua_setglobal(L, "readargument");

    lua_CompileOptions options = {};
    options.optimizationLevel = 1;
    options.debugLevel = 2;
    size_t size = 0;
    char* bytecode = luau_compile("local function f(a) readargument() return a end f(50)", 53, &options, &size);
    int loaded = luau_load(L, "=argument", bytecode, size, 0);
    free(bytecode);
    REQUIRE(loaded == 0);
    CHECK(lua_pcall(L, 0, 0, 0) == LUA_OK);
}

TEST_CASE("Debugger")
{
    static int breakhits = 0;
    static lua_State* interruptedthread = nullptr;
    static bool singlestep = false;
    static int stephits = 0;
    static bool protectederror = false;
    static int errorhits = 0;
    static bool failnextprotectederror = false;

    SUBCASE("")
    {
        singlestep = false;
    }
    SUBCASE("SingleStep")
    {
        singlestep = true;
    }

    breakhits = 0;
    interruptedthread = nullptr;
    stephits = 0;
    protectederror = false;
    errorhits = 0;
    failnextprotectederror = false;

    luwu_CompileOptions copts = defaultOptions();
    copts.debugLevel = 2;

    runConformance(
        "debugger.luau",
        [](lua_State* L)
        {
            lua_Callbacks* cb = lua_callbacks(L);

            lua_singlestep(L, singlestep);

            // this will only be called in single-step mode
            cb->debugstep = [](lua_State* L, lua_Debug* ar)
            {
                stephits++;
            };

            // for breakpoints to work we should make sure debugbreak is installed
            cb->debugbreak = [](lua_State* L, lua_Debug* ar)
            {
                breakhits++;

                // make sure we can trace the stack for every breakpoint we hit
                lua_debugtrace(L);

                // for every breakpoint, we break on the first invocation and continue on second
                // this allows us to easily step off breakpoints
                // (real implementaiton may require singlestepping)
                if (breakhits % 2 == 1)
                    lua_break(L);
            };

            // for resuming off a breakpoint inside a coroutine we need to resume the interrupted coroutine
            cb->debuginterrupt = [](lua_State* L, lua_Debug* ar)
            {
                CHECK(interruptedthread == nullptr);
                CHECK(ar->userdata); // userdata contains the interrupted thread

                interruptedthread = static_cast<lua_State*>(ar->userdata);
            };

            cb->debugprotectederror = [](lua_State* L)
            {
                CHECK(lua_isyieldable(L));
                errorhits++;
                if (failnextprotectederror)
                {
                    failnextprotectederror = false;
                    luaL_error(L, "debugger callback failed");
                }
                protectederror = true;
                lua_break(L);
            };

            lua_pushcclosurek(
                L,
                [](lua_State* L) -> int
                {
                    failnextprotectederror = true;
                    return 0;
                },
                "failnextdebugerror",
                0,
                nullptr
            );
            lua_setglobal(L, "failnextdebugerror");

            lua_pushcclosurek(
                L,
                [](lua_State* L) -> int
                {
                    int count = luaL_checkinteger(L, 1);
                    lua_pushinteger(L, errorhits);
                    errorhits = count;
                    return 1;
                },
                "errexchange",
                0,
                nullptr
            );
            lua_setglobal(L, "errexchange");

            // add breakpoint() function
            lua_pushcclosurek(
                L,
                [](lua_State* L) -> int
                {
                    int line = luaL_checkinteger(L, 1);
                    bool enabled = luaL_optboolean(L, 2, true);

                    lua_Debug ar = {};
                    lua_getinfo(L, lua_stackdepth(L) - 1, "f", &ar);

                    lua_breakpoint(L, -1, line, enabled);
                    return 0;
                },
                "breakpoint",
                0,
                nullptr
            );
            lua_setglobal(L, "breakpoint");
        },
        [](lua_State* L) -> bool
        {
            if (protectederror)
            {
                protectederror = false;

                if (interruptedthread)
                {
                    CHECK(lua_resumeerror(interruptedthread, nullptr) == LUA_OK);
                    interruptedthread = nullptr;
                    return false;
                }

                return true;
            }

            CHECK(breakhits % 2 == 1);

            if (breakhits == 1)
            {
                // test lua_getargument
                int a = lua_getargument(L, 0, 1);
                REQUIRE(a);
                CHECK(lua_tointeger(L, -1) == 50);
                lua_pop(L, 1);

                int v = lua_getargument(L, 0, 2);
                REQUIRE(v);
                CHECK(lua_tointeger(L, -1) == 42);
                lua_pop(L, 1);

                // test lua_getlocal
                const char* l = lua_getlocal(L, 0, 1);
                REQUIRE(l);
                CHECK(strcmp(l, "b") == 0);
                CHECK(lua_tointeger(L, -1) == 50);
                lua_pop(L, 1);

                // test lua_getupvalue
                lua_Debug ar = {};
                lua_getinfo(L, 0, "f", &ar);

                const char* u = lua_getupvalue(L, -1, 1);
                REQUIRE(u);
                CHECK(strcmp(u, "a") == 0);
                CHECK(lua_tointeger(L, -1) == 5);
                lua_pop(L, 2);
            }
            else if (breakhits == 3)
            {
                // validate assignment via lua_getlocal
                const char* l = lua_getlocal(L, 0, 1);
                REQUIRE(l);
                CHECK(strcmp(l, "a") == 0);
                CHECK(lua_tointeger(L, -1) == 6);
                lua_pop(L, 1);
            }
            else if (breakhits == 5)
            {
                // validate assignment via lua_getlocal
                const char* l = lua_getlocal(L, 1, 1);
                REQUIRE(l);
                CHECK(strcmp(l, "a") == 0);
                CHECK(lua_tointeger(L, -1) == 7);
                lua_pop(L, 1);
            }
            else if (breakhits == 7)
            {
                // validate assignment via lua_getlocal
                const char* l = lua_getlocal(L, 1, 1);
                REQUIRE(l);
                CHECK(strcmp(l, "a") == 0);
                CHECK(lua_tointeger(L, -1) == 8);
                lua_pop(L, 1);
            }
            else if (breakhits == 9)
            {
                // validate assignment via lua_getlocal
                const char* l = lua_getlocal(L, 1, 1);
                REQUIRE(l);
                CHECK(strcmp(l, "a") == 0);
                CHECK(lua_tointeger(L, -1) == 9);
                lua_pop(L, 1);
            }
            else if (breakhits == 13)
            {
                // validate assignment via lua_getlocal
                const char* l = lua_getlocal(L, 0, 1);
                REQUIRE(l);
                CHECK(strcmp(l, "a") == 0);
                CHECK(lua_isnil(L, -1));
                lua_pop(L, 1);
            }
            else if (breakhits == 15)
            {
                // test lua_getlocal
                const char* x = lua_getlocal(L, 2, 1);
                REQUIRE(x);
                CHECK(strcmp(x, "x") == 0);
                lua_pop(L, 1);

                const char* a1 = lua_getlocal(L, 2, 2);
                REQUIRE(!a1);
            }

            if (interruptedthread)
            {
                lua_resume(interruptedthread, nullptr, 0);
                interruptedthread = nullptr;
            }

            return false;
        },
        lua_newstate(limitedRealloc, nullptr),
        &copts,
        /* skipCodegen */ true
    ); // Native code doesn't support debugging yet

    CHECK(breakhits == 16); // 2 hits per breakpoint

    if (singlestep)
        CHECK(stephits > 100); // note; this will depend on number of instructions which can vary, so we just make sure the callback gets hit often
}

TEST_CASE("InterruptInspection")
{
    static bool skipbreak = false;

    runConformance(
        "basic.luau",
        [](lua_State* L)
        {
            lua_Callbacks* cb = lua_callbacks(L);

            cb->interrupt = [](lua_State* L, int gc)
            {
                if (gc >= 0)
                    return;

                if (!lua_isyieldable(L))
                    return;

                if (!skipbreak)
                    lua_break(L);

                skipbreak = !skipbreak;
            };
        },
        [](lua_State* L) -> bool
        {
            // Debug info can be retrieved from every location
            lua_Debug ar = {};
            CHECK(lua_getinfo(L, 0, "nsl", &ar));

            // Simulating a hook being called from the original break location
            lua_callhook(
                L,
                [](lua_State* L, lua_Debug* ar)
                {
                    CHECK(lua_getinfo(L, 0, "nsl", ar));
                },
                nullptr
            );

            return false;
        },
        nullptr,
        nullptr,
        /* skipCodegen */ true
    );
}

// Luwu: a callback that pushes and pops a value leaves the running frame the size it was
TEST_CASE("InterruptPushKeepsFrame")
{
    std::string source = R"(
local function run()
    for i = 1, 100000 do
        math.max(i, i)
        tostring(i)
    end

    -- a pattern match calls the callback too
    local text = string.rep("ab", 20000)
    local count = 0

    for _ in string.gmatch(text, "(a)b") do
        count += 1
    end

    return count
end

assert(run() == 20000)
)";

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    if (codegen && luau_codegen_supported())
        luau_codegen_create(L);

    luaL_openlibs(L);

    size_t bytecodeSize = 0;
    char* bytecode = luwu_compile(source.data(), source.size(), nullptr, &bytecodeSize);
    int result = luau_load(L, "=InterruptPushKeepsFrame", bytecode, bytecodeSize, 0);
    free(bytecode);

    REQUIRE(result == LUA_OK);

    if (codegen && luau_codegen_supported())
        luau_codegen_compile(L, -1);

    lua_callbacks(L)->interrupt = [](lua_State* L, int gc)
    {
        if (gc >= 0)
            return;

        lua_pushstring(L, "x");
        lua_pop(L, 1);
    };

    int status = lua_pcall(L, 0, 0, 0);
    CHECK_MESSAGE(status == LUA_OK, (status == LUA_OK ? "" : lua_tostring(L, -1)));
}

TEST_CASE("InterruptErrorInspection")
{
    // for easy access in no-capture lambda
    static int target = 0;
    static int step = 0;

    std::string source = R"(
function fib(n)
    return n < 2 and 1 or fib(n - 1) + fib(n - 2)
end

fib(5)
)";

    for (target = 0; target < 20; target++)
    {
        step = 0;

        StateRef globalState(luaL_newstate(), lua_close);
        lua_State* L = globalState.get();

        luaL_openlibs(L);
        luaL_sandbox(L);
        luaL_sandboxthread(L);

        size_t bytecodeSize = 0;
        char* bytecode = luwu_compile(source.data(), source.size(), nullptr, &bytecodeSize);
        int result = luau_load(L, "=InterruptErrorInspection", bytecode, bytecodeSize, 0);
        free(bytecode);

        REQUIRE(result == LUA_OK);

        lua_Callbacks* cb = lua_callbacks(L);

        cb->interrupt = [](lua_State* L, int gc)
        {
            if (gc >= 0)
                return;

            if (step == target)
                luaL_error(L, "test");

            step++;
        };

        lua_resume(L, nullptr, 0);

        // Debug info can be retrieved from every location
        lua_Debug ar = {};
        CHECK(lua_getinfo(L, 0, "nsl", &ar));

        // Simulating a hook being called from the original break location
        lua_callhook(
            L,
            [](lua_State* L, lua_Debug* ar)
            {
                CHECK(lua_getinfo(L, 0, "nsl", ar));
            },
            nullptr
        );
    }
}

TEST_CASE("NDebugGetUpValue")
{
    luwu_CompileOptions copts = defaultOptions();
    copts.debugLevel = 0;
    // Don't optimize away any upvalues
    copts.optimizationLevel = 0;

    runConformance(
        "ndebug_upvalues.luau",
        nullptr,
        [](lua_State* L) -> bool
        {
            // push the second frame's closure to the stack
            lua_Debug ar = {};
            REQUIRE(lua_getinfo(L, 1, "f", &ar));

            // get the first upvalue
            const char* u = lua_getupvalue(L, -1, 1);
            REQUIRE(u);
            // upvalue name is unknown without debug info
            CHECK(strcmp(u, "") == 0);
            CHECK(lua_tointeger(L, -1) == 5);
            lua_pop(L, 2);

            return false;
        },
        nullptr,
        &copts,
        /* skipCodegen */ false
    );
}

TEST_CASE("SameHash")
{
    extern unsigned int luaS_hash(const char* str, size_t len); // internal function, declared in lstring.h - not exposed via lua.h

    // To keep VM and compiler separate, we duplicate the hash function definition
    // This test validates that the hash function in question returns the same results on basic inputs
    // If this is violated, some code may regress in performance due to hash slot misprediction in inline caches
    {
        // Luwu: upstream's hash is the one LuwuFastStringHash turns off
        ScopedFastFlag sff{FFlag::LuwuFastStringHash, false};
        CHECK(luaS_hash("", 0) == Luau::BytecodeBuilder::getStringHash({"", 0}));
        CHECK(luaS_hash("lua", 3) == Luau::BytecodeBuilder::getStringHash({"lua", 3}));
        CHECK(luaS_hash("luau", 4) == Luau::BytecodeBuilder::getStringHash({"luau", 4}));
        CHECK(luaS_hash("luaubytecode", 12) == Luau::BytecodeBuilder::getStringHash({"luaubytecode", 12}));
        CHECK(luaS_hash("luaubytecodehash", 16) == Luau::BytecodeBuilder::getStringHash({"luaubytecodehash", 16}));
    }

    // Also hash should work on unaligned source data even when hashing long strings
    char buf[128] = {};
    CHECK(luaS_hash(buf + 1, 120) == luaS_hash(buf + 2, 120));

    // Luwu: under LuwuFastStringHash, the compiler's hints come from the hash the VM uses, long strings included
    ScopedFastFlag sff{FFlag::LuwuFastStringHash, true};
    const char* const keys[] = {"", "a", "lua", "luau", "luaubytecode", "luaubytecodehash", "a key long enough to take the hash's loop"};
    for (const char* key : keys)
        CHECK(Luau::fastStringHash(key, strlen(key)) == Luau::BytecodeBuilder::getStringHash({key, strlen(key)}));
    CHECK(Luau::fastStringHash(buf + 1, 120) == Luau::fastStringHash(buf + 2, 120));

    // strings of up to 16 bytes keep upstream's hash
    CHECK(Luau::fastStringHash("luaubytecodehash", 16) == luaS_hash("luaubytecodehash", 16));
    CHECK(Luau::fastStringHash("luaubytecodehashes", 18) != luaS_hash("luaubytecodehashes", 18));
}

// Luwu: a VM keeps the string hash it was created with when LuwuFastStringHash changes, and bytecode compiled under
// one setting runs under the other: its hashes are slot hints the VM checks
TEST_CASE("FastStringHashSettingsMix")
{
    const char* source = R"(
        local t = { a_field_name_longer_than_16 = 1, another_long_field_name_here = 2, short = 3 }
        t.a_field_name_longer_than_16 += 10
        local key = "a_field_name_" .. "longer_than_16"
        return t[key] + t.another_long_field_name_here + t.short
    )";

    for (bool compiledFast : {false, true})
    {
        for (bool vmFast : {false, true})
        {
            size_t bytecodeSize = 0;
            char* bytecode = nullptr;
            {
                ScopedFastFlag compile{FFlag::LuwuFastStringHash, compiledFast};
                bytecode = luau_compile(source, strlen(source), nullptr, &bytecodeSize);
            }

            ScopedFastFlag create{FFlag::LuwuFastStringHash, vmFast};
            StateRef globalState(luaL_newstate(), lua_close);
            lua_State* L = globalState.get();
            lua_pushstring(L, "a string made before the flag changes, past 16 bytes");

            // the flag changing after the VM exists changes nothing for it
            ScopedFastFlag flip{FFlag::LuwuFastStringHash, !vmFast};
            lua_pushstring(L, "a string made before the flag changes, past 16 bytes");
            CHECK(lua_rawequal(L, -1, -2));
            lua_pop(L, 2);

            REQUIRE(luau_load(L, "=mix", bytecode, bytecodeSize, 0) == 0);
            free(bytecode);
            REQUIRE(lua_pcall(L, 0, 1, 0) == LUA_OK);
            CHECK(lua_tonumber(L, -1) == 16);
        }
    }
}

// Luwu: how evenly `hashes` fill a power-of-two number of buckets picked by their low bits, as the string table and
// tables pick them. The share of empty buckets must be near what a random hash gives, and no bucket may hold many.
static void checkSpread(const std::vector<uint32_t>& hashes)
{
    uint32_t buckets = 1;
    while (buckets < hashes.size())
        buckets *= 2;

    std::vector<int> load(buckets, 0);
    for (uint32_t hash : hashes)
        load[hash & (buckets - 1)]++;

    int empty = 0;
    int fullest = 0;
    for (int count : load)
    {
        empty += count == 0;
        fullest = std::max(fullest, count);
    }

    double expectedEmpty = exp(-double(hashes.size()) / buckets);
    CHECK(fabs(double(empty) / buckets - expectedEmpty) < 0.03);
    CHECK(fullest <= 12);
}

TEST_CASE("FastStringHashSpreadsKeys")
{
    std::vector<uint32_t> sequential;
    for (int i = 1; i <= 100000; i++)
    {
        std::string key = "w" + std::to_string(i);
        sequential.push_back(Luau::fastStringHash(key.data(), key.size()));
    }
    checkSpread(sequential);

    std::vector<uint32_t> prefixed;
    for (int i = 0; i < 20000; i++)
    {
        std::string key = "src/modules/shared/components/inventory/item_" + std::to_string(i);
        prefixed.push_back(Luau::fastStringHash(key.data(), key.size()));
    }
    checkSpread(prefixed);

    // every one-byte change of a 40-byte string, and how many of the hash's 32 bits each one-bit change flips
    std::string base(40, 'k');
    uint32_t baseHash = Luau::fastStringHash(base.data(), base.size());
    std::vector<uint32_t> changed;
    double flippedBits = 0;
    int flips = 0;
    for (size_t position = 0; position < base.size(); position++)
    {
        for (int byte = 0; byte < 256; byte++)
        {
            if (byte == 'k')
                continue;

            std::string key = base;
            key[position] = char(byte);
            uint32_t hash = Luau::fastStringHash(key.data(), key.size());
            changed.push_back(hash);

            bool oneBit = ((byte ^ 'k') & ((byte ^ 'k') - 1)) == 0;
            if (oneBit)
            {
                uint32_t difference = hash ^ baseHash;
                int bits = 0;
                for (; difference; difference &= difference - 1)
                    bits++;
                flippedBits += bits;
                flips++;
            }
        }
    }
    checkSpread(changed);
    CHECK(flippedBits / flips > 14.0);
    CHECK(flippedBits / flips < 18.0);

    // strings of every length from 0 to 64 hash differently
    std::vector<uint32_t> lengths;
    std::string a(64, 'a');
    for (size_t length = 0; length <= 64; length++)
        lengths.push_back(Luau::fastStringHash(a.data(), length));
    std::sort(lengths.begin(), lengths.end());
    CHECK(std::unique(lengths.begin(), lengths.end()) == lengths.end());
}

TEST_CASE("Reference")
{
    static int dtorhits = 0;

    dtorhits = 0;

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    // note, we push two userdata objects but only pin one of them (the first one)
    lua_newuserdatadtor(
        L,
        0,
        [](lua_State*, void* data)
        {
            dtorhits++;
        }
    );
    lua_newuserdatadtor(
        L,
        0,
        [](lua_State*, void* data)
        {
            dtorhits++;
        }
    );

    lua_gc(L, LUA_GCCOLLECT, 0);
    CHECK(dtorhits == 0);

    int ref = lua_ref(L, -2);
    lua_pop(L, 2);

    lua_gc(L, LUA_GCCOLLECT, 0);
    CHECK(dtorhits == 1);

    lua_getref(L, ref);
    CHECK(lua_isuserdata(L, -1));
    lua_pop(L, 1);

    lua_gc(L, LUA_GCCOLLECT, 0);
    CHECK(dtorhits == 1);

    lua_unref(L, ref);

    lua_gc(L, LUA_GCCOLLECT, 0);
    CHECK(dtorhits == 2);
}

TEST_CASE("NewUserdataOverflow")
{
    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    lua_pushcfunction(
        L,
        [](lua_State* L1)
        {
            // The following userdata request might cause an overflow.
            lua_newuserdatadtor(L1, SIZE_MAX, [](lua_State*, void* d) {});
            // The overflow might segfault in the following call.
            lua_getmetatable(L1, -1);
            return 0;
        },
        nullptr
    );

    CHECK(lua_pcall(L, 0, 0, 0) == LUA_ERRRUN);
    CHECK(strcmp(lua_tostring(L, -1), "memory allocation error: userdata too big (exceeds maximum of 2.00 GiB)") == 0);
}

TEST_CASE("SandboxWithoutLibs")
{
    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    luaopen_base(L); // Load only base library
    luaL_sandbox(L);

    CHECK(lua_getreadonly(L, LUA_GLOBALSINDEX));
}

TEST_CASE("ApiTables")
{
    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    int lu1 = 1;
    int lu2 = 2;

    lua_newtable(L);
    lua_pushnumber(L, 123.0);
    lua_setfield(L, -2, "key");
    lua_pushnumber(L, 456.0);
    lua_rawsetfield(L, -2, "key2");
    lua_pushstring(L, "key3");
    lua_rawseti(L, -2, 5);
    lua_pushstring(L, "key4");
    lua_rawsetp(L, -2, &lu1);
    lua_pushstring(L, "key5");
    lua_rawsetptagged(L, -2, &lu2, 1);
    lua_pushstring(L, "key6");
    lua_rawsetptagged(L, -2, &lu2, 2);

    // lua_gettable
    lua_pushstring(L, "key");
    CHECK(lua_gettable(L, -2) == LUA_TNUMBER);
    CHECK(lua_tonumber(L, -1) == 123.0);
    lua_pop(L, 1);

    // lua_getfield
    CHECK(lua_getfield(L, -1, "key") == LUA_TNUMBER);
    CHECK(lua_tonumber(L, -1) == 123.0);
    lua_pop(L, 1);

    // lua_rawgetfield
    CHECK(lua_rawgetfield(L, -1, "key2") == LUA_TNUMBER);
    CHECK(lua_tonumber(L, -1) == 456.0);
    lua_pop(L, 1);

    // lua_rawget
    lua_pushstring(L, "key");
    CHECK(lua_rawget(L, -2) == LUA_TNUMBER);
    CHECK(lua_tonumber(L, -1) == 123.0);
    lua_pop(L, 1);

    // lua_rawgeti
    CHECK(lua_rawgeti(L, -1, 5) == LUA_TSTRING);
    CHECK(strcmp(lua_tostring(L, -1), "key3") == 0);
    lua_pop(L, 1);

    // lua_rawgetp
    CHECK(lua_rawgetp(L, -1, &lu1) == LUA_TSTRING);
    CHECK(strcmp(lua_tostring(L, -1), "key4") == 0);
    lua_pop(L, 1);

    // lua_rawsetptagged
    CHECK(lua_rawgetptagged(L, -1, &lu2, 1) == LUA_TSTRING);
    CHECK(strcmp(lua_tostring(L, -1), "key5") == 0);
    lua_pop(L, 1);

    CHECK(lua_rawgetptagged(L, -1, &lu2, 2) == LUA_TSTRING);
    CHECK(strcmp(lua_tostring(L, -1), "key6") == 0);
    lua_pop(L, 1);

    CHECK(lua_rawgetptagged(L, -1, &lu2, 0) == LUA_TNIL);
    lua_pop(L, 1);

    // lua_clonetable
    lua_clonetable(L, -1);

    CHECK(lua_getfield(L, -1, "key") == LUA_TNUMBER);
    CHECK(lua_tonumber(L, -1) == 123.0);
    lua_pop(L, 1);

    // modify clone
    lua_pushnumber(L, 456.0);
    lua_rawsetfield(L, -2, "key");

    // remove clone
    lua_pop(L, 1);

    // check original
    CHECK(lua_getfield(L, -1, "key") == LUA_TNUMBER);
    CHECK(lua_tonumber(L, -1) == 123.0);
    lua_pop(L, 1);

    // lua_cleartable
    lua_cleartable(L, -1);
    lua_pushnil(L);
    CHECK(lua_next(L, -2) == 0);

    lua_pop(L, 1);
}

TEST_CASE("ApiIter")
{
    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    lua_newtable(L);
    lua_pushnumber(L, 123.0);
    lua_setfield(L, -2, "key");
    lua_pushnumber(L, 456.0);
    lua_rawsetfield(L, -2, "key2");
    lua_pushstring(L, "test");
    lua_rawseti(L, -2, 1);

    // Lua-compatible iteration interface: lua_next
    double sum1 = 0;
    lua_pushnil(L);
    while (lua_next(L, -2))
    {
        sum1 += lua_tonumber(L, -2); // key
        sum1 += lua_tonumber(L, -1); // value
        lua_pop(L, 1);               // pop value, key is used by lua_next
    }
    CHECK(sum1 == 580);

    // Luau iteration interface: lua_rawiter (faster and preferable to lua_next)
    double sum2 = 0;
    for (int index = 0; index = lua_rawiter(L, -1, index), index >= 0;)
    {
        sum2 += lua_tonumber(L, -2); // key
        sum2 += lua_tonumber(L, -1); // value
        lua_pop(L, 2);               // pop both key and value
    }
    CHECK(sum2 == 580);

    // check lua_rawiter compatibility with C stack limit
    lua_settop(L, 18);
    lua_pushvalue(L, 1);

    CHECK(lua_gettop(L) == 19);

    // Luau iteration interface: lua_rawiter (faster and preferable to lua_next)
    double sum3 = 0;
    for (int index = 0; index = lua_rawiter(L, -1, index), index >= 0;)
    {
        sum3 += lua_tonumber(L, -2); // key
        sum3 += lua_tonumber(L, -1); // value
        lua_pop(L, 2);               // pop both key and value
    }
    CHECK(sum3 == 580);

    // pop everything
    lua_pop(L, 19);
}

static int cpcallTest(lua_State* L)
{
    bool shouldFail = *(bool*)(lua_tolightuserdata(L, 1));

    if (shouldFail)
    {
        luaL_error(L, "Failed");
    }
    else
    {
        lua_pushinteger(L, 123);
        lua_setglobal(L, "cpcallvalue");
    }

    return 0;
}

TEST_CASE("ApiCalls")
{
    ScopedFastFlag sff{FFlag::LuwuNoFenv, false};
    StateRef globalState = runConformance("apicalls.luau", nullptr, nullptr, lua_newstate(limitedRealloc, nullptr));
    lua_State* L = globalState.get();

    // lua_call
    {
        lua_getfield(L, LUA_GLOBALSINDEX, "add");
        lua_pushnumber(L, 40);
        lua_pushnumber(L, 2);
        lua_call(L, 2, 1);
        CHECK(lua_isnumber(L, -1));
        CHECK(lua_tonumber(L, -1) == 42);
        lua_pop(L, 1);
    }

    // lua_call variadic
    {
        lua_getfield(L, LUA_GLOBALSINDEX, "getnresults");
        lua_pushinteger(L, 200);
        lua_call(L, 1, LUA_MULTRET);
        CHECK(lua_gettop(L) == 200);
        lua_pop(L, 200);
    }

    // lua_pcall
    {
        lua_getfield(L, LUA_GLOBALSINDEX, "add");
        lua_pushnumber(L, 40);
        lua_pushnumber(L, 2);
        int status = lua_pcall(L, 2, 1, 0);
        CHECK(status == LUA_OK);
        CHECK(lua_isnumber(L, -1));
        CHECK(lua_tonumber(L, -1) == 42);
        lua_pop(L, 1);
    }

    // lua_pcall variadic
    {
        lua_getfield(L, LUA_GLOBALSINDEX, "getnresults");
        lua_pushinteger(L, 200);
        int status = lua_pcall(L, 1, LUA_MULTRET, 0);
        CHECK(status == LUA_OK);
        CHECK(lua_gettop(L) == 200);
        lua_pop(L, 200);
    }

    // baselib pcall variadic
    {
        lua_getfield(L, LUA_GLOBALSINDEX, "pcall");
        lua_getfield(L, LUA_GLOBALSINDEX, "getnresults");
        lua_pushinteger(L, 200);
        lua_call(L, 2, LUA_MULTRET);
        CHECK(lua_gettop(L) == 201);
        lua_pop(L, 200);
        CHECK(lua_toboolean(L, -1) == 1);
        lua_pop(L, 1);
    }

    // lua_cpcall success
    {
        bool shouldFail = false;
        CHECK(lua_cpcall(L, cpcallTest, &shouldFail) == LUA_OK);
        CHECK(lua_status(L) == LUA_OK);

        lua_getglobal(L, "cpcallvalue");
        CHECK(luaL_checkinteger(L, -1) == 123);
        lua_pop(L, 1);
    }

    // lua_cpcall failure
    {
        bool shouldFail = true;
        CHECK(lua_cpcall(L, cpcallTest, &shouldFail) == LUA_ERRRUN);
        REQUIRE(lua_isstring(L, -1));
        CHECK(std::string(lua_tostring(L, -1)) == "Failed");
        lua_pop(L, 1);

        CHECK(lua_status(L) == LUA_OK);
    }

    // lua_cpcall early failure
    {
        bool shouldFail = false;

        CHECK(lua_gettop(L) == 0);

        luaL_checkstack(L, LUAI_MAXCSTACK - 1, "must succeed");

        for (int i = 0; i < LUAI_MAXCSTACK - 1; i++)
            lua_pushnumber(L, 1.0);

        CHECK(lua_cpcall(L, cpcallTest, &shouldFail) == LUA_ERRRUN);
        REQUIRE(lua_isstring(L, -1));
        CHECK(std::string(lua_tostring(L, -1)) == "stack limit");
        lua_pop(L, 1);

        CHECK(lua_status(L) == LUA_OK);

        lua_pop(L, LUAI_MAXCSTACK - 1);
    }

    // lua_resume does not make thread yieldable
    {
        lua_State* L2 = lua_newthread(L);

        lua_pushcclosurek(
            L2,
            [](lua_State* L)
            {
                CHECK(lua_isyieldable(L) == 0);
                return 0;
            },
            nullptr,
            0,
            nullptr
        );
        lua_call(L2, 0, 0);

        lua_getfield(L2, LUA_GLOBALSINDEX, "getnresults");
        lua_pushinteger(L2, 1);
        int status = lua_resume(L2, nullptr, 1);
        REQUIRE(status == LUA_OK);
        CHECK(lua_gettop(L2) == 1);
        lua_pop(L2, 1);

        lua_pushcclosurek(
            L2,
            [](lua_State* L)
            {
                CHECK(lua_isyieldable(L) == 0);
                return 0;
            },
            nullptr,
            0,
            nullptr
        );
        lua_call(L2, 0, 0);

        lua_pop(L, 1);
    }

    // lua_equal with a sleeping thread wake up
    {
        lua_State* L2 = lua_newthread(L);

        lua_getfield(L2, LUA_GLOBALSINDEX, "create_with_tm");
        lua_pushnumber(L2, 42);
        lua_pcall(L2, 1, 1, 0);

        lua_getfield(L2, LUA_GLOBALSINDEX, "create_with_tm");
        lua_pushnumber(L2, 42);
        lua_pcall(L2, 1, 1, 0);

        // Reset GC
        lua_gc(L2, LUA_GCCOLLECT, 0);

        // Try to mark 'L2' as sleeping
        // Can't control GC precisely, even in tests
        lua_gc(L2, LUA_GCSTEP, 8);

        CHECK(lua_equal(L2, -1, -2) == 1);
        lua_pop(L2, 2);

        lua_pop(L, 1);
    }

    // lua_clonefunction + fenv
    {
        lua_getfield(L, LUA_GLOBALSINDEX, "getpi");
        lua_call(L, 0, 1);
        CHECK(lua_tonumber(L, -1) == 3.1415926);
        lua_pop(L, 1);

        lua_getfield(L, LUA_GLOBALSINDEX, "getpi");

        // clone & override env
        lua_clonefunction(L, -1);
        lua_newtable(L);
        lua_pushnumber(L, 42);
        lua_setfield(L, -2, "pi");
        lua_setfenv(L, -2);

        lua_call(L, 0, 1);
        CHECK(lua_tonumber(L, -1) == 42);
        lua_pop(L, 1);

        // this one calls original function again
        lua_call(L, 0, 1);
        CHECK(lua_tonumber(L, -1) == 3.1415926);
        lua_pop(L, 1);
    }

    // lua_clonefunction + upvalues
    {
        lua_getfield(L, LUA_GLOBALSINDEX, "incuv");
        lua_call(L, 0, 1);
        CHECK(lua_tonumber(L, -1) == 1);
        lua_pop(L, 1);

        lua_getfield(L, LUA_GLOBALSINDEX, "incuv");
        // two clones
        lua_clonefunction(L, -1);
        lua_clonefunction(L, -2);

        lua_call(L, 0, 1);
        CHECK(lua_tonumber(L, -1) == 2);
        lua_pop(L, 1);

        lua_call(L, 0, 1);
        CHECK(lua_tonumber(L, -1) == 3);
        lua_pop(L, 1);

        // this one calls original function again
        lua_call(L, 0, 1);
        CHECK(lua_tonumber(L, -1) == 4);
        lua_pop(L, 1);
    }

    // lua_pcall on OOM
    {
        lua_getfield(L, LUA_GLOBALSINDEX, "largealloc");
        int res = lua_pcall(L, 0, 0, 0);
        CHECK(res == LUA_ERRMEM);
        lua_pop(L, 1);
    }

    // lua_pcall on OOM with an error handler
    {
        lua_getfield(L, LUA_GLOBALSINDEX, "oops");
        lua_getfield(L, LUA_GLOBALSINDEX, "largealloc");
        int res = lua_pcall(L, 0, 1, -2);
        CHECK(res == LUA_ERRMEM);
        CHECK((lua_isstring(L, -1) && strcmp(lua_tostring(L, -1), "oops") == 0));
        lua_pop(L, 2);
    }

    // lua_pcall on OOM with an error handler that errors
    {
        lua_getfield(L, LUA_GLOBALSINDEX, "error");
        lua_getfield(L, LUA_GLOBALSINDEX, "largealloc");
        int res = lua_pcall(L, 0, 1, -2);
        CHECK(res == LUA_ERRERR);
        CHECK((lua_isstring(L, -1) && strcmp(lua_tostring(L, -1), "error in error handling") == 0));
        lua_pop(L, 2);
    }

    // lua_pcall on OOM with an error handler that OOMs
    {
        lua_getfield(L, LUA_GLOBALSINDEX, "largealloc");
        lua_getfield(L, LUA_GLOBALSINDEX, "largealloc");
        int res = lua_pcall(L, 0, 1, -2);
        CHECK(res == LUA_ERRMEM);
        CHECK((lua_isstring(L, -1) && strcmp(lua_tostring(L, -1), "not enough memory") == 0));
        lua_pop(L, 2);
    }

    // lua_pcall on error with an error handler that OOMs
    {
        lua_getfield(L, LUA_GLOBALSINDEX, "largealloc");
        lua_getfield(L, LUA_GLOBALSINDEX, "error");
        int res = lua_pcall(L, 0, 1, -2);
        CHECK(res == LUA_ERRERR);
        CHECK((lua_isstring(L, -1) && strcmp(lua_tostring(L, -1), "error in error handling") == 0));
        lua_pop(L, 2);
    }

    CHECK(lua_gettop(L) == 0);
}

TEST_CASE("ApiPcallMulti")
{
    ScopedFastFlag luauPcallMulti{FFlag::LuwuPcallMulti, true};
    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    // A simple function that errors
    lua_pushcfunction(L, [](lua_State* L) -> int {
        lua_pushstring(L, "test error");
        lua_error(L);
        return 0;
    }, "errorfunc");
    lua_setglobal(L, "errorfunc");

    // An error handler that returns 3 values
    lua_pushcfunction(L, [](lua_State* L) -> int {
        lua_pushstring(L, "traceback1");
        lua_pushstring(L, "traceback2");
        lua_pushvalue(L, 1); // original error
        return 3;
    }, "multi_err_handler");
    lua_setglobal(L, "multi_err_handler");

    // An error handler that errors itself
    lua_pushcfunction(L, [](lua_State* L) -> int {
        lua_pushstring(L, "error in error handling");
        lua_error(L);
        return 0;
    }, "bad_err_handler");
    lua_setglobal(L, "bad_err_handler");

    // Test multiple returns
    lua_getglobal(L, "multi_err_handler");
    int handler_idx = lua_gettop(L);

    lua_getglobal(L, "errorfunc");
    int status = lua_pcallmulti(L, 0, 3, handler_idx);
    CHECK_EQ(status, LUA_ERRRUN);
    CHECK_EQ(lua_gettop(L), 4); // err handler + 3 results
    CHECK_EQ(std::string(lua_tostring(L, -3)), "traceback1");
    CHECK_EQ(std::string(lua_tostring(L, -2)), "traceback2");
    CHECK_EQ(std::string(lua_tostring(L, -1)), "test error");
    lua_pop(L, 3); // pop results
    
    // Test multiple returns where we pass nresults = LUA_MULTRET
    lua_getglobal(L, "errorfunc");
    status = lua_pcallmulti(L, 0, LUA_MULTRET, handler_idx);
    CHECK_EQ(status, LUA_ERRRUN);
    CHECK_EQ(lua_gettop(L), 4); // err handler + 3 results
    CHECK_EQ(std::string(lua_tostring(L, -3)), "traceback1");
    CHECK_EQ(std::string(lua_tostring(L, -2)), "traceback2");
    CHECK_EQ(std::string(lua_tostring(L, -1)), "test error");
    lua_pop(L, 3); // pop results

    // Test error inside error handler
    lua_getglobal(L, "bad_err_handler");
    int bad_handler_idx = lua_gettop(L);
    lua_getglobal(L, "errorfunc");
    status = lua_pcallmulti(L, 0, 0, bad_handler_idx);
    CHECK_EQ(status, LUA_ERRERR);
    // Should push a generic error string for LUA_ERRERR
    CHECK_EQ(lua_gettop(L), 3); // err handler1 + err handler 2 + error
    CHECK_EQ(std::string(lua_tostring(L, -1)), "error in error handling");
    lua_pop(L, 1); // pop the error string

    // Test error handler triggering stack realloc then erroring
    lua_pushcfunction(L, [](lua_State* L) -> int {
        luaL_checkstack(L, 20000, "too many stack elements");
        for (int i = 0; i < 20000; i++)
        {
            lua_pushstring(L, "stack padding");
        }
        lua_error(L);
        return 0;
    }, "stack_realloc_err_handler");
    lua_setglobal(L, "stack_realloc_err_handler");

    lua_getglobal(L, "stack_realloc_err_handler");
    int stack_realloc_handler_idx = lua_gettop(L);
    lua_getglobal(L, "errorfunc");
    status = lua_pcallmulti(L, 0, 0, stack_realloc_handler_idx);
    CHECK_EQ(status, LUA_ERRERR);
    CHECK_EQ(lua_gettop(L), 4); // err handler1 + err handler 2 + err handler 3 + error
    CHECK_EQ(std::string(lua_tostring(L, -1)), "error in error handling");
    lua_pop(L, 4); // clean up everything
}

TEST_CASE("ApiAtoms")
{
    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    lua_callbacks(L)->useratom = [](lua_State* L, const char* s, size_t l) -> int16_t
    {
        if (strcmp(s, "string") == 0)
            return 0;
        if (strcmp(s, "important") == 0)
            return 1;

        return -1;
    };

    lua_pushstring(L, "string");
    lua_pushstring(L, "import");
    lua_pushstring(L, "ant");
    lua_concat(L, 2);
    lua_pushstring(L, "unimportant");

    int a1, a2, a3;
    const char* s1 = lua_tostringatom(L, -3, &a1);
    const char* s2 = lua_tostringatom(L, -2, &a2);
    const char* s3 = lua_tostringatom(L, -1, &a3);

    CHECK(strcmp(s1, "string") == 0);
    CHECK(a1 == 0);

    CHECK(strcmp(s2, "important") == 0);
    CHECK(a2 == 1);

    CHECK(strcmp(s3, "unimportant") == 0);
    CHECK(a3 == -1);
}

// Luwu: strings still alive stay interned through many sweeps, growth and shrinking of the string table, under either
// string hash
TEST_CASE("StringTableSurvivesSweeps")
{
    for (bool fast : {false, true})
    {
        ScopedFastFlag sff{FFlag::LuwuFastStringHash, fast};
        StateRef globalState(luaL_newstate(), lua_close);
        lua_State* L = globalState.get();

        // keeps every third string alive across rounds
        lua_newtable(L);
        int kept = 0;
        for (int round = 0; round < 4; round++)
        {
            for (int i = 0; i < 30000; i++)
            {
                std::string s = (i % 2 ? "short" : "a string long enough for the multiply hash ") + std::to_string(round * 30000 + i);
                lua_pushlstring(L, s.data(), s.size());
                if (i % 3 == 0)
                    lua_rawseti(L, -2, ++kept);
                else
                    lua_pop(L, 1);
            }
            lua_gc(L, LUA_GCCOLLECT, 0);
        }

        // a string made again is the one the table kept
        int checked = 0;
        for (int round = 0; round < 4; round++)
        {
            for (int i = 0; i < 30000; i += 3)
            {
                std::string s = (i % 2 ? "short" : "a string long enough for the multiply hash ") + std::to_string(round * 30000 + i);
                lua_rawgeti(L, -1, ++checked);
                lua_pushlstring(L, s.data(), s.size());
                CHECK(lua_rawequal(L, -1, -2));
                lua_pop(L, 2);
            }
        }
        CHECK(checked == kept);

        // dropping them all lets the table shrink and empty
        lua_pop(L, 1);
        lua_gc(L, LUA_GCCOLLECT, 0);
        lua_pushstring(L, "short7");
        lua_pushstring(L, "short7");
        CHECK(lua_rawequal(L, -1, -2));
    }
}

// Luwu: lua_createstringarray makes the same interned strings lua_pushlstring does, across several batches and with
// strings it already has, long ones and embedded zeros among them
TEST_CASE("ApiCreateStringArray")
{
    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    lua_callbacks(L)->useratom = [](lua_State* L, const char* s, size_t l) -> int16_t
    {
        return strcmp(s, "atom") == 0 ? 7 : -1;
    };

    std::vector<std::string> pieces;
    for (int i = 0; i < 1000; i++)
        pieces.push_back(i % 3 == 0 ? std::string("repeated") : "piece " + std::to_string(i));
    pieces.push_back("");
    pieces.push_back(std::string("with\0zero", 9));
    pieces.push_back("a string long enough to take the hash's 12-byte blocks: " + std::string(40, 'x'));
    pieces.push_back("atom");

    std::vector<const char*> data;
    std::vector<size_t> lens;
    for (const std::string& piece : pieces)
    {
        data.push_back(piece.data());
        lens.push_back(piece.size());
    }

    // a string that exists before the array is found, not made again
    lua_pushstring(L, "repeated");
    lua_createstringarray(L, data.data(), lens.data(), int(pieces.size()));
    REQUIRE(lua_istable(L, -1));
    CHECK(lua_objlen(L, -1) == int(pieces.size()));

    lua_gc(L, LUA_GCCOLLECT, 0);

    for (int i = 0; i < int(pieces.size()); i++)
    {
        lua_rawgeti(L, -1, i + 1);
        lua_pushlstring(L, pieces[i].data(), pieces[i].size());
        CHECK(lua_rawequal(L, -1, -2));
        size_t len = 0;
        const char* s = lua_tolstring(L, -2, &len);
        CHECK(std::string(s, len) == pieces[i]);
        lua_pop(L, 2);
    }

    lua_rawgeti(L, -1, 1);
    CHECK(lua_rawequal(L, -1, -3));
    lua_pop(L, 1);

    int atom = 0;
    lua_rawgeti(L, -1, int(pieces.size()));
    lua_tostringatom(L, -1, &atom);
    CHECK(atom == 7);
    lua_pop(L, 1);

    lua_createstringarray(L, NULL, NULL, 0);
    REQUIRE(lua_istable(L, -1));
    CHECK(lua_objlen(L, -1) == 0);
}

static bool endsWith(const std::string& str, const std::string& suffix)
{
    if (suffix.length() > str.length())
        return false;

    return suffix == std::string_view(str.c_str() + str.length() - suffix.length(), suffix.length());
}

TEST_CASE("ApiType")
{
    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    lua_pushnumber(L, 2);
    CHECK(strcmp(luaL_typename(L, -1), "number") == 0);
    CHECK(strcmp(luaL_typename(L, 1), "number") == 0);
    CHECK(lua_type(L, -1) == LUA_TNUMBER);
    CHECK(lua_type(L, 1) == LUA_TNUMBER);

    CHECK(strcmp(luaL_typename(L, 2), "no value") == 0);
    CHECK(lua_type(L, 2) == LUA_TNONE);
    CHECK(strcmp(lua_typename(L, lua_type(L, 2)), "no value") == 0);

    lua_newuserdata(L, 0);
    CHECK(strcmp(luaL_typename(L, -1), "userdata") == 0);
    CHECK(lua_type(L, -1) == LUA_TUSERDATA);

    lua_newtable(L);
    lua_pushstring(L, "hello");
    lua_setfield(L, -2, "__type");
    lua_setmetatable(L, -2);

    CHECK(strcmp(luaL_typename(L, -1), "hello") == 0);
    CHECK(lua_type(L, -1) == LUA_TUSERDATA);
}

// Luwu Tags (rfcs/tags.md): the representation, through the C API
// Luwu Tags (rfcs/tags.md): lua_newobject builds tags from a tag declared in a function
TEST_CASE("ApiConstructsLocalTags")
{
    ScopedFastFlag flags[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuDefaultArguments, true},
        {FFlag::DebugLuwuTags, true},
    };

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    const char* source = R"(
        local function f()
            tag Step(n: number = 5)
            return Step, Step(7)
        end
        return f()
    )";
    size_t bytecodeSize = 0;
    char* bytecode = luwu_compile(source, strlen(source), nullptr, &bytecodeSize);
    REQUIRE(luau_load(L, "=localtag", bytecode, bytecodeSize, 0) == 0);
    free(bytecode);
    REQUIRE(lua_pcall(L, 0, 2, 0) == LUA_OK);

    lua_pushvalue(L, 1);
    lua_pushnumber(L, 7);
    lua_newobject(L, 3);
    CHECK(lua_istag(L, -1));
    CHECK(lua_rawequal(L, -1, 2));

    // without an argument the field takes its default
    lua_pushvalue(L, 1);
    lua_newobject(L, 4);
    CHECK(lua_gettop(L) == 4);
    CHECK(strcmp(luaL_tolstring(L, -1, NULL), "Step(5)") == 0);
}

TEST_CASE("ApiClassOfTag")
{
    ScopedFastFlag flags[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuTags, true}};
    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    const char* source = R"(
        trait Named
            function label(self): string
                return "named"
            end
        end
        tag Plain
        tag Labeled implements Named
        tag Score(count: number)
        return Score, Score(3), Plain, Labeled
    )";
    size_t bytecodeSize = 0;
    char* bytecode = luwu_compile(source, strlen(source), nullptr, &bytecodeSize);
    REQUIRE(luau_load(L, "=classof", bytecode, bytecodeSize, 0) == 0);
    free(bytecode);
    REQUIRE(lua_pcall(L, 0, 4, 0) == LUA_OK);

    // a tag has no class, whether it holds a value or not
    CHECK(lua_classof(L, 1) == 0);
    CHECK(lua_classof(L, 2) == 0);
    CHECK(lua_classof(L, 3) == 0);
    CHECK(lua_classof(L, 4) == 0);
    CHECK(lua_gettop(L) == 4);
}

TEST_CASE("PlainTagsFromScriptsInTheApi")
{
    ScopedFastFlag flags[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuTags, true}};
    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    const char* source = "trait Named end\ntag Stop\nreturn Stop, Named";
    size_t size = 0;
    char* bytecode = luwu_compile(source, strlen(source), nullptr, &size);
    REQUIRE(luau_load(L, "=tags", bytecode, size, 0) == 0);
    free(bytecode);
    REQUIRE(lua_pcall(L, 0, 2, 0) == LUA_OK);

    CHECK(strcmp(lua_gettagname(L, 1), "Stop") == 0);
    CHECK(lua_gettagfield(L, 1) == nullptr);
    CHECK(lua_gettagpayload(L, 1) == LUA_TNONE);
    CHECK(lua_classof(L, 1) == 0);

    // only a tag that the embedder made can be given traits
    auto implement = [](lua_State* L) -> int
    {
        lua_implementtraits(L, 1, 1);
        return 0;
    };
    lua_pushcfunction(L, implement, "implement");
    lua_pushvalue(L, 1);
    lua_pushvalue(L, 2);
    CHECK(lua_pcall(L, 2, 0, 0) == LUA_ERRRUN);
    CHECK(strstr(luaL_tolstring(L, -1, NULL), "'Stop'"));

    auto hold = [](lua_State* L) -> int
    {
        lua_pushtag(L, lua_tagid(L, 1), 2);
        return 1;
    };
    lua_settop(L, 2);
    lua_pushcfunction(L, hold, "hold");
    lua_pushvalue(L, 1);
    lua_pushnumber(L, 5);
    CHECK(lua_pcall(L, 2, 1, 0) == LUA_ERRRUN);
    CHECK(strstr(luaL_tolstring(L, -1, NULL), "'Stop'"));
}

TEST_CASE("ApiPushNewTag")
{
    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    lua_pushnewtag(L, "Common", nullptr); // 1
    lua_pushnewtag(L, "Score", "count");  // 2: the constructor
    CHECK(lua_gettop(L) == 2);
    CHECK(strcmp(lua_gettagname(L, 1), "Common") == 0);
    CHECK(lua_gettagfield(L, 1) == nullptr);
    CHECK(strcmp(lua_gettagfield(L, 2), "count") == 0);

    lua_pushvalue(L, 2);
    lua_pushnumber(L, 3);
    lua_call(L, 1, 1); // 3: Score(3)
    CHECK(strcmp(luaL_tolstring(L, 3, NULL), "Score(3)") == 0);
    CHECK(strcmp(lua_gettagfield(L, 3), "count") == 0);
    lua_settop(L, 3);

    // two declarations with one name are different tags
    lua_pushnewtag(L, "Common", nullptr);
    CHECK(!lua_rawequal(L, 1, 4));
    lua_settop(L, 3);

    // the GC reuses the ids of declarations nothing holds, and keeps the ones on the stack
    int highest = 0;
    for (int i = 0; i < 2000; i++)
    {
        lua_pushnewtag(L, "Temporary", "value");
        highest = lua_tagid(L, -1) > highest ? lua_tagid(L, -1) : highest;
        lua_pop(L, 1);
        if (i % 100 == 0)
            lua_gc(L, LUA_GCCOLLECT, 0);
    }
    CHECK(highest < 1000);
    CHECK(strcmp(luaL_tolstring(L, 3, NULL), "Score(3)") == 0);
    CHECK(strcmp(lua_gettagname(L, 1), "Common") == 0);

    lua_pushnumber(L, 1);
    CHECK(lua_gettagfield(L, -1) == nullptr);
}

TEST_CASE("ApiTags")
{
    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    int wins = lua_newtagtype(L, "Wins", "count");

    // the constructor is a tag too, holds nothing, and is called to make one
    CHECK(lua_istag(L, -1));
    CHECK(lua_tagid(L, -1) == wins);
    CHECK(lua_gettagpayload(L, -1) == LUA_TNONE);
    CHECK(strcmp(luaL_typename(L, -1), "tag") == 0);
    lua_pushnumber(L, 40);
    lua_call(L, 1, 1);
    CHECK(strcmp(luaL_tolstring(L, -1, NULL), "Wins(40)") == 0);
    lua_settop(L, 0);

    int losses = lua_newtagtype(L, "Losses", "count");
    lua_settop(L, 0);
    int cont = lua_newtag(L, "Continue"); // 1
    lua_pushnil(L); // 2 and 3 keep the indices below
    lua_pushnil(L);
    CHECK(wins != losses);

    CHECK(lua_istag(L, 1));
    CHECK(lua_type(L, 1) == LUA_TTAG);
    CHECK(strcmp(luaL_typename(L, 1), "tag") == 0);
    CHECK(lua_toboolean(L, 1)); // tags are truthy
    CHECK(strcmp(luaL_tolstring(L, 1, NULL), "Continue") == 0);
    lua_pop(L, 1);

    // Equality: the same declaration and raw-equal payloads
    lua_pushnumber(L, 40);
    lua_pushtag(L, wins, -1); // 5: Wins(40)
    lua_pushtag(L, wins, 4);  // 6: Wins(40)
    lua_pushtag(L, losses, 4); // 7: Losses(40)
    CHECK(lua_rawequal(L, 5, 6));
    CHECK(lua_equal(L, 5, 6));
    CHECK(!lua_rawequal(L, 5, 7));
    CHECK(!lua_rawequal(L, 5, 4)); // a tag never equals its payload
    CHECK(strcmp(luaL_tolstring(L, 5, NULL), "Wins(40)") == 0);
    lua_pop(L, 1);

    // An absent payload differs from a nil one
    lua_pushnil(L);
    lua_pushtag(L, wins, -1); // 9: Wins(nil)
    CHECK(lua_gettagpayload(L, 9) == LUA_TNIL);
    CHECK(lua_gettagpayload(L, 1) == LUA_TNONE);
    lua_settop(L, 7);

    // Pushing a payload into a field-less tag raises
    lua_pushcfunction(
        L,
        [](lua_State* L) -> int
        {
            lua_pushtag(L, int(lua_tointeger(L, 1)), 1);
            return 0;
        },
        "pushcontinue"
    );
    lua_pushinteger(L, cont);
    CHECK(lua_pcall(L, 1, 0, 0) != LUA_OK);
    lua_pop(L, 1);

    // Payloads of every kind come back unchanged: GC objects, integers keep their mode, boxed vectors and tags
    lua_pushstring(L, "name");
    lua_pushtag(L, wins, -1);
    CHECK(lua_type(L, -1) == LUA_TGCTAG);
    CHECK(strcmp(luaL_tolstring(L, -1, NULL), "Wins(\"name\")") == 0);
    lua_pop(L, 3);

    lua_pushinteger64(L, -7);
    lua_pushtag(L, wins, -1);
    CHECK(lua_gettagpayload(L, -1) == LUA_TINTEGER);
    CHECK(lua_tointeger64(L, -1, NULL) == -7);
    lua_pop(L, 3);

    lua_pushvector(L, 1, 2, 3);
    lua_pushtag(L, wins, -1);
    lua_pushvector(L, 1, 2, 3);
    lua_pushtag(L, wins, -1);
    CHECK(lua_rawequal(L, -1, -3)); // boxed payloads compare by value
    CHECK(lua_gettagpayload(L, -1) == LUA_TVECTOR);
    CHECK(lua_tovector(L, -1)[2] == 3);
    lua_pop(L, 5);

    lua_pushtag(L, losses, 6); // Losses(Wins(40))
    lua_pushtag(L, losses, 6);
    CHECK(lua_rawequal(L, -1, -2));
    CHECK(strcmp(luaL_tolstring(L, -1, NULL), "Losses(Wins(40))") == 0);
    lua_settop(L, 7);

    // Table keys hash by the same rule as equality
    lua_newtable(L); // 8
    lua_pushvalue(L, 5);
    lua_pushstring(L, "won");
    lua_rawset(L, 8);
    lua_pushtag(L, wins, 4); // a separately built Wins(40)
    lua_rawget(L, 8);
    CHECK(strcmp(lua_tostring(L, -1), "won") == 0);
    lua_pop(L, 1);
    lua_pushvalue(L, 7); // Losses(40)
    lua_rawget(L, 8);
    CHECK(lua_isnil(L, -1));
    lua_settop(L, 7);
}

// Luwu Tags (rfcs/tags.md): a tag holding a GC object keeps it alive, and dead keys keep their declaration
TEST_CASE("ApiTagsGc")
{
    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    int wins = lua_newtagtype(L, "Wins", "count");
    int losses = lua_newtagtype(L, "Losses", "count");
    lua_settop(L, 0);

    // The tag is the only reference to its table
    lua_newtable(L);
    lua_pushstring(L, "kept");
    lua_setfield(L, -2, "value");
    lua_pushtag(L, wins, -1);
    lua_remove(L, 1);
    for (int i = 0; i < 4; i++)
        lua_gc(L, LUA_GCCOLLECT, 0);
    CHECK(lua_gettagpayload(L, 1) == LUA_TTABLE);
    lua_getfield(L, -1, "value");
    CHECK(strcmp(lua_tostring(L, -1), "kept") == 0);
    lua_settop(L, 0);

    // `Wins(t)` and `Losses(t)` are different keys of one table, and `next` tells them apart after one is removed
    lua_newtable(L); // 1: the map
    lua_newtable(L); // 2: t
    lua_pushtag(L, wins, 2);
    lua_pushnumber(L, 1);
    lua_rawset(L, 1);
    lua_pushtag(L, losses, 2);
    lua_pushnumber(L, 2);
    lua_rawset(L, 1);

    int seen = 0;
    lua_pushnil(L);
    while (lua_next(L, 1))
    {
        seen++;
        lua_pop(L, 1);
        // clear the entry we're on: its key becomes dead once the GC runs
        lua_pushvalue(L, -1);
        lua_pushnil(L);
        lua_rawset(L, 1);
        lua_gc(L, LUA_GCCOLLECT, 0);
    }
    CHECK(seen == 2);
}

// An allocator that overwrites every block it frees, so a read through a stale pointer reads garbage
static void* poisonFreedBlocks(void* ud, void* ptr, size_t osize, size_t nsize)
{
#if LUWU_TESTS_HAVE_ASAN
    // the VM frees a page with its blocks still poisoned
    if (ptr)
        __asan_unpoison_memory_region(ptr, osize);
#endif

    void* block = nsize > 0 ? malloc(nsize) : nullptr;
    if (nsize > 0 && !block)
        return nullptr;

    if (ptr)
    {
        if (block)
            memcpy(block, ptr, osize < nsize ? osize : nsize);
        memset(ptr, 0xff, osize);
        free(ptr);
    }

    return block;
}

// Luwu Tags (rfcs/tags.md): lua_pushtag reads its payload after growing the stack, and a tag in the ref pool
// keeps its declaration through a collection that was already running when the ref was taken
TEST_CASE("ApiTagsKeepPayloadsAndDeclarations")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::DebugLuwuTags, true},
        {FFlag::LuwuManagedReferences2, true},
    };

    // Where upstream's LuauAutoStack flag still exists, the C API grows the stack only with it on
    struct AutoStack
    {
        Luau::FValue<bool>* flag = nullptr;
        bool old = false;

        AutoStack()
        {
            for (Luau::FValue<bool>* f = Luau::FValue<bool>::list; f; f = f->next)
            {
                if (strcmp(f->name, "LuauAutoStack") == 0)
                    flag = f;
            }
            if (flag)
            {
                old = flag->value;
                flag->value = true;
            }
        }

        ~AutoStack()
        {
            if (flag)
                flag->value = old;
        }
    } autoStack;

    {
        StateRef globalState(lua_newstate(poisonFreedBlocks, nullptr), lua_close);
        lua_State* L = globalState.get();
        luaL_openlibs(L);

        // the outer function grows the stack past the sizes the allocator's pages hold, so freeing it reaches the allocator;
        // the inner one fills its frame, so pushing the tag grows the stack again and moves it
        lua_pushcfunction(
            L,
            [](lua_State* L) -> int
            {
                lua_checkstack(L, 300);
                lua_pushcfunction(
                    L,
                    [](lua_State* L) -> int
                    {
                        int wrapped = lua_newtagtype(L, "Wrapped", "value");
                        lua_newtable(L);
                        int payload = lua_gettop(L);

                        while (L->stack_last - L->top > 2)
                        {
                            lua_checkstack(L, 1);
                            lua_pushnil(L);
                        }
                        lua_checkstack(L, 1);
                        lua_pushvalue(L, payload);

                        lua_pushtag(L, wrapped, -1);
                        bool same = lua_gettagpayload(L, -1) == LUA_TTABLE && lua_rawequal(L, -1, payload);
                        lua_pushboolean(L, same);
                        return 1;
                    },
                    "pushtag"
                );
                lua_call(L, 0, 1);
                return 1;
            },
            "grow"
        );
        REQUIRE(lua_pcall(L, 0, 1, 0) == LUA_OK);
        CHECK(lua_toboolean(L, -1));
    }

    {
        StateRef globalState(luaL_newstate(), lua_close);
        lua_State* L = globalState.get();
        luaL_openlibs(L);
        lua_gc(L, LUA_GCSETSTEPSIZE, 1);

        // enough garbage that marking takes many steps
        lua_newtable(L);
        for (int i = 1; i <= 20000; i++)
        {
            lua_newtable(L);
            lua_rawseti(L, -2, i);
        }
        lua_setglobal(L, "ballast");

        // the declaration is reachable only through the value once the chunk is collected
        const char* source = "tag Done\nreturn Done";
        luwu_CompileOptions options = defaultOptions();
        size_t bytecodeSize = 0;
        char* bytecode = luwu_compile(source, strlen(source), &options, &bytecodeSize);
        REQUIRE(luau_load(L, "=tag", bytecode, bytecodeSize, 0) == 0);
        free(bytecode);
        lua_call(L, 0, 1);
        lua_newtable(L);
        lua_insert(L, -2);
        lua_rawseti(L, -2, 1);
        lua_setglobal(L, "holder");
        lua_gc(L, LUA_GCCOLLECT, 0);

        while (L->global->gcstate != GCSpropagate)
            lua_gc(L, LUA_GCSTEP, 0);

        // move the tag from `holder` into the ref pool while the collection marks
        lua_getglobal(L, "holder");
        lua_rawgeti(L, -1, 1);
        int ref = lua_refpool(L, -1);
        int id = lua_tagid(L, -1);
        lua_pop(L, 1);
        lua_pushnil(L);
        lua_rawseti(L, -2, 1);
        lua_settop(L, 0);

        while (L->global->gcstate != GCSpause)
            lua_gc(L, LUA_GCSTEP, 0);

        // a freed declaration has no name, and a new one would reuse its id
        lua_getrefpool(L, ref);
        CHECK(lua_tagid(L, -1) == id);
        CHECK(strcmp(luaL_tolstring(L, -1, nullptr), "Done") == 0);
    }
}

TEST_CASE("ApiBuffer")
{
    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    lua_newbuffer(L, 1000);

    REQUIRE(lua_type(L, -1) == LUA_TBUFFER);

    CHECK(lua_isbuffer(L, -1));
    CHECK(lua_objlen(L, -1) == 1000);

    CHECK(strcmp(lua_typename(L, LUA_TBUFFER), "buffer") == 0);

    CHECK(strcmp(luaL_typename(L, -1), "buffer") == 0);

    void* p1 = lua_tobuffer(L, -1, nullptr);

    size_t len = 0;
    void* p2 = lua_tobuffer(L, -1, &len);
    CHECK(len == 1000);
    CHECK(p1 == p2);

    void* p3 = luaL_checkbuffer(L, -1, nullptr);
    CHECK(p1 == p3);

    len = 0;
    void* p4 = luaL_checkbuffer(L, -1, &len);
    CHECK(len == 1000);
    CHECK(p1 == p4);

    memset(p1, 0xab, 1000);

    CHECK(lua_topointer(L, -1) != nullptr);

    lua_newbuffer(L, 0);

    lua_pushvalue(L, -2);

    CHECK(lua_equal(L, -3, -1));
    CHECK(!lua_equal(L, -2, -1));

    lua_pop(L, 1);
}

int slowlyOverflowStack(lua_State* L)
{
    for (int i = 0; i < LUAI_MAXCSTACK * 2; i++)
    {
        luaL_checkstack(L, 1, "test");
        lua_pushnumber(L, 1.0);
    }

    return 0;
}

TEST_CASE("ApiStack")
{
    StateRef globalState(lua_newstate(blockableRealloc, nullptr), lua_close);
    lua_State* GL = globalState.get();

    {
        lua_State* L = lua_newthread(GL);

        lua_pushcfunction(L, slowlyOverflowStack, "foo");
        int result = lua_pcall(L, 0, 0, 0);
        REQUIRE(result == LUA_ERRRUN);
        CHECK(strcmp(luaL_checkstring(L, -1), "stack overflow (test)") == 0);
    }

    {
        lua_State* L = lua_newthread(GL);

        REQUIRE(lua_checkstack(L, 100) == 1);

        blockableReallocAllowed = false;
        REQUIRE(lua_checkstack(L, 1000) == 0);
        blockableReallocAllowed = true;

        REQUIRE(lua_checkstack(L, 1000) == 1);

        REQUIRE(lua_checkstack(L, LUAI_MAXCSTACK * 2) == 0);
    }
}

// Luwu structured runtime errors: a protected call that discards its error, like the GC's resizes and lua_checkstack,
// leaves an error that coroutine.wrap or `try` still has to catch recorded
TEST_CASE("ErrorRecordSurvivesDiscardedOutOfMemory")
{
    StateRef globalState(lua_newstate(blockableRealloc, nullptr), lua_close);
    lua_State* L = globalState.get();

    // caught the way coroutine.wrap catches it, so the record stays and its sentinel is on top
    auto raiseRecorded = [](lua_State* L)
    {
        Pfunc raise = [](lua_State* L, void*)
        {
            luaG_notyieldableerror(L);
        };
        REQUIRE(luaD_rawrunprotectedrecorded(L, raise, nullptr) == LUA_ERRRUN);
        REQUIRE(luaG_iserrorrecord(L, L->top - 1));
    };

    raiseRecorded(L);
    blockableReallocAllowed = false;
    CHECK(lua_checkstack(L, 5000) == 0);
    blockableReallocAllowed = true;
    CHECK(luaG_iserrorrecord(L, L->top - 1));

    // a call that grew the stack and returned leaves a stack the GC shrinks, which fails
    lua_settop(L, 0);
    lua_CFunction grow = [](lua_State* L)
    {
        REQUIRE(lua_checkstack(L, 1000) == 1);
        return 0;
    };
    lua_pushcfunction(L, grow, "grow");
    lua_call(L, 0, 0);
    raiseRecorded(L);
    blockableReallocAllowed = false;
    lua_gc(L, LUA_GCCOLLECT, 0);
    blockableReallocAllowed = true;
    CHECK(luaG_iserrorrecord(L, L->top - 1));
}

// Luwu Classes (rfcs/classes): an index past the top has no value for luaL_tolstring's private `__tostring` check
TEST_CASE("ApiToLStringPastTheTop")
{
    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    lua_pushnumber(L, 1);
    CHECK(luaL_tolstring(L, 3, nullptr) != nullptr);
    CHECK(lua_gettop(L) == 2);
}

TEST_CASE("ApiAlloc")
{
    int ud = 0;
    StateRef globalState(lua_newstate(limitedRealloc, &ud), lua_close);
    lua_State* L = globalState.get();

    void* udCheck = nullptr;
    bool allocfIsSet = lua_getallocf(L, &udCheck) == limitedRealloc;
    CHECK(allocfIsSet);
    CHECK(udCheck == &ud);
}

TEST_CASE("ApiEncode")
{
    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    // Changing the key changes the pointer (at least for these keys)
    {
        lua_setpointerencodekey(L, 111111, 222222, 333333, 444444);
        uintptr_t a = lua_encodepointer(L, uintptr_t(0xc0ffee12));

        lua_setpointerencodekey(L, 999999, 888888, 777777, 666666);
        uintptr_t b = lua_encodepointer(L, uintptr_t(0xc0ffee12));

        CHECK(a != 0xc0ffee12);
        CHECK(a != b);
    }

    // Identity keys
    {
        lua_setpointerencodekey(L, 1, 0, 0, 0);
        CHECK(lua_encodepointer(L, uintptr_t(0xc0ffee12)) == uintptr_t(0xc0ffee12));

        lua_setpointerencodekey(L, 0, 1, 0, 0);
        CHECK(lua_encodepointer(L, uintptr_t(0xc0ffee12)) == uintptr_t(0xc0ffee12));
    }

    // Not random
    {
        lua_setpointerencodekey(L, 111111, 222222, 333333, 444444);
        uintptr_t a = lua_encodepointer(L, uintptr_t(0xc0ffee12));
        uintptr_t b = lua_encodepointer(L, uintptr_t(0xc0ffee12));
        CHECK(a == b);
    }

    // A few exact value tests
    if (sizeof(void*) == 8)
    {
        struct Vector64
        {
            uint64_t a, b, c, d;
            uint64_t input;
            uint64_t expected;
        } vector64[] = {
            {111111ull, 222222ull, 333333ull, 444444ull, 0x00000000c0ffee12ull, 0xc497c9f06c9901c3ull},
            {999999ull, 888888ull, 777777ull, 666666ull, 0x0123456789abcdefull, 0xc7bb09966ae1c6d4ull},
            {0x0706050403020100ull,
             0x0f0e0d0c0b0a0908ull,
             0x1716151413121110ull,
             0x1f1e1d1c1b1a1918ull,
             0xfedcba9876543210ull,
             0xd6729ee7b7c47d59ull},
            {0ull, 0ull, 0ull, 0ull, 0xffffffffffffffffull, 0xcd819a7f2506d0f7ull},
        };

        for (const Vector64& vector : vector64)
        {
            lua_setpointerencodekey(L, vector.a, vector.b, vector.c, vector.d);
            CHECK(lua_encodepointer(L, uintptr_t(vector.input)) == uintptr_t(vector.expected));
        }
    }
    else
    {
        struct Vector32
        {
            uint64_t a, b, c, d;
            uint32_t input;
            uint32_t expected;
        } vector32[] = {
            {111111ull, 222222ull, 333333ull, 444444ull, 0xc0ffee12ul, 0x523aabfaul},
            {999999ull, 888888ull, 777777ull, 666666ull, 0x89abcdeful, 0x1fa6cbdaul},
            {0x0706050403020100ull, 0x0f0e0d0c0b0a0908ull, 0x1716151413121110ull, 0x1f1e1d1c1b1a1918ull, 0x76543210ul, 0x571c084aul},
            {0ull, 0ull, 0ull, 0ull, 0xfffffffful, 0x2463651ful},
        };

        for (const Vector32& vector : vector32)
        {
            lua_setpointerencodekey(L, vector.a, vector.b, vector.c, vector.d);
            CHECK(lua_encodepointer(L, uintptr_t(vector.input)) == uintptr_t(vector.expected));
        }
    }
}

#if !LUA_USE_LONGJMP
TEST_CASE("ExceptionObject")
{
    struct ExceptionResult
    {
        bool exceptionGenerated;
        std::string description;
    };

    auto captureException = [](lua_State* L, const char* functionToRun)
    {
        try
        {
            lua_State* threadState = lua_newthread(L);
            lua_getfield(threadState, LUA_GLOBALSINDEX, functionToRun);
            CHECK(lua_isLfunction(threadState, -1));
            lua_call(threadState, 0, 0);
        }
        catch (std::exception& e)
        {
            CHECK(e.what() != nullptr);
            return ExceptionResult{true, e.what()};
        }
        return ExceptionResult{false, ""};
    };

    StateRef globalState = runConformance("exceptions.luau", nullptr, nullptr, lua_newstate(limitedRealloc, nullptr));
    lua_State* L = globalState.get();

    {
        ExceptionResult result = captureException(L, "infinite_recursion_error");
        CHECK(result.exceptionGenerated);
    }

    {
        ExceptionResult result = captureException(L, "empty_function");
        CHECK_FALSE(result.exceptionGenerated);
    }

    {
        ExceptionResult result = captureException(L, "pass_number_to_error");
        CHECK(result.exceptionGenerated);
        CHECK(endsWith(result.description, "42"));
    }

    {
        ExceptionResult result = captureException(L, "pass_string_to_error");
        CHECK(result.exceptionGenerated);
        CHECK(endsWith(result.description, "string argument"));
    }

    {
        ExceptionResult result = captureException(L, "pass_table_to_error");
        CHECK(result.exceptionGenerated);
    }

    {
        ExceptionResult result = captureException(L, "large_allocation_error");
        CHECK(result.exceptionGenerated);
    }
}

// A host's exception that isn't a std::exception, like a Rust panic
struct HostException
{
    int value;
};

TEST_CASE("HostExceptionUnwindsThroughProtectedCalls")
{
    ScopedFastFlag pcallMulti{FFlag::LuwuPcallMulti, true};

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    if (codegen && luau_codegen_supported())
        luau_codegen_create(L);
    luaL_openlibs(L);

    static int reached;
    reached = 0;
    lua_pushcfunction(
        L,
        [](lua_State* L) -> int
        {
            throw HostException{7};
        },
        "boom"
    );
    lua_setglobal(L, "boom");
    lua_pushcfunction(
        L,
        [](lua_State* L) -> int
        {
            reached++;
            return 0;
        },
        "reached"
    );
    lua_setglobal(L, "reached");

    auto load = [&](const char* source)
    {
        size_t size = 0;
        char* bytecode = luau_compile(source, strlen(source), nullptr, &size);
        int status = luau_load(L, "=test", bytecode, size, 0);
        free(bytecode);
        REQUIRE(status == 0);
        if (codegen && luau_codegen_supported())
            luau_codegen_compile(L, -1);
    };

    const char* sources[] = {
        "pcall(boom) reached()",
        "xpcall(boom, reached) reached()",
        "xpcall(error, boom) reached()",
        "pcall(function() pcall(boom) reached() end) reached()",
        "local x = 1 pcall(function() local f = function() x += 1 end pcall(boom) f() end) reached()",
        "pcall(table.sort, { 3, 2, 1 }, boom) reached()",
        "co = coroutine.create(function() pcall(boom) reached() end) coroutine.resume(co) reached()",
        "co = coroutine.create(function() pcall(function() coroutine.yield() boom() end) reached() end)"
        " coroutine.resume(co) coroutine.resume(co) reached()",
    };

    for (const char* source : sources)
    {
        CAPTURE(source);
        for (bool multi : {false, true})
        {
            lua_pushnil(L);
            lua_setglobal(L, "co");
            lua_pushinteger(L, 11);
            load(source);

            int caught = 0;
            try
            {
                if (multi)
                    lua_pcallmulti(L, 0, 0, 0);
                else
                    lua_pcall(L, 0, 0, 0);
            }
            catch (HostException& e)
            {
                caught = e.value;
            }
            CHECK(caught == 7);
            CHECK(reached == 0);

            // only the value below the function is left
            REQUIRE(lua_gettop(L) == 1);
            CHECK(lua_tointeger(L, 1) == 11);
            lua_settop(L, 0);

            // a coroutine the exception left has failed
            lua_getglobal(L, "co");
            if (lua_State* co = lua_tothread(L, -1))
            {
                CHECK(lua_costatus(L, co) == LUA_COERR);
                CHECK(lua_isnil(co, -1));
            }
            lua_pop(L, 1);

            load("local ok, err = pcall(error, 'x') assert(not ok and err == 'x')"
                 " assert(coroutine.wrap(function() return coroutine.yield(5) end)() == 5)"
                 " if co then assert(coroutine.status(co) == 'dead' and not coroutine.resume(co)) end"
                 " assert(coroutine.isyieldable() == false)");
            CHECK(lua_pcall(L, 0, 0, 0) == LUA_OK);
            lua_settop(L, 0);
            lua_gc(L, LUA_GCCOLLECT, 0);
        }
    }
}
#endif

TEST_CASE("IfElseExpression")
{
    runConformance("ifelseexpr.luau");
}

// Optionally returns debug info for the first Luau stack frame that is encountered on the callstack.
static std::optional<lua_Debug> getFirstLuauFrameDebugInfo(lua_State* L)
{
    static std::string_view kLua = "Lua";
    lua_Debug ar;
    for (int i = 0; lua_getinfo(L, i, "sl", &ar); i++)
    {
        if (kLua == ar.what)
            return ar;
    }
    return std::nullopt;
}

TEST_CASE("TagMethodError")
{
    static std::vector<int> expectedHits;

    // Loop over two modes:
    //   when doLuaBreak is false the test only verifies that callbacks occur on the expected lines in the Luau source
    //   when doLuaBreak is true the test additionally calls lua_break to ensure breaking the debugger doesn't cause the VM to crash
    for (bool doLuaBreak : {false, true})
    {
        expectedHits = {37, 54, 73};

        static int index;
        static bool luaBreak;
        index = 0;
        luaBreak = doLuaBreak;

        // To restore from a protected error break, we return 'true' so that test runner will use lua_resumeerror
        auto yieldCallback = [](lua_State* L) -> bool
        {
            return true;
        };

        runConformance(
            "tmerror.luau",
            [](lua_State* L)
            {
                auto* cb = lua_callbacks(L);

                cb->debugprotectederror = [](lua_State* L)
                {
                    std::optional<lua_Debug> ar = getFirstLuauFrameDebugInfo(L);

                    CHECK(lua_isyieldable(L));
                    REQUIRE(ar.has_value());
                    REQUIRE(index < int(std::size(expectedHits)));
                    CHECK(ar->currentline == expectedHits[index++]);

                    if (luaBreak)
                    {
                        // Cause luau execution to break when 'error' is called via 'pcall'
                        // This call to lua_break is a regression test for an issue where debugprotectederror
                        // was called on a thread that couldn't be yielded even though lua_isyieldable was true.
                        lua_break(L);
                    }
                };
            },
            yieldCallback
        );

        // Make sure the number of break points hit was the expected number
        CHECK(index == std::size(expectedHits));
    }
}

static void runCoverageConformance(int level)
{
    luwu_CompileOptions copts = defaultOptions();
    copts.optimizationLevel = level;
    copts.coverageLevel = 2;

    runConformance(
        "coverage.luau",
        [](lua_State* L)
        {
            lua_pushcfunction(
                L,
                [](lua_State* L) -> int
                {
                    luaL_argexpected(L, lua_isLfunction(L, 1), 1, "function");

                    lua_newtable(L);
                    lua_getcoverage(
                        L,
                        1,
                        L,
                        [](void* context, const char* function, int linedefined, int depth, const int* hits, size_t size)
                        {
                            lua_State* L = static_cast<lua_State*>(context);

                            lua_newtable(L);

                            lua_pushstring(L, function);
                            lua_setfield(L, -2, "name");

                            lua_pushinteger(L, linedefined);
                            lua_setfield(L, -2, "linedefined");

                            lua_pushinteger(L, depth);
                            lua_setfield(L, -2, "depth");

                            for (size_t i = 0; i < size; ++i)
                                if (hits[i] != -1)
                                {
                                    lua_pushinteger(L, hits[i]);
                                    lua_rawseti(L, -2, int(i));
                                }

                            lua_rawseti(L, -2, lua_objlen(L, -2) + 1);
                        }
                    );

                    return 1;
                },
                "getcoverage"
            );
            lua_setglobal(L, "getcoverage");
        },
        nullptr,
        nullptr,
        &copts
    );
}

TEST_CASE("Coverage")
{
    runCoverageConformance(1); // compiler inlining at -O2 would change the hit counts
}

TEST_CASE("RuntimeInliningCoverage")
{
    ScopedFastFlag luauCIProto{FFlag::LuauCIProto, true};
    ScopedFastFlag luauPromoteProto{FFlag::LuauPromoteProto, true};
    ScopedFastInt noCompilerInlining{FInt::LuauCompileInlineDepth, 0};

    bool wasEnabled = runtimeInlining;
    runtimeInlining = true;
    runCoverageConformance(2);
    runtimeInlining = wasEnabled;
}

TEST_CASE("StringConversion")
{
    runConformance("strconv.luau");
}

TEST_CASE("GCDump")
{
    // internal function, declared in lgc.h - not exposed via lua.h
    extern void luaC_enumheap(
        lua_State * L,
        void* context,
        void (*node)(void* context, void* ptr, uint8_t tt, uint8_t memcat, size_t size, const char* name),
        void (*edge)(void* context, void* from, void* to, const char* name)
    );

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    // push various objects on stack to cover different paths
    lua_createtable(L, 1, 2);
    lua_pushstring(L, "value");
    lua_setfield(L, -2, "key");

    lua_pushstring(L, "u42");
    lua_setfield(L, -2, "__type");

    lua_pushinteger(L, 42);
    lua_rawseti(L, -2, 1000);

    lua_pushinteger(L, 42);
    lua_rawseti(L, -2, 1);

    lua_pushvalue(L, -1);
    lua_setmetatable(L, -2);

    lua_newuserdata(L, 42);
    lua_pushvalue(L, -2);
    lua_setmetatable(L, -2);

    lua_pushinteger(L, 1);
    lua_pushcclosure(L, lua_silence, "test", 1);

    lua_newbuffer(L, 100);

    lua_State* CL = lua_newthread(L);

    lua_pushstring(CL, R"(
local x
x = {}
local function f()
    x[1] = math.abs(42)
end
function foo()
    x[2] = ''
    for i = 1, 10000 do x[2] ..= '1234567890' end
end
foo()
return f
)");
    lua_pushstring(CL, "=GCDump");
    REQUIRE(lua_loadstring(CL) == 1);
    REQUIRE(lua_resume(CL, nullptr, 0) == LUA_OK);

#ifdef _WIN32
    const char* path = "NUL";
#else
    const char* path = "/dev/null";
#endif

    FILE* f = fopen(path, "w");
    REQUIRE(f);

    lua_gc(L, LUA_GCCOLLECT, 0);
    lua_memorydump(L, f, nullptr);

    fclose(f);

    struct Node
    {
        void* ptr;
        uint8_t tag;
        uint8_t memcat;
        size_t size;
        std::string name;
    };

    struct EnumContext
    {
        Luau::DenseHashMap<void*, Node> nodes{nullptr};
        Luau::DenseHashMap<void*, std::vector<void*>> edges{nullptr};
        void* registry = nullptr;

        bool seenTargetString = false;
    } ctx;

    luaC_enumheap(
        L,
        &ctx,
        [](void* ctx, void* gco, uint8_t tt, uint8_t memcat, size_t size, const char* name)
        {
            EnumContext& context = *(EnumContext*)ctx;

            if (name)
            {
                std::string_view sv{name};

                if (tt == LUA_TUSERDATA)
                    CHECK(sv == "u42");
                else if (tt == LUA_TPROTO)
                    CHECK((sv == "proto unnamed:1 =GCDump" || sv == "proto foo:7 =GCDump" || sv == "proto f:4 =GCDump"));
                else if (tt == LUA_TFUNCTION)
                    CHECK((sv == "test" || sv == "unnamed:1 =GCDump" || sv == "foo:7 =GCDump" || sv == "f:4 =GCDump"));
                else if (tt == LUA_TTHREAD)
                    CHECK(sv == "thread at unnamed:1 =GCDump");
            }
            else if (tt == LUA_TSTRING && size >= 100000)
            {
                CHECK(!context.seenTargetString);
                context.seenTargetString = true;

                // The only string we have in this test that is 100000 characters long should include string data overhead
                CHECK(size > 100000);
            }

            if (name && std::string_view{name} == "registry")
                context.registry = gco;

            context.nodes[gco] = {gco, tt, memcat, size, name ? name : ""};
        },
        [](void* ctx, void* s, void* t, const char*)
        {
            EnumContext& context = *(EnumContext*)ctx;
            context.edges[s].push_back(t);
        }
    );

    CHECK(!ctx.nodes.empty());
    CHECK(!ctx.edges.empty());
    CHECK(ctx.seenTargetString);

    // Everything alive after a full collection is reachable from the registry or the main thread
    REQUIRE(ctx.registry);
    REQUIRE(ctx.nodes.find(L));

    Luau::DenseHashSet<void*> reached{nullptr};
    std::vector<void*> pending{ctx.registry, L};

    while (!pending.empty())
    {
        void* object = pending.back();
        pending.pop_back();

        if (reached.contains(object))
            continue;
        reached.insert(object);

        CHECK(ctx.nodes.find(object));

        if (const std::vector<void*>* targets = ctx.edges.find(object))
            pending.insert(pending.end(), targets->begin(), targets->end());
    }

    for (const auto& entry : ctx.nodes)
    {
        const Node& node = entry.second;
        INFO("type ", int(node.tag), " size ", node.size, " name ", node.name);
        CHECK(reached.contains(node.ptr));
    }
}

TEST_CASE("Interrupt")
{
    // Native code translates some method calls together with the method lookup only when classes are on
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    luwu_CompileOptions copts = defaultOptions();
    copts.optimizationLevel = 1; // disable loop unrolling to get fixed expected hit results

    static int index;

    StateRef globalState = runConformance("interrupt.luau", nullptr, nullptr, nullptr, &copts);

    lua_State* L = globalState.get();

    // note: for simplicity here we setup the interrupt callback when the test starts
    // however, this carries a noticeable performance cost. in a real application,
    // it's advised to set interrupt callback on a timer from a different thread,
    // and set it back to nullptr once the interrupt triggered.

    // define the interrupt to check the expected hits
    static const int expectedhits[] = {11, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 8, 20, 15, 15, 15, 15, 18, 25, 23, 26};

    lua_callbacks(L)->interrupt = [](lua_State* L, int gc)
    {
        if (gc >= 0)
            return;

        CHECK(index < int(std::size(expectedhits)));

        lua_Debug ar = {};
        lua_getinfo(L, 0, "l", &ar);

        CHECK(ar.currentline == expectedhits[index]);

        index++;

        // check that we can yield inside an interrupt
        if (index == 4)
            lua_yield(L, 0);
    };

    {
        lua_State* T = lua_newthread(L);

        lua_getglobal(T, "test");

        index = 0;
        int status = lua_resume(T, nullptr, 0);
        CHECK(status == LUA_YIELD);
        CHECK(index == 4);

        status = lua_resume(T, nullptr, 0);
        CHECK(status == LUA_OK);
        CHECK(index == int(std::size(expectedhits)));

        lua_pop(L, 1);
    }

    // redefine the interrupt to break after 10 iterations of a loop that would otherwise be infinite
    // the test exposes a few global functions that we will call; the interrupt will force a yield
    lua_callbacks(L)->interrupt = [](lua_State* L, int gc)
    {
        if (gc >= 0)
            return;

        CHECK(index < 11);
        if (++index == 11)
            lua_yield(L, 0);
    };

    for (int test = 1; test <= 10; ++test)
    {
        lua_State* T = lua_newthread(L);

        std::string name = "infloop" + std::to_string(test);
        lua_getglobal(T, name.c_str());

        index = 0;
        int status = lua_resume(T, nullptr, 0);
        CHECK(status == LUA_YIELD);
        CHECK(index == 11);

        // abandon the thread
        lua_pop(L, 1);
    }

    // break at every third safe point. Breaking at every one would never finish because the interrupted instruction runs
    // the interrupt again when it resumes.
    lua_callbacks(L)->interrupt = [](lua_State* L, int gc)
    {
        if (gc < 0 && ++index % 3 == 0)
            lua_break(L);
    };

    {
        lua_State* T = lua_newthread(L);

        lua_getglobal(T, "pausedmethodcalls");

        index = 0;
        int breaks = 0;
        int status = lua_resume(T, nullptr, 0);
        while (status == LUA_BREAK)
        {
            breaks++;
            status = lua_resume(T, nullptr, 0);
        }

        CHECK(status == LUA_OK);
        CHECK(breaks > 100);

        lua_pop(L, 1);
    }

    lua_callbacks(L)->interrupt = [](lua_State* L, int gc)
    {
        if (gc >= 0)
            return;

        index++;

        if (index == 1'000)
        {
            index = 0;
            luaL_error(L, "timeout");
        }
    };

    for (int test = 1; test <= 6; ++test)
    {
        lua_State* T = lua_newthread(L);

        std::string name = "hang" + std::to_string(test);
        lua_getglobal(T, name.c_str());

        index = 0;
        int status = lua_resume(T, nullptr, 0);
        CHECK(status == LUA_ERRRUN);
        CHECK(strstr(luaL_checkstring(T, -1), "timeout") != nullptr);

        lua_pop(L, 1);
    }

    {
        lua_State* T = lua_newthread(L);

        lua_getglobal(T, "hangpcall");

        index = 0;
        int status = lua_resume(T, nullptr, 0);
        CHECK(status == LUA_OK);

        lua_pop(L, 1);
    }
}

TEST_CASE("InterruptErrorsPassNestedProtectedCalls")
{
    // Every interrupt past the first 300 raises an error, like a host stopping a script at its time limit. Each script makes
    // several protected calls per level. If the innermost call could catch every error, the script would run for 2^100 steps
    // or more. After `kGiveUp` interrupts, the interrupt sets `state.stop` instead and the test fails.
    static const int kGiveUp = 20000;
    static int hits;

    const char* scripts[] = {
        // pcall
        R"(
            local x = setmetatable({}, { __add = pcall, __call = function(a, b)
                if state.stop then return end
                local _ = a + b
                local _ = a + b
            end })
            while not state.stop do local _ = x + x end
        )",
        // pcall reached through __index, whose instruction has a second word
        R"(
            local x
            x = setmetatable({}, { __index = pcall, __call = function(a, b)
                if state.stop then return end
                local _ = a.key
                local _ = a.key
            end })
            while not state.stop do local _ = x.key end
        )",
        // xpcall with a handler that runs protected calls too
        R"(
            local x, y
            local function body()
                if state.stop then return end
                local _ = x + y
                local _ = x + y
            end
            local mt = { __add = xpcall, __call = body }
            x = setmetatable({}, mt)
            y = body
            while not state.stop do local _ = x + y end
        )",
        // a coroutine that starts with xpcall, whose handler branches too
        R"(
            local wrap = setmetatable({}, { __add = coroutine.wrap })
            local t = {}
            local mt = {}
            local function body()
                if state.stop then return end
                mt.__call = xpcall + wrap
                t[body_ref.f] = 1
                mt.__call = xpcall + wrap
                t[body_ref.f] = 1
            end
            body_ref.f = body
            mt.__newindex = pcall
            local first = setmetatable({}, { __call = body })
            setmetatable(t, mt)
            while not state.stop do local _ = first + setmetatable({}, { __add = pcall }) end
        )",
        // xpcall with pcall as the handler
        R"(
            local x
            x = setmetatable({}, { __add = xpcall, __call = function()
                if state.stop then return end
                local _ = x + pcall
                local _ = x + pcall
            end })
            while not state.stop do local _ = x + pcall end
        )",
        // coroutine.resume on coroutines that a metamethod created
        R"(
            local create = setmetatable({}, { __add = coroutine.create })
            local resume = setmetatable({}, { __add = coroutine.resume })
            local function body()
                if state.stop then return end
                local _ = (body_ref.f + create) + resume
                local _ = (body_ref.f + create) + resume
            end
            body_ref.f = body
            while not state.stop do local _ = (body + create) + resume end
        )",
        // a coroutine whose body is pcall catches the raise and finishes normally
        R"(
            local create = setmetatable({}, { __add = coroutine.create })
            local resume
            resume = setmetatable({}, { __add = coroutine.resume, __call = function()
                if state.stop then return end
                local _ = (pcall + create) + resume
                local _ = (pcall + create) + resume
            end })
            while not state.stop do local _ = (pcall + create) + resume end
        )",
        // the same through coroutine.wrap
        R"(
            local wrap = setmetatable({}, { __add = coroutine.wrap })
            local call
            call = setmetatable({}, { __add = pcall, __call = function()
                if state.stop then return end
                local _ = (pcall + wrap) + call
                local _ = (pcall + wrap) + call
            end })
            while not state.stop do local _ = (pcall + wrap) + call end
        )",
        // protected calls made from a table.foreach callback inside a metamethod
        R"(
            local x
            local list = {}
            x = setmetatable({}, { __add = pcall, __call = function()
                if state.stop then return end
                local _ = x + x
                table.foreach(list, pcall)
                local _ = x + x
            end })
            list[x] = 1
            while not state.stop do local _ = x + x end
        )",
        // ordinary calls
        R"(
            local function f()
                if state.stop then return end
                pcall(f)
                pcall(f)
                coroutine.resume(coroutine.create(f))
                pcall(f)
            end
            while not state.stop do pcall(f) end
        )",
    };

    for (const char* source : scripts)
    {
        for (bool inThread : {false, true})
        {
            CAPTURE(std::string(source));
            CAPTURE(inThread);

            StateRef globalState(luaL_newstate(), lua_close);
            lua_State* GL = globalState.get();

            if (codegen && luau_codegen_supported())
                luau_codegen_create(GL);

            luaL_openlibs(GL);
            lua_newtable(GL);
            lua_setglobal(GL, "state");
            lua_newtable(GL);
            lua_setglobal(GL, "body_ref");

            hits = 0;
            lua_callbacks(GL)->interrupt = [](lua_State* L, int gc)
            {
                if (gc >= 0)
                    return;

                hits++;

                if (hits > kGiveUp)
                {
                    lua_rawcheckstack(L, 2);
                    lua_getglobal(L, "state");
                    lua_pushboolean(L, true);
                    lua_setfield(L, -2, "stop");
                    lua_pop(L, 1);
                }
                else if (hits > 300)
                {
                    luaL_error(L, "time limit");
                }
            };

            lua_State* L = inThread ? lua_newthread(GL) : GL;

            size_t bytecodeSize = 0;
            char* bytecode = luwu_compile(source, strlen(source), nullptr, &bytecodeSize);
            int result = luau_load(L, "=InterruptErrors", bytecode, bytecodeSize, 0);
            free(bytecode);
            REQUIRE(result == LUA_OK);

            if (codegen && luau_codegen_supported())
                luau_codegen_compile(L, -1);

            int status = inThread ? lua_resume(L, nullptr, 0) : lua_pcall(L, 0, 0, 0);
            CHECK(status != LUA_OK);
            CHECK(hits < kGiveUp);

            // the state still works once the host stops raising
            lua_callbacks(GL)->interrupt = nullptr;
            lua_settop(GL, 0);
            lua_getglobal(GL, "tostring");
            lua_pushinteger(GL, 1);
            CHECK(lua_pcall(GL, 1, 1, 0) == LUA_OK);
        }
    }
}

// The extra interrupt after pcall catches an error can't yield. It must not run for a pcall that a CALL instruction started,
// or a host that yields from its interrupt without checking lua_isyieldable would break.
TEST_CASE("InterruptYieldsAroundPcall")
{
    const char* source = R"(
        local caught = 0
        for i = 1, 50 do
            if not pcall(error, "x") then caught += 1 end
            if not pcall(function() error("y") end) then caught += 1 end
        end
        return caught
    )";

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* GL = globalState.get();
    luaL_openlibs(GL);

    // yields every other time because resuming runs the interrupt again for the same instruction
    static bool yield;
    yield = false;
    lua_callbacks(GL)->interrupt = [](lua_State* L, int gc)
    {
        if (gc >= 0)
            return;

        yield = !yield;
        if (yield)
            lua_yield(L, 0);
    };

    lua_State* L = lua_newthread(GL);
    size_t bytecodeSize = 0;
    char* bytecode = luwu_compile(source, strlen(source), nullptr, &bytecodeSize);
    int result = luau_load(L, "=InterruptYields", bytecode, bytecodeSize, 0);
    free(bytecode);
    REQUIRE(result == LUA_OK);

    int yields = 0;
    int status = LUA_YIELD;
    while (status == LUA_YIELD)
    {
        status = lua_resume(L, nullptr, 0);
        yields++;
    }

    REQUIRE(status == LUA_OK);
    CHECK(yields > 100);
    CHECK(lua_tointeger(L, -1) == 100);
}

// The calls double at each level because both keys of a table lead to the next level. Only table.foreach can run the
// interrupt here: the script calls no Luwu function after start().
TEST_CASE("InterruptStopsNestedForeach")
{
    const char* source = R"(
        local t = {}
        for i = 1, 18 do
            t = { [t] = table.foreach, [table.clone(t)] = table.foreach }
        end
        start()
        table.foreach(t, table.foreach)
    )";

    static int hits;

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    lua_pushcfunction(
        L,
        [](lua_State* L) -> int
        {
            hits = 0;
            lua_callbacks(L)->interrupt = [](lua_State* L, int gc)
            {
                if (gc < 0 && ++hits > 100)
                    luaL_error(L, "time limit");
            };
            return 0;
        },
        "start"
    );
    lua_setglobal(L, "start");

    size_t bytecodeSize = 0;
    char* bytecode = luwu_compile(source, strlen(source), nullptr, &bytecodeSize);
    int result = luau_load(L, "=InterruptForeach", bytecode, bytecodeSize, 0);
    free(bytecode);
    REQUIRE(result == LUA_OK);

    CHECK(lua_pcall(L, 0, 0, 0) == LUA_ERRRUN);
    CHECK(hits == 101);
}

TEST_CASE("UserdataApi")
{
    static int dtorhits = 0;

    dtorhits = 0;

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    // setup dtor for tag 42 (created later)
    auto dtor = [](lua_State* l, void* data)
    {
        dtorhits += *(int*)data;
    };
    bool dtorIsNull = lua_getuserdatadtor(L, 42) == nullptr;
    CHECK(dtorIsNull);
    lua_setuserdatadtor(L, 42, dtor);
    bool dtorIsSet = lua_getuserdatadtor(L, 42) == dtor;
    CHECK(dtorIsSet);

    // light user data
    int lud;
    lua_pushlightuserdata(L, &lud);

    CHECK(lua_tolightuserdata(L, -1) == &lud);
    CHECK(lua_touserdata(L, -1) == &lud);
    CHECK(lua_topointer(L, -1) == &lud);

    // regular user data
    int* ud1 = (int*)lua_newuserdata(L, 4);
    *ud1 = 42;

    CHECK(lua_tolightuserdata(L, -1) == nullptr);
    CHECK(lua_touserdata(L, -1) == ud1);
    CHECK(lua_topointer(L, -1) == ud1);

    // tagged user data
    int* ud2 = (int*)lua_newuserdatatagged(L, 4, 42);
    *ud2 = -4;

    CHECK(lua_touserdatatagged(L, -1, 42) == ud2);
    CHECK(lua_touserdatatagged(L, -1, 41) == nullptr);
    CHECK(lua_userdatatag(L, -1) == 42);

    lua_setuserdatatag(L, -1, 43);
    CHECK(lua_userdatatag(L, -1) == 43);
    lua_setuserdatatag(L, -1, 42);

    // user data with inline dtor
    void* ud3 = lua_newuserdatadtor(
        L,
        4,
        [](lua_State*, void* data)
        {
            dtorhits += *(int*)data;
        }
    );

    void* ud4 = lua_newuserdatadtor(
        L,
        1,
        [](lua_State*, void* data)
        {
            dtorhits += *(char*)data;
        }
    );

    *(int*)ud3 = 43;
    *(char*)ud4 = 3;

    // user data with named metatable
    luaL_newmetatable(L, "udata1");
    luaL_newmetatable(L, "udata2");

    void* ud5 = lua_newuserdata(L, 0);
    luaL_getmetatable(L, "udata1");
    lua_setmetatable(L, -2);

    void* ud6 = lua_newuserdata(L, 0);
    luaL_getmetatable(L, "udata2");
    lua_setmetatable(L, -2);

    CHECK(luaL_checkudata(L, -2, "udata1") == ud5);
    CHECK(luaL_checkudata(L, -1, "udata2") == ud6);

    // tagged user data with fast metatable access
    luaL_newmetatable(L, "udata3");
    lua_pushvalue(L, -1);
    lua_setuserdatametatable(L, 50);

    luaL_newmetatable(L, "udata4");
    lua_pushvalue(L, -1);
    lua_setuserdatametatable(L, 51);

    void* ud7 = lua_newuserdatatagged(L, 16, 50);
    lua_getuserdatametatable(L, 50);
    lua_setmetatable(L, -2);

    void* ud8 = lua_newuserdatataggedwithmetatable(L, 16, 51);

    CHECK(luaL_checkudata(L, -2, "udata3") == ud7);
    CHECK(luaL_checkudata(L, -1, "udata4") == ud8);

    globalState.reset();

    CHECK(dtorhits == 42);
}

TEST_CASE("UserdataMarkCallback")
{
    ScopedFastFlag luauGcTraceUdata{FFlag::LuauGcTraceUdata, true};

    struct State
    {
        lua_State* markedState = nullptr;
        void* markedData = nullptr;
        int markHits = 0;
    };
    State state;

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    lua_setthreaddata(L, &state);

    lua_setuserdatamark(
        L,
        42,
        [](lua_State* L, void* data)
        {
            State* s = static_cast<State*>(lua_getthreaddata(L));
            s->markedState = L;
            s->markedData = data;
            s->markHits++;
        }
    );

    void* ud = lua_newuserdatatagged(L, sizeof(int), 42);
    lua_ref(L, -1);
    lua_pop(L, 1);

    lua_gc(L, LUA_GCCOLLECT, 0);

    CHECK(state.markHits == 1);
    CHECK(state.markedState == L);
    CHECK(state.markedData == ud);
}

TEST_CASE("WeakRefSurvivesWhenMarked")
{
    ScopedFastFlag luauGcTraceUdata{FFlag::LuauGcTraceUdata, true};

    struct State
    {
        int ref = LUA_REFNIL;
    };
    State state;

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    lua_setthreaddata(L, &state);

    lua_newtable(L);
    state.ref = lua_weakref(L, -1);
    const void* tablePtr = lua_topointer(L, -1);
    lua_pop(L, 1);

    lua_setembeddergc(
        L,
        [](lua_State* L, lua_EmbedderMark markref)
        {
            if (markref)
                markref(L, static_cast<State*>(lua_getthreaddata(L))->ref);
        }
    );

    lua_gc(L, LUA_GCCOLLECT, 0);
    REQUIRE(lua_getweakref(L, state.ref) == LUA_TTABLE);
    CHECK(lua_topointer(L, -1) == tablePtr);
    lua_pop(L, 1);

    state.ref = lua_weakunref(L, state.ref);
    lua_gc(L, LUA_GCCOLLECT, 0);
    REQUIRE(lua_getweakref(L, state.ref) == LUA_TNIL);
    lua_pop(L, 1);
}

TEST_CASE("WeakRefCollectedWhenNotMarked")
{
    ScopedFastFlag luauGcTraceUdata{FFlag::LuauGcTraceUdata, true};

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    lua_newtable(L);
    int ref = lua_weakref(L, -1);
    lua_pop(L, 1);

    // An unsound embedder mark callback that fails to mark the embedder ref
    lua_setembeddergc(L, [](lua_State*, lua_EmbedderMark) {});

    lua_gc(L, LUA_GCCOLLECT, 0);
    REQUIRE(lua_getweakref(L, ref) == LUA_TNIL);
    lua_pop(L, 1);
}

TEST_CASE("WeakRefFullChain")
{
    ScopedFastFlag luauGcTraceUdata{FFlag::LuauGcTraceUdata, true};

    struct State
    {
        // Simulate an embedder-owned native object that owns a Luau object
        bool nativeObjectMarked = false;
        int callbackRef = LUA_REFNIL;

        // Extra state for testing
        int marksRequested = 0;
        int marksPerformed = 0;
    };
    State state;

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    lua_setthreaddata(L, &state);

    // When the userdata is marked, simulate marking the native object
    lua_setuserdatamark(
        L,
        42,
        [](lua_State* L, void*)
        {
            static_cast<State*>(lua_getthreaddata(L))->nativeObjectMarked = true;
        }
    );

    // If the native object is marked, mark the ref that it logically owns
    lua_setembeddergc(
        L,
        [](lua_State* L, lua_EmbedderMark markref)
        {
            State* s = static_cast<State*>(lua_getthreaddata(L));
            if (!markref)
            {
                // cycle reset
                s->nativeObjectMarked = false;
                s->marksRequested = 0;
                s->marksPerformed = 0;
            }
            else
            {
                // mark requested
                s->marksRequested++;
                if (s->nativeObjectMarked)
                {
                    s->marksPerformed++;
                    markref(L, s->callbackRef);
                }
            }
        }
    );

    // Userdata is reachable through the registry
    lua_newuserdatatagged(L, sizeof(int), 42);
    int udRef = lua_ref(L, -1);
    lua_pop(L, 1);

    // Create a table that is owned only by the userdata's native object
    lua_newtable(L);
    state.callbackRef = lua_weakref(L, -1);
    const void* tablePtr = lua_topointer(L, -1);
    lua_pop(L, 1);

    // Cycle 1: userdata alive -> native object marked -> table marked
    lua_gc(L, LUA_GCCOLLECT, 0);
    REQUIRE(lua_getweakref(L, state.callbackRef) == LUA_TTABLE);
    CHECK(lua_topointer(L, -1) == tablePtr);
    lua_pop(L, 1);
    CHECK(state.marksRequested == 2);
    CHECK(state.marksPerformed == 2);

    // Cycle 2: userdata unreachable -> ... -> table never marked and collected
    lua_unref(L, udRef);
    lua_gc(L, LUA_GCCOLLECT, 0);
    REQUIRE(lua_getweakref(L, state.callbackRef) == LUA_TNIL);
    lua_pop(L, 1);
    CHECK(state.marksRequested == 1);
    CHECK(state.marksPerformed == 0);
}

// provide alignment of 16 for userdata objects with size of 16 and up as long as the Luau allocation functions supports it
TEST_CASE("UserdataAlignment")
{
    const auto testAllocate = [](void* ud, void* ptr, size_t osize, size_t nsize) -> void*
    {
        if (nsize == 0)
        {
            ::operator delete(ptr, std::align_val_t(16));
            return nullptr;
        }
        else if (osize == 0)
        {
            return ::operator new(nsize, std::align_val_t(16));
        }

        // resize is unreachable in this test and is omitted
        return nullptr;
    };

    StateRef globalState(lua_newstate(testAllocate, nullptr), lua_close);
    lua_State* L = globalState.get();

    for (int size = 16; size <= 4096; size += 4)
    {
        for (int i = 0; i < 10; i++)
        {
            void* data = lua_newuserdata(L, size);
            LUAU_ASSERT(uintptr_t(data) % 16 == 0);
            lua_pop(L, 1);
        }

        for (int i = 0; i < 10; i++)
        {
            void* data = lua_newuserdatadtor(L, size, [](lua_State*, void* data) {});
            LUAU_ASSERT(uintptr_t(data) % 16 == 0);
            lua_pop(L, 1);
        }
    }
}

TEST_CASE("LightuserdataApi")
{
    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    void* value = (void*)0x12345678;

    lua_pushlightuserdatatagged(L, value, 1);
    CHECK(lua_lightuserdatatag(L, -1) == 1);
    CHECK(lua_tolightuserdatatagged(L, -1, 0) == nullptr);
    CHECK(lua_tolightuserdatatagged(L, -1, 1) == value);

    lua_setlightuserdataname(L, 1, "id");
    CHECK(!lua_getlightuserdataname(L, 0));
    CHECK(strcmp(lua_getlightuserdataname(L, 1), "id") == 0);
    CHECK(strcmp(luaL_typename(L, -1), "id") == 0);
    lua_pop(L, 1);

    lua_pushlightuserdatatagged(L, value, 0);
    lua_pushlightuserdatatagged(L, value, 1);
    CHECK(lua_rawequal(L, -1, -2) == 0);
    lua_pop(L, 2);

    // Check lightuserdata table key uniqueness
    lua_newtable(L);

    lua_pushlightuserdatatagged(L, value, 2);
    lua_pushinteger(L, 20);
    lua_settable(L, -3);
    lua_pushlightuserdatatagged(L, value, 3);
    lua_pushinteger(L, 30);
    lua_settable(L, -3);

    lua_pushlightuserdatatagged(L, value, 2);
    lua_gettable(L, -2);
    lua_pushinteger(L, 20);
    CHECK(lua_rawequal(L, -1, -2) == 1);
    lua_pop(L, 2);

    lua_pushlightuserdatatagged(L, value, 3);
    lua_gettable(L, -2);
    lua_pushinteger(L, 30);
    CHECK(lua_rawequal(L, -1, -2) == 1);
    lua_pop(L, 2);

    lua_pop(L, 1);

    // Still possible to rename the global lightuserdata name using a metatable
    lua_pushlightuserdata(L, value);
    CHECK(strcmp(luaL_typename(L, -1), "userdata") == 0);

    lua_createtable(L, 0, 1);
    lua_pushstring(L, "luserdata");
    lua_setfield(L, -2, "__type");
    lua_setmetatable(L, -2);

    CHECK(strcmp(luaL_typename(L, -1), "luserdata") == 0);
    lua_pop(L, 1);

    globalState.reset();
}

TEST_CASE("DebugApi")
{
    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    lua_pushnumber(L, 10);

    lua_Debug ar;
    CHECK(lua_getinfo(L, -1, "f", &ar) == 0);  // number is not a function
    CHECK(lua_getinfo(L, -10, "f", &ar) == 0); // not on stack
}

static int cYieldingIteratorContinuation(lua_State* L, int status)
{
    int index = luaL_checkinteger(L, 2);
    lua_pushinteger(L, index + 1);
    lua_pushinteger(L, index + 1);
    return 2;
}

static int cYieldingIterator(lua_State* L)
{
    int max = luaL_checkinteger(L, 1);
    int index = luaL_checkinteger(L, 2);

    if (index >= max)
        return 0; // nil: end iteration

    lua_pushinteger(L, index + 1);
    return lua_yield(L, 1);
}

TEST_CASE("Iter")
{
    runConformance(
        "iter.luau",
        [](lua_State* L)
        {
            setupNativeHelpers(L);

            lua_pushcclosurek(L, cYieldingIterator, "cYieldingIterator", 0, cYieldingIteratorContinuation);
            lua_setglobal(L, "cYieldingIterator");
        }
    );
}

TEST_CASE("IterFenv")
{
    runConformance("iter_fenv.luau");
}

const int kInt64Tag = 1;

static int64_t getInt64(lua_State* L, int idx)
{
    if (void* p = lua_touserdatatagged(L, idx, kInt64Tag))
        return *static_cast<int64_t*>(p);

    if (lua_isnumber(L, idx))
        return lua_tointeger(L, idx);

    luaL_typeerror(L, 1, "int64");
}

static void pushInt64(lua_State* L, int64_t value)
{
    void* p = lua_newuserdatatagged(L, sizeof(int64_t), kInt64Tag);

    luaL_getmetatable(L, "int64");
    lua_setmetatable(L, -2);

    *static_cast<int64_t*>(p) = value;
}

TEST_CASE("Userdata")
{
    runConformance(
        "userdata.luau",
        [](lua_State* L)
        {
            // create metatable with all the metamethods
            luaL_newmetatable(L, "int64");

            lua_pushliteral(L, "int64");
            lua_setfield(L, -2, "__type");

            // __index
            lua_pushcfunction(
                L,
                [](lua_State* L)
                {
                    void* p = luaL_checkudatatagged(L, 1, kInt64Tag);
                    const char* name = luaL_checkstring(L, 2);

                    if (strcmp(name, "value") == 0)
                    {
                        lua_pushnumber(L, double(*static_cast<int64_t*>(p)));
                        return 1;
                    }

                    luaL_error(L, "unknown field %s", name);
                },
                nullptr
            );
            lua_setfield(L, -2, "__index");

            // __newindex
            lua_pushcfunction(
                L,
                [](lua_State* L)
                {
                    void* p = luaL_checkudatatagged(L, 1, kInt64Tag);
                    const char* name = luaL_checkstring(L, 2);

                    if (strcmp(name, "value") == 0)
                    {
                        double value = luaL_checknumber(L, 3);
                        *static_cast<int64_t*>(p) = int64_t(value);
                        return 0;
                    }

                    luaL_error(L, "unknown field %s", name);
                },
                nullptr
            );
            lua_setfield(L, -2, "__newindex");

            // __eq
            lua_pushcfunction(
                L,
                [](lua_State* L)
                {
                    lua_pushboolean(L, getInt64(L, 1) == getInt64(L, 2));
                    return 1;
                },
                nullptr
            );
            lua_setfield(L, -2, "__eq");

            // __lt
            lua_pushcfunction(
                L,
                [](lua_State* L)
                {
                    lua_pushboolean(L, getInt64(L, 1) < getInt64(L, 2));
                    return 1;
                },
                nullptr
            );
            lua_setfield(L, -2, "__lt");

            // __le
            lua_pushcfunction(
                L,
                [](lua_State* L)
                {
                    lua_pushboolean(L, getInt64(L, 1) <= getInt64(L, 2));
                    return 1;
                },
                nullptr
            );
            lua_setfield(L, -2, "__le");

            // __add
            lua_pushcfunction(
                L,
                [](lua_State* L)
                {
                    pushInt64(L, getInt64(L, 1) + getInt64(L, 2));
                    return 1;
                },
                nullptr
            );
            lua_setfield(L, -2, "__add");

            // __sub
            lua_pushcfunction(
                L,
                [](lua_State* L)
                {
                    pushInt64(L, getInt64(L, 1) - getInt64(L, 2));
                    return 1;
                },
                nullptr
            );
            lua_setfield(L, -2, "__sub");

            // __mul
            lua_pushcfunction(
                L,
                [](lua_State* L)
                {
                    pushInt64(L, getInt64(L, 1) * getInt64(L, 2));
                    return 1;
                },
                nullptr
            );
            lua_setfield(L, -2, "__mul");

            // __div
            lua_pushcfunction(
                L,
                [](lua_State* L)
                {
                    // ideally we'd guard against 0 but it's a test so eh
                    pushInt64(L, getInt64(L, 1) / getInt64(L, 2));
                    return 1;
                },
                nullptr
            );
            lua_setfield(L, -2, "__div");

            // __idiv
            lua_pushcfunction(
                L,
                [](lua_State* L)
                {
                    // for testing we use different semantics here compared to __div: __idiv rounds to negative inf, __div truncates (rounds to zero)
                    // additionally, division loses precision here outside of 2^53 range
                    // we do not necessarily recommend this behavior in production code!
                    pushInt64(L, int64_t(floor(double(getInt64(L, 1)) / double(getInt64(L, 2)))));
                    return 1;
                },
                nullptr
            );
            lua_setfield(L, -2, "__idiv");

            // __mod
            lua_pushcfunction(
                L,
                [](lua_State* L)
                {
                    // ideally we'd guard against 0 and INT64_MIN but it's a test so eh
                    pushInt64(L, getInt64(L, 1) % getInt64(L, 2));
                    return 1;
                },
                nullptr
            );
            lua_setfield(L, -2, "__mod");

            // __pow
            lua_pushcfunction(
                L,
                [](lua_State* L)
                {
                    pushInt64(L, int64_t(pow(double(getInt64(L, 1)), double(getInt64(L, 2)))));
                    return 1;
                },
                nullptr
            );
            lua_setfield(L, -2, "__pow");

            // __unm
            lua_pushcfunction(
                L,
                [](lua_State* L)
                {
                    pushInt64(L, -getInt64(L, 1));
                    return 1;
                },
                nullptr
            );
            lua_setfield(L, -2, "__unm");

            // __tostring
            lua_pushcfunction(
                L,
                [](lua_State* L)
                {
                    int64_t value = getInt64(L, 1);
                    std::string str = std::to_string(value);
                    lua_pushlstring(L, str.c_str(), str.length());
                    return 1;
                },
                nullptr
            );
            lua_setfield(L, -2, "__tostring");

            // ctor
            lua_pushcfunction(
                L,
                [](lua_State* L)
                {
                    double v = luaL_checknumber(L, 1);
                    pushInt64(L, int64_t(v));
                    return 1;
                },
                "int64"
            );
            lua_setglobal(L, "int64");
        }
    );
}

TEST_CASE("SafeEnv")
{
    runConformance("safeenv.luau");
}

TEST_CASE("Native")
{
    // This tests requires code to run natively, otherwise all 'is_native' checks will fail
    if (!codegen || !luau_codegen_supported())
        return;

    // the CLI and embedders run with dead store elimination's restore hints, which exitRestoresTag needs
    ScopedFastFlag dseRestoreHints{FFlag::LuauCodegenDseRestoreHints, true};

    luwu_CompileOptions copts = defaultOptions();

    SUBCASE("Checked")
    {
        FFlag::DebugLuauAbortingChecks.value = true;

        SUBCASE("O0")
        {
            copts.optimizationLevel = 0;
        }
        SUBCASE("O1")
        {
            copts.optimizationLevel = 1;
        }
        SUBCASE("O2")
        {
            copts.optimizationLevel = 2;
        }
    }

    SUBCASE("Regular")
    {
        FFlag::DebugLuauAbortingChecks.value = false;

        SUBCASE("O0")
        {
            copts.optimizationLevel = 0;
        }
        SUBCASE("O1")
        {
            copts.optimizationLevel = 1;
        }
        SUBCASE("O2")
        {
            copts.optimizationLevel = 2;
        }
    }

    runConformance(
        "native.luau",
        [](lua_State* L)
        {
            setupNativeHelpers(L);
        },
        nullptr,
        nullptr,
        &copts
    );
}

// Single-steps `source`, pauses it once, and continues without single-stepping. Returns the script's result as a string.
// The pause comes at the `target`th single-step hook, or at the `target`th interrupt when `pauseInInterrupt` is set.
static std::string runWithSingleStepPause(const char* source, bool native, bool pauseInInterrupt, int target, bool& paused)
{
    static int remaining;
    remaining = target;

    paused = false;

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    if (native)
        luau_codegen_create(L);

    luaL_openlibs(L);

    if (pauseInInterrupt)
        lua_callbacks(L)->interrupt = [](lua_State* L, int gc)
        {
            if (gc < 0 && remaining > 0 && --remaining == 0)
                lua_break(L);
        };
    else
        lua_callbacks(L)->debugstep = [](lua_State* L, lua_Debug* ar)
        {
            if (remaining > 0 && --remaining == 0)
                lua_break(L);
        };

    lua_State* T = lua_newthread(L);

    luwu_CompileOptions copts = defaultOptions();
    copts.optimizationLevel = 1;
    copts.typeInfoLevel = 1;

    size_t bytecodeSize = 0;
    char* bytecode = luwu_compile(source, strlen(source), &copts, &bytecodeSize);
    int result = luau_load(T, "=SingleStepPause", bytecode, bytecodeSize, 0);
    free(bytecode);
    REQUIRE(result == LUA_OK);

    if (native)
        luau_codegen_compile(T, -1);

    lua_singlestep(T, true);
    int status = lua_resume(T, nullptr, 0);

    if (status == LUA_BREAK)
    {
        paused = true;
        lua_singlestep(T, false);
        status = lua_resume(T, nullptr, 0);
    }

    REQUIRE(status == LUA_OK);
    return luaL_tolstring(T, -1, nullptr);
}

TEST_CASE("NativeResumeAfterSingleStepPause")
{
    if (!codegen || !luau_codegen_supported())
        return;

    // pcall marks the function it calls to run natively even during single-stepping
    const char* arithmetic = R"(
        local function f(a: number, b: number, t: {number})
            local x = a * 2 + b
            local y = x * x - a
            local z = t[1] + t[2] * y
            t[3] = z + x
            return x + y + z + t[3]
        end
        return select(2, pcall(f, 3, 4, {5, 6}))
    )";

    // The interpreter calls the interrupt callback at the end of a numeric loop and native code calls it at the start
    const char* loop = R"(
        local function f(a: number, b: number)
            local s = 0
            local x = a / 3
            for i = 1, b do
                local q = x * i
                s = s + q * q - i
            end
            return s + x
        end
        return select(2, pcall(f, 3, 9))
    )";

    // Single-stepping can also pause after a nested call returns to the function
    const char* nested = R"(
        local function g(a: number, b: number): number
            return a * b + 1
        end
        local function f(a: number, b: number)
            local x = a * 2 + b
            local y = g(x, a) * x
            local z = y * y - x
            return x + y + z * a
        end
        return select(2, pcall(f, 3, 4))
    )";

    for (const char* source : {arithmetic, loop, nested})
    {
        for (bool pauseInInterrupt : {false, true})
        {
            bool paused = false;
            std::string expected = runWithSingleStepPause(source, /* native */ false, pauseInInterrupt, 0, paused);
            CHECK(!paused);

            int target = 1;

            for (;; target++)
            {
                std::string actual = runWithSingleStepPause(source, /* native */ true, pauseInInterrupt, target, paused);

                CAPTURE(std::string(source));
                CAPTURE(pauseInInterrupt);
                CAPTURE(target);
                CHECK(actual == expected);

                // A script that finishes before the pause means every pause has been tried
                if (!paused)
                    break;
            }

            CHECK(target > 3);
        }
    }
}

TEST_CASE("NativeIntegerSpills")
{
    luwu_CompileOptions copts = defaultOptions();

    SUBCASE("O0")
    {
        copts.optimizationLevel = 0;
    }
    SUBCASE("O1")
    {
        copts.optimizationLevel = 1;
    }
    SUBCASE("O2")
    {
        copts.optimizationLevel = 2;
    }

    runConformance("native_integer_spills.luau", nullptr, nullptr, nullptr, &copts);
}

TEST_CASE("NativeTypeAnnotations")
{
    // This tests requires code to run natively, otherwise all 'is_native' checks will fail
    if (!codegen || !luau_codegen_supported())
        return;

    runConformance(
        "native_types.luau",
        [](lua_State* L)
        {
            setupNativeHelpers(L);
            setupVectorHelpers(L);
        }
    );
}

TEST_CASE("NativeUserdata")
{
    luwu_CompileOptions copts = defaultOptions();
    Luau::CodeGen::CompilationOptions nativeOpts = defaultCodegenOptions();

    static const char* kUserdataCompileTypes[] = {"vec2", "color", "mat3", "vertex", nullptr};
    copts.userdataTypes = kUserdataCompileTypes;

    SUBCASE("NoIrHooks")
    {
        SUBCASE("O0")
        {
            copts.optimizationLevel = 0;
        }
        SUBCASE("O1")
        {
            copts.optimizationLevel = 1;
        }
        SUBCASE("O2")
        {
            copts.optimizationLevel = 2;
        }
    }
    SUBCASE("IrHooks")
    {
        nativeOpts.hooks.vectorAccessBytecodeType = vectorAccessBytecodeType;
        nativeOpts.hooks.vectorNamecallBytecodeType = vectorNamecallBytecodeType;
        nativeOpts.hooks.vectorAccess = vectorAccess;
        nativeOpts.hooks.vectorNamecall = vectorNamecall;

        nativeOpts.hooks.userdataAccessBytecodeType = userdataAccessBytecodeType;
        nativeOpts.hooks.userdataMetamethodBytecodeType = userdataMetamethodBytecodeType;
        nativeOpts.hooks.userdataNamecallBytecodeType = userdataNamecallBytecodeType;
        nativeOpts.hooks.userdataAccess = userdataAccess;
        nativeOpts.hooks.userdataMetamethod = userdataMetamethod;
        nativeOpts.hooks.userdataNamecall = userdataNamecall;

        nativeOpts.userdataTypes = kUserdataRunTypes;

        SUBCASE("O0")
        {
            copts.optimizationLevel = 0;
        }
        SUBCASE("O1")
        {
            copts.optimizationLevel = 1;
        }
        SUBCASE("O2")
        {
            copts.optimizationLevel = 2;
        }
    }

    runConformance(
        "native_userdata.luau",
        [](lua_State* L)
        {
            Luau::CodeGen::setUserdataRemapper(
                L,
                kUserdataRunTypes,
                [](void* context, const char* str, size_t len) -> uint8_t
                {
                    const char** types = (const char**)context;

                    uint8_t index = 0;

                    std::string_view sv{str, len};

                    for (; *types; ++types)
                    {
                        if (sv == *types)
                            return index;

                        index++;
                    }

                    return 0xff;
                }
            );

            setupVectorHelpers(L);
            setupUserdataHelpers(L);
        },
        nullptr,
        nullptr,
        &copts,
        false,
        &nativeOpts
    );
}

TEST_CASE("UserdataDirectAccess")
{
    // Reset global state
    nameToAtom.clear();
    nextAtomId = 1;
    atomToDirectSlot.clear();

    runConformance(
        "udata_direct.luau",
        [](lua_State* L)
        {
            lua_callbacks(L)->useratom = [](lua_State* L, const char* s, size_t l) -> int16_t
            {
                return getOrCreateAtom(std::string(s, l));
            };

            setupVectorHelpers(L);
            setupUserdataHelpers(L);

            SUBCASE("DirectAccess")
            {
                int vec2Ok = lua_registeruserdatadirectaccess(L, kTagVec2, vec2DirectIndex, vec2DirectNewindex, vec2DirectNamecall);
                REQUIRE(vec2Ok == 1);

                int vertexOk = lua_registeruserdatadirectaccess(L, kTagVertex, vertexDirectIndex, vertexDirectNewindex, vertexDirectNamecall);
                REQUIRE(vertexOk == 1);
            }

            SUBCASE("ValidateMetatable")
            {
                // Check that metatable behavior matches the direct access setup
            }
        }
    );
}

// Luwu Traits (rfcs/classes/traits.md)
// Luwu class reflection (rfcs/classes): class.member, class.members, class.fields, class.traits and class.Member
TEST_CASE("ClassMembers")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::DebugLuwuBundles, false},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::LuwuDefaultArguments, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    runConformance("class_members.luwu", setcatchbugs);

    // methods and initializers are inlined into code outside their class
    luwu_CompileOptions optimized = defaultOptions();
    optimized.optimizationLevel = 2;
    runConformance("class_members.luwu", setcatchbugs, nullptr, nullptr, &optimized);
}

// Luwu class reflection (rfcs/classes) of Luwu bundles, which have members only when the `bundle` library is on
TEST_CASE("ClassMembersOfBundles")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    runConformance("class_members_bundles.luwu");
}

// Luwu class reflection (rfcs/classes) with Luwu Tags (rfcs/tags.md)
TEST_CASE("ClassMembersOfTags")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::DebugLuwuBundles, false},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::LuwuDefaultArguments, true},
        {FFlag::DebugLuwuTags, true},
    };

    runConformance("class_members_tags.luwu");
}

TEST_CASE("Traits")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        // trait and primary constructor parameter defaults are function parameter defaults
        {FFlag::LuwuDefaultArguments, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuGenericNominals, true},
    };

    runConformance("traits.luwu");
}

static void runClassesFixesConformance(const char* name);

// Luwu Nested Declarations (rfcs/nested-declarations.md): classes and traits declared in class and trait bodies
TEST_CASE("NestedDeclarations")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    luwu_CompileOptions optimized = defaultOptions();
    optimized.optimizationLevel = 2;

    runConformance("nested_declarations.luwu");
    // methods are inlined into code outside their class
    runConformance("nested_declarations.luwu", nullptr, nullptr, nullptr, &optimized);
}

// Luwu Classes (rfcs/classes): const class fields the compiler folds, and calls through `Outer.Inner`
TEST_CASE("ClassConstants")
{
    ScopedFastFlag sffs[] = {{FFlag::DebugLuwuNestedDeclarations, true}, {FFlag::DebugLuwuClassesInFunctions, true}};
    runClassesFixesConformance("class_constants.luwu");
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): bare nested names in patterns
TEST_CASE("NestedDeclarationsInPatterns")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuDestructuring, true},
    };

    runConformance("nested_patterns.luwu");
}

// Luwu Enums (rfcs/nested-declarations.md): enums, which only their variants implement, and `variant` in traits
TEST_CASE("Enums")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    runConformance("enums.luwu");
}

// Luwu Traits (rfcs/classes/traits.md): private access survives inlining, which only -O2 does
TEST_CASE("TraitsPrivateInlining")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuDefaultArguments, true},
        {FFlag::LuwuNonePrimitive, true},
    };

    luwu_CompileOptions copts = defaultOptions();
    copts.optimizationLevel = 2;
    runConformance("traits_private_inlining.luwu", nullptr, nullptr, nullptr, &copts);
}

// Luwu Traits (rfcs/classes/traits.md): a trait's methods give the same results inlined (-O2) and called (-O0 and -O1)
TEST_CASE("TraitsInlining")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuDefaultArguments, true},
        {FFlag::LuwuNonePrimitive, true},
    };

    for (int level : {0, 1, 2})
    {
        luwu_CompileOptions copts = defaultOptions();
        copts.optimizationLevel = level;
        runConformance("traits_inlining.luwu", nullptr, nullptr, nullptr, &copts);
    }
}

// Luwu Traits (rfcs/classes/traits.md): a trait's functions use its private members on any value implementing it
TEST_CASE("TraitsPrivate")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuDefaultArguments, true},
        {FFlag::LuwuNonePrimitive, true},
    };

    // the compiler makes the classes' copies of a trait's functions, and may inline calls between them at -O2
    for (int level : {0, 1, 2})
    {
        luwu_CompileOptions copts = defaultOptions();
        copts.optimizationLevel = level;
        runConformance("traits_private.luwu", nullptr, nullptr, nullptr, &copts);
    }
}

// Luwu Traits (rfcs/classes/traits.md): a nil class parameter passed on to a trait's parameter leaves the field with the
// trait's default
TEST_CASE("TraitForwardedArguments")
{
    ScopedFastFlag sffs[]{
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    // constructions are inlined at -O2 only
    for (int level : {0, 1, 2})
    {
        luwu_CompileOptions copts = defaultOptions();
        copts.optimizationLevel = level;
        runConformance("traits_forwarded_arguments.luwu", nullptr, nullptr, nullptr, &copts);
    }
}

// Luwu Traits (rfcs/classes/traits.md): every metamethod but `__call` works on class and trait values like on objects
TEST_CASE("ValueMetamethods")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
    };

    runConformance("value_metamethods.luwu");
}

TEST_CASE("TraitsClassValues")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuTableDiscard, true},
    };

    runConformance("traits_class_values.luwu");
}

// Luwu Traits (rfcs/classes/traits.md): a class's copy of a trait method keeps the breakpoints set in the original
TEST_CASE("TraitsDebugger")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuDefaultArguments, true},
        {FFlag::LuwuGenericNominals, true},
    };

    static int breakhits = 0;
    breakhits = 0;

    luwu_CompileOptions copts = defaultOptions();
    copts.debugLevel = 2;
    copts.optimizationLevel = 0;

    runConformance(
        "traits_debugger.luwu",
        [](lua_State* L)
        {
            // every hit just continues
            lua_callbacks(L)->debugbreak = [](lua_State* L, lua_Debug* ar)
            {
                breakhits++;
            };

            lua_pushcclosurek(
                L,
                [](lua_State* L) -> int
                {
                    int line = luaL_checkinteger(L, 1);

                    lua_Debug ar = {};
                    lua_getinfo(L, lua_stackdepth(L) - 1, "f", &ar);

                    lua_breakpoint(L, -1, line, true);
                    return 0;
                },
                "breakpoint",
                0,
                nullptr
            );
            lua_setglobal(L, "breakpoint");
        },
        nullptr,
        nullptr,
        &copts,
        /* skipCodegen */ true
    );

    // Cat's copy, Dog's copy, and Cat's again through the trait
    CHECK(breakhits == 3);
}

// Luwu Traits (rfcs/classes/traits.md): reloading traits, passing them off as classes, odd member order, traits as
// values, and classes implementing a trait from chunks the trait's own code loads
TEST_CASE("CursedClasses")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuDefaultArguments, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuGenericNominals, true},
    };

    runConformance("cursed_classes.luwu");
}

static std::string joinNames(const std::set<std::string>& names)
{
    std::string joined;
    for (const std::string& name : names)
        joined += name + " ";
    return joined;
}

// The public members a builtin class's objects have in the VM, metamethods included. Static members come after them.
static std::string vmClassMembers(const Class* classdef)
{
    std::set<std::string> names;
    for (uint32_t i = 0; i < classdef->objectmembercount; i++)
    {
        const TString* name = classdef->members[i].name;
        if (name && !(classdef->members[i].flags & LBC_CLASSMEMBER_PRIVATE))
            names.insert(getstr(name));
    }
    return joinNames(names);
}

// The public members the type checker gives the objects of a declared class: their properties, except `__init`, which
// can't be read, and the metamethods in their metatable
static std::string declaredObjectMembers(Luau::TypeId objectType)
{
    std::set<std::string> names;
    const Luau::ExternType* object = Luau::get<Luau::ExternType>(Luau::follow(objectType));
    REQUIRE(object);

    for (const auto& prop : object->props())
    {
        if (!prop.second.isPrivate && prop.first != "__init")
            names.insert(prop.first);
    }

    if (object->metatable)
    {
        const Luau::TableType* metatable = Luau::get<Luau::TableType>(Luau::follow(*object->metatable));
        REQUIRE(metatable);
        for (const auto& metamethod : metatable->props)
            names.insert(metamethod.first);
    }
    return joinNames(names);
}

// The public members of the objects of the class value `classValue` (see declaredObjectMembers)
static std::string declaredClassMembers(Luau::TypeId classValue)
{
    const Luau::ExternType* value = Luau::get<Luau::ExternType>(Luau::follow(classValue));
    REQUIRE(value);
    REQUIRE(value->relation);
    const Luau::Obj* obj = Luau::get_if<Luau::Obj>(&*value->relation);
    REQUIRE(obj);
    return declaredObjectMembers(obj->ty);
}

// The declared class value named `name` in the library table
static std::optional<Luau::TypeId> declaredClassValue(const Luau::TableType* library, const std::string& name)
{
    auto declared = library->props.find(name);
    if (declared == library->props.end() || !declared->second.readTy)
        return std::nullopt;
    return declared->second.readTy;
}

// Luwu collections, bundles and try expressions: the builtin definitions declare each class the VM builds, with exactly
// its public members. The collections classes are in the `collections` table, and `Some`, `Ok` and `Err` are globals.
// A bundle class is a type the `bundle` library exports, since the library's table holds only functions. The error
// variants are in the `Error` table, and `integer.Mode` in the `integer` library.
TEST_CASE("BuiltinClassDeclarationsMatchTheVm")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true},
        {FFlag::LuauIntegerType2, true},
        {FFlag::DebugLuwuIntegers, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::DebugLuwuUnicodeText, true},
    };

    Luau::NullFileResolver fileResolver;
    Luau::NullConfigResolver configResolver;
    Luau::Frontend frontend{Luau::SolverMode::New, &fileResolver, &configResolver};
    Luau::registerBuiltinGlobals(frontend, frontend.globals);

    const Luau::TableType* library = Luau::get<Luau::TableType>(Luau::follow(Luau::getGlobalBinding(frontend.globals, "collections")));
    REQUIRE(library);
    // `Error` is a trait whose `own const` members are its variants and `Context`
    const Luau::ExternType* errors = Luau::get<Luau::ExternType>(Luau::follow(Luau::getGlobalBinding(frontend.globals, "Error")));
    REQUIRE(errors);
    const Luau::TableType* integers = Luau::get<Luau::TableType>(Luau::follow(Luau::getGlobalBinding(frontend.globals, "integer")));
    REQUIRE(integers);
    const auto& bundleTypes = frontend.globals.globalScope->importedTypeBindings["bundle"];
    auto declaredErrorMember = [&](const std::string& name) -> std::optional<Luau::TypeId>
    {
        auto member = errors->props().find(name);
        if (member == errors->props().end() || !member->second.readTy)
            return std::nullopt;
        return member->second.readTy;
    };

    StateRef state(luaL_newstate(), lua_close);
    luaL_openlibs(state.get());

    for (int kind = 0; kind < LUWU_BUILTIN__COUNT; kind++)
    {
        const Class* classdef = state->global->builtinclasses[kind];
        REQUIRE(classdef);
        std::string name = getstr(classdef->name);
        INFO(name);

        // an internal class (`Groups`, what `v:groups(n)` gives) is opaque, and the library doesn't export it
        if (classdef->isopaque)
        {
            CHECK_FALSE(declaredClassValue(library, name));
            continue;
        }

        if (kind <= LUWU_BUILTIN_BIGBUNDLE)
        {
            auto declaredBundle = bundleTypes.find(name);
            REQUIRE(declaredBundle != bundleTypes.end());
            CHECK_EQ(declaredObjectMembers(declaredBundle->second.type), vmClassMembers(classdef));
            continue;
        }

        // Luwu class reflection (rfcs/classes): `class.Member` and `class.Path` are the `class` module's exports
        if (kind == LUWU_BUILTIN_CLASSMEMBER || kind == LUWU_BUILTIN_CLASSPATH)
        {
            const char* exported = kind == LUWU_BUILTIN_CLASSMEMBER ? "Member" : "Path";
            std::optional<Luau::TypeFun> declaredType = frontend.globals.globalScope->lookupImportedType("class", exported);
            REQUIRE(declaredType);
            CHECK_EQ(declaredObjectMembers(declaredType->type), vmClassMembers(classdef));
            continue;
        }

        bool isGlobal = kind == LUWU_BUILTIN_SOME || kind == LUWU_BUILTIN_OK || kind == LUWU_BUILTIN_ERR || kind == LUWU_BUILTIN_OPTION ||
                        kind == LUWU_BUILTIN_RESULT;
        // `Error.Context` is in `Error` without being a variant
        bool inError = kind == LUWU_BUILTIN_ERRORCONTEXT || (kind >= LUWU_BUILTIN_ERR_FIRST && kind <= LUWU_BUILTIN_ERR_LAST);
        std::optional<Luau::TypeId> declared;
        if (isGlobal)
            declared = Luau::getGlobalBinding(frontend.globals, name.c_str());
        else if (inError)
            declared = declaredErrorMember(name);
        else if (kind == LUWU_BUILTIN_INTEGERMODE)
            declared = declaredClassValue(integers, name);
        else
            declared = declaredClassValue(library, name);
        REQUIRE(declared);
        CHECK_EQ(declaredClassMembers(*declared), vmClassMembers(classdef));
    }
}

TEST_CASE("Collections")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuRuntimeTypesLibrary, true},
    };

    runConformance("collections.luwu");
}

// Luwu Text: `collections.Text`, UTF-8 text stored as `u8` integers
TEST_CASE("Text")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuIntegers, true},
        {FFlag::DebugLuwuUnicodeText, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuMatchExpressions, true},
    };

    runConformance("text.luwu");
}

// Luwu Serialization (rfcs/serialization.md): serialization.Json, opened as luaopen_require would
TEST_CASE("SerializationJson")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::DebugLuwuSerialization, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    runConformance(
        "serialization_json.luwu",
        [](lua_State* L)
        {
            // Calls a function with arguments in a new thread, like a host's `task.spawn`: `spawnthread(f, ...)`. The
            // arguments stay on the calling thread's stack while the new thread runs. Returns whether it finished, and
            // its error.
            lua_CFunction spawnThread = [](lua_State* L)
            {
                int count = lua_gettop(L);
                lua_State* thread = lua_newthread(L);
                for (int i = 1; i <= count; i++)
                    lua_xpush(L, thread, i);

                int status = lua_resume(thread, L, count - 1);
                lua_pushboolean(L, status == LUA_OK);
                if (status == LUA_OK)
                    return 1;
                lua_xpush(thread, L, -1);
                return 2;
            };
            lua_pushcfunction(L, spawnThread, "spawnthread");
            lua_setglobal(L, "spawnthread");
            lua_pop(L, luaopen_serialization(L));
        }
    );
}

// Luwu ast library: parsing source into node objects, queried and matched with `is` patterns
TEST_CASE("AstLibrary")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuRuntimeTypesLibrary, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuStringExtensions, true},
        {FFlag::LuwuTableComprehensions, true},
        {FFlag::DebugLuwuIntegers, true},
        {FFlag::DebugLuwuAstLibrary, true},
        {FFlag::LuauExportValueSyntax, true},
    };

    runConformance(
        "ast.luwu",
        [](lua_State* L)
        {
            lua_pop(L, luaopen_ast(L));
        }
    );
}

// Luwu ast library: the host's interrupt and memory limit stop its parses, walks and printing
TEST_CASE("AstLibraryInterrupts")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuAstLibrary, true},
    };

    static int callsleft;
    static int calls;
    static int callback;

    // stop_after(calls, f): whether an interrupt that raises on its `calls`th call stopped `f`
    auto stopafter = [](lua_State* L) -> int
    {
        callsleft = luaL_checkinteger(L, 1);
        luaL_checktype(L, 2, LUA_TFUNCTION);
        lua_callbacks(L)->interrupt = [](lua_State* L, int gc)
        {
            if (gc < 0 && --callsleft == 0)
                luaL_error(L, "stopped");
        };
        lua_settop(L, 2);
        int status = lua_pcall(L, 0, 0, 0);
        lua_callbacks(L)->interrupt = nullptr;
        lua_pushboolean(L, status == LUA_ERRRUN && strstr(lua_tostring(L, -1), "stopped") != nullptr);
        return 1;
    };

    // during(callback, f): runs `f` with an interrupt that calls `callback`, and gives how many times it did
    auto during = [](lua_State* L) -> int
    {
        luaL_checktype(L, 1, LUA_TFUNCTION);
        luaL_checktype(L, 2, LUA_TFUNCTION);
        lua_settop(L, 2);
        callback = lua_ref(L, 1);
        calls = 0;
        lua_callbacks(L)->interrupt = [](lua_State* L, int gc)
        {
            // only the library's work: the VM calls the interrupt from Luwu functions
            lua_Debug ar = {};
            bool fromlibrary = gc < 0 && lua_getinfo(L, 0, "s", &ar) && strcmp(ar.what, "C") == 0;
            if (!fromlibrary)
                return;

            auto interrupt = lua_callbacks(L)->interrupt;
            lua_callbacks(L)->interrupt = nullptr;
            ++calls;
            luaL_checkstack(L, 1, "interrupt");
            lua_getref(L, callback);
            int status = lua_pcall(L, 0, 0, 0);
            if (status != LUA_OK)
                lua_pop(L, 1);
            lua_callbacks(L)->interrupt = interrupt;
        };
        lua_call(L, 0, 0);
        lua_callbacks(L)->interrupt = nullptr;
        lua_unref(L, callback);
        lua_pushinteger(L, calls);
        return 1;
    };

    auto collect = [](lua_State* L) -> int
    {
        lua_gc(L, LUA_GCCOLLECT, 0);
        return 0;
    };

    static lua_CFunction functions[] = {stopafter, during, collect};
    runConformance(
        "ast_interrupt.luwu",
        [](lua_State* L)
        {
            lua_pop(L, luaopen_ast(L));
            lua_pushcfunction(L, functions[0], "stop_after");
            lua_setglobal(L, "stop_after");
            lua_pushcfunction(L, functions[1], "during");
            lua_setglobal(L, "during");
            lua_pushcfunction(L, functions[2], "collect");
            lua_setglobal(L, "collect");
        },
        nullptr,
        lua_newstate(limitedRealloc, nullptr)
    );
}

// Luwu ast library: a parse's memory counts toward the host's limit, and a replaced parse is collected
TEST_CASE("AstLibraryMemory")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuAstLibrary, true},
        {FFlag::LuwuIfLocal, true},
    };

    struct Budget
    {
        size_t used = 0;
        double limit = HUGE_VAL;
        // allocations that succeed before one fails, or -1 to fail none
        int countdown = -1;
    };
    static Budget budget;
    budget = Budget();

    auto limitedtotal = [](void* ud, void* ptr, size_t osize, size_t nsize) -> void*
    {
        Budget* budget = static_cast<Budget*>(ud);
        if (nsize == 0)
        {
            budget->used -= osize;
            free(ptr);
            return nullptr;
        }
        if (nsize > osize && double(budget->used + (nsize - osize)) > budget->limit)
            return nullptr;
        if (nsize > osize && budget->countdown >= 0 && budget->countdown-- == 0)
            return nullptr;
        void* block = realloc(ptr, nsize);
        if (block)
            budget->used += nsize - osize;
        return block;
    };

    runConformance(
        "ast_memory.luwu",
        [](lua_State* L)
        {
            lua_pop(L, luaopen_ast(L));
            lua_pushcfunction(
                L,
                [](lua_State* L) -> int
                {
                    lua_pushnumber(L, double(budget.used));
                    return 1;
                },
                "used"
            );
            lua_setglobal(L, "used");
            lua_pushcfunction(
                L,
                [](lua_State* L) -> int
                {
                    budget.limit = luaL_checknumber(L, 1);
                    return 0;
                },
                "limit"
            );
            lua_setglobal(L, "limit");
            lua_pushcfunction(
                L,
                [](lua_State* L) -> int
                {
                    budget.countdown = luaL_checkinteger(L, 1);
                    return 0;
                },
                "failafter"
            );
            lua_setglobal(L, "failafter");
            lua_pushcfunction(
                L,
                [](lua_State* L) -> int
                {
                    lua_gc(L, LUA_GCCOLLECT, 0);
                    return 0;
                },
                "collect"
            );
            lua_setglobal(L, "collect");
        },
        nullptr,
        lua_newstate(limitedtotal, &budget)
    );

    // closing the state gave back every page
    CHECK(budget.used == 0);
}

// Luwu ast library: every kind of node, the syntax of feature flags included
TEST_CASE("AstLibrarySyntax")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::LuwuTableComprehensions, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::DebugLuwuTags, true},
        {FFlag::LuauExportValueSyntax, true},
        {FFlag::DebugLuwuPoperators, true},
        {FFlag::DebugLuwuOkOperators, true},
        {FFlag::DebugLuwuIntegers, true},
        {FFlag::LuwuStringExtensions, true},
        {FFlag::LuwuDefaultArguments, true},
        {FFlag::LuwuAttributesEverywhere, true},
        {FFlag::LuwuTableFunctionFields, true},
        {FFlag::LuwuComparisonChaining, true},
        {FFlag::DebugLuwuAstLibrary, true},
        {FFlag::DebugLuwuFinalBindings, true},
    };

    runConformance(
        "ast_syntax.luwu",
        [](lua_State* L)
        {
            lua_pop(L, luaopen_ast(L));
        }
    );
}

// Luwu Serialization (rfcs/serialization.md): `collections`' data structures, lossy and lossless, in every format
TEST_CASE("SerializationCollections")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::DebugLuwuSerialization, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::DebugLuwuRuntimeTypesLibrary, true},
    };

    runConformance(
        "serialization_collections.luwu",
        [](lua_State* L)
        {
            lua_pop(L, luaopen_serialization(L));
        }
    );
}

// Luwu Serialization (rfcs/serialization.md): serialization.Luwon
TEST_CASE("SerializationLuwon")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::DebugLuwuSerialization, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuDefaultArguments, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuNamelessFields, true},
    };

    runConformance(
        "serialization_luwon.luwu",
        [](lua_State* L)
        {
            lua_pop(L, luaopen_serialization(L));
        }
    );
}

// Luwu Serialization (rfcs/serialization.md) and Luwu Nested Declarations (rfcs/nested-declarations.md): runtime inlining and
// decoded objects whose classes share a name
TEST_CASE("SerializationInlining")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuauCIProto, true},
        {FFlag::LuauPromoteProto, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::DebugLuwuSerialization, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuDefaultArguments, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuNamelessFields, true},
        {FFlag::DebugLuwuTags, true},
    };
    bool trustsAnnotations = false;
    SUBCASE("ChecksAnnotations") {}
    SUBCASE("TrustsAnnotations")
    {
        trustsAnnotations = true;
    }
    ScopedFastFlag trust{FFlag::DebugLuwuCompilerTrustsTypeAnnotations, trustsAnnotations};

    luwu_CompileOptions copts = runtimeInliningOptions();
    bool wasEnabled = runtimeInlining;
    runtimeInlining = true;
    runConformance(
        "serialization_inlining.luwu",
        [](lua_State* L)
        {
            lua_pop(L, luaopen_serialization(L));
            lua_pushcfunction(
                L,
                [](lua_State* L)
                {
                    const Proto* proto = static_cast<const Closure*>(lua_topointer(L, 1))->l.p;
                    bool inlined = proto->deoptimized != nullptr;
                    // the compiler starts a method it inlined with a check of the object's class
                    for (int pc = 0; pc < proto->sizecode; pc += Luau::getOpLength(LuauOpcode(LUAU_INSN_OP(proto->code[pc]))))
                        inlined |= LUAU_INSN_OP(proto->code[pc]) == LOP_CHECKSELFCLASS;
                    lua_pushboolean(L, inlined);
                    return 1;
                },
                "was_inlined"
            );
            lua_setglobal(L, "was_inlined");
        },
        nullptr,
        nullptr,
        &copts
    );
    runtimeInlining = wasEnabled;
}

// Luwu Serialization (rfcs/serialization.md) and Luwu Tags (rfcs/tags.md): tags in Luwon data files
TEST_CASE("SerializationTags")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::DebugLuwuSerialization, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuDefaultArguments, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuNamelessFields, true},
        {FFlag::DebugLuwuTags, true},
    };

    runConformance(
        "serialization_tags.luwu",
        [](lua_State* L)
        {
            lua_pop(L, luaopen_serialization(L));
        }
    );
}

// Luwu Serialization (rfcs/serialization.md) and Luwu Integers (rfcs/integers.md): integers in Luwon and JSON
TEST_CASE("SerializationIntegers")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::DebugLuwuSerialization, true},
        {FFlag::LuauIntegerType2, true},
        {FFlag::DebugLuwuIntegers, true},
    };

    runConformance(
        "serialization_integers.luwu",
        [](lua_State* L)
        {
            lua_pop(L, luaopen_serialization(L));
        }
    );
}

// Luwu try expressions: `try e case ...`, which needs match expressions and destructuring's patterns
TEST_CASE("TryExpressionsWithCaseArms")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuDestructuring, true},
    };

    runConformance("try_match.luwu", setcatchbugs);
    runConformance("try_match_registers.luwu", setcatchbugs);
    runConformance("try_nested_patterns.luwu");
}

TEST_CASE("TryExpressionsWithCatchArms")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuDefaultArguments, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuDestructuring, true},
    };

    for (int level = 0; level <= 2; ++level)
    {
        CAPTURE(level);
        luwu_CompileOptions copts = defaultOptions();
        copts.optimizationLevel = level;
        runConformance("try_catch.luwu", nullptr, nullptr, nullptr, &copts);
    }
}

TEST_CASE("TryExpressions")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        // a function without `self` is static, which objects can't reach
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        // an `Error.Context`'s argument can be a `.(name, position)` bundle
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    runConformance(
        "try.luwu",
        [](lua_State* L)
        {
            setcatchbugs(L);
            lua_pushcfunction(L, resumeerror, "resumeerror");
            lua_setglobal(L, "resumeerror");
        }
    );
    for (int level = 0; level <= 2; ++level)
    {
        CAPTURE(level);
        luwu_CompileOptions copts = defaultOptions();
        copts.optimizationLevel = level;
        for (const char* name : {"debug_rescue.luwu", "rawpcall.luwu"})
        {
            runConformance(
                name,
                [](lua_State* L)
                {
                    lua_pushcfunction(L, resumeerror, "resumeerror");
                    lua_setglobal(L, "resumeerror");
                },
                nullptr,
                nullptr,
                &copts
            );
        }
    }
    runConformance("try_variants.luwu", setcatchbugs);
    runConformance("try_inlined.luwu", setcatchbugs);
    runConformance("try_errors.luwu", setcatchbugs);
    runConformance("try_traceback.luwu");
    runConformance("try_origin.luwu", setcatchbugs);
    runConformance("try_blame.luwu");
    runConformance(
        "try_raise_by_return.luwu",
        [](lua_State* L)
        {
            setcatchbugs(L);
            lua_pushcfunction(L, raisevalue, "raisevalue");
            lua_setglobal(L, "raisevalue");
        }
    );
}

TEST_CASE("Integers")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::DebugLuwuIntegers, true},
    };

    runConformance("integers.luwu", setcatchbugs);
    runConformance("integer_library.luwu", setcatchbugs);
}

TEST_CASE("IntegerPatterns")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::DebugLuwuIntegers, true},
        {FFlag::LuwuDoExpr, true},
    };

    runConformance("integer_patterns.luwu");

    // only -O2 proves an asserted integer
    luwu_CompileOptions copts = defaultOptions();
    copts.optimizationLevel = 2;
    runConformance("integer_patterns.luwu", nullptr, nullptr, nullptr, &copts);
}

TEST_CASE("IntegersInterrupt")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuIntegers, true},
    };

    // for easy access in no-capture lambdas
    static int calls = 0;
    static int limit = 0;

    auto run = [](const char* source, void (*interrupt)(lua_State*, int)) -> std::string
    {
        StateRef globalState(luaL_newstate(), lua_close);
        lua_State* L = globalState.get();
        luaL_openlibs(L);

        size_t bytecodeSize = 0;
        char* bytecode = luwu_compile(source, strlen(source), nullptr, &bytecodeSize);
        int loaded = luau_load(L, "=IntegersInterrupt", bytecode, bytecodeSize, 0);
        free(bytecode);
        REQUIRE(loaded == LUA_OK);

        calls = 0;
        lua_callbacks(L)->interrupt = interrupt;
        int status = lua_pcall(L, 0, 1, 0);
        lua_callbacks(L)->interrupt = nullptr;

        // a collection raises an error object instead of a string
        std::string result = luaL_tolstring(L, -1, nullptr);
        return status == LUA_OK ? result : "error: " + result;
    };

    // a callback that collects garbage and grows the stack can't break the operation it interrupts
    auto disruptive = [](lua_State* L, int gc)
    {
        if (gc >= 0)
            return;

        calls++;
        lua_gc(L, LUA_GCCOLLECT, 0);
        lua_checkstack(L, 2000);
        for (int i = 0; i < 2000; i++)
            lua_pushnil(L);
        lua_pop(L, 2000);
    };

    // each script is a few VM instructions, so most of the calls come from inside bigint arithmetic
    CHECK(run("return tostring(7int ^ 300000int % 1000000007int)", disruptive) == "347822114");
    CHECK(calls > 10);
    CHECK(run("return tostring((7int ^ 300000int) // -(3int ^ 10000int) % 1000000007int)", disruptive) == "523000271");
    CHECK(calls > 10);
    CHECK(run("return #tostring(7int ^ 30000int)", disruptive) == "25353");
    CHECK(calls > 10);
    CHECK(run("return tostring(integer.sqrt(7int ^ 30000int) % 1000000007int)", disruptive) == "110057669");
    CHECK(calls > 10);
    CHECK(run("return tostring(integer.lrotate(1u32, 7int ^ 30000int + 5int))", disruptive) == "64");
    CHECK(calls > 10);
    CHECK(run("return tostring(integer.cast(string.rep('7', 60000)) % 1000000007int)", disruptive) == "416941782");
    CHECK(calls > 10);

    // a timeout stops an operation that would otherwise run for minutes
    auto timeout = [](lua_State* L, int gc)
    {
        if (gc >= 0)
            return;

        if (++calls == limit)
            luaL_error(L, "timeout");
    };

    limit = 20;
    CHECK(run("return 9223372036854775807int ^ 1000000int", timeout).find("timeout") != std::string::npos);
    CHECK(run("return tostring(7int ^ 100000int)", timeout).find("timeout") != std::string::npos);
    CHECK(run("local x = 7int ^ 200000int return x * x", timeout).find("timeout") != std::string::npos);
    CHECK(run("return integer.cast(string.rep('7', 200000))", timeout).find("timeout") != std::string::npos);

    // a dividend 2^31 bits longer than its divisor, the size where a bit count no longer fits in an `int`
    CHECK(run("return tostring(integer.lshift(1int, 2147483648int) % 1000000007int)", nullptr) == "829787081");

    // a callback that runs Lua while Vec:concat formats a bigint can empty the Vec, and concat raises instead of reading
    // the entries the callback freed
    auto emptiesVec = [](lua_State* L, int gc)
    {
        if (gc >= 0 || calls > 0)
            return;

        lua_Debug ar;
        if (!lua_getinfo(L, 0, "sn", &ar) || strcmp(ar.what, "C") != 0 || !ar.name || !strstr(ar.name, "concat"))
            return;

        calls++;
        lua_getglobal(L, "on_interrupt");
        lua_call(L, 0, 0);
    };

    const char* concatSource = R"(
local big = 2int ^ 40000int
local v = collections.Vec()
for i = 1, 200 do
    v:push(big + 1int)
end
function on_interrupt()
    v:clear()
    v:shrink()
end
return v:concat(",")
)";
    CHECK(run(concatSource, emptiesVec).find("the interrupt callback changed the container") != std::string::npos);
    CHECK(calls == 1);
}

TEST_CASE("OkOperators")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::DebugLuwuOkOperators, true},
    };

    {
        const int previousLevel = optimizationLevel;
        optimizationLevel = 2;
        runConformance("ok_operators.luwu");
        optimizationLevel = previousLevel;
    }

    runConformance("ok_operators.luwu");
}

// Luwu ok operators: `? return`, `? break`, `? continue`, and `case` and `when` arms after `?`
TEST_CASE("OkOperatorGuardsAndArms")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuOkOperators, true},
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuDoExpr, true},
    };

    runConformance("ok_guards.luwu");
}

// Luwu structured runtime errors: `pusherror(variant, ...)` gives the error that lua_pusherror builds
static int pusherror(lua_State* L)
{
    lua_pusherror(L, lua_ErrorVariant(luaL_checkinteger(L, 1)), lua_gettop(L) - 1);
    CHECK(lua_gettop(L) == 2);
    return 1;
}

static int raiseerror(lua_State* L)
{
    pusherror(L);
    return lua_raise(L);
}

// `setcontext(err, field, value)`
static int setcontext(lua_State* L)
{
    lua_settop(L, 3);
    lua_seterrorcontext(L, 1, lua_ErrorContext(luaL_checkinteger(L, 2)));
    CHECK(lua_gettop(L) == 2);
    lua_settop(L, 1);
    return 1;
}

// `setbundlesubject(err, name, position)`
static int setbundlesubject(lua_State* L)
{
    lua_settop(L, 3);
    lua_packbundle(L, 2);
    lua_seterrorcontext(L, -2, LUA_ERRORCONTEXT_SUBJECT);
    CHECK(lua_gettop(L) == 1);
    return 1;
}

// `setblame(err, blame)`
static int setblame(lua_State* L)
{
    lua_seterrorblame(L, 1, lua_ErrorBlame(luaL_checkinteger(L, 2)));
    lua_settop(L, 1);
    return 1;
}

// Sets the global `name` to a table that gives each of the C enum's `names` its number
static void setenumglobal(lua_State* L, const char* name, const std::vector<const char*>& names)
{
    lua_createtable(L, 0, int(names.size()));
    for (size_t i = 0; i < names.size(); i++)
    {
        lua_pushinteger(L, int(i));
        lua_setfield(L, -2, names[i]);
    }
    lua_setglobal(L, name);
}

TEST_CASE("ErrorCApi")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    runConformance(
        "error_c_api.luwu",
        [](lua_State* L)
        {
            const std::vector<const char*> variants = {
                "NotIndexable", "InvalidKey",     "NotCallable", "InvalidOperation", "MissingMember", "ReadOnly",     "DivisionByZero",   "NotYieldable",
                "StackOverflow", "InvalidValue",  "InvalidType", "AssertionFailed",  "Overflow",      "Underflow",    "CannotBeParsed",   "Fractional",
                "NaN",           "Infinite",      "Negative",    "Positive",         "Unreachable",   "Unimplemented", "Unsupported",     "NotFound",
                "AlreadyExists", "PermissionDenied", "OutOfRange", "InvalidState",   "Interrupt",     "TimedOut",
                "ContractBroken", "Disconnected", "Full", "Empty", "Unavailable",
            };
            REQUIRE(variants.size() == LUA_ERROR_COUNT);
            setenumglobal(L, "VARIANTS", variants);
            setenumglobal(L, "FIELDS", {"operation", "subject", "kind", "value", "label"});
            setenumglobal(L, "BLAMES", {"Failure", "Misuse", "Defect", "Interrupt"});

            const luaL_Reg functions[] = {
                {"pusherror", pusherror},
                {"raiseerror", raiseerror},
                {"setcontext", setcontext},
                {"setbundlesubject", setbundlesubject},
                {"setblame", setblame},
            };
            for (const luaL_Reg& function : functions)
            {
                lua_pushcfunction(L, function.func, function.name);
                lua_setglobal(L, function.name);
            }
        }
    );
}

TEST_CASE("ErrorVariants")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuIntegers, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuOkOperators, true},
    };

    const int previouslevel = optimizationLevel;
    for (int level = 0; level <= 2; ++level)
    {
        CAPTURE(level);
        optimizationLevel = level;
        runConformance("error_variants.luwu");
    }
    optimizationLevel = previouslevel;
}

// Checks that `raise` raises an error of the variant named `variant` that prints as `text`, and that `pcall` gives
// `text`.
static void checkraises(lua_State* L, lua_CFunction raise, const char* variant, const char* text)
{
    static const char kSource[] = R"(
        const raise, variant, text = ...
        const function check(err)
            assert(typeof(err) == variant and tostring(err) == text, `expected {variant} "{text}", got {typeof(err)} "{err}"`)
        end
        const _, caught = pcall(raise)
        assert(caught == text, `expected "{text}", got {caught}`)
        const _, raw = rawpcall(raise)
        check(raw)
        check(debug.rescue(raise).error)
    )";

    luwu_CompileOptions copts = defaultOptions();
    size_t size = 0;
    char* bytecode = luwu_compile(kSource, strlen(kSource), &copts, &size);
    REQUIRE(luau_load(L, "=checkraises", bytecode, size, 0) == 0);
    free(bytecode);
    lua_pushcfunction(L, raise, "raise");
    lua_pushstring(L, variant);
    lua_pushstring(L, text);
    int status = lua_pcall(L, 3, 0, 0);
    if (status != LUA_OK)
        FAIL_CHECK(luaL_tolstring(L, -1, nullptr));
    lua_settop(L, 0);
}

// A new namespace each time. A test can then declare the same class for every way it catches the error.
static const char* newnamespace()
{
    static int count = 0;
    static std::string name;
    name = "@test/variants" + std::to_string(count++);
    return name.c_str();
}

// Pushes a new class with one public field
static void pushplainclass(lua_State* L, const char* name)
{
    lua_ClassMember members[] = {{"value", 0}};
    lua_newclass(L, newnamespace(), name, members, 1, 0);
}

static void pushtakenclass(lua_State* L)
{
    lua_ClassMember members[] = {{"value", 0}};
    lua_newclass(L, "@test/variants", "Taken", members, 1, 0);
}

TEST_CASE("CApiErrorVariants")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuTryExpressions, true},
    };

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    const char* const kType = "Error.InvalidType";
    const char* const kValue = "Error.InvalidValue";
    const char* const kState = "Error.InvalidState";
    const char* const kContract = "Error.ContractBroken";

    // values of the wrong type
    checkraises(
        L,
        [](lua_State* L)
        {
            lua_pushnumber(L, 1);
            lua_setclassopaque(L, -1);
            return 0;
        },
        kType,
        "expected a class or object, got number"
    );
    checkraises(
        L,
        [](lua_State* L)
        {
            lua_pushnumber(L, 1);
            lua_newobject(L, -1);
            return 0;
        },
        kType,
        "attempt to construct a number value"
    );
    checkraises(
        L,
        [](lua_State* L)
        {
            lua_pushnumber(L, 1);
            lua_pushnumber(L, 1);
            return lua_classimplements(L, -1, -2);
        },
        kType,
        "expected a trait, got number"
    );
    checkraises(
        L,
        [](lua_State* L)
        {
            lua_pushnumber(L, 1);
            lua_pushnumber(L, 1);
            return lua_classis(L, -1, -2);
        },
        kType,
        "expected a class, got number"
    );
    checkraises(
        L,
        [](lua_State* L)
        {
            lua_pushnumber(L, 1);
            lua_implementtraits(L, -1, 0);
            return 0;
        },
        kType,
        "expected a class or trait from lua_newclass or lua_newtrait, got "
        "number"
    );
    checkraises(
        L,
        [](lua_State* L)
        {
            pushplainclass(L, "NotTrait");
            lua_traitneeds(L, -1, 0);
            return 0;
        },
        kType,
        "lua_traitneeds expects a trait, but 'NotTrait' is a class; use "
        "lua_implementtraits"
    );
    checkraises(
        L,
        [](lua_State* L)
        {
            lua_pushnumber(L, 1);
            return lua_getfieldslot(L, -1, 1);
        },
        kType,
        "expected an object, got number"
    );
    checkraises(
        L,
        [](lua_State* L)
        {
            pushplainclass(L, "Meta");
            lua_newtable(L);
            lua_setmetatable(L, -2);
            return 0;
        },
        "Error.Unsupported",
        "cannot set the metatable of a class"
    );

    // names, sizes and flags of declared classes
    checkraises(
        L,
        [](lua_State* L)
        {
            lua_newclass(L, newnamespace(), "end", nullptr, 0, 0);
            return 1;
        },
        kValue,
        "'end' isn't a valid class name: use an identifier"
    );
    checkraises(
        L,
        [](lua_State* L)
        {
            lua_newclass(L, "my lib", "Path", nullptr, 0, 0);
            return 1;
        },
        kValue,
        "'my lib' isn't a valid namespace for class 'Path': use a "
        "require-by-string path, like '@std/fs'"
    );
    checkraises(
        L,
        [](lua_State* L)
        {
            lua_newclass(L, newnamespace(), "Huge", nullptr, 0, size_t(UINT32_MAX) + 1);
            return 1;
        },
        "Error.Overflow",
        "class 'Huge' can't have more than 4294967295 bytes of native data"
    );
    pushtakenclass(L);
    lua_settop(L, 0);
    checkraises(
        L,
        [](lua_State* L)
        {
            pushtakenclass(L);
            return 1;
        },
        "Error.AlreadyExists",
        "native class '@test/variants.Taken' is already registered"
    );
    checkraises(
        L,
        [](lua_State* L)
        {
            lua_ClassMember members[] = {{"two words", 0}};
            lua_newclass(L, newnamespace(), "Broken", members, 1, 0);
            return 1;
        },
        kValue,
        "'two words' isn't a valid member name for class 'Broken'"
    );
    checkraises(
        L,
        [](lua_State* L)
        {
            lua_ClassMember members[] = {{"value", 0}, {"value", 0}};
            lua_newclass(L, newnamespace(), "Broken", members, 2, 0);
            return 1;
        },
        kContract,
        "class 'Broken' has two members named 'value'"
    );
    checkraises(
        L,
        [](lua_State* L)
        {
            lua_ClassMember members[] = {{"value", LUA_CLASSMEMBER_FINAL}};
            lua_newclass(L, newnamespace(), "Broken", members, 1, 0);
            return 1;
        },
        kContract,
        "member 'value' of class 'Broken' can't use FINAL, EXPECTED, OPTIONAL, "
        "SCOPED or TRAITS: only traits have those flags"
    );
    checkraises(
        L,
        [](lua_State* L)
        {
            lua_ClassMember members[] = {{"call", LUA_CLASSMEMBER_METHOD}};
            lua_pushnumber(L, 1);
            lua_newclass(L, newnamespace(), "Broken", members, 1, 0);
            return 1;
        },
        kContract,
        "member 'call' of class 'Broken' needs a function, got number"
    );

    // steps of a declaration in the wrong order
    checkraises(
        L,
        [](lua_State* L)
        {
            lua_newtrait(L, newnamespace(), "Twice", nullptr, 0);
            lua_traitneeds(L, -1, 0);
            lua_newtrait(L, newnamespace(), "Needed", nullptr, 0);
            lua_traitneeds(L, -2, 1);
            lua_newtrait(L, newnamespace(), "Needed2", nullptr, 0);
            lua_traitneeds(L, -2, 1);
            return 0;
        },
        kState,
        "trait 'Twice' already says what it needs"
    );
    checkraises(
        L,
        [](lua_State* L)
        {
            lua_newtrait(L, newnamespace(), "Wrong", nullptr, 0);
            lua_pushnumber(L, 1);
            lua_traitneeds(L, -2, 1);
            return 0;
        },
        kContract,
        "trait 'Wrong' can only need traits, but got number"
    );
    checkraises(
        L,
        [](lua_State* L)
        {
            lua_newtrait(L, newnamespace(), "Implementer", nullptr, 0);
            lua_implementtraits(L, -1, 0);
            return 0;
        },
        kContract,
        "trait 'Implementer' can't implement traits: give it a '__needs' "
        "instead"
    );
    checkraises(
        L,
        [](lua_State* L)
        {
            pushplainclass(L, "Built");
            lua_pushvalue(L, -1);
            lua_newobject(L, -1);
            lua_implementtraits(L, 1, 0);
            return 0;
        },
        kState,
        "class 'Built' can't implement traits: it has already constructed an "
        "object"
    );
    checkraises(
        L,
        [](lua_State* L)
        {
            pushplainclass(L, "NoField");
            lua_pushnil(L);
            lua_setmemberdefault(L, 1, "nope");
            return 0;
        },
        "Error.MissingMember",
        "'NoField' has no field 'nope' to give a value"
    );

    // objects
    checkraises(
        L,
        [](lua_State* L)
        {
            pushplainclass(L, "Slots");
            lua_newobject(L, 1);
            return lua_getfieldslot(L, -1, 7);
        },
        "Error.OutOfRange",
        "class 'Slots' has no field slot 7"
    );
    checkraises(
        L,
        [](lua_State* L)
        {
            lua_newtrait(L, newnamespace(), "NoObjects", nullptr, 0);
            lua_setnativeobjectdtor(L, 1, nullptr);
            return 0;
        },
        "Error.Unsupported",
        "trait 'NoObjects' has no objects to destroy"
    );

    // errors that Luau raises too
    checkraises(
        L,
        [](lua_State* L)
        {
            lua_newbuffer(L, size_t(1) << 40);
            return 0;
        },
        "Error.Overflow",
        "memory allocation error: buffer too big (exceeds maximum of 1.00 GiB)"
    );
    checkraises(
        L,
        [](lua_State* L)
        {
            lua_createtable(L, INT_MAX, 0);
            return 1;
        },
        "Error.Overflow",
        "table overflow"
    );
    checkraises(
        L,
        [](lua_State* L)
        {
            lua_createtable(L, 0, INT_MAX);
            return 1;
        },
        "Error.Overflow",
        "table overflow"
    );
    checkraises(
        L,
        [](lua_State* L)
        {
            return lua_break(L);
        },
        "Error.NotYieldable",
        "attempt to break across metamethod/C-call boundary"
    );
}

// The C functions that classes.luwu calls
static void setupclassestest(lua_State* L)
{
    // yielding C functions (via lua_yield with continuations) so classes.luwu can verify that
    // a class method calling a yielding C function still suspends/resumes correctly, including
    // when that method is inlined -- see rfcs/classes
    lua_pushcclosurek(L, singleYield, "singleYield", 0, singleYieldContinuation);
    lua_setglobal(L, "singleYield");

    lua_pushcclosurek(L, multipleYields, "multipleYields", 0, multipleYieldsContinuation);
    lua_setglobal(L, "multipleYields");

    // stand-ins for a native plugin trying to read a private member through the C API
    lua_pushcfunction(L, pluginReadMember, "pluginReadMember");
    lua_setglobal(L, "pluginReadMember");

    lua_pushcfunction(L, pluginReadMemberOnNewThread, "pluginReadMemberOnNewThread");
    lua_setglobal(L, "pluginReadMemberOnNewThread");

    lua_pushcfunction(L, pluginWriteMember, "pluginWriteMember");
    lua_setglobal(L, "pluginWriteMember");

    lua_pushcfunction(L, pluginSetMetatable, "pluginSetMetatable");
    lua_setglobal(L, "pluginSetMetatable");

    lua_pushcfunction(L, pluginGetMetatable, "pluginGetMetatable");
    lua_setglobal(L, "pluginGetMetatable");

    lua_pushcfunction(L, pluginNewObject, "pluginNewObject");
    lua_setglobal(L, "pluginNewObject");

    lua_pushcfunction(L, pluginMemberAccess, "pluginMemberAccess");
    lua_setglobal(L, "pluginMemberAccess");

    lua_pushcfunction(L, pluginIsMemberConst, "pluginIsMemberConst");
    lua_setglobal(L, "pluginIsMemberConst");

    lua_pushcfunction(L, pluginClassName, "pluginClassName");
    lua_setglobal(L, "pluginClassName");
}

// `pcall` gives the same text for the errors about classes and traits when the result library is open
TEST_CASE("ClassErrorVariants")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuAttributesEverywhere, true},
        {FFlag::LuauExportValueSyntax, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuDefaultArguments, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::DebugLuwuTryExpressions, true},
    };

    for (const char* name :
         {"traits.luwu", "traits_private.luwu", "traits_private_inlining.luwu", "nested_declarations.luwu", "enums.luwu", "cursed_classes.luwu",
          "classes_fixes_vm.luwu", "classes_fixes_compiler.luwu"})
    {
        CAPTURE(name);
        runConformance(name);
    }
    runConformance("classes.luwu", setupclassestest);
}

// Luwu try expressions: ranges around `do` expressions, which can write locals before they raise and leave the range
// early
TEST_CASE("TryExpressionsWithDoExpressions")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuTableComprehensions, true},
    };

    runConformance("try_do.luwu", setcatchbugs);
}

// Luwu try expressions: results bound by `if const` and the other `when` chains, which are kept in registers
TEST_CASE("TryExpressionsInWhenChains")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::LuwuIfLocal, true},
    };

    runConformance("try_when.luwu");
}

TEST_CASE("ProtectedCallErrorObjects")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::DebugLuwuTryExpressions, true},
    };

    runConformance("try_pcall.luwu");
    {
        // inlining changes which frames raise and catch
        const int previousLevel = optimizationLevel;
        optimizationLevel = 2;
        runConformance("try_pcall.luwu");
        optimizationLevel = previousLevel;
    }
    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    // an error that code raises on purpose is an object, whose `tostring` is its message
    lua_getglobal(L, "unreachable");
    lua_pushstring(L, "foo");
    REQUIRE(lua_pcall(L, 1, 0, 0) == LUA_ERRRUN);
    CHECK(lua_type(L, -1) == LUA_TOBJECT);
    CHECK(std::string(luaL_tolstring(L, -1, nullptr)) == "reached code that should be unreachable: foo");
    lua_settop(L, 0);

    // an error that the language raises is a string
    lua_getglobal(L, "assert");
    lua_pushboolean(L, 0);
    REQUIRE(lua_pcall(L, 1, 0, 0) == LUA_ERRRUN);
    REQUIRE(lua_type(L, -1) == LUA_TSTRING);
    CHECK(std::string(lua_tostring(L, -1)) == "assertion failed!");
}

TEST_CASE("OptionAndResult")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuRuntimeTypesLibrary, true},
    };

    runConformance("option_result.luwu", setcatchbugs);
}

// Luwu Tags (rfcs/tags.md): `Some` and `Ok` are tags. The scripts read the `tags` global where that shows.
TEST_CASE("OptionAndResultTags")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::DebugLuwuRuntimeTypesLibrary, true},
        {FFlag::DebugLuwuTags, true},
    };

    auto setup = [](lua_State* L)
    {
        lua_pushboolean(L, 1);
        lua_setglobal(L, "tags");
        lua_pushcfunction(L, resumeerror, "resumeerror");
        lua_setglobal(L, "resumeerror");
        setcatchbugs(L);
    };

    runConformance("option_result.luwu", setup);
    runConformance("try.luwu", setup);
    runConformance("try_variants.luwu", setup);
    runConformance("try_inlined.luwu", setup);
    runConformance("try_errors.luwu", setup);
}

// Luwu Tags (rfcs/tags.md): the C API on `Some` and `Ok` as tags
TEST_CASE("OptionAndResultTagsCApi")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::DebugLuwuTags, true},
    };

    StateRef state(luaL_newstate(), lua_close);
    lua_State* L = state.get();
    luaL_openlibs(L);

    lua_getglobal(L, "Some");
    CHECK(lua_istag(L, 1));
    CHECK(std::string(lua_gettagname(L, 1)) == "Some");
    CHECK(std::string(lua_gettagfield(L, 1)) == "value");
    // the tag itself isn't an option
    CHECK_FALSE(lua_issome(L, 1));
    CHECK(lua_getpayload(L, 1) == LUA_TNONE);

    lua_pushvalue(L, 1);
    lua_pushnumber(L, 5);
    lua_newobject(L, 2);
    REQUIRE(lua_gettop(L) == 2);
    CHECK(lua_issome(L, 2));
    CHECK_FALSE(lua_isresultok(L, 2));
    CHECK(lua_tagid(L, 2) == lua_tagid(L, 1));
    CHECK(std::string(luaL_typename(L, 2)) == "some");
    CHECK(lua_getpayload(L, 2) == LUA_TNUMBER);
    lua_pop(L, 1);

    lua_pushtag(L, lua_tagid(L, 1), 2);
    CHECK(lua_issome(L, 3));
    lua_pop(L, 1);

    // a tag has no class
    CHECK(lua_classof(L, 2) == 0);
    CHECK(lua_getclassname(L, 2) == nullptr);

    lua_getglobal(L, "Option");
    CHECK(lua_classimplements(L, 2, 3));
    lua_getglobal(L, "Result");
    CHECK_FALSE(lua_classimplements(L, 2, 4));
}

TEST_CASE("CollectionsFastPaths")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    runConformance("collections_fastpaths.luwu");
}

TEST_CASE("CollectionsOrderedMap")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    runConformance("collections_orderedmap.luwu");
}

// The default seeds run here. The CLI can pass other ones to the script.
TEST_CASE("CollectionsOrderedMapModel")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
    };

    runConformance("collections_orderedmap_model.luwu");
}

// Growing allocations left before one fails, or -1 when none fail
static long collectionsAllocationsLeft = -1;

static void* countdownRealloc(void* ud, void* ptr, size_t osize, size_t nsize)
{
    if (nsize == 0)
    {
        free(ptr);
        return nullptr;
    }

    if (nsize > osize && collectionsAllocationsLeft >= 0)
    {
        if (collectionsAllocationsLeft == 0)
            return nullptr;

        collectionsAllocationsLeft--;
    }

    return realloc(ptr, nsize);
}

TEST_CASE("CollectionsOutOfMemory")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
    };

    runConformance(
        "collections_oom.luwu",
        [](lua_State* L)
        {
            lua_pushcfunction(
                L,
                [](lua_State* L)
                {
                    collectionsAllocationsLeft = long(luaL_checkinteger(L, 1));
                    return 0;
                },
                "failallocationsafter"
            );
            lua_setglobal(L, "failallocationsafter");
        },
        nullptr,
        lua_newstate(countdownRealloc, nullptr)
    );

    collectionsAllocationsLeft = -1;
}

TEST_CASE("ClassesExportHoistingRepro")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuauExportValueSyntax, true},
        {FFlag::LuwuDefaultArguments, true},
        {FFlag::LuwuExportedClassIsNilWorkaround, true},
    };

    runConformance("classes_export_hoisting.luwu");
}

// Luwu Classes (rfcs/classes): a C function of the standard libraries has no member access rights of its own
// (luaR_accessor), so luaopen_ functions mark every C function they make as a builtin
static void collectNonBuiltins(lua_State* L, const char* prefix, std::vector<std::string>& found)
{
    lua_pushnil(L);
    while (lua_next(L, -2) != 0)
    {
        std::string name = std::string(prefix) + (lua_type(L, -2) == LUA_TSTRING ? lua_tostring(L, -2) : "?");
        if (lua_iscfunction(L, -1) && !static_cast<const Closure*>(lua_topointer(L, -1))->isbuiltin)
            found.push_back(name);

        lua_pop(L, 1);
    }
}

TEST_CASE("StandardLibraryFunctionsAreBuiltins")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    std::vector<std::string> found;
    lua_pushvalue(L, LUA_GLOBALSINDEX);
    collectNonBuiltins(L, "", found);
    lua_pop(L, 1);

    lua_pushnil(L);
    while (lua_next(L, LUA_GLOBALSINDEX) != 0)
    {
        if (lua_istable(L, -1) && lua_type(L, -2) == LUA_TSTRING)
        {
            std::string prefix = std::string(lua_tostring(L, -2)) + ".";
            collectNonBuiltins(L, prefix.c_str(), found);
        }

        lua_pop(L, 1);
    }

    CHECK_MESSAGE(found.empty(), "not builtins: " << (found.empty() ? "" : found[0]));
}

// Luwu Classes (rfcs/classes): runs `source`, which returns a builtin and its arguments, then calls the builtin as the body
// of a coroutine that nothing in Luwu resumed. Returns the error, or the last result. No Luwu code is running during the
// call, so the builtin has no access to private members.
static std::string runBuiltinCoroutine(const char* source)
{
    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    size_t size = 0;
    char* bytecode = luwu_compile(source, strlen(source), nullptr, &size);
    int loaded = luau_load(L, "=source", bytecode, size, 0);
    free(bytecode);
    REQUIRE(loaded == 0);
    lua_call(L, 0, LUA_MULTRET);

    lua_State* co = lua_newthread(L);
    lua_insert(L, 1);
    int count = lua_gettop(L) - 1;
    lua_xmove(L, co, count);
    lua_resume(co, nullptr, count - 1);
    return lua_tostring(co, -1);
}

TEST_CASE("BuiltinCoroutineHasNoPrivateAccess")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    std::string nestedClass = runBuiltinCoroutine(R"(
        class Outer
            private class Secret end
        end
        return string.gsub, "Secret", "%a+", setmetatable({}, { __index = Outer })
    )");
    CHECK(nestedClass.find("private") != std::string::npos);

    std::string constructor = runBuiltinCoroutine(R"(
        class Hidden
            private function __init(self) end
        end
        return pcall, Hidden
    )");
    CHECK(constructor.find("private") != std::string::npos);
}

TEST_CASE("Classes")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        // class fields and primary constructor parameters carry attributes
        {FFlag::LuwuAttributesEverywhere, true},
        // a primary constructor's parameter defaults are function parameter defaults
        {FFlag::LuwuDefaultArguments, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuGenericNominals, true},
        // a function without `self` is static, which objects can't reach
        {FFlag::LuwuTraits, true},
    };

    runConformance("classes.luwu", setupclassestest);
}

TEST_CASE("ClassesInlining")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // Method inlining only runs at O2, and the conformance default is O1 -- at O1 every case in this
    // file passes vacuously. See tests/conformance/classes_inlining.luwu.
    luwu_CompileOptions copts = defaultOptions();
    copts.optimizationLevel = 2;

    // The trusted receiver tier (a declared parameter, local or field type) only inlines when the compiler may act
    // on annotations. The file says `--!trust`, which only counts when the flag allows it: run it both ways. The file
    // reads the setting from `trustsAnnotations`.
    for (bool trust : {false, true})
    {
        CAPTURE(trust);
        ScopedFastFlag trustFlag{FFlag::DebugLuwuCompilerTrustsTypeAnnotations, trust};

        runConformance(
            "classes_inlining.luwu",
            [](lua_State* L)
            {
                lua_pushboolean(L, FFlag::DebugLuwuCompilerTrustsTypeAnnotations);
                lua_setglobal(L, "trustsAnnotations");
            },
            nullptr,
            nullptr,
            &copts
        );
    }
}

TEST_CASE("ClassesNativeCodegen")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
    };

    // Deliberately a separate file from classes.luwu: that one contains `@native` functions, and a module
    // with any `@native` function natively compiles only those, so the rest of its protos stay interpreted
    // and can't exercise the lowering of the class opcodes. See tests/conformance/classes_ncg.luwu.
    runConformance("classes_ncg.luwu");
}

TEST_CASE("ClassesOpaque")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuTraits, true},
    };

    runConformance(
        "classes_opaque.luwu",
        [](lua_State* L)
        {
            lua_pushcfunction(
                L,
                [](lua_State* L)
                {
                    lua_setclassopaque(L, 1);
                    return 0;
                },
                "markopaque"
            );
            lua_setglobal(L, "markopaque");
        }
    );
}

// Luwu Classes (rfcs/classes): regressions for review fixes, one file per area. Each runs at every
// optimization level, since several of the bugs were specific to O2 inlining or to O0's lack of it.
static void runClassesFixesConformance(const char* name)
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDefaultArguments, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuGenericNominals, true},
        // names the variable in const-binding errors ("Variable 'self' is constant ...")
        {FFlag::LuauExportValueSyntax, true},
        // a trait's `__create` is what reaches the C constructor (the constructor closure lifetime case)
        {FFlag::LuwuTraits, true},
    };

    for (int level = 0; level <= 2; ++level)
    {
        CAPTURE(level);
        luwu_CompileOptions copts = defaultOptions();
        copts.optimizationLevel = level;
        runConformance(name, nullptr, nullptr, nullptr, &copts);
    }
}

// Luwu Classes (rfcs/classes): runtime inlining of class methods
TEST_CASE("RuntimeInliningClassMethods")
{
    ScopedFastFlag luauBytecodeFold{FFlag::LuauBytecodeFold, true};
    ScopedFastFlag luauBytecodeSlotAlloc{FFlag::LuauBytecodeSlotAlloc, true};
    ScopedFastFlag luauCIProto{FFlag::LuauCIProto, true};
    ScopedFastFlag luauPromoteProto{FFlag::LuauPromoteProto, true};

    bool wasEnabled = runtimeInlining;
    runtimeInlining = true;
    runClassesFixesConformance("runtime_inlining_classes.luwu");
    runtimeInlining = wasEnabled;
}

TEST_CASE("CompilerInliningTryOrigin")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::DebugLuwuBundles, true},
    };

    bool wasCodegen = codegen;
    SUBCASE("Interpreted")
    {
        codegen = false;
    }
    SUBCASE("Native")
    {
        codegen = true;
    }

    luwu_CompileOptions copts = defaultOptions();
    copts.optimizationLevel = 2;
    runConformance("try_origin.luwu", setcatchbugs, nullptr, nullptr, &copts);

    codegen = wasCodegen;
}

// Luwu Traits (rfcs/classes/traits.md): a trait function's copy for one class isn't inlined for another class
TEST_CASE("RuntimeInliningTraitCopies")
{
    ScopedFastFlag luauBytecodeFold{FFlag::LuauBytecodeFold, true};
    ScopedFastFlag luauBytecodeSlotAlloc{FFlag::LuauBytecodeSlotAlloc, true};
    ScopedFastFlag luauCIProto{FFlag::LuauCIProto, true};
    ScopedFastFlag luauPromoteProto{FFlag::LuauPromoteProto, true};
    ScopedFastFlag debugLuwuNestedDeclarations{FFlag::DebugLuwuNestedDeclarations, true};

    bool wasEnabled = runtimeInlining;
    runtimeInlining = true;
    runClassesFixesConformance("runtime_inlining_trait_copies.luwu");
    runtimeInlining = wasEnabled;
}

static bool optimizedCallStack = false;

// The debug API reports the same stack at -O1 and -O2 because the compiler records the calls it inlined
TEST_CASE("CompilerInliningCallStack")
{
    for (int level : {1, 2})
    {
        for (int debugLevel : {1, 2})
        {
            CAPTURE(level);
            CAPTURE(debugLevel);
            luwu_CompileOptions copts = defaultOptions();
            copts.optimizationLevel = level;
            copts.debugLevel = debugLevel;

            auto setup = [](lua_State* L)
            {
                lua_pushboolean(L, optimizedCallStack);
                lua_setglobal(L, "inlined");
            };
            optimizedCallStack = level == 2;
            runConformance("compiler_inlining_call_stack.luau", setup, nullptr, nullptr, &copts);
        }
    }
}

// A function that calls debug.info or debug.traceback stays in a separate frame under both the compiler's inliner (O2)
// and the runtime inliner
TEST_CASE("CallStackInlining")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        // the VM only switches a call to the caller's inlined copy with both of these on
        {FFlag::LuauCIProto, true},
        {FFlag::LuauPromoteProto, true},
    };

    bool wasEnabled = runtimeInlining;
    runtimeInlining = true;

    for (int optimizationLevel : {1, 2})
    {
        CAPTURE(optimizationLevel);
        luwu_CompileOptions copts = defaultOptions();
        copts.optimizationLevel = optimizationLevel;

        runConformance("call_stack_inlining.luwu", nullptr, nullptr, nullptr, &copts);
    }

    runtimeInlining = wasEnabled;
}

// Sets up the frame that a tail call leaves behind
static int markTailCall(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TFUNCTION);
    Proto* p = clvalue(L->base)->l.p;

    CallInfo* ci = L->ci - 1;
    ci->tailp = p;
    ci->tailsavedpc = p->code + 1;
    ci->flags |= LUA_CALLINFO_TAIL;
    return 0;
}

TEST_CASE("TailCallShadowFrame")
{
    // the script counts levels, and -O2 would inline some of the functions it counts
    luwu_CompileOptions copts = defaultOptions();
    copts.optimizationLevel = 1;

    auto setup = [](lua_State* L)
    {
        lua_pushcfunction(L, markTailCall, "marktailcall");
        lua_setglobal(L, "marktailcall");
    };
    runConformance("tail_call_shadow_frame.luau", setup, nullptr, nullptr, &copts);
}

TEST_CASE("ClassesFixesVm")
{
    runClassesFixesConformance("classes_fixes_vm.luwu");
}

TEST_CASE("ClassesInBlocks")
{
    // Final bindings make some of these lines errors
    ScopedFastFlag noFinalBindings{FFlag::DebugLuwuFinalBindings, false};
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::DebugLuwuTags, true},
        {FFlag::DebugLuwuClassesInFunctions, true},
    };

    runClassesFixesConformance("classes_in_blocks.luwu");
    runClassesFixesConformance("classes_in_functions.luwu");
    runClassesFixesConformance("tags_read_above.luwu");
    runClassesFixesConformance("tags_in_functions.luwu");
}

// Luwu Classes (rfcs/classes): classes in the blocks that `do` expressions and `match` arms run
TEST_CASE("ClassesInExpressions")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::DebugLuwuClassesInFunctions, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::DebugLuwuMatchExpressions, true},
    };

    runClassesFixesConformance("classes_in_expressions.luwu");
}

TEST_CASE("ClassesFixesCompiler")
{
    runClassesFixesConformance("classes_fixes_compiler.luwu");
}

// Kept apart from the other two files for the same reason as classes_ncg.luwu: no `@native` functions, so the
// --codegen run compiles every proto natively.
TEST_CASE("ClassesFixesNativeCodegen")
{
    runClassesFixesConformance("classes_fixes_ncg.luwu");
}

// Luwu Classes (rfcs/classes): the C API for classes, called the way an embedder calls it: from C, with no
// Lua frame anywhere on the stack. The language rules treat this case specially. Native code bypasses
// `private`, but it is still held to `const` and to the ban on reading `__init`.
namespace
{

enum class ClassesCApiHook
{
    None,
    CollectGarbage,
    WriteConstField,
};

ClassesCApiHook classesCApiHook = ClassesCApiHook::None;

// Called from `Frozen.__init` with the object under construction.
int classesCApiHookFn(lua_State* L)
{
    switch (classesCApiHook)
    {
    case ClassesCApiHook::None:
        break;
    case ClassesCApiHook::CollectGarbage:
        lua_gc(L, LUA_GCCOLLECT, 0);
        break;
    case ClassesCApiHook::WriteConstField:
        // a C function called from inside `__init` is not `__init`
        lua_pushnumber(L, 999);
        lua_setfield(L, 1, "id");
        break;
    }
    return 0;
}

int classesCApiThunk(lua_State* L)
{
    (*static_cast<std::function<void(lua_State*)>*>(lua_tolightuserdata(L, lua_upvalueindex(1))))(L);
    return 0;
}

// Runs `f` in a protected C frame (still no Lua frame) and returns the error message, or "" on success.
std::string classesCApiProtected(lua_State* L, std::function<void(lua_State*)> f)
{
    lua_pushlightuserdata(L, &f);
    lua_pushcclosure(L, classesCApiThunk, "classesCApiThunk", 1);
    if (lua_pcall(L, 0, 0, 0) == LUA_OK)
        return "";

    std::string message = lua_tostring(L, -1) ? lua_tostring(L, -1) : "<non-string error>";
    lua_pop(L, 1);
    return message;
}

} // namespace

// A class statement that runs out of memory while it implements its traits must free the layout arrays it made
TEST_CASE("TraitsOutOfMemory")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuNonePrimitive, true},
    };

    struct Heap
    {
        // Growing allocations left before one fails, or -1 when none fail
        long allocationsleft = -1;
        size_t bytes = 0;
        bool failed = false;
    };

    lua_Alloc alloc = [](void* ud, void* ptr, size_t osize, size_t nsize) -> void*
    {
        Heap* heap = static_cast<Heap*>(ud);

        if (nsize == 0)
        {
            free(ptr);
            heap->bytes -= osize;
            return nullptr;
        }

        if (nsize > osize && heap->allocationsleft >= 0)
        {
            if (heap->allocationsleft == 0)
            {
                heap->failed = true;
                return nullptr;
            }

            heap->allocationsleft--;
        }

        void* result = realloc(ptr, nsize);
        if (result)
            heap->bytes += nsize - osize;
        return result;
    };

    // 80 fields and 80 functions make every layout array too large to share a page of the allocator
    std::string source = "trait T\n";
    for (int i = 0; i < 80; i++)
        source += "    f" + std::to_string(i) + " = " + std::to_string(i) + "\n";
    for (int i = 0; i < 80; i++)
        source += "    function g" + std::to_string(i) + "(self) end\n";
    source += "end\nclass K implements T\n    name = 'x'\nend\n";

    size_t bytecodesize = 0;
    char* bytecode = luwu_compile(source.c_str(), source.size(), nullptr, &bytecodesize);

    for (long allocation = 0;; allocation++)
    {
        Heap heap;

        {
            StateRef globalState(lua_newstate(alloc, &heap), lua_close);
            lua_State* L = globalState.get();
            luaL_openlibs(L);
            REQUIRE(luau_load(L, "=TraitsOutOfMemory", bytecode, bytecodesize, 0) == 0);

            heap.allocationsleft = allocation;
            int status = lua_pcall(L, 0, 0, 0);
            heap.allocationsleft = -1;

            if (!heap.failed)
                CHECK(status == LUA_OK);
        }

        CHECK(heap.bytes == 0);

        if (!heap.failed)
            break;
    }

    free(bytecode);
}

// Luwu Traits (rfcs/classes/traits.md): the traits C API, from an embedder context with no Lua frame
// Luwu Classes (rfcs/classes): lua_gcdump writes each class's name as a JSON string, so the dump stays valid JSON
TEST_CASE("ClassesHeapDumpQuotesNames")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
    };

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    const char* source = "class HeapDumpedPoint(x: number) end\nreturn HeapDumpedPoint";
    size_t bytecodeSize = 0;
    char* bytecode = luwu_compile(source, strlen(source), nullptr, &bytecodeSize);
    int loadResult = luau_load(L, "=ClassesHeapDump", bytecode, bytecodeSize, 0);
    free(bytecode);
    REQUIRE(loadResult == 0);
    REQUIRE(lua_pcall(L, 0, 1, 0) == LUA_OK);

    FILE* file = tmpfile();
    REQUIRE(file);
    lua_gcdump(L, file, nullptr);
    long size = ftell(file);
    std::string dump(size_t(size), '\0');
    rewind(file);
    REQUIRE(fread(dump.data(), 1, dump.size(), file) == dump.size());
    fclose(file);

    CHECK(dump.find(R"("name":"HeapDumpedPoint","membernames")") != std::string::npos);
    CHECK(dump.find(R"("name":HeapDumpedPoint)") == std::string::npos);
}

TEST_CASE("TraitsCApi")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuDefaultArguments, true},
        {FFlag::LuwuNonePrimitive, true},
    };

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    const char* source = R"(
trait Component
    final function id(self)
        return 1
    end

    function describe(self)
        return "component"
    end
end

trait Card needs Component end

class Ace() implements Card end

class Plain() end

trait Factory
    function make(Self)
        return Self()
    end
end

class Deck() implements Factory end

return Component, Card, Ace(), Plain(), Ace, Factory, Deck
)";

    size_t bytecodeSize = 0;
    char* bytecode = luwu_compile(source, strlen(source), nullptr, &bytecodeSize);
    int loadResult = luau_load(L, "=TraitsCApi", bytecode, bytecodeSize, 0);
    free(bytecode);
    REQUIRE(loadResult == 0);
    REQUIRE(lua_pcall(L, 0, 7, 0) == LUA_OK);
    // stack: Component, Card, an Ace, a Plain, Ace, Factory, Deck

    SUBCASE("lua_istrait")
    {
        CHECK(lua_istrait(L, 1) == 1);
        CHECK(lua_istrait(L, 2) == 1);
        CHECK(lua_istrait(L, 5) == 0);
        CHECK(lua_istrait(L, 3) == 0);
    }

    SUBCASE("lua_classimplements")
    {
        CHECK(lua_classimplements(L, 3, 2) == 1);
        CHECK(lua_classimplements(L, 3, 1) == 1); // through `Card needs Component`
        CHECK(lua_classimplements(L, 4, 1) == 0);
        CHECK(lua_classimplements(L, 5, 1) == 0); // Component's methods take `self`
        CHECK(lua_classimplements(L, 7, 6) == 1); // every member of Factory is on the class value
        CHECK(lua_classimplements(L, 12, 1) == 0); // an unused stack slot

        std::string err = classesCApiProtected(
            L,
            [](lua_State* L)
            {
                lua_pushnumber(L, 1);
                lua_pushnumber(L, 2);
                lua_classimplements(L, 1, 2);
            }
        );
        CHECK(err == "expected a trait, got number");
    }

    SUBCASE("lua_ismemberfinal")
    {
        CHECK(lua_ismemberfinal(L, 1, "id") == 1);
        CHECK(lua_ismemberfinal(L, 1, "describe") == 0);
        CHECK(lua_ismemberfinal(L, 1, "nope") == 0);
        CHECK(lua_ismemberfinal(L, 3, "id") == 1); // an implementing class keeps the trait's final member
        CHECK(lua_ismemberfinal(L, 5, "describe") == 0);

        std::string err = classesCApiProtected(
            L,
            [](lua_State* L)
            {
                lua_pushliteral(L, "hi");
                lua_ismemberfinal(L, 1, "x");
            }
        );
        CHECK(err == "expected a class or object, got string");
    }

    CHECK(lua_gettop(L) == 7);
}

TEST_CASE("LuauModulesRunUpstreamClassesWithClassCompat")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::DebugLuwuLuauClassCompat, true},
    };

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    // upstream Luau 0.742's class syntax: `public` fields next to unqualified methods, construction by calling, `classof`
    const char* source = R"(
class Point
    public x
    public y

    function magnitude(self)
        return math.sqrt(self.x * self.x + self.y * self.y)
    end
end

local p = Point { x = 3, y = 4 }
assert(p:magnitude() == 5)
assert(class.isinstance(p, Point))
assert(class.classof(p) == Point)
return "OK"
)";

    luwu_CompileOptions options = {};
    options.optimizationLevel = 1;
    options.debugLevel = 1;
    options.language = LUA_LANGUAGE_LUAU;

    size_t bytecodeSize = 0;
    char* bytecode = luwu_compile(source, strlen(source), &options, &bytecodeSize);
    int loadResult = luau_load(L, "=LuauClassCompat", bytecode, bytecodeSize, 0);
    free(bytecode);

    REQUIRE(loadResult == 0);
    REQUIRE(lua_pcall(L, 0, 1, 0) == LUA_OK);
    CHECK_EQ(std::string(lua_tostring(L, -1)), "OK");
}

// Luwu try expressions: options and results built and read by an embedder, with no Lua frame
TEST_CASE("OptionAndResultCApi")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    SUBCASE("an Err caught before the library is opened again still reads as text")
    {
        const char* source = "local function f() error('x') end  return try f()";
        size_t bytecodeSize = 0;
        char* bytecode = luwu_compile(source, strlen(source), nullptr, &bytecodeSize);
        int loadResult = luau_load(L, "=ReopenedResult", bytecode, bytecodeSize, 0);
        free(bytecode);
        REQUIRE(loadResult == 0);
        REQUIRE(lua_pcall(L, 0, 1, 0) == LUA_OK);

        lua_pushcfunction(L, luaopen_result, "luaopen_result");
        lua_call(L, 0, 0);

        lua_getfield(L, -1, "module");
        CHECK(lua_type(L, -1) == LUA_TSTRING);
        lua_pop(L, 1);
        lua_getfield(L, -1, "traceback");
        CHECK(lua_type(L, -1) == LUA_TSTRING);
    }

    SUBCASE("built values are the library's own and work from Luwu code")
    {
        const char* source = R"(
return function(some, ok, err)
    return some:get(), ok:ok(), err:err(), ok:err(), tostring(some)
end
)";
        size_t bytecodeSize = 0;
        char* bytecode = luwu_compile(source, strlen(source), nullptr, &bytecodeSize);
        int loadResult = luau_load(L, "=OptionAndResultCApi", bytecode, bytecodeSize, 0);
        free(bytecode);
        REQUIRE(loadResult == 0);
        REQUIRE(lua_pcall(L, 0, 1, 0) == LUA_OK);

        lua_pushliteral(L, "payload");
        lua_pushsome(L, -1);
        lua_pushnumber(L, 42);
        lua_pushresultok(L, -1);
        lua_remove(L, -2);
        lua_pushliteral(L, "failed");
        lua_pushresulterr(L, -1);
        lua_remove(L, -2);
        lua_remove(L, 2); // the "payload" string, so only the some holds it
        // stack: function, some, ok, err

        lua_gc(L, LUA_GCCOLLECT, 0);

        CHECK(lua_issome(L, 2) == 1);
        CHECK(lua_isresultok(L, 3) == 1);
        CHECK(lua_isresulterr(L, 4) == 1);
        CHECK(lua_issome(L, 3) == 0);
        CHECK(lua_isresultok(L, 4) == 0);
        CHECK(lua_isresulterr(L, 1) == 0);

        REQUIRE(lua_getpayload(L, 2) == LUA_TSTRING);
        CHECK(std::string(lua_tostring(L, -1)) == "payload");
        lua_pop(L, 1);
        REQUIRE(lua_getpayload(L, 4) == LUA_TSTRING);
        CHECK(std::string(lua_tostring(L, -1)) == "failed");
        lua_pop(L, 1);
        CHECK(lua_getpayload(L, 1) == LUA_TNONE);
        CHECK(lua_gettop(L) == 4);

        REQUIRE(lua_pcall(L, 3, 5, 0) == LUA_OK);
        CHECK(std::string(lua_tostring(L, 1)) == "payload");
        CHECK(lua_tonumber(L, 2) == 42);
        CHECK(std::string(lua_tostring(L, 3)) == "failed");
        CHECK(lua_issymnone(L, 4));
        CHECK(std::string(lua_tostring(L, 5)) == "Some(\"payload\")");
    }

    SUBCASE("some holds nil and none")
    {
        lua_pushnil(L);
        lua_pushsome(L, -1);
        REQUIRE(lua_issome(L, -1));
        CHECK(lua_getpayload(L, -1) == LUA_TNIL);
        lua_pop(L, 3);

        lua_pushsymnone(L);
        lua_pushsome(L, -1);
        REQUIRE(lua_issome(L, -1));
        CHECK(lua_getpayload(L, -1) == LUA_TSYMNONE);
        lua_pop(L, 3);

        // ok and err hold any value
        lua_pushnil(L);
        lua_pushresultok(L, -1);
        CHECK(lua_getpayload(L, -1) == LUA_TNIL);
    }

    SUBCASE("building raises when the library isn't open")
    {
        StateRef bareState(luaL_newstate(), lua_close);
        lua_State* bare = bareState.get();

        std::string err = classesCApiProtected(
            bare,
            [](lua_State* L)
            {
                lua_pushnumber(L, 1);
                lua_pushresultok(L, -1);
            }
        );
        CHECK(err == "open the result library (luaopen_result) before building an Ok, Err or Some");

        err = classesCApiProtected(
            bare,
            [](lua_State* L)
            {
                luaopen_debug(L);
                lua_getfield(L, -1, "rescue");
                lua_pushvalue(L, -1);
                lua_call(L, 1, 1);
            }
        );
        CHECK(err == "open the result library (luaopen_result) before calling debug.rescue");

        lua_pushnumber(bare, 1);
        CHECK(lua_isresultok(bare, -1) == 0);
        CHECK(lua_getpayload(bare, -1) == LUA_TNONE);
    }
}

// Luwu structured runtime errors: errors that an embedder builds with no Lua frame
TEST_CASE("ErrorCApiWithoutLuaFrame")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::DebugLuwuTryExpressions, true},
    };

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    SUBCASE("a raised error reaches lua_pcall as an object")
    {
        luaL_openlibs(L);

        lua_pushcfunction(
            L,
            [](lua_State* L) -> int
            {
                lua_pushnumber(L, 12);
                lua_pushnumber(L, 1);
                lua_pushnumber(L, 10);
                lua_pusherror(L, LUA_ERROR_OUTOFRANGE, 3);
                lua_pushliteral(L, "resize");
                lua_seterrorcontext(L, -2, LUA_ERRORCONTEXT_OPERATION);
                lua_pushliteral(L, "count");
                lua_seterrorcontext(L, -2, LUA_ERRORCONTEXT_SUBJECT);
                lua_seterrorblame(L, -1, LUA_BLAME_MISUSE);
                return lua_raise(L);
            },
            "resize"
        );
        REQUIRE(lua_pcall(L, 0, 0, 0) == LUA_ERRRUN);
        REQUIRE(lua_type(L, -1) == LUA_TOBJECT);
        CHECK(std::string(luaL_tolstring(L, -1, nullptr)) == "'resize': argument 'count' must be between 1 and 10, got 12");
    }

    SUBCASE("without the result library")
    {
        std::string err = classesCApiProtected(
            L,
            [](lua_State* L)
            {
                lua_pushnumber(L, 1);
                lua_pusherror(L, LUA_ERROR_NOTFOUND, 1);
            }
        );
        CHECK(err == "'lua_pusherror' can't be used in this state: open the result library (luaopen_result) first");

        err = classesCApiProtected(
            L,
            [](lua_State* L)
            {
                lua_pushnumber(L, 1);
                lua_pushliteral(L, "f");
                lua_seterrorcontext(L, 1, LUA_ERRORCONTEXT_OPERATION);
            }
        );
        CHECK(err == "'lua_seterrorcontext': argument 'idx' must be a builtin Error variant, got a number");

        err = classesCApiProtected(
            L,
            [](lua_State* L)
            {
                lua_pushnumber(L, 1);
                lua_seterrorblame(L, 1, LUA_BLAME_DEFECT);
            }
        );
        CHECK(err == "'lua_seterrorblame': argument 'idx' must be an object that implements Error, got a number");
    }
}

TEST_CASE("ClassesFieldDefaultsGiveTheMainFunctionNoUpvalues")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // with full debug info, a field default reading a constant local made the compiler give main an upvalue
    const char* source = "local k = 5\nclass O\n    z = k\nend\nreturn O().z\n";

    Luau::BytecodeBuilder bcb;
    Luau::CompileOptions options;
    options.optimizationLevel = 1;
    options.debugLevel = 2;
    compileOrThrow(bcb, source, options);

    const std::string& bytecode = bcb.getBytecode();
    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);
    REQUIRE(luau_load(L, "=ClassesFieldDefaults", bytecode.data(), bytecode.size(), 0) == 0);

    // lua_getupvalue checks the index against the function's prototype, and the main closure has no upvalues
    CHECK(lua_getupvalue(L, -1, 1) == nullptr);

    REQUIRE(lua_pcall(L, 0, 1, 0) == LUA_OK);
    CHECK(lua_tonumber(L, -1) == 5);
}

// Luwu: luau_compile takes upstream 0.730's options and compiles Luau, so Luwu syntax is an error there. luwu_compile
// compiles Luwu by default.
TEST_CASE("LuauCompileCompilesLuauAndLuwuCompileCompilesLuwu")
{
    ScopedFastFlag sff{FFlag::LuwuClasses, true};

    const char* source = "class Point(public x: number) end\nreturn Point(1).x";

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    size_t bytecodeSize = 0;
    lua_CompileOptions luauOptions = {};
    luauOptions.optimizationLevel = 1;
    luauOptions.debugLevel = 1;
    char* bytecode = luau_compile(source, strlen(source), &luauOptions, &bytecodeSize);
    CHECK(luau_load(L, "=luau", bytecode, bytecodeSize, 0) != 0);
    free(bytecode);
    lua_pop(L, 1);

    bytecode = luwu_compile(source, strlen(source), nullptr, &bytecodeSize);
    REQUIRE(luau_load(L, "=luwu", bytecode, bytecodeSize, 0) == 0);
    free(bytecode);
    REQUIRE(lua_pcall(L, 0, 1, 0) == LUA_OK);
    CHECK_EQ(lua_tonumber(L, -1), 1);
}

// upstream 0.730's lua_CompileOptions, field for field: an embedder built against its header passes this many bytes
struct UpstreamCompileOptions
{
    int optimizationLevel;
    int debugLevel;
    int typeInfoLevel;
    int coverageLevel;
    const char* vectorLib;
    const char* vectorCtor;
    const char* vectorType;
    const char* const* mutableGlobals;
    const char* const* userdataTypes;
    const char* const* librariesWithKnownMembers;
    lua_LibraryMemberTypeCallback libraryMemberTypeCb;
    lua_LibraryMemberConstantCallback libraryMemberConstantCb;
    const char* const* disabledBuiltins;
};
static_assert(sizeof(lua_CompileOptions) == sizeof(UpstreamCompileOptions), "lua_CompileOptions must keep upstream 0.730's layout");

TEST_CASE("ClassesCApi")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDefaultArguments, true},
        {FFlag::LuwuNonePrimitive, true},
        // a trait's `__create` is what reaches the C constructor (the debug name case)
        {FFlag::LuwuTraits, true},
    };

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    lua_pushcfunction(L, classesCApiHookFn, "hook");
    lua_setglobal(L, "hook");
    classesCApiHook = ClassesCApiHook::None;

    const char* source = R"(
class Plain
    public x: number
    private y: number = 2
    public tag: string = "plain"
end

class Frozen
    public const id: number
    public label: string
    private secret: number

    public function __init(self, id: number, label: string, ...)
        self.id = id
        self.label = label
        self.secret = select("#", ...)
        hook(self)
    end

    public function __add(self, other)
        return Frozen(self.id + other.id, "sum")
    end

    private function hidden(self) end
end

class Hidden private (public const code: number, private note: string) end

class Yielder
    function __init(self)
        coroutine.yield()
    end
end

class YieldingDefault
    public x: any = coroutine.yield()
end

Plain_ = Plain
Frozen_ = Frozen
Hidden_ = Hidden
Yielder_ = Yielder
YieldingDefault_ = YieldingDefault
)";

    size_t bytecodeSize = 0;
    char* bytecode = luwu_compile(source, strlen(source), nullptr, &bytecodeSize);
    int loadResult = luau_load(L, "=ClassesCApi", bytecode, bytecodeSize, 0);
    free(bytecode);
    REQUIRE(loadResult == 0);
    REQUIRE(lua_pcall(L, 0, 0, 0) == LUA_OK);
    REQUIRE(lua_gettop(L) == 0);

    SUBCASE("lua_newobject calls __init with its arguments and replaces class and arguments with the object")
    {
        lua_pushliteral(L, "below");
        lua_getglobal(L, "Frozen_");
        lua_pushnumber(L, 7);
        lua_pushliteral(L, "seven");
        lua_pushboolean(L, true);
        lua_pushnil(L);

        lua_newobject(L, 2);

        REQUIRE(lua_gettop(L) == 2);
        CHECK(lua_isstring(L, 1));
        REQUIRE(lua_isobject(L, 2));
        lua_getfield(L, 2, "id");
        CHECK(lua_tonumber(L, -1) == 7);
        lua_getfield(L, 2, "label");
        CHECK(strcmp(lua_tostring(L, -1), "seven") == 0);
        lua_getfield(L, 2, "secret"); // native code bypasses `private`
        CHECK(lua_tonumber(L, -1) == 2);
    }

    SUBCASE("lua_newobject accepts a negative index")
    {
        lua_getglobal(L, "Frozen_");
        lua_pushnumber(L, 1);
        lua_pushliteral(L, "a");

        lua_newobject(L, -3);

        REQUIRE(lua_gettop(L) == 1);
        CHECK(lua_isobject(L, 1));
    }

    SUBCASE("lua_newobject grows the stack for many arguments")
    {
        const int extra = 1000;
        REQUIRE(lua_checkstack(L, extra + 3));
        lua_getglobal(L, "Frozen_");
        lua_pushnumber(L, 1);
        lua_pushliteral(L, "many");
        for (int i = 0; i < extra; i++)
            lua_pushnumber(L, i);

        lua_newobject(L, 1);

        REQUIRE(lua_gettop(L) == 1);
        lua_getfield(L, 1, "secret");
        CHECK(lua_tonumber(L, -1) == extra);
    }

    SUBCASE("lua_newobject keeps the object alive through a full collection inside __init")
    {
        classesCApiHook = ClassesCApiHook::CollectGarbage;
        lua_getglobal(L, "Frozen_");
        lua_pushnumber(L, 3);
        lua_pushliteral(L, "collected");

        lua_newobject(L, 1);
        classesCApiHook = ClassesCApiHook::None;
        lua_gc(L, LUA_GCCOLLECT, 0);

        REQUIRE(lua_isobject(L, 1));
        lua_getfield(L, 1, "label");
        CHECK(strcmp(lua_tostring(L, -1), "collected") == 0);
    }

    SUBCASE("lua_newobject runs the POD constructor and applies defaults")
    {
        lua_getglobal(L, "Plain_");
        lua_newtable(L);
        lua_pushnumber(L, 5);
        lua_setfield(L, -2, "x");
        lua_newobject(L, 1);
        REQUIRE(lua_gettop(L) == 1);
        lua_getfield(L, 1, "x");
        CHECK(lua_tonumber(L, -1) == 5);
        lua_getfield(L, 1, "y");
        CHECK(lua_tonumber(L, -1) == 2);
        lua_settop(L, 0);

        lua_getglobal(L, "Plain_");
        lua_newobject(L, 1);
        REQUIRE(lua_gettop(L) == 1);
        lua_getfield(L, 1, "x");
        CHECK(lua_isnil(L, -1));
    }

    SUBCASE("lua_newobject calls a private primary constructor")
    {
        lua_getglobal(L, "Hidden_");
        lua_pushnumber(L, 42);
        lua_pushliteral(L, "psst");
        lua_newobject(L, 1);
        REQUIRE(lua_gettop(L) == 1);
        lua_getfield(L, 1, "code");
        CHECK(lua_tonumber(L, -1) == 42);
        lua_getfield(L, 1, "note");
        CHECK(strcmp(lua_tostring(L, -1), "psst") == 0);
    }

    SUBCASE("lua_newobject raises on a value that is not a class")
    {
        std::string err = classesCApiProtected(
            L,
            [](lua_State* L)
            {
                lua_newtable(L);
                lua_newobject(L, 1);
            }
        );
        CHECK(err == "attempt to construct a table value");
    }

    SUBCASE("lua_newobject raises what __init raises, including a C function writing a const field")
    {
        classesCApiHook = ClassesCApiHook::WriteConstField;
        std::string err = classesCApiProtected(
            L,
            [](lua_State* L)
            {
                lua_getglobal(L, "Frozen_");
                lua_pushnumber(L, 1);
                lua_pushliteral(L, "a");
                lua_newobject(L, 1);
            }
        );
        classesCApiHook = ClassesCApiHook::None;
        CHECK(err == "'id' is a const member of 'Frozen' and cannot be assigned outside Frozen's '__init' constructor");
    }

    SUBCASE("lua_newobject cannot yield inside __init")
    {
        lua_State* T = lua_newthread(L);
        lua_pushcfunction(
            T,
            [](lua_State* T)
            {
                lua_getglobal(T, "Yielder_");
                lua_newobject(T, 1);
                return 1;
            },
            "newYielder"
        );
        CHECK(lua_resume(T, nullptr, 0) == LUA_ERRRUN);
        CHECK(strstr(lua_tostring(T, -1), "yield") != nullptr);
    }

    SUBCASE("construction can't yield out of lua_newobject from a C function with a continuation")
    {
        for (const char* name : {"Yielder_", "YieldingDefault_"})
        {
            lua_State* T = lua_newthread(L);
            lua_pushcclosurek(
                T,
                [](lua_State* T)
                {
                    lua_newobject(T, 1);
                    return 1;
                },
                "newYielderContinuable",
                0,
                [](lua_State* T, int)
                {
                    return 1;
                }
            );
            lua_getglobal(T, name);
            CHECK(lua_resume(T, nullptr, 1) == LUA_ERRRUN);
            CHECK(strstr(lua_tostring(T, -1), "yield") != nullptr);
            lua_pop(L, 1);
        }
    }

    SUBCASE("lua_setfield from the embedder: const raises, private and public fields write")
    {
        lua_getglobal(L, "Frozen_");
        lua_pushnumber(L, 1);
        lua_pushliteral(L, "a");
        lua_newobject(L, 1);
        lua_setglobal(L, "frozen");

        std::string err = classesCApiProtected(
            L,
            [](lua_State* L)
            {
                lua_getglobal(L, "frozen");
                lua_pushnumber(L, 2);
                lua_setfield(L, 1, "id");
            }
        );
        CHECK(err == "'id' is a const member of 'Frozen' and cannot be assigned outside Frozen's '__init' constructor");

        lua_getglobal(L, "frozen");
        lua_getfield(L, 1, "id");
        CHECK(lua_tonumber(L, -1) == 1);
        lua_pop(L, 1);

        lua_pushliteral(L, "b");
        lua_setfield(L, 1, "label");
        lua_pushnumber(L, 99);
        lua_setfield(L, 1, "secret");
        lua_getfield(L, 1, "label");
        CHECK(strcmp(lua_tostring(L, -1), "b") == 0);
        lua_getfield(L, 1, "secret");
        CHECK(lua_tonumber(L, -1) == 99);
    }

    SUBCASE("reading __init from the embedder raises, for every class")
    {
        for (const char* global : {"Frozen_", "Plain_", "Hidden_"})
        {
            std::string className = std::string(global, strlen(global) - 1);
            std::string blocked =
                "'__init' of '" + className + "' cannot be accessed or called explicitly; construct a new object with " + className + "(...) instead";

            std::string classErr = classesCApiProtected(
                L,
                [global](lua_State* L)
                {
                    lua_getglobal(L, global);
                    lua_getfield(L, 1, "__init");
                }
            );
            CHECK(classErr == blocked);

            std::string objectErr = classesCApiProtected(
                L,
                [global](lua_State* L)
                {
                    lua_getglobal(L, global);
                    // Plain takes the POD constructor's single table of fields
                    if (strcmp(global, "Plain_") != 0)
                    {
                        lua_pushnumber(L, 1);
                        lua_pushliteral(L, "a");
                    }
                    lua_newobject(L, 1);
                    lua_getfield(L, 1, "__init");
                }
            );
            CHECK(objectErr == blocked);
        }
    }

    SUBCASE("metatables of classes and objects are never exposed or replaced")
    {
        lua_getglobal(L, "Frozen_");
        lua_pushnumber(L, 1);
        lua_pushliteral(L, "a");
        lua_newobject(L, 1);
        lua_getglobal(L, "Frozen_");

        // both have a metatable internally: the object's holds __add, the class's holds __call
        CHECK(lua_getmetatable(L, 1) == 0);
        CHECK(lua_getmetatable(L, 2) == 0);
        CHECK(lua_gettop(L) == 2);

        lua_setglobal(L, "cls");
        lua_setglobal(L, "obj");

        for (const char* global : {"obj", "cls"})
        {
            std::string err = classesCApiProtected(
                L,
                [global](lua_State* L)
                {
                    lua_getglobal(L, global);
                    lua_newtable(L);
                    lua_setmetatable(L, 1);
                }
            );
            CHECK(err == (std::string("cannot set the metatable of a ") + (strcmp(global, "obj") == 0 ? "object" : "class")));
        }

        // a failed lua_setmetatable must not have installed a metatable for every object instead
        lua_getglobal(L, "Plain_");
        lua_newobject(L, 1);
        CHECK(lua_getmetatable(L, 1) == 0);
    }

    SUBCASE("luaL_getmetafield and luaL_callmeta still find an object's metamethods")
    {
        lua_getglobal(L, "Frozen_");
        lua_pushnumber(L, 1);
        lua_pushliteral(L, "a");
        lua_newobject(L, 1);

        CHECK(luaL_getmetafield(L, 1, "__add") == 1);
        CHECK(lua_gettop(L) == 2);
        CHECK(lua_isfunction(L, 2));
        lua_pop(L, 1);

        CHECK(luaL_getmetafield(L, 1, "__sub") == 0);
        CHECK(luaL_callmeta(L, 1, "__tostring") == 0);
        CHECK(lua_gettop(L) == 1);

        // a class with no metamethods has no metatable at all
        lua_getglobal(L, "Plain_");
        lua_newobject(L, 2);
        CHECK(luaL_getmetafield(L, 2, "__add") == 0);
        CHECK(lua_gettop(L) == 2);
    }

    SUBCASE("lua_getmemberaccess")
    {
        lua_getglobal(L, "Frozen_");
        lua_getglobal(L, "Hidden_");
        lua_pushnumber(L, 1);
        lua_pushliteral(L, "a");
        lua_newobject(L, 2);

        CHECK(lua_getmemberaccess(L, 1, "id") == LUA_MEMBERPUBLIC); // an instance field, queried on the class
        CHECK(lua_getmemberaccess(L, 1, "secret") == LUA_MEMBERPRIVATE);
        CHECK(lua_getmemberaccess(L, 1, "hidden") == LUA_MEMBERPRIVATE);
        CHECK(lua_getmemberaccess(L, 1, "__add") == LUA_MEMBERPUBLIC);
        CHECK(lua_getmemberaccess(L, 1, "__init") == LUA_MEMBERPUBLIC); // blocked, but that isn't access
        CHECK(lua_getmemberaccess(L, 1, "nope") == LUA_MEMBERMISSING);
        CHECK(lua_getmemberaccess(L, 2, "code") == LUA_MEMBERPUBLIC);
        CHECK(lua_getmemberaccess(L, 2, "note") == LUA_MEMBERPRIVATE);
        CHECK(lua_getmemberaccess(L, 2, "__init") == LUA_MEMBERPRIVATE); // a private primary constructor
        CHECK(lua_gettop(L) == 2);

        std::string err = classesCApiProtected(
            L,
            [](lua_State* L)
            {
                lua_pushnumber(L, 5);
                lua_getmemberaccess(L, 1, "x");
            }
        );
        CHECK(err == "expected a class or object, got number");
    }

    SUBCASE("lua_ismemberconst")
    {
        lua_getglobal(L, "Frozen_");
        lua_getglobal(L, "Hidden_");
        lua_pushnumber(L, 1);
        lua_pushliteral(L, "a");
        lua_newobject(L, 2);

        CHECK(lua_ismemberconst(L, 1, "id") == 1);
        CHECK(lua_ismemberconst(L, 1, "label") == 0);
        CHECK(lua_ismemberconst(L, 1, "hidden") == 1); // functions are always immutable
        CHECK(lua_ismemberconst(L, 1, "__add") == 1);
        CHECK(lua_ismemberconst(L, 1, "nope") == 0);
        CHECK(lua_ismemberconst(L, 2, "code") == 1); // a `const` primary constructor parameter
        CHECK(lua_ismemberconst(L, 2, "note") == 0);
        CHECK(lua_ismemberconst(L, 2, "__init") == 1);
        CHECK(lua_gettop(L) == 2);

        std::string err = classesCApiProtected(
            L,
            [](lua_State* L)
            {
                lua_pushliteral(L, "hi");
                lua_ismemberconst(L, 1, "x");
            }
        );
        CHECK(err == "expected a class or object, got string");
    }

    SUBCASE("lua_getclassname")
    {
        lua_getglobal(L, "Hidden_");
        lua_getglobal(L, "Hidden_");
        lua_pushnumber(L, 1);
        lua_pushliteral(L, "a");
        lua_newobject(L, 2);
        lua_pushnumber(L, 5);

        CHECK(strcmp(lua_getclassname(L, 1), "Hidden") == 0);
        CHECK(strcmp(lua_getclassname(L, 2), "Hidden") == 0);
        CHECK(lua_getclassname(L, 3) == nullptr);
        CHECK(lua_getclassname(L, 10) == nullptr); // an unused stack slot
        CHECK(lua_gettop(L) == 3);
    }

    SUBCASE("lua_classof")
    {
        lua_getglobal(L, "Hidden_");
        lua_getglobal(L, "Hidden_");
        lua_pushnumber(L, 1);
        lua_pushliteral(L, "a");
        lua_newobject(L, 2);
        lua_pushnumber(L, 5);
        lua_getglobal(L, "Plain_");

        // an object gives its class
        CHECK(lua_classof(L, 2) == 1);
        CHECK(lua_rawequal(L, -1, 1));
        CHECK(!lua_rawequal(L, -1, 4));

        // anything else pushes nothing, a class included, like `class.of`
        CHECK(lua_classof(L, 1) == 0);
        CHECK(lua_classof(L, 3) == 0);
        CHECK(lua_classof(L, 10) == 0); // an unused stack slot
        CHECK(lua_gettop(L) == 5);
    }

    SUBCASE("lua_classof grows the stack")
    {
        // Where upstream's LuauAutoStack flag still exists, the C API grows the stack only with it on
        struct AutoStack
        {
            Luau::FValue<bool>* flag = nullptr;
            bool old = false;

            AutoStack()
            {
                for (Luau::FValue<bool>* f = Luau::FValue<bool>::list; f; f = f->next)
                {
                    if (strcmp(f->name, "LuauAutoStack") == 0)
                        flag = f;
                }
                if (flag)
                {
                    old = flag->value;
                    flag->value = true;
                }
            }

            ~AutoStack()
            {
                if (flag)
                    flag->value = old;
            }
        } autoStack;

        lua_getglobal(L, "Hidden_");
        lua_pushnumber(L, 1);
        lua_pushliteral(L, "a");
        lua_newobject(L, 1);
        REQUIRE(lua_gettop(L) == 1);
        for (int i = 0; i < 400; i++)
            CHECK(lua_classof(L, 1) == 1);
        CHECK(lua_gettop(L) == 401);
    }

    SUBCASE("lua_classis")
    {
        lua_getglobal(L, "Hidden_");
        lua_getglobal(L, "Hidden_");
        lua_pushnumber(L, 1);
        lua_pushliteral(L, "a");
        lua_newobject(L, 2);
        lua_getglobal(L, "Plain_");
        lua_pushnumber(L, 5);

        CHECK(lua_classis(L, 2, 1) == 1);
        CHECK(lua_classis(L, 2, 3) == 0); // another class
        CHECK(lua_classis(L, 1, 1) == 0); // a class isn't an object of itself
        CHECK(lua_classis(L, 4, 1) == 0);
        CHECK(lua_classis(L, 10, 1) == 0); // an unused stack slot
        CHECK(lua_gettop(L) == 4);

        std::string err = classesCApiProtected(
            L,
            [](lua_State* L)
            {
                lua_pushnumber(L, 1);
                lua_pushnumber(L, 2);
                lua_classis(L, 1, 2);
            }
        );
        CHECK(err == "expected a class, got number");
    }

    SUBCASE("lua_newobject on a POD class reads an object argument's private fields as the embedder")
    {
        lua_getglobal(L, "Plain_");
        lua_newobject(L, 1);
        lua_pushnumber(L, 7);
        lua_setfield(L, 1, "y");

        lua_getglobal(L, "Plain_");
        lua_pushvalue(L, 1);
        lua_newobject(L, 2);
        lua_getfield(L, 2, "y");
        CHECK(lua_tonumber(L, -1) == 7);
        lua_settop(L, 0);

        lua_getglobal(L, "Plain_");
        lua_pushnil(L);
        lua_newobject(L, 1);
        lua_getfield(L, 1, "y");
        CHECK(lua_tonumber(L, -1) == 2);
    }

    SUBCASE("heap enumeration counts inline members and reports class edges")
    {
        // internal function, declared in lgc.h - not exposed via lua.h
        extern void luaC_enumheap(
            lua_State * L,
            void* context,
            void (*node)(void* context, void* ptr, uint8_t tt, uint8_t memcat, size_t size, const char* name),
            void (*edge)(void* context, void* from, void* to, const char* name)
        );

        lua_getglobal(L, "Frozen_");
        lua_pushnumber(L, 1);
        lua_pushliteral(L, "a");
        lua_newobject(L, 1);

        struct HeapContext
        {
            void* frozenObject = nullptr;
            size_t frozenObjectSize = 0;
            bool ownerclass = false;
            bool memberdefaults = false;
            bool instancemetatable = false;
            bool objectclass = false;
        } ctx;

        luaC_enumheap(
            L,
            &ctx,
            [](void* ctx, void* gco, uint8_t tt, uint8_t memcat, size_t size, const char* name)
            {
                if (tt == LUA_TOBJECT && name && strcmp(name, "object Frozen") == 0)
                {
                    static_cast<HeapContext*>(ctx)->frozenObject = gco;
                    static_cast<HeapContext*>(ctx)->frozenObjectSize = size;
                }
            },
            [](void* ctx, void* from, void* to, const char* name)
            {
                HeapContext& context = *static_cast<HeapContext*>(ctx);
                std::string_view sv{name ? name : ""};
                context.ownerclass |= sv == "ownerclass";
                context.memberdefaults |= sv == "memberdefaults";
                context.instancemetatable |= sv == "instancemetatable";
                context.objectclass |= from == context.frozenObject && sv == "class";
            }
        );

        // Frozen has three fields, each a TValue stored inline after the object header
        CHECK(ctx.frozenObjectSize >= 3 * 16);
        CHECK(ctx.ownerclass);
        CHECK(ctx.memberdefaults);    // Plain's constant default for `tag`
        CHECK(ctx.instancemetatable); // Frozen's `__add`
        CHECK(ctx.objectclass);
    }

    SUBCASE("loading classes survives an allocation failure at any point, and leaks nothing")
    {
        // internal functions, declared in lgc.h - not exposed via lua.h
        extern void luaC_validate(lua_State * L);
        extern void luaC_enumheap(
            lua_State * L,
            void* context,
            void (*node)(void* context, void* ptr, uint8_t tt, uint8_t memcat, size_t size, const char* name),
            void (*edge)(void* context, void* from, void* to, const char* name)
        );

        struct Budget
        {
            size_t live = 0;
            long remaining = -1; // negative: unlimited
        };

        lua_Alloc alloc = [](void* ud, void* ptr, size_t osize, size_t nsize) -> void*
        {
            Budget* budget = static_cast<Budget*>(ud);

            if (nsize == 0)
            {
                free(ptr);
                budget->live -= osize;
                return nullptr;
            }

            if (budget->remaining == 0)
                return nullptr;
            if (budget->remaining > 0)
                budget->remaining--;

            void* result = realloc(ptr, nsize);
            if (result)
                budget->live += nsize - osize;
            return result;
        };

        // Allocations over 1KB bypass the VM's page allocator and reach `alloc` one by one, so a long class
        // name and many defaulted fields put a failure point at each of the class's own buffers.
        std::string oomSource = std::string(source) + "class " + std::string(1100, 'W') + "\n";
        for (int i = 0; i < 140; i++)
            oomSource += "    public f" + std::to_string(i) + ": string = \"d" + std::to_string(i) + "\"\n";
        oomSource += "    public function get(self) return self.f0 end\n    public function __tostring(self) return self.f1 end\nend\n";

        size_t oomBytecodeSize = 0;
        char* oomBytecode = luwu_compile(oomSource.data(), oomSource.size(), nullptr, &oomBytecodeSize);

#ifdef _WIN32
        FILE* devNull = fopen("NUL", "w");
#else
        FILE* devNull = fopen("/dev/null", "w");
#endif
        REQUIRE(devNull);

        bool loaded = false;
        for (long allowed = 0; !loaded && allowed < 100000; allowed++)
        {
            Budget budget;
            lua_State* OL = lua_newstate(alloc, &budget);
            REQUIRE(OL);

            budget.remaining = allowed;
            int status = luau_load(OL, "=ClassesCApiOom", oomBytecode, oomBytecodeSize, 0);
            budget.remaining = -1;
            loaded = status == 0;

            // A class the failure left half-built is still in the heap, and the heap walks visit it.
            luaC_validate(OL);
            lua_memorydump(OL, devNull, nullptr);
            luaC_enumheap(
                OL, nullptr, [](void*, void*, uint8_t, uint8_t, size_t, const char*) {}, [](void*, void*, void*, const char*) {}
            );

            lua_close(OL);
            CHECK(budget.live == 0);
        }

        fclose(devNull);
        free(oomBytecode);
        CHECK(loaded);
    }

    SUBCASE("the constructor's debug name outlives its class")
    {
        // Freed blocks are scribbled over and kept until the state closes, so a name read out of memory
        // the class freed comes back as garbage instead of whatever the allocator left there. The name
        // is over 1KB, which the VM's page allocator hands to `alloc` directly.
        struct Quarantine
        {
            std::vector<void*> freed;

            // Under ASAN the VM poisons a page's unused blocks and hands the page back still poisoned
            static void scribble(void* ptr, size_t size)
            {
#if LUWU_TESTS_HAVE_ASAN
                __asan_unpoison_memory_region(ptr, size);
#endif
                memset(ptr, 0xab, size);
            }
        };

        lua_Alloc alloc = [](void* ud, void* ptr, size_t osize, size_t nsize) -> void*
        {
            Quarantine* quarantine = static_cast<Quarantine*>(ud);

            if (nsize == 0)
            {
                if (ptr)
                {
                    Quarantine::scribble(ptr, osize);
                    quarantine->freed.push_back(ptr);
                }
                return nullptr;
            }

            void* result = malloc(nsize);
            if (result && ptr)
            {
                memcpy(result, ptr, osize < nsize ? osize : nsize);
                Quarantine::scribble(ptr, osize);
                quarantine->freed.push_back(ptr);
            }
            return result;
        };

        Quarantine quarantine;
        lua_State* QL = lua_newstate(alloc, &quarantine);
        REQUIRE(QL);
        luaL_openlibs(QL);

        std::string className(1100, 'N');
        // a class constructs through its compiled constructor, which debug.info never hands out; a trait's `__create`
        // reaches the C constructor
        std::string classSource = "trait " + className +
                                  "\n"
                                  "    function __create()\n"
                                  "        LEAKED_CTOR = debug.info(2, 'f')\n"
                                  "    end\n"
                                  "end\n"
                                  "WEAK = setmetatable({}, { __mode = 'k' })\n"
                                  "WEAK[" +
                                  className + "] = true\n" + "pcall(" + className + ")\n";
        const char* checkSource = "assert(next(WEAK) == nil, 'the class was not collected')\nreturn debug.info(LEAKED_CTOR, 'n')\n";

        auto load = [&](const char* chunk)
        {
            size_t size = 0;
            char* bytecode = luwu_compile(chunk, strlen(chunk), nullptr, &size);
            REQUIRE(luau_load(QL, "=ClassesCApiDebugName", bytecode, size, 0) == 0);
            free(bytecode);
        };

        load(classSource.c_str());
        REQUIRE(lua_pcall(QL, 0, 0, 0) == LUA_OK);
        lua_gc(QL, LUA_GCCOLLECT, 0);
        lua_gc(QL, LUA_GCCOLLECT, 0);

        load(checkSource);
        REQUIRE(lua_pcall(QL, 0, 1, 0) == LUA_OK);
        REQUIRE(lua_isstring(QL, -1));
        CHECK(std::string(lua_tostring(QL, -1)) == className + "() constructor");

        lua_close(QL);
        for (void* block : quarantine.freed)
            free(block);
    }
}

// The native data ClassesNativeData gives its objects
struct NativeDataPayload
{
    int* destroyed;
    double value;
};

static void destroyNativeDataPayload(lua_State* L, void* data)
{
    NativeDataPayload* payload = static_cast<NativeDataPayload*>(data);
    if (payload->destroyed)
        (*payload->destroyed)++;
}

// Pushes an object of the global class `name`, constructed from C with no arguments
static void newNativeDataObject(lua_State* L, const char* name)
{
    lua_getglobal(L, name);
    lua_newobject(L, -1);
}

// Compiles and runs Luwu `source` in `L`, leaving its `nresults` results. Returns the status, with the error on the
// stack when it fails.
static int runNativeClassSource(lua_State* L, const char* source, int nresults)
{
    size_t bytecodeSize = 0;
    char* bytecode = luwu_compile(source, strlen(source), nullptr, &bytecodeSize);
    int loadResult = luau_load(L, "=NativeClasses", bytecode, bytecodeSize, 0);
    free(bytecode);
    if (loadResult != 0)
        return loadResult;
    return lua_pcall(L, 0, nresults, 0);
}

// Luwu Tags (rfcs/tags.md): lua_implementtraits on a tag from lua_newtag, as `tag Idle implements Named` declares
TEST_CASE("ApiTagImplementsTraits")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuTags, true},
    };

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    const char* source = R"(
        trait Named
            function label(self)
                return "tag " .. class.name(self)
            end
        end
        return Named
    )";
    REQUIRE(runNativeClassSource(L, source, 1) == LUA_OK);
    lua_setglobal(L, "Named");

    lua_newtag(L, "Idle");
    lua_getglobal(L, "Named");
    lua_implementtraits(L, -2, 1);
    CHECK(lua_istag(L, -1));
    lua_getglobal(L, "Named");
    CHECK(lua_classimplements(L, -2, -1));
    lua_pop(L, 1);
    lua_gc(L, LUA_GCCOLLECT, 0);
    lua_setglobal(L, "Idle");

    REQUIRE(runNativeClassSource(L, "return Idle:label(), class.of(Idle) == Idle, class.implements(Idle, Named)", 3) == LUA_OK);
    CHECK(strcmp(lua_tostring(L, -3), "tag Idle") == 0);
    CHECK(lua_toboolean(L, -2));
    CHECK(lua_toboolean(L, -1));

    // a tag can implement a trait built from C and has its functions and metamethods
    auto describe = [](lua_State* L) -> int
    {
        lua_pushfstring(L, "described %s", lua_gettagname(L, 1));
        return 1;
    };
    const lua_ClassMember members[] = {
        {"describe", LUA_CLASSMEMBER_METHOD},
        {"__tostring", LUA_CLASSMEMBER_METHOD},
    };
    lua_newtag(L, "Busy");
    lua_pushcfunction(L, describe, "describe");
    lua_pushcfunction(L, describe, "__tostring");
    lua_newtrait(L, "@test/tags", "Described", members, 2);
    lua_implementtraits(L, -2, 1);
    lua_setglobal(L, "Busy");

    REQUIRE(runNativeClassSource(L, "return Busy:describe(), tostring(Busy)", 2) == LUA_OK);
    CHECK(strcmp(lua_tostring(L, -2), "described Busy") == 0);
    CHECK(strcmp(lua_tostring(L, -1), "described Busy") == 0);
}

TEST_CASE("ClassesNativeData")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
    };

    // outlives the state: lua_close runs the destructors that count into it
    int destroyed = 0;

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    const lua_ClassMember members[] = {
        {"label", LUA_CLASSMEMBER_FIELD},
    };

    lua_newclass(L, "@test/data", "Handle", members, 1, sizeof(NativeDataPayload));
    lua_setnativeobjectdtor(L, -1, destroyNativeDataPayload);
    lua_setglobal(L, "Handle");

    lua_newclass(L, "@test/data", "Other", members, 1, sizeof(NativeDataPayload));
    lua_setglobal(L, "Other");

    // a builtin class has no namespace, so its objects aren't native objects
    const luaR_NativeMember plainMembers[] = {
        {"label", nullptr, 0, nullptr},
    };
    luaR_newbuiltinclass(L, "Plain", plainMembers, 1, nullptr);
    lua_setglobal(L, "Plain");

    SUBCASE("lua_getclasstypeof gives typeof of a native class's objects")
    {
        lua_getglobal(L, "Handle");
        CHECK(strcmp(lua_getclasstypeof(L, -1), "@test/data.Handle") == 0);
        newNativeDataObject(L, "Handle");
        CHECK(strcmp(lua_getclasstypeof(L, -1), "@test/data.Handle") == 0);
        lua_pushnumber(L, 1);
        CHECK(lua_getclasstypeof(L, -1) == nullptr);
        lua_pop(L, 3);
    }

    SUBCASE("New objects get zeroed data and keep it through collections")
    {
        newNativeDataObject(L, "Handle");
        NativeDataPayload* payload = static_cast<NativeDataPayload*>(lua_tonativeobject(L, -1));
        REQUIRE(payload);
        CHECK(payload->destroyed == nullptr);
        CHECK(payload->value == 0);
        payload->destroyed = &destroyed;
        payload->value = 42;

        // churn the heap so the collections free something next to it
        for (int i = 0; i < 1000; i++)
        {
            newNativeDataObject(L, "Plain");
            lua_pop(L, 1);
        }
        lua_gc(L, LUA_GCCOLLECT, 0);
        lua_gc(L, LUA_GCCOLLECT, 0);

        CHECK(lua_tonativeobject(L, -1) == payload);
        CHECK(payload->value == 42);
        CHECK(destroyed == 0);

        // the member is still an ordinary field
        lua_pushliteral(L, "first");
        lua_setfield(L, -2, "label");
        lua_getfield(L, -1, "label");
        CHECK(strcmp(lua_tostring(L, -1), "first") == 0);
    }

    SUBCASE("Only objects of native classes have native data")
    {
        newNativeDataObject(L, "Other");
        CHECK(lua_tonativeobject(L, -1) != nullptr);
        newNativeDataObject(L, "Plain");
        CHECK(lua_tonativeobject(L, -1) == nullptr);
        lua_pushnumber(L, 1);
        CHECK(lua_tonativeobject(L, -1) == nullptr);
        lua_getglobal(L, "Handle");
        CHECK(lua_tonativeobject(L, -1) == nullptr);
    }

    SUBCASE("Constructing from Luwu code gives the object data")
    {
        REQUIRE(runNativeClassSource(L, "return Handle()", 1) == LUA_OK);

        NativeDataPayload* payload = static_cast<NativeDataPayload*>(lua_tonativeobject(L, -1));
        REQUIRE(payload);
        CHECK(payload->destroyed == nullptr);
    }

    SUBCASE("The destructor runs once when the object is collected")
    {
        newNativeDataObject(L, "Handle");
        static_cast<NativeDataPayload*>(lua_tonativeobject(L, -1))->destroyed = &destroyed;
        lua_pop(L, 1);

        lua_gc(L, LUA_GCCOLLECT, 0);
        CHECK(destroyed == 1);
        lua_gc(L, LUA_GCCOLLECT, 0);
        CHECK(destroyed == 1);
    }

    SUBCASE("The destructor runs once when the state is closed")
    {
        newNativeDataObject(L, "Handle");
        static_cast<NativeDataPayload*>(lua_tonativeobject(L, -1))->destroyed = &destroyed;
        lua_setglobal(L, "kept");

        globalState.reset();
        CHECK(destroyed == 1);
    }
}

// A native class's data: what NativeClassesCApi's `Counter` holds
struct NativeCounter
{
    double count;
    double step;
};

// Counter(step): its `__init`, with the step in an upvalue's place when none is given
static int nativeCounterInit(lua_State* L)
{
    NativeCounter* counter = static_cast<NativeCounter*>(luaL_checknativeobject(L, 1, "@test/counting", "Counter"));
    counter->step = luaL_optnumber(L, 2, lua_tonumber(L, lua_upvalueindex(1)));
    lua_pushliteral(L, "fresh");
    lua_setfield(L, 1, "label");
    return 0;
}

static int nativeCounterBump(lua_State* L)
{
    NativeCounter* counter = static_cast<NativeCounter*>(luaL_checknativeobject(L, 1, "@test/counting", "Counter"));
    counter->count += counter->step;
    lua_pushnumber(L, counter->count);
    return 1;
}

static int nativeCounterZero(lua_State* L)
{
    lua_pushnumber(L, 0);
    return 1;
}

static int nativeCounterToString(lua_State* L)
{
    NativeCounter* counter = static_cast<NativeCounter*>(luaL_checknativeobject(L, 1, "@test/counting", "Counter"));
    lua_pushfstring(L, "Counter(%d)", int(counter->count));
    return 1;
}

// The arguments of a lua_newclass call that NativeClassesCApi expects to raise
struct NativeClassCall
{
    const char* namespacename;
    const char* name;
    const lua_ClassMember* members;
    int count;
    size_t nativesize = 0;
};

static int newNativeClassFromCall(lua_State* L)
{
    const NativeClassCall* call = static_cast<const NativeClassCall*>(lua_tolightuserdata(L, 1));
    for (int i = 0; i < call->count; i++)
    {
        if (call->members[i].flags & (LUA_CLASSMEMBER_METHOD | LUA_CLASSMEMBER_FUNCTION))
            lua_pushcfunction(L, nativeCounterZero, call->members[i].name);
    }
    lua_newclass(L, call->namespacename, call->name, call->members, call->count, call->nativesize);
    return 1;
}

// The error lua_newclass raises for `call`, or "" when it doesn't
static std::string newNativeClassError(lua_State* L, const NativeClassCall& call)
{
    lua_pushcfunction(L, newNativeClassFromCall, "newNativeClassFromCall");
    lua_pushlightuserdata(L, const_cast<NativeClassCall*>(&call));
    int status = lua_pcall(L, 1, 1, 0);
    std::string message = status == LUA_OK ? "" : lua_tostring(L, -1);
    lua_pop(L, 1);
    return message;
}

// luaL_checknativeobject on argument 1, with the namespace and the name in upvalues 1 and 2 (nil passes NULL)
static int checkNativeObjectWith(lua_State* L)
{
    luaL_checknativeobject(L, 1, lua_tostring(L, lua_upvalueindex(1)), lua_tostring(L, lua_upvalueindex(2)));
    return 0;
}

// The error luaL_checknativeobject raises for the value on top of the stack, which it pops, or "" when it doesn't
static std::string checkNativeObjectError(lua_State* L, const char* namespacename, const char* name)
{
    for (const char* upvalue : {namespacename, name})
    {
        if (upvalue)
            lua_pushstring(L, upvalue);
        else
            lua_pushnil(L);
    }
    lua_pushcclosure(L, checkNativeObjectWith, "checkNativeObjectWith", 2);
    lua_insert(L, -2);
    int status = lua_pcall(L, 1, 0, 0);
    std::string message = status == LUA_OK ? "" : lua_tostring(L, -1);
    lua_pop(L, status == LUA_OK ? 0 : 1);
    return message;
}

static int nativeNamedClassToString(lua_State* L)
{
    lua_pushliteral(L, "the Named class");
    return 1;
}

// Builds a class of 15 methods from a C function, whose frame has only the room every C function gets (LUA_MINSTACK)
static int newManyMethodClass(lua_State* L)
{
    static const char* const names[] = {"m1", "m2", "m3", "m4", "m5", "m6", "m7", "m8", "m9", "m10", "m11", "m12", "m13", "m14", "m15"};
    lua_ClassMember members[15];
    for (int i = 0; i < 15; i++)
    {
        members[i] = {names[i], LUA_CLASSMEMBER_METHOD};
        lua_pushcfunction(L, nativeCounterZero, names[i]);
    }
    lua_newclass(L, "@test/stack", "Many", members, 15, 0);
    return 1;
}

// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): a class an embedder builds through lua_newclass is a class like any other
TEST_CASE("NativeClassesCApi")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
    };

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    const lua_ClassMember members[] = {
        {"label", LUA_CLASSMEMBER_FIELD},
        {"secret", LUA_CLASSMEMBER_FIELD | LUA_CLASSMEMBER_PRIVATE},
        {"__init", LUA_CLASSMEMBER_METHOD},
        {"bump", LUA_CLASSMEMBER_METHOD},
        {"zero", LUA_CLASSMEMBER_FUNCTION},
        {"__tostring", LUA_CLASSMEMBER_METHOD},
    };

    lua_pushnumber(L, 2);
    lua_pushcclosure(L, nativeCounterInit, "__init", 1);
    lua_pushcfunction(L, nativeCounterBump, "bump");
    lua_pushcfunction(L, nativeCounterZero, "zero");
    lua_pushcfunction(L, nativeCounterToString, "__tostring");
    int top = lua_gettop(L);
    lua_newclass(L, "@test/counting", "Counter", members, int(sizeof(members) / sizeof(members[0])), sizeof(NativeCounter));
    CHECK(lua_gettop(L) == top - 3);
    lua_setglobal(L, "Counter");

    SUBCASE("Luwu code constructs it, calls its methods and reads its fields")
    {
        const char* source = R"(
            local c = Counter()
            local d = Counter(10)
            c:bump()
            d:bump()
            return c:bump(), d.label, Counter.zero(), tostring(c), typeof(c), class.name(c), class.isinstance(c, Counter),
                pcall(function() return c.secret end)
        )";
        REQUIRE(runNativeClassSource(L, source, 8) == LUA_OK);
        CHECK(lua_tonumber(L, -8) == 4);
        CHECK(strcmp(lua_tostring(L, -7), "fresh") == 0);
        CHECK(lua_tonumber(L, -6) == 0);
        CHECK(strcmp(lua_tostring(L, -5), "Counter(4)") == 0);
        CHECK(strcmp(lua_tostring(L, -4), "@test/counting.Counter") == 0);
        CHECK(strcmp(lua_tostring(L, -3), "Counter") == 0);
        CHECK(lua_toboolean(L, -2));
        CHECK(!lua_toboolean(L, -1));
    }

    SUBCASE("lua_isnativeobject checks the namespace and the name")
    {
        REQUIRE(runNativeClassSource(L, "return Counter()", 1) == LUA_OK);
        CHECK(lua_isnativeobject(L, -1, nullptr, nullptr));
        CHECK(lua_isnativeobject(L, -1, "@test/counting", nullptr));
        CHECK(lua_isnativeobject(L, -1, "@test/counting", "Counter"));
        CHECK(!lua_isnativeobject(L, -1, "@test/counting", "Timer"));
        CHECK(!lua_isnativeobject(L, -1, "@test", "Counter"));
        lua_getglobal(L, "Counter");
        CHECK(!lua_isnativeobject(L, -1, nullptr, nullptr));
    }

    SUBCASE("luaL_checknativeobject needs a class name and a class with native data")
    {
        REQUIRE(runNativeClassSource(L, "return Counter()", 1) == LUA_OK);
        lua_pushvalue(L, -1);
        CHECK(checkNativeObjectError(L, "@test/counting", "Counter") == "");
        lua_pushvalue(L, -1);
        CHECK(checkNativeObjectError(L, nullptr, nullptr).find("needs a namespace and a class name") != std::string::npos);
        lua_pushvalue(L, -1);
        CHECK(checkNativeObjectError(L, "@test/counting", nullptr).find("needs a namespace and a class name") != std::string::npos);

        const lua_ClassMember fieldOnly[] = {{"x", LUA_CLASSMEMBER_FIELD}};
        lua_newclass(L, "@test/counting", "Plain", fieldOnly, 1, 0);
        lua_call(L, 0, 1);
        CHECK(checkNativeObjectError(L, "@test/counting", "Plain").find("has no native data") != std::string::npos);
    }

    SUBCASE("A class-only __tostring formats the class value, not its objects")
    {
        const lua_ClassMember named[] = {{"__tostring", LUA_CLASSMEMBER_FUNCTION | LUA_CLASSMEMBER_STATIC}};
        lua_pushcfunction(L, nativeNamedClassToString, "__tostring");
        lua_newclass(L, "@test/counting", "Named", named, 1, 0);
        lua_setglobal(L, "Named");

        REQUIRE(runNativeClassSource(L, "return tostring(Named), tostring(Named())", 2) == LUA_OK);
        CHECK(strcmp(lua_tostring(L, -2), "the Named class") == 0);
        CHECK(strcmp(lua_tostring(L, -1), "the Named class") != 0);
    }

    SUBCASE("A native data size past 32 bits raises")
    {
        const lua_ClassMember none[] = {{"x", LUA_CLASSMEMBER_FIELD}};
        NativeClassCall huge{"@test/counting", "Huge", none, 1, size_t(UINT32_MAX) + 1};
        CHECK(newNativeClassError(L, huge).find("can't have more than 4294967295 bytes of native data") != std::string::npos);
        NativeClassCall largest{"@test/counting", "Largest", none, 1, UINT32_MAX};
        CHECK(newNativeClassError(L, largest) == "");
    }

    SUBCASE("A method called with another value raises")
    {
        REQUIRE(runNativeClassSource(L, "return pcall(Counter().bump, {})", 2) == LUA_OK);
        CHECK(!lua_toboolean(L, -2));
        CHECK(strstr(lua_tostring(L, -1), "@test/counting.Counter expected") != nullptr);
    }

    SUBCASE("Building a class needs no stack room past its functions")
    {
        lua_pushcfunction(L, newManyMethodClass, "newManyMethodClass");
        REQUIRE(lua_pcall(L, 0, 1, 0) == LUA_OK);
        CHECK(lua_isclass(L, -1));
    }

    SUBCASE("Bad names, namespaces and members raise")
    {
        const lua_ClassMember none[] = {{"x", LUA_CLASSMEMBER_FIELD}};
        CHECK(newNativeClassError(L, {"@test/counting", "Counter", none, 1}).find("already registered") != std::string::npos);
        CHECK(newNativeClassError(L, {"@test/counting", "end", none, 1}).find("isn't a valid class name") != std::string::npos);
        CHECK(newNativeClassError(L, {"@test/counting", "Two Words", none, 1}).find("isn't a valid class name") != std::string::npos);
        CHECK(newNativeClassError(L, {"seal@std/fs", "Path", none, 1}).find("isn't a valid namespace") != std::string::npos);
        CHECK(newNativeClassError(L, {"@std//fs", "Path", none, 1}).find("isn't a valid namespace") != std::string::npos);
        CHECK(newNativeClassError(L, {"my lib", "Path", none, 1}).find("isn't a valid namespace") != std::string::npos);
        CHECK(newNativeClassError(L, {"", "Path", none, 1}).find("isn't a valid namespace") != std::string::npos);
        CHECK(newNativeClassError(L, {"zune.fs", "File", none, 1}) == "");
        CHECK(newNativeClassError(L, {"@pkg/my-lib", "File", none, 1}) == "");

        const lua_ClassMember privateOperator[] = {{"__add", LUA_CLASSMEMBER_METHOD | LUA_CLASSMEMBER_PRIVATE}};
        CHECK(newNativeClassError(L, {"@test/bad", "A", privateOperator, 1}).find("can't be private") != std::string::npos);
        const lua_ClassMember publicOk[] = {{"__ok", LUA_CLASSMEMBER_FIELD}};
        CHECK(newNativeClassError(L, {"@test/bad", "B", publicOk, 1}).find("must be private") != std::string::npos);
        const lua_ClassMember index[] = {{"__index", LUA_CLASSMEMBER_METHOD}};
        CHECK(newNativeClassError(L, {"@test/bad", "C", index, 1}).find("can't define '__index'") != std::string::npos);
        const lua_ClassMember traitFlag[] = {{"x", LUA_CLASSMEMBER_METHOD | LUA_CLASSMEMBER_EXPECTED}};
        CHECK(newNativeClassError(L, {"@test/bad", "D", traitFlag, 1}).find("only traits have") != std::string::npos);
        const lua_ClassMember constMethod[] = {{"x", LUA_CLASSMEMBER_METHOD | LUA_CLASSMEMBER_CONST}};
        CHECK(newNativeClassError(L, {"@test/bad", "E", constMethod, 1}).find("can't be const") != std::string::npos);

        // Luwu Traits (rfcs/classes/traits.md): a placement's readers have to be able to pass the first parameter
        const lua_ClassMember twoKinds[] = {{"x", LUA_CLASSMEMBER_METHOD | LUA_CLASSMEMBER_FUNCTION}};
        CHECK(newNativeClassError(L, {"@test/bad", "F", twoKinds, 1}).find("more than one of") != std::string::npos);
        const lua_ClassMember classesMethod[] = {{"x", LUA_CLASSMEMBER_METHOD | LUA_CLASSMEMBER_CLASSES}};
        CHECK(newNativeClassError(L, {"@test/bad", "G", classesMethod, 1}).find("CLASSES needs OBJECTS") != std::string::npos);
        const lua_ClassMember objectsClassMethod[] = {{"x", LUA_CLASSMEMBER_CLASSMETHOD | LUA_CLASSMEMBER_SHARED}};
        CHECK(newNativeClassError(L, {"@test/bad", "H", objectsClassMethod, 1}).find("can't have OBJECTS") != std::string::npos);
        const lua_ClassMember traitsInClass[] = {{"x", LUA_CLASSMEMBER_FUNCTION | LUA_CLASSMEMBER_TRAITS}};
        CHECK(newNativeClassError(L, {"@test/bad", "I", traitsInClass, 1}).find("only traits have") != std::string::npos);
    }
}

// Reads field slot 1 of its argument from C, for ClassFieldSlotsFromC's Vec check
static int readFirstFieldSlot(lua_State* L)
{
    lua_getfieldslot(L, 1, 1);
    return 1;
}

static int writeFirstFieldSlot(lua_State* L)
{
    lua_pushnumber(L, 1);
    lua_setfieldslot(L, 1, 1);
    return 0;
}

static int countFieldSlots(lua_State* L)
{
    lua_pushnumber(L, lua_getfieldcount(L, 1));
    return 1;
}

static int readFirstFieldInfo(lua_State* L)
{
    lua_pushnumber(L, lua_getfieldinfo(L, 1, 1));
    return 1;
}

// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): lua_newclass raises for a method value that isn't a function
static int newClassWithNumberMethod(lua_State* L)
{
    const lua_ClassMember members[] = {
        {"bump", LUA_CLASSMEMBER_METHOD},
    };
    lua_pushnumber(L, 42);
    lua_newclass(L, "@test/broken", "Broken", members, 1, 0);
    return 1;
}

// Gives the native class `Copy` the method `get` of the Luwu class at index 1
static int newClassWithLuwuMethod(lua_State* L)
{
    const lua_ClassMember members[] = {{"get", LUA_CLASSMEMBER_METHOD}};
    lua_getfield(L, 1, "get");
    lua_newclass(L, "@test/native", "Copy", members, 1, 0);
    return 1;
}

// Implements `get` of a native trait with the method `get` of the Luwu class at index 1
static int implementWithLuwuMethod(lua_State* L)
{
    const lua_ClassMember members[] = {{"get", LUA_CLASSMEMBER_METHOD | LUA_CLASSMEMBER_EXPECTED}};
    lua_newtrait(L, "@test/native", "Getter", members, 1);
    lua_newclass(L, "@test/native", "Implementer", NULL, 0, 0);
    lua_getfield(L, 1, "get");
    lua_setqualified(L, -2, -3, "get");
    return 1;
}

// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): a method is compiled for the class that declares it
TEST_CASE("NativeClassesRefuseMethodsOfLuwuClasses")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
    };

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    lua_pushcfunction(L, newClassWithLuwuMethod, "newClassWithLuwuMethod");
    lua_setglobal(L, "copy");
    lua_pushcfunction(L, implementWithLuwuMethod, "implementWithLuwuMethod");
    lua_setglobal(L, "implement");

    const char* source = R"(
        class Point
            private x = 1
            public function get(self)
                return self.x
            end
        end

        const copied, copyerror = pcall(copy, Point)
        assert(not copied and string.find(tostring(copyerror), "'Point'", 1, true))
        const implemented, implementerror = pcall(implement, Point)
        assert(not implemented and string.find(tostring(implementerror), "'Point'", 1, true))

        -- the refused calls left the method with its class
        assert(Point():get() == 1)
    )";
    int status = runNativeClassSource(L, source, 0);
    INFO(std::string(status == LUA_OK ? "" : lua_tostring(L, -1)));
    CHECK(status == LUA_OK);
}

// Returns a map from the name of each member of the value at index 1 to a table with its `flags`, `number`, `value`, and
// `default`, followed by a list of its traits
static int readClass(lua_State* L)
{
    lua_settop(L, 1);
    lua_newtable(L);
    for (int member = 1; member <= lua_getmembercount(L, 1); member++)
    {
        int flags = lua_getmemberinfo(L, 1, member);
        if (flags == -1)
        {
            CHECK(lua_gettop(L) == 2);
            continue;
        }

        lua_newtable(L);
        lua_pushinteger(L, flags);
        lua_setfield(L, -2, "flags");
        lua_pushinteger(L, member);
        lua_setfield(L, -2, "number");
        if (lua_getmembervalue(L, 1, member))
            lua_setfield(L, -2, "value");
        if (lua_getmemberdefault(L, 1, member))
            lua_setfield(L, -2, "default");
        lua_settable(L, 2);
    }

    // numbers out of range push nothing
    for (int member : {-1, 0, lua_getmembercount(L, 1) + 1})
    {
        CHECK(lua_getmemberinfo(L, 1, member) == -1);
        CHECK(lua_getmembervalue(L, 1, member) == 0);
        CHECK(lua_getmemberdefault(L, 1, member) == 0);
    }
    CHECK(lua_gettrait(L, 1, 0) == 0);
    CHECK(lua_gettrait(L, 1, lua_gettraitcount(L, 1) + 1) == 0);
    CHECK(lua_gettop(L) == 2);

    lua_newtable(L);
    for (int trait = 1; trait <= lua_gettraitcount(L, 1); trait++)
    {
        CHECK(lua_gettrait(L, 1, trait) == 1);
        lua_rawseti(L, 3, trait);
    }
    return 2;
}

static int callWrapped(lua_State* L)
{
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, lua_gettop(L) - 1, LUA_MULTRET);
    return lua_gettop(L);
}

// Builds a native class named by index 2 with the members of the class at index 1. Skips
// the constructor and the methods written in Luwu, and wraps the other Luwu functions in C functions.
static int copyClass(lua_State* L)
{
    std::string copyname = luaL_checkstring(L, 2);
    lua_settop(L, 1);
    std::vector<std::string> names;
    std::vector<int> flags;
    std::vector<int> numbers;
    for (int member = 1; member <= lua_getmembercount(L, 1); member++)
    {
        int memberflags = lua_getmemberinfo(L, 1, member);
        if (memberflags == -1)
            continue;

        std::string name = lua_tostring(L, -1);
        lua_pop(L, 1);
        bool isfunction = memberflags & (LUA_CLASSMEMBER_METHOD | LUA_CLASSMEMBER_FUNCTION | LUA_CLASSMEMBER_CLASSMETHOD);
        if (isfunction)
        {
            REQUIRE(lua_getmembervalue(L, 1, member) == 1);
            bool isluwu = !lua_iscfunction(L, -1);
            if (name == "__init" || (isluwu && !(memberflags & LUA_CLASSMEMBER_FUNCTION)))
            {
                lua_pop(L, 1);
                continue;
            }
            if (isluwu)
                lua_pushcclosure(L, callWrapped, "callWrapped", 1);
        }

        names.push_back(name);
        flags.push_back(memberflags);
        numbers.push_back(member);
    }

    std::vector<lua_ClassMember> members;
    for (size_t i = 0; i < names.size(); i++)
        members.push_back({names[i].c_str(), flags[i]});
    lua_newclass(L, "@test/copies", copyname.c_str(), members.data(), int(members.size()), 0);

    for (size_t i = 0; i < names.size(); i++)
    {
        if (lua_getmemberdefault(L, 1, numbers[i]))
            lua_setmemberdefault(L, -2, names[i].c_str());
    }
    return 1;
}

static int nativeGaugeDouble(lua_State* L)
{
    lua_getfield(L, 1, "level");
    lua_pushnumber(L, lua_tonumber(L, -1) * 2);
    return 1;
}

static int nativeGaugeUnit(lua_State* L)
{
    lua_pushliteral(L, "bar");
    return 1;
}

static int newGauge(lua_State* L)
{
    const lua_ClassMember members[] = {
        {"level", LUA_CLASSMEMBER_FIELD},
        {"secret", LUA_CLASSMEMBER_FIELD | LUA_CLASSMEMBER_PRIVATE},
        {"limit", LUA_CLASSMEMBER_FIELD | LUA_CLASSMEMBER_STATIC | LUA_CLASSMEMBER_CONST},
        {"double", LUA_CLASSMEMBER_METHOD},
        {"unit", LUA_CLASSMEMBER_FUNCTION},
    };
    lua_pushcfunction(L, nativeGaugeDouble, "double");
    lua_pushcfunction(L, nativeGaugeUnit, "unit");
    lua_newclass(L, "@test/native", "Gauge", members, 5, 0);
    lua_pushnumber(L, 21);
    lua_setmemberdefault(L, -2, "level");
    lua_pushnumber(L, 100);
    lua_setmemberdefault(L, -2, "limit");
    return 1;
}

// Luwu class reflection (rfcs/classes/reflection.md)
TEST_CASE("ClassMembersCApi")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    lua_pushcfunction(L, readClass, "readClass");
    lua_setglobal(L, "read_class");
    lua_pushcfunction(L, copyClass, "copyClass");
    lua_setglobal(L, "copy_class");
    lua_pushcfunction(L, newGauge, "newGauge");
    lua_setglobal(L, "new_gauge");

    const std::pair<const char*, int> flags[] = {
        {"METHOD", LUA_CLASSMEMBER_METHOD},
        {"FUNCTION", LUA_CLASSMEMBER_FUNCTION},
        {"CLASSMETHOD", LUA_CLASSMEMBER_CLASSMETHOD},
        {"CONST", LUA_CLASSMEMBER_CONST},
        {"PRIVATE", LUA_CLASSMEMBER_PRIVATE},
        {"EXPECTED", LUA_CLASSMEMBER_EXPECTED},
        {"CLASSES", LUA_CLASSMEMBER_CLASSES},
        {"OBJECTS", LUA_CLASSMEMBER_OBJECTS},
    };
    for (const auto& [name, flag] : flags)
    {
        lua_pushinteger(L, flag);
        lua_setglobal(L, name);
    }

    const char* source = R"(
        const function has(member, ...)
            assert(member, `no member to check on line {debug.info(2, "l")}`)
            for _, flag in { ... } do
                if bit32.band(member.flags, flag) == 0 then
                    return false
                end
            end
            return true
        end
        const ANY_FUNCTION = bit32.bor(METHOD, FUNCTION, CLASSMETHOD)

        -- a native class, and a class built from what was read
        const Gauge = new_gauge()
        const gauge = read_class(Gauge)
        assert(gauge.level.number == 1 and not has(gauge.level, ANY_FUNCTION))
        assert(gauge.level.value == nil and gauge.level.default == 21)
        assert(has(gauge.secret, PRIVATE) and gauge.secret.default == nil)
        assert(has(gauge.limit, CONST, CLASSES) and gauge.limit.value == 100)
        assert(has(gauge.double, METHOD) and has(gauge.unit, FUNCTION))
        assert(read_class(Gauge()).level.value == 21)

        const Copy = copy_class(Gauge, "GaugeCopy")
        assert(Copy ~= Gauge and Copy.limit == 100 and Copy.unit() == "bar")
        assert(Copy():double() == 42)
        for name, member in read_class(Copy) do
            assert(member.flags == gauge[name].flags, name)
            assert(member.default == gauge[name].default, name)
        end

        -- a Luwu class
        trait Base
            public base = 1
        end
        trait Named needs Base
            expect public function name(self): string
            public function greet(self)
                return "hi " .. self:name()
            end
        end
        class Player implements Named
            private gold = 5
            public items = {}
            public const id = 7
            public function name(self)
                return "ada"
            end
            public static function origin()
                return "home"
            end
        end

        const player, traits = read_class(Player)
        assert(#traits == 2 and traits[1] == Named and traits[2] == Base)
        assert(has(player.gold, PRIVATE) and player.gold.value == nil)
        -- `items` is computed for each object, and so are the other defaults of its class
        assert(player.gold.default == nil and player.items.default == nil)
        assert(has(player.id, CONST))
        assert(has(player.name, METHOD) and has(player.greet, METHOD))
        assert(has(player.origin, FUNCTION) and player.origin.value() == "home")
        assert(player.__defaults == nil)
        const ada = read_class(Player())
        assert(ada.gold.value == 5 and type(ada.items.value) == "table")
        assert(ada.gold.number == player.gold.number)

        const PlayerCopy = copy_class(Player, "PlayerCopy")
        assert(PlayerCopy.origin() == "home" and read_class(PlayerCopy).name == nil)
        assert(Player():greet() == "hi ada")

        class Settings
            public volume = 5
            public const id = 7
        end
        assert(read_class(Settings).volume.default == 5)
        const settings = copy_class(Settings, "SettingsCopy")()
        assert(settings.volume == 5 and settings.id == 7)

        -- traits
        const named, needed = read_class(Named)
        assert(has(named.name, FUNCTION, EXPECTED) and named.name.value == nil)
        assert(has(named.greet, METHOD) and type(named.greet.value) == "function")
        assert(#needed == 1 and needed[1] == Base)

        -- constructors, class methods, and operators of the class value
        class Ordered(public rank: number)
            public function make(Self)
                return Self(1)
            end
            public static function __lt(Self, other)
                return true
            end
        end
        const ordered = read_class(Ordered)
        assert(has(ordered.__init, METHOD) and has(ordered.make, CLASSMETHOD))
        assert(ordered.__lt ~= nil and type(ordered.__lt.value) == "function")

        -- builtin classes have members, and other values have none
        const builtin = read_class(Error)
        assert(has(builtin.blame, OBJECTS) and has(builtin.failure, METHOD) and builtin.NotFound.value == Error.NotFound)
        assert(has(read_class(Error.NotFound).raise, METHOD))
        for _, value in { 1, "text", {}, print } do
            const members, none = read_class(value)
            assert(next(members) == nil and #none == 0)
        end
    )";
    int status = runNativeClassSource(L, source, 0);
    INFO(std::string(status == LUA_OK ? "" : lua_tostring(L, -1)));
    CHECK(status == LUA_OK);
}

TEST_CASE("NativeClassMembersMustBeFunctions")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
    };

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    lua_pushcfunction(L, newClassWithNumberMethod, "newClassWithNumberMethod");
    REQUIRE(lua_pcall(L, 0, 1, 0) == LUA_ERRRUN);
    CHECK(std::string(lua_tostring(L, -1)).find("member 'bump' of class 'Broken' needs a function, got number") != std::string::npos);
}

// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): each of these pushes one value and grows the stack for it
TEST_CASE("ClassApiPushesGrowTheStack")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
    };

    // Where upstream's LuauAutoStack flag still exists, the C API grows the stack only with it on
    struct AutoStack
    {
        Luau::FValue<bool>* flag = nullptr;
        bool old = false;

        AutoStack()
        {
            for (Luau::FValue<bool>* f = Luau::FValue<bool>::list; f; f = f->next)
            {
                if (strcmp(f->name, "LuauAutoStack") == 0)
                    flag = f;
            }
            if (flag)
            {
                old = flag->value;
                flag->value = true;
            }
        }

        ~AutoStack()
        {
            if (flag)
                flag->value = old;
        }
    } autoStack;

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    REQUIRE(runNativeClassSource(L, "class Point\n    public x = 1\nend\nreturn Point()\n", 1) == LUA_OK);
    int point = lua_absindex(L, -1);

    for (int i = 0; i < 400; i++)
        lua_getfieldinfo(L, point, 1);
    for (int i = 0; i < 400; i++)
        lua_getfieldslot(L, point, 1);
    for (int i = 0; i < 400; i++)
        lua_packbundle(L, 0);
    CHECK(lua_gettop(L) == 1201);
    CHECK(strcmp(lua_tostring(L, 2), "x") == 0);
    CHECK(lua_tonumber(L, 402) == 1);
    CHECK(lua_isbundle(L, -1));
}

// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): C code reads and writes an object's fields by slot, private and const ones
// included, which is how a format serializes a class it doesn't know
TEST_CASE("ClassFieldSlotsFromC")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::DebugLuwuBundles, true},
    };

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    const char* source = R"(
        class Point
            public x = 1
            private secret = "hidden"
            public const label = "p"

            public function reveal(self)
                return self.secret
            end
        end

        class Sealed implements class.Opaque
            public y = 2
        end

        return Point(), Sealed(), collections.Vec()
    )";
    REQUIRE(runNativeClassSource(L, source, 3) == LUA_OK);
    int point = lua_absindex(L, -3);
    int sealed = lua_absindex(L, -2);
    int vec = lua_absindex(L, -1);

    REQUIRE(lua_getfieldcount(L, point) == 3);
    lua_pushnumber(L, 1);
    CHECK(lua_getfieldcount(L, -1) == 0);
    lua_pop(L, 1);

    const char* names[] = {"x", "secret", "label"};
    const int flags[] = {LUA_CLASSMEMBER_FIELD, LUA_CLASSMEMBER_PRIVATE, LUA_CLASSMEMBER_CONST};
    for (int slot = 1; slot <= 3; slot++)
    {
        CHECK(lua_getfieldinfo(L, point, slot) == flags[slot - 1]);
        CHECK(strcmp(lua_tostring(L, -1), names[slot - 1]) == 0);
        lua_pop(L, 1);
    }
    CHECK(lua_getfieldinfo(L, point, 4) == -1);
    CHECK(lua_getfieldinfo(L, point, 0) == -1);

    CHECK(lua_getfieldslot(L, point, 1) == LUA_TNUMBER);
    CHECK(lua_tonumber(L, -1) == 1);
    lua_pop(L, 1);

    // C writes private and const fields, and Luwu code sees the writes
    lua_pushliteral(L, "changed");
    lua_setfieldslot(L, point, 2);
    lua_pushliteral(L, "q");
    lua_setfieldslot(L, point, 3);
    lua_getfield(L, point, "reveal");
    lua_pushvalue(L, point);
    lua_call(L, 1, 1);
    CHECK(strcmp(lua_tostring(L, -1), "changed") == 0);
    lua_pop(L, 1);
    lua_getfield(L, point, "label");
    CHECK(strcmp(lua_tostring(L, -1), "q") == 0);
    lua_pop(L, 1);

    CHECK(!lua_isopaque(L, point));
    CHECK(lua_isopaque(L, sealed));

    // a builtin class's layout is the VM's, so no slot of a Vec or a bundle is reachable from C
    lua_pushnumber(L, 1);
    lua_pushnumber(L, 2);
    lua_packbundle(L, 2);
    int bundle = lua_gettop(L);
    const lua_CFunction refused[] = {readFirstFieldSlot, writeFirstFieldSlot, countFieldSlots, readFirstFieldInfo};
    for (int builtin : {vec, bundle})
    {
        for (lua_CFunction fn : refused)
        {
            lua_pushcfunction(L, fn, "slotAccess");
            lua_pushvalue(L, builtin);
            REQUIRE(lua_pcall(L, 1, 1, 0) != LUA_OK);
            CHECK(strstr(lua_tostring(L, -1), "is a builtin class: its fields aren't accessible by slot from C") != nullptr);
            lua_pop(L, 1);
        }
    }

    // a native class's fields are reachable by slot
    const lua_ClassMember members[] = {{"x", LUA_CLASSMEMBER_FIELD}};
    lua_newclass(L, "@test/slots", "Native", members, 1, 0);
    lua_newobject(L, -1);
    int native = lua_gettop(L);
    REQUIRE(lua_getfieldcount(L, native) == 1);
    lua_pushnumber(L, 7);
    lua_setfieldslot(L, native, 1);
    CHECK(lua_getfieldslot(L, native, 1) == LUA_TNUMBER);
    CHECK(lua_tonumber(L, -1) == 7);
}

// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): the table of registered ids is made by the first lua_newclass, which can run
// while a collection is in progress. The collection must keep it.
TEST_CASE("NativeClassIdsSurviveACollectionInProgress")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
    };

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    // into the middle of a cycle, past the point where the roots were marked
    lua_gc(L, LUA_GCCOLLECT, 0);
    for (int step = 0; step < 10000 && L->global->gcstate != GCSpropagate; step++)
        lua_gc(L, LUA_GCSTEP, 0);
    REQUIRE(L->global->gcstate == GCSpropagate);

    const lua_ClassMember members[] = {{"x", LUA_CLASSMEMBER_FIELD}};
    lua_newclass(L, "@test/gc", "First", members, 1, 0);
    lua_pop(L, 1);

    lua_gc(L, LUA_GCCOLLECT, 0);
    lua_gc(L, LUA_GCCOLLECT, 0);

    lua_newclass(L, "@test/gc", "Second", members, 1, 0);
    lua_pop(L, 1);

    // the first id is still registered
    lua_pushcfunction(L, newNativeClassFromCall, "newNativeClassFromCall");
    NativeClassCall again = {"@test/gc", "First", members, 1};
    lua_pushlightuserdata(L, &again);
    REQUIRE(lua_pcall(L, 1, 1, 0) != LUA_OK);
    CHECK(strstr(lua_tostring(L, -1), "already registered") != nullptr);
}

// The classes NativeTraitsCApi's `Described.__implemented` was called with, by name
static std::string nativeTraitImplementedLog;

static int nativeTraitImplemented(lua_State* L)
{
    nativeTraitImplementedLog += std::string(lua_getclassname(L, 1)) + ";";
    return 0;
}

// Described.describe(self): the object's `name` field and `title()`, which implementing classes define
static int nativeTraitDescribe(lua_State* L)
{
    lua_getfield(L, 1, "name");
    lua_getfield(L, 1, "title");
    lua_pushvalue(L, 1);
    lua_call(L, 1, 1);
    lua_pushfstring(L, "%s the %s", lua_tostring(L, -2), lua_tostring(L, -1));
    return 1;
}

static int nativeTraitKind(lua_State* L)
{
    lua_pushliteral(L, "described");
    return 1;
}

static int nativeTraitTitle(lua_State* L)
{
    lua_pushliteral(L, "gadget");
    return 1;
}

// Described:make(), a class method: the name of the class it's called on
static int nativeTraitMake(lua_State* L)
{
    lua_pushstring(L, lua_getclassname(L, 1));
    return 1;
}

// Gadget's own `Described.describe`, which `obj:Described:describe()` calls
static int nativeTraitQualifiedDescribe(lua_State* L)
{
    lua_pushliteral(L, "the qualified gadget");
    return 1;
}

// Encoded's scoped `encode(self)`: the object's `name` field, tagged
static int nativeTraitEncode(lua_State* L)
{
    lua_getfield(L, 1, "name");
    lua_pushfstring(L, "encoded %s", lua_tostring(L, -1));
    return 1;
}

// Labeled's `needs`: the trait in its upvalue
static int nativeTraitNeeds(lua_State* L)
{
    lua_pushvalue(L, lua_upvalueindex(1));
    return 1;
}

// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): a trait an embedder builds through lua_newtrait gives the classes that
// implement it its C functions, whether they're written in Luwu or C
static int newSharedNameTrait(lua_State* L)
{
    const lua_ClassMember members[] = {
        {"kind", LUA_CLASSMEMBER_FUNCTION},
        {"kind", LUA_CLASSMEMBER_METHOD | LUA_CLASSMEMBER_SCOPED},
    };
    lua_pushcfunction(L, nativeTraitKind, "kind");
    lua_pushcfunction(L, nativeTraitTitle, "kind");
    lua_newtrait(L, "@test/traits", "Tagged", members, 2);
    return 1;
}

static int newDuplicateMemberTrait(lua_State* L)
{
    const lua_ClassMember members[] = {
        {"kind", LUA_CLASSMEMBER_FUNCTION},
        {"kind", LUA_CLASSMEMBER_METHOD},
    };
    lua_pushcfunction(L, nativeTraitKind, "kind");
    lua_pushcfunction(L, nativeTraitTitle, "kind");
    lua_newtrait(L, "@test/traits", "Twice", members, 2);
    return 1;
}

// Luwu Traits (rfcs/classes/traits.md): a native trait's scoped member may share an unscoped one's name, like a Luwu trait's
TEST_CASE("NativeTraitsShareNamesWithScopedMembers")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
    };

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    lua_pushcfunction(L, newSharedNameTrait, "newSharedNameTrait");
    REQUIRE(lua_pcall(L, 0, 1, 0) == LUA_OK);
    lua_setglobal(L, "Tagged");

    const char* source = R"(
        class Item implements Tagged
        end
        return Tagged.kind(), Item():Tagged:kind()
    )";
    REQUIRE(runNativeClassSource(L, source, 2) == LUA_OK);
    CHECK_EQ(std::string(lua_tostring(L, -2)), "described");
    CHECK_EQ(std::string(lua_tostring(L, -1)), "gadget");
    lua_pop(L, 2);

    lua_pushcfunction(L, newDuplicateMemberTrait, "newDuplicateMemberTrait");
    REQUIRE(lua_pcall(L, 0, 1, 0) != LUA_OK);
    CHECK(std::string(lua_tostring(L, -1)).find("trait 'Twice' has two members named 'kind'") != std::string::npos);
}

TEST_CASE("NativeTraitsCApi")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
    };

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);
    nativeTraitImplementedLog.clear();

    const lua_ClassMember members[] = {
        {"name", LUA_CLASSMEMBER_FIELD},
        {"describe", LUA_CLASSMEMBER_METHOD},
        {"title", LUA_CLASSMEMBER_METHOD | LUA_CLASSMEMBER_EXPECTED},
        {"kind", LUA_CLASSMEMBER_FUNCTION},
        {"make", LUA_CLASSMEMBER_CLASSMETHOD},
        {"__implemented", LUA_CLASSMEMBER_FUNCTION | LUA_CLASSMEMBER_OWN},
    };

    lua_pushcfunction(L, nativeTraitDescribe, "describe");
    lua_pushcfunction(L, nativeTraitKind, "kind");
    lua_pushcfunction(L, nativeTraitMake, "make");
    lua_pushcfunction(L, nativeTraitImplemented, "__implemented");
    lua_newtrait(L, "@test/traits", "Described", members, int(sizeof(members) / sizeof(members[0])));
    lua_pushliteral(L, "nameless");
    lua_setmemberdefault(L, -2, "name");
    CHECK(lua_istrait(L, -1));
    lua_setglobal(L, "Described");

    SUBCASE("A Luwu class gets the trait's C functions and its hook runs")
    {
        const char* source = R"(
            class Lamp implements Described
                public function title(self)
                    return "lamp"
                end
            end

            class Desk implements Described
                public name = "desk"

                public function title(self)
                    return "table"
                end

                public function describe(self)
                    return "a " .. Described.describe(self)
                end
            end

            local lamp = Lamp()
            return lamp:describe(), Desk():describe(), Lamp.kind(), class.implements(lamp, Described), typeof(Described),
                Desk:make(), Described.make(Lamp), tostring(Described)
        )";
        REQUIRE(runNativeClassSource(L, source, 8) == LUA_OK);
        // "builtin trait" is kept for the traits the VM defines, like Error
        CHECK(strncmp(lua_tostring(L, -1), "trait: 0x", 9) == 0);
        lua_pop(L, 1);
        CHECK(strcmp(lua_tostring(L, -7), "nameless the lamp") == 0);
        CHECK(strcmp(lua_tostring(L, -6), "a desk the table") == 0);
        CHECK(strcmp(lua_tostring(L, -5), "described") == 0);
        CHECK(lua_toboolean(L, -4));
        CHECK(strcmp(lua_tostring(L, -3), "trait") == 0);
        CHECK(strcmp(lua_tostring(L, -2), "Desk") == 0);
        CHECK(strcmp(lua_tostring(L, -1), "Lamp") == 0);
        CHECK(nativeTraitImplementedLog == "Lamp;Desk;");
    }

    SUBCASE("Scoped functions are reached only through the trait")
    {
        const lua_ClassMember encodedMembers[] = {
            {"encode", LUA_CLASSMEMBER_METHOD | LUA_CLASSMEMBER_SCOPED},
            {"decode", LUA_CLASSMEMBER_CLASSMETHOD | LUA_CLASSMEMBER_SCOPED},
        };
        lua_pushcfunction(L, nativeTraitEncode, "encode");
        lua_pushcfunction(L, nativeTraitMake, "decode");
        lua_newtrait(L, "@test/traits", "Encoded", encodedMembers, 2);
        lua_setglobal(L, "Encoded");

        const char* source = R"(
            class Thing implements Encoded
                public name = "thing"
            end
            local t = Thing()
            return t:Encoded:encode(), Thing:Encoded:decode(), pcall(function() return t.encode end)
        )";
        REQUIRE(runNativeClassSource(L, source, 4) == LUA_OK);
        CHECK(strcmp(lua_tostring(L, -4), "encoded thing") == 0);
        CHECK(strcmp(lua_tostring(L, -3), "Thing") == 0);
        CHECK(!lua_toboolean(L, -2));
    }

    SUBCASE("Placements put members where inherit(...) does")
    {
        const lua_ClassMember placedMembers[] = {
            {"registry", LUA_CLASSMEMBER_OWN},
            {"limit", LUA_CLASSMEMBER_STATIC},
            {"count", LUA_CLASSMEMBER_SHARED},
            {"render", LUA_CLASSMEMBER_METHOD | LUA_CLASSMEMBER_OBJECTS},
            {"poke", LUA_CLASSMEMBER_CLASSMETHOD | LUA_CLASSMEMBER_TRAITS},
        };
        lua_pushcfunction(L, nativeTraitDescribe, "render");
        lua_pushcfunction(L, nativeTraitMake, "poke");
        lua_newtrait(L, "@test/traits", "Placed", placedMembers, int(sizeof(placedMembers) / sizeof(placedMembers[0])));
        lua_newtable(L);
        lua_setmemberdefault(L, -2, "registry");
        lua_pushnumber(L, 10);
        lua_setmemberdefault(L, -2, "limit");
        lua_pushnumber(L, 3);
        lua_setmemberdefault(L, -2, "count");
        lua_setglobal(L, "Placed");

        const char* source = R"(
            trait Sleepy needs Placed
            end
            class Box implements Placed
                public name = "box"

                public function title(self)
                    return "described"
                end
            end
            local box = Box()
            local function raised(f)
                local ok, err = pcall(f)
                return if ok then "" else err
            end
            return type(Placed.registry), Box.limit, box.count, box:render(), Sleepy:poke(),
                raised(function() return Box.registry end), raised(function() return Box.render(box) end),
                raised(function() return Placed.poke end)
        )";
        REQUIRE(runNativeClassSource(L, source, 8) == LUA_OK);
        CHECK(strcmp(lua_tostring(L, -8), "table") == 0);
        CHECK(lua_tonumber(L, -7) == 10);
        CHECK(lua_tonumber(L, -6) == 3);
        CHECK(strcmp(lua_tostring(L, -5), "box the described") == 0);
        CHECK(strcmp(lua_tostring(L, -4), "Sleepy") == 0);
        CHECK(strstr(lua_tostring(L, -3), "registry") != nullptr);
        CHECK(strstr(lua_tostring(L, -2), "member of objects of 'Box'") != nullptr);
        CHECK(strstr(lua_tostring(L, -1), "member of traits that need trait 'Placed'") != nullptr);

        // a class's fields on the class value, one that objects read and one they don't
        const lua_ClassMember tallyMembers[] = {
            {"count", LUA_CLASSMEMBER_FIELD},
            {"total", LUA_CLASSMEMBER_FIELD | LUA_CLASSMEMBER_SHARED},
            {"registry", LUA_CLASSMEMBER_FIELD | LUA_CLASSMEMBER_STATIC},
        };
        lua_newclass(L, "@test/traits", "Tally", tallyMembers, 3, 0);
        lua_pushnumber(L, 5);
        lua_setmemberdefault(L, -2, "total");
        lua_pushliteral(L, "registry");
        lua_setmemberdefault(L, -2, "registry");
        lua_setglobal(L, "Tally");

        const char* tallySource = R"(
            local tally = Tally()
            return tally.total, Tally.total, Tally.registry, tally.count
        )";
        REQUIRE(runNativeClassSource(L, tallySource, 4) == LUA_OK);
        CHECK(lua_tonumber(L, -4) == 5);
        CHECK(lua_tonumber(L, -3) == 5);
        CHECK(strcmp(lua_tostring(L, -2), "registry") == 0);
        CHECK(lua_isnil(L, -1));
    }

    SUBCASE("A native trait needs another through __needs")
    {
        const lua_ClassMember labeledMembers[] = {
            {"__needs", LUA_CLASSMEMBER_FUNCTION | LUA_CLASSMEMBER_OWN},
        };
        lua_getglobal(L, "Described");
        lua_pushcclosure(L, nativeTraitNeeds, "__needs", 1);
        lua_newtrait(L, "@test/traits", "Labeled", labeledMembers, 1);
        lua_setglobal(L, "Labeled");

        const char* source = R"(
            class Sign implements Labeled
                public function title(self)
                    return "sign"
                end
            end
            local sign = Sign()
            return sign:describe(), class.implements(sign, Described), class.implements(sign, Labeled)
        )";
        REQUIRE(runNativeClassSource(L, source, 3) == LUA_OK);
        CHECK(strcmp(lua_tostring(L, -3), "nameless the sign") == 0);
        CHECK(lua_toboolean(L, -2));
        CHECK(lua_toboolean(L, -1));
    }

    SUBCASE("A native trait needs another through lua_traitneeds")
    {
        lua_newtrait(L, "@test/traits", "Titled", nullptr, 0);
        lua_getglobal(L, "Described");
        lua_traitneeds(L, -2, 1);
        lua_pushvalue(L, -1);
        lua_setglobal(L, "Titled");

        std::string twice = classesCApiProtected(
            L,
            [](lua_State* L)
            {
                lua_getglobal(L, "Titled");
                lua_getglobal(L, "Described");
                lua_traitneeds(L, -2, 1);
            }
        );
        CHECK(twice.find("already says what it needs") != std::string::npos);
        std::string notatrait = classesCApiProtected(
            L,
            [](lua_State* L)
            {
                lua_newtrait(L, "@test/traits", "Wrong", nullptr, 0);
                lua_pushnumber(L, 1);
                lua_traitneeds(L, -2, 1);
            }
        );
        CHECK(notatrait.find("can only need traits") != std::string::npos);

        const char* source = R"(
            class Poster implements Titled
                public function title(self)
                    return "poster"
                end
            end
            local poster = Poster()
            return poster:describe(), class.implements(poster, Described), class.implements(Titled, Described)
        )";
        REQUIRE(runNativeClassSource(L, source, 3) == LUA_OK);
        CHECK(strcmp(lua_tostring(L, -3), "nameless the poster") == 0);
        CHECK(lua_toboolean(L, -2));
        CHECK(!lua_toboolean(L, -1));
    }

    SUBCASE("A class that doesn't define the expected function raises")
    {
        const char* source = "class Empty implements Described end";
        CHECK(runNativeClassSource(L, source, 0) != LUA_OK);
        CHECK(strstr(lua_tostring(L, -1), "title") != nullptr);
    }

    SUBCASE("A native class implements the trait too")
    {
        const lua_ClassMember gadgetMembers[] = {
            {"title", LUA_CLASSMEMBER_METHOD},
        };
        lua_pushcfunction(L, nativeTraitTitle, "title");
        lua_newclass(L, "@test/traits", "Gadget", gadgetMembers, 1, 0);
        lua_getglobal(L, "Described");
        lua_pushcfunction(L, nativeTraitQualifiedDescribe, "describe");
        lua_setqualified(L, -3, -2, "describe");
        lua_implementtraits(L, -2, 1);
        lua_setglobal(L, "Gadget");

        const char* source = R"(
            local g = Gadget()
            return g:describe(), g:Described:describe(), class.implements(g, Described), g
        )";
        REQUIRE(runNativeClassSource(L, source, 4) == LUA_OK);
        CHECK(strcmp(lua_tostring(L, -4), "nameless the gadget") == 0);
        CHECK(strcmp(lua_tostring(L, -3), "the qualified gadget") == 0);
        CHECK(lua_toboolean(L, -2));
        CHECK(nativeTraitImplementedLog == "Gadget;");

        // C reads the qualified version the way `g:Described:describe` does
        lua_getglobal(L, "Described");
        lua_getqualified(L, -2, -1, "describe");
        lua_pushvalue(L, -3);
        lua_call(L, 1, 1);
        CHECK(strcmp(lua_tostring(L, -1), "the qualified gadget") == 0);
    }

    // An object that already exists has no room for the fields a trait adds
    SUBCASE("A native class can't implement a trait once it has constructed an object")
    {
        const lua_ClassMember members[] = {
            {"title", LUA_CLASSMEMBER_FIELD},
        };
        lua_newclass(L, "@test/traits", "Early", members, 1, 0);
        lua_setglobal(L, "Early");

        const lua_ClassMember traitMembers[] = {
            {"extra", LUA_CLASSMEMBER_FIELD},
        };
        lua_newtrait(L, "@test/traits", "Extra", traitMembers, 1);
        lua_setglobal(L, "Extra");

        SUBCASE("from C")
        {
            lua_getglobal(L, "Early");
            lua_newobject(L, -1);
        }
        SUBCASE("from Luwu")
        {
            REQUIRE(runNativeClassSource(L, "return Early()", 1) == LUA_OK);
        }
        SUBCASE("with a table of fields")
        {
            REQUIRE(runNativeClassSource(L, "return Early({ title = 'early' })", 1) == LUA_OK);
        }
        // the class remembers constructing an object that was collected since
        SUBCASE("collected")
        {
            REQUIRE(runNativeClassSource(L, "Early()", 0) == LUA_OK);
            lua_gc(L, LUA_GCCOLLECT, 0);
        }

        std::string implemented = classesCApiProtected(
            L,
            [](lua_State* L)
            {
                lua_getglobal(L, "Early");
                lua_getglobal(L, "Extra");
                lua_implementtraits(L, -2, 1);
            }
        );
        CHECK(implemented.find("class 'Early' can't implement traits: it has already constructed an object") != std::string::npos);

        std::string qualified = classesCApiProtected(
            L,
            [](lua_State* L)
            {
                lua_getglobal(L, "Early");
                lua_getglobal(L, "Described");
                lua_pushcfunction(L, nativeTraitQualifiedDescribe, "describe");
                lua_setqualified(L, -3, -2, "describe");
            }
        );
        CHECK(qualified.find("class 'Early' can't implement traits: it has already constructed an object") != std::string::npos);

        // the refused calls leave the class as it was
        lua_getglobal(L, "Early");
        CHECK(lua_getfieldcount(L, -1) == 1);
        CHECK(runNativeClassSource(L, "return Early()", 1) == LUA_OK);
    }
}

// Luwu Classes (rfcs/classes): differential and crash fuzzing of classes.
//
// tests/classes_fuzz/run.luau generates random class programs. It runs each one through the luau CLI at every
// optimization level, both interpreted and natively compiled, compares the results against -O0, and reports any
// crash, assert or divergence.
//
// run.luau is a seal script. It needs seal 0.8.x at 0.8.1 or later: ChildProcess:status arrived in 0.8.1, and
// 0.9.0 breaks the std APIs it uses. seal is looked up on PATH (seal.exe on Windows), or at LUWU_SEAL. Without
// seal this case fails. Set LUWU_SKIP_CLASSES_FUZZ=1 to skip it on purpose.
//
// LUWU_CLASSES_FUZZ_COUNT and LUWU_CLASSES_FUZZ_START pick the seeds. The default is 300 programs, starting
// at seed 1.
//
// The fuzzer covers every -O level and codegen mode itself. So this case runs only in the configuration that
// sets neither -O nor --codegen, not again under each of them.
//
// Run it from an assert-enabled build: it uses the luau CLI built alongside this binary.
static int nativeClassValueToString(lua_State* L)
{
    lua_pushstring(L, "the Gadget class");
    return 1;
}

static int nativeObjectToString(lua_State* L)
{
    lua_pushstring(L, "a gadget");
    return 1;
}

static int nativeObjectLength(lua_State* L)
{
    lua_pushnumber(L, 3);
    return 1;
}

// Luwu builtin classes: a class built in C++ places its `__` members the way a class body does (Luau/ClassMemberNames.h):
// metamethods go on its objects, and a static `__tostring` on the class value
TEST_CASE("ClassesNativeMembersFollowTheRegistry")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
    };

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    const luaR_NativeMember members[] = {
        {"label", nullptr, 0, nullptr},
        {"__tostring", nativeObjectToString, 0, nullptr},
        {"__tostring", nativeClassValueToString, LBC_CLASSMEMBER_ONVALUE, nullptr},
        {"__len", nativeObjectLength, 0, nullptr},
    };

    luaR_newbuiltinclass(L, "Gadget", members, int(sizeof(members) / sizeof(members[0])), nullptr);
    lua_setglobal(L, "Gadget");

    const luaR_NativeMember plainMembers[] = {
        {"label", nullptr, 0, nullptr},
    };
    luaR_newbuiltinclass(L, "Plain", plainMembers, 1, nullptr);
    lua_setglobal(L, "Plain");

    const char* source = R"(
        local g = Gadget()
        assert(tostring(Gadget) == "the Gadget class")
        assert(tostring(g) == "a gadget" and #g == 3)
        -- the value metamethod has no member slot, and isn't builtin printing
        assert(g.label == nil)
        assert(string.find(tostring(Plain), "^class: "))
        return "OK"
    )";

    size_t bytecodeSize = 0;
    char* bytecode = luwu_compile(source, strlen(source), nullptr, &bytecodeSize);
    REQUIRE(luau_load(L, "=native", bytecode, bytecodeSize, 0) == 0);
    free(bytecode);

    REQUIRE(lua_pcall(L, 0, 1, 0) == LUA_OK);
    CHECK(std::string(lua_tostring(L, -1)) == "OK");
}

static int nativeStaticMake(lua_State* L)
{
    lua_pushstring(L, "made");
    return 1;
}

// Luwu builtin classes: a static method of a class built in C++ is the class value's, like a function without `self` in a
// class body, and its objects don't have it
TEST_CASE("ClassesNativeStaticMethodsAreTheClassValues")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
    };

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    const luaR_NativeMember members[] = {
        {"label", nullptr, 0, nullptr},
        {"__len", nativeObjectLength, 0, nullptr},
        {"make", nativeStaticMake, LBC_CLASSMEMBER_ONVALUE, nullptr},
    };

    Class* classdef = luaR_newbuiltinclass(L, "Widget", members, int(sizeof(members) / sizeof(members[0])), nullptr);
    CHECK(classdef->objectmembercount == 3);
    lua_setglobal(L, "Widget");

    const char* source = R"(
        local w = Widget()
        assert(Widget.make() == "made")
        assert(#w == 3)
        assert(not pcall(function() return w.make end))
        return "OK"
    )";

    size_t bytecodeSize = 0;
    char* bytecode = luwu_compile(source, strlen(source), nullptr, &bytecodeSize);
    REQUIRE(luau_load(L, "=native", bytecode, bytecodeSize, 0) == 0);
    free(bytecode);

    REQUIRE(lua_pcall(L, 0, 1, 0) == LUA_OK);
    CHECK(std::string(lua_tostring(L, -1)) == "OK");
}

TEST_CASE("ClassesFuzz")
{
    const char* skipEnv = std::getenv("LUWU_SKIP_CLASSES_FUZZ");
    if (skipEnv && *skipEnv && strcmp(skipEnv, "0") != 0)
    {
        MESSAGE("skipped: LUWU_SKIP_CLASSES_FUZZ is set");
        return;
    }

    if (codegen || optimizationLevel != 1)
    {
        MESSAGE("skipped: the classes fuzzer runs its own -O levels and codegen modes, so it only runs without -O and --codegen");
        return;
    }

#if !defined(LUWU_CLASSES_FUZZ_DIR) || !defined(LUWU_REPL_CLI_PATH)
    FAIL("the classes fuzzer isn't configured for this build (LUWU_CLASSES_FUZZ_DIR, LUWU_REPL_CLI_PATH); set LUWU_SKIP_CLASSES_FUZZ=1 to skip it");
#else
#ifdef _WIN32
    const char* nullDevice = "NUL";
    const char* tempEnv = "TEMP";
#else
    const char* nullDevice = "/dev/null";
    const char* tempEnv = "TMPDIR";
#endif

    auto runCommand = [](std::string command, std::string& output) -> int
    {
        output.clear();
#ifdef _WIN32
        // _popen runs `cmd /c <command>`, and cmd strips the first and last quote of a command that starts with one
        command = "\"" + command + "\"";
        FILE* pipe = _popen(command.c_str(), "r");
#else
        FILE* pipe = popen(command.c_str(), "r");
#endif
        if (!pipe)
            return -1;

        char buffer[4096];
        while (size_t read = fread(buffer, 1, sizeof(buffer), pipe))
            output.append(buffer, read);

#ifdef _WIN32
        return _pclose(pipe);
#else
        int status = pclose(pipe);
        return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
    };

    std::string cli = LUWU_REPL_CLI_PATH;
    struct stat st;
    if (stat(cli.c_str(), &st) != 0)
        FAIL("luwu CLI not found at " << cli << "; build it (the Makefile's luwu-tests and CMake's Luwu.Conformance already do)");

    const char* sealEnv = std::getenv("LUWU_SEAL");
    std::string seal = sealEnv && *sealEnv ? sealEnv : "seal";

    std::string versionOutput;
    if (runCommand("\"" + seal + "\" --version 2>" + nullDevice, versionOutput) != 0)
        FAIL("seal not found: install seal 0.8.x at >= 0.8.1 or point LUWU_SEAL at it, or set LUWU_SKIP_CLASSES_FUZZ=1 to skip the classes fuzzer");

    while (!versionOutput.empty() && isspace((unsigned char)versionOutput.back()))
        versionOutput.pop_back();

    int major = 0, minor = 0, patch = 0;
    // run.luau targets seal 0.8.x: 0.8.1 added ChildProcess:status, and 0.9.0 makes breaking changes to the std APIs it uses
    if (sscanf(versionOutput.c_str(), "%d.%d.%d", &major, &minor, &patch) != 3 || std::make_tuple(major, minor, patch) < std::make_tuple(0, 8, 1) ||
        std::make_tuple(major, minor, patch) >= std::make_tuple(0, 9, 0))
        FAIL("seal " << versionOutput << " isn't supported: the classes fuzzer needs seal 0.8.x at >= 0.8.1 (point LUWU_SEAL at one, or set "
                                         "LUWU_SKIP_CLASSES_FUZZ=1 to skip it)");

    const char* countEnv = std::getenv("LUWU_CLASSES_FUZZ_COUNT");
    const char* startEnv = std::getenv("LUWU_CLASSES_FUZZ_START");
    std::string count = countEnv && *countEnv ? countEnv : "300";
    std::string start = startEnv && *startEnv ? startEnv : "1";
    unsigned jobs = std::max(1u, std::thread::hardware_concurrency());

    const char* tmp = std::getenv(tempEnv);
    std::string work = std::string(tmp && *tmp ? tmp : "/tmp") + "/luwu_classes_fuzz_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());

    std::string command = "\"" + seal + "\" \"" LUWU_CLASSES_FUZZ_DIR "/run.luau\" --luau \"" + cli + "\" --start " + start + " --count " + count +
                          " --jobs " + std::to_string(jobs) + " --work \"" + work + "\"";

    // the CLI asserts when asked for native code on a platform without it (e.g. 32-bit Windows)
    if (!luau_codegen_supported())
        command += " --no-codegen";

    command += " 2>&1";

    std::string output;
    int exitCode = runCommand(command, output);

    INFO(command);
    INFO(output);
    CHECK(exitCode == 0);
#endif
}

TEST_CASE("ClassesNativeNamecallLearnsMemberSlot")
{
    // Native TRY_OBJECT_NAMECALL_ADDR reads the member offset cached in NAMECALL's operand C, and the only
    // thing that writes it under native code is the fallback it misses into (executeNAMECALL). If that
    // stops patching, method calls on objects still work but resolve the name through the fallback on
    // every call -- a ~5ns-per-call slowdown no behavioral test can see. So check the patch itself.
    if (!luau_codegen_supported())
        return;

    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);
    luau_codegen_create(L);

    // `drive` takes its receiver untyped, as a method call on an object from another module does
    const char* source = R"(
class Counter
    public a: number
    public b: number

    public function first(self): number
        return self.a
    end

    public function second(self): number
        return self.b
    end
end

function drive(o)
    local sum = 0
    for _ = 1, 100 do
        sum += o:second()
    end
    return sum
end

counter = Counter { a = 1, b = 2 }
)";

    luwu_CompileOptions compileOptions = {};
    compileOptions.optimizationLevel = 2;
    size_t bytecodeSize = 0;
    char* bytecode = luwu_compile(source, strlen(source), &compileOptions, &bytecodeSize);
    int loadResult = luau_load(L, "=ClassesNativeNamecallLearnsMemberSlot", bytecode, bytecodeSize, 0);
    free(bytecode);
    REQUIRE(loadResult == 0);

    Luau::CodeGen::CompilationResult nativeResult = Luau::CodeGen::compile(L, -1, defaultCodegenOptions());
    REQUIRE(nativeResult.result == Luau::CodeGen::CodeGenCompilationResult::Success);
    REQUIRE(lua_pcall(L, 0, 0, 0) == LUA_OK);

    lua_getglobal(L, "drive");
    Proto* proto = static_cast<const Closure*>(lua_topointer(L, -1))->l.p;
    REQUIRE(proto->execdata != nullptr);

    lua_getglobal(L, "counter");
    const Class* counterClass = static_cast<const Object*>(lua_topointer(L, -1))->lclass;
    REQUIRE(lua_pcall(L, 1, 1, 0) == LUA_OK);
    CHECK(lua_tonumber(L, -1) == 200);

    int namecalls = 0;

    for (int pc = 0; pc < proto->sizecode; pc++)
    {
        if (LUAU_INSN_OP(proto->code[pc]) != LOP_NAMECALL)
            continue;

        namecalls++;
        uint8_t slot = LUAU_INSN_C(proto->code[pc]);
        REQUIRE(slot < counterClass->membercount);
        CHECK(strcmp(getstr(counterClass->members[slot].name), "second") == 0);
    }

    CHECK(namecalls == 1);
}

// Luwu Traits (rfcs/classes/traits.md): a class's copy of a default from a trait in the same file is compiled with the
// module, so native code compiles it too. A copy the VM makes when the class implements the trait never would be, which
// no behavioral test can see, so check the copy's proto itself.
TEST_CASE("TraitsSameFileDefaultsCompileNatively")
{
    if (!luau_codegen_supported())
        return;

    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
    };

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);
    luau_codegen_create(L);

    const char* source = R"(
trait Summing
    expect public items: { number }
    public function sum(self): number
        local total = 0
        for _, v in self.items do
            total += v
        end
        return total
    end
end

class Bag(items: { number }) implements Summing
    public items
end

bag = Bag({ 1, 2, 3 })
traitSum = Summing.sum
bagSum = Bag.sum
)";

    luwu_CompileOptions compileOptions = {};
    compileOptions.optimizationLevel = 2;
    size_t bytecodeSize = 0;
    char* bytecode = luwu_compile(source, strlen(source), &compileOptions, &bytecodeSize);
    int loadResult = luau_load(L, "=TraitsSameFileDefaultsCompileNatively", bytecode, bytecodeSize, 0);
    free(bytecode);
    REQUIRE(loadResult == 0);

    Luau::CodeGen::CompilationResult nativeResult = Luau::CodeGen::compile(L, -1, defaultCodegenOptions());
    REQUIRE(nativeResult.result == Luau::CodeGen::CodeGenCompilationResult::Success);
    REQUIRE(lua_pcall(L, 0, 0, 0) == LUA_OK);

    lua_getglobal(L, "bagSum");
    const Closure* copy = static_cast<const Closure*>(lua_topointer(L, -1));
    REQUIRE(copy);
    REQUIRE(!copy->isC);
    CHECK(copy->l.p->execdata != nullptr);

    lua_getglobal(L, "bag");
    CHECK(copy->l.p->ownerclass == static_cast<const Object*>(lua_topointer(L, -1))->lclass);

    // a method read through its trait is the trait's dispatcher, a C function
    lua_getglobal(L, "traitSum");
    CHECK(lua_iscfunction(L, -1));

    lua_getglobal(L, "bagSum");
    lua_getglobal(L, "bag");
    REQUIRE(lua_pcall(L, 1, 1, 0) == LUA_OK);
    CHECK(lua_tonumber(L, -1) == 6);
}

// Luwu Traits (rfcs/classes/traits.md): a class implementing a trait from another chunk gets copies the VM makes at
// runtime, after native code compiled the trait's chunk. Each copy runs the native code of the function it copies,
// nested functions included, without compiling its own (lua_ExecutionCallbacks::functioncopied). A copy of an
// interpreted function stays interpreted. Invisible to any behavioral test, so check the copies' protos.
TEST_CASE("TraitsCopiedFromAnotherChunkShareNativeCode")
{
    if (!luau_codegen_supported())
        return;

    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
    };

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);
    luau_codegen_create(L);

    auto run = [&](const char* name, const char* source, bool native)
    {
        luwu_CompileOptions compileOptions = {};
        compileOptions.optimizationLevel = 2;
        size_t bytecodeSize = 0;
        char* bytecode = luwu_compile(source, strlen(source), &compileOptions, &bytecodeSize);
        int loadResult = luau_load(L, name, bytecode, bytecodeSize, 0);
        free(bytecode);
        REQUIRE(loadResult == 0);

        if (native)
        {
            Luau::CodeGen::CompilationResult nativeResult = Luau::CodeGen::compile(L, -1, defaultCodegenOptions());
            REQUIRE(nativeResult.result == Luau::CodeGen::CodeGenCompilationResult::Success);
        }

        REQUIRE(lua_pcall(L, 0, 0, 0) == LUA_OK);
    };

    run("=nativeTrait", R"(
trait Summing
    expect public items: { number }
    public function sum(self): number
        local total = 0
        for _, v in self.items do
            total += v
        end
        return total
    end
    public function summer(self): () -> number
        return function()
            local total = 0
            for _, v in self.items do
                total += v
            end
            return total
        end
    end
end
NativeSumming = Summing
)",
        /* native */ true);

    run("=interpretedTrait", R"(
trait Counting
    expect public items: { number }
    public function count(self): number
        return #self.items
    end
end
InterpretedCounting = Counting
)",
        /* native */ false);

    // the class's chunk stays interpreted: only the hook can give its copies native code
    run("=classes", R"(
class Bag(items: { number }) implements NativeSumming, InterpretedCounting
    public items
end
bag = Bag({ 1, 2, 3 })
bagSum = Bag.sum
bagSummer = Bag.summer
bagCount = Bag.count
traitSum = NativeSumming.sum
traitSummer = NativeSumming.summer
)",
        /* native */ false);

    // `Trait.method` reads as a dispatcher whose third upvalue is the trait's own closure, the one classes copy
    auto traitOwnFunction = [&](const char* global) -> const Closure*
    {
        lua_getglobal(L, global);
        REQUIRE(lua_iscfunction(L, -1));
        REQUIRE(lua_getupvalue(L, -1, 3));
        const Closure* own = static_cast<const Closure*>(lua_topointer(L, -1));
        lua_pop(L, 2);
        REQUIRE(own);
        REQUIRE(!own->isC);
        return own;
    };

    lua_getglobal(L, "bagSum");
    const Closure* sum = static_cast<const Closure*>(lua_topointer(L, -1));
    REQUIRE(sum);
    REQUIRE(!sum->isC);
    CHECK(sum->l.p->execdata != nullptr);
    CHECK(sum->l.p->execdata == traitOwnFunction("traitSum")->l.p->execdata);

    lua_getglobal(L, "bagSummer");
    const Closure* summer = static_cast<const Closure*>(lua_topointer(L, -1));
    REQUIRE(summer);
    REQUIRE(!summer->isC);
    REQUIRE(summer->l.p->sizep == 1);
    const Closure* ownSummer = traitOwnFunction("traitSummer");
    REQUIRE(ownSummer->l.p->sizep == 1);
    CHECK(summer->l.p->p[0] != ownSummer->l.p->p[0]);
    CHECK(summer->l.p->p[0]->execdata != nullptr);
    CHECK(summer->l.p->p[0]->execdata == ownSummer->l.p->p[0]->execdata);

    lua_getglobal(L, "bagCount");
    const Closure* count = static_cast<const Closure*>(lua_topointer(L, -1));
    REQUIRE(count);
    REQUIRE(!count->isC);
    CHECK(count->l.p->execdata == nullptr);

    lua_getglobal(L, "bagSum");
    lua_getglobal(L, "bag");
    REQUIRE(lua_pcall(L, 1, 1, 0) == LUA_OK);
    CHECK(lua_tonumber(L, -1) == 6);
    lua_pop(L, 1);

    // the closure the shared native code creates is over the copy's nested proto, and runs natively too
    lua_getglobal(L, "bagSummer");
    lua_getglobal(L, "bag");
    REQUIRE(lua_pcall(L, 1, 1, 0) == LUA_OK);
    const Closure* created = static_cast<const Closure*>(lua_topointer(L, -1));
    REQUIRE(created);
    CHECK(created->l.p == summer->l.p->p[0]);
    REQUIRE(lua_pcall(L, 0, 1, 0) == LUA_OK);
    CHECK(lua_tonumber(L, -1) == 6);
}

TEST_CASE("ExportedClasses")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuauExportValueSyntax, true},
        {FFlag::LuwuExportedClassIsNilWorkaround, true},
    };

    runConformance("exportclasses.luwu");
}

[[nodiscard]] static std::string makeHugeFunctionSource()
{
    std::string source;

    // add non-executed block that requires JUMPKX and generates a lot of constants that take available short (15-bit) constant space
    source += "if ... then\n";
    source += "local _ = {\n";

    for (int i = 0; i < 40000; ++i)
    {
        source += "0.";
        source += std::to_string(i);
        source += ",";
    }

    source += "}\n";
    source += "end\n";

    // use failed fast-calls with imports and constants to exercise all of the more complex fallback sequences
    source += "return bit32.lshift('84', -1)";

    return source;
}

TEST_CASE("HugeFunction")
{
    std::string source = makeHugeFunctionSource();

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    if (codegen && luau_codegen_supported())
        luau_codegen_create(L);

    luaL_openlibs(L);
    luaL_sandbox(L);
    luaL_sandboxthread(L);

    size_t bytecodeSize = 0;
    char* bytecode = luwu_compile(source.data(), source.size(), nullptr, &bytecodeSize);
    int result = luau_load(L, "=HugeFunction", bytecode, bytecodeSize, 0);
    free(bytecode);

    REQUIRE(result == 0);

    if (codegen && luau_codegen_supported())
    {
        Luau::CodeGen::CompilationOptions nativeOptions{Luau::CodeGen::CodeGen_ColdFunctions};
        Luau::CodeGen::compile(L, -1, nativeOptions);
    }

    int status = lua_resume(L, nullptr, 0);
    REQUIRE(status == 0);

    CHECK(lua_tonumber(L, -1) == 42);
}

TEST_CASE("HugeFunctionLoadFailure")
{
    // This test case verifies that if an out-of-memory error occurs inside of
    // luau_load, we are not left with any GC objects in inconsistent states
    // that would cause issues during garbage collection.
    //
    // We create a script with a huge function in it, then pass this to
    // luau_load.  This should require two "large" allocations:  One for the
    // code array and one for the constants array (k).  We run this test twice
    // and fail each of these two allocations.
    std::string source = makeHugeFunctionSource();

    static const size_t expectedTotalLargeAllocations = 2;

    static size_t largeAllocationToFail = 0;
    static size_t largeAllocationCount = 0;

    const auto testAllocate = [](void* ud, void* ptr, size_t osize, size_t nsize) -> void*
    {
        if (nsize == 0)
        {
            free(ptr);
            return nullptr;
        }
        else if (nsize > 32768)
        {
            if (largeAllocationCount == largeAllocationToFail)
                return nullptr;

            ++largeAllocationCount;
            return realloc(ptr, nsize);
        }
        else
        {
            return realloc(ptr, nsize);
        }
    };

    size_t bytecodeSize = 0;
    char* const bytecode = luwu_compile(source.data(), source.size(), nullptr, &bytecodeSize);

    for (largeAllocationToFail = 0; largeAllocationToFail != expectedTotalLargeAllocations; ++largeAllocationToFail)
    {
        largeAllocationCount = 0;

        StateRef globalState(lua_newstate(testAllocate, nullptr), lua_close);
        lua_State* L = globalState.get();

        luaL_openlibs(L);
        luaL_sandbox(L);
        luaL_sandboxthread(L);

        int status = luau_load(L, "=HugeFunction", bytecode, bytecodeSize, 0);
        REQUIRE(status == 1);

        const char* error = lua_tostring(L, -1);
        CHECK(strcmp(error, "not enough memory") == 0);

        lua_gc(L, LUA_GCCOLLECT, 0);
    }

    free(bytecode);

    REQUIRE_EQ(largeAllocationToFail, expectedTotalLargeAllocations);
}

TEST_CASE("HugeConstantTable")
{
    std::string source = "function foo(...)\n";

    source += "    local args = ...\n";
    source += "    local t = args and {\n";

    for (int i = 0; i < 400; i++)
    {
        for (int k = 0; k < 100; k++)
        {
            source += "call(";
            source += std::to_string(i * 100 + k);
            source += ".125), ";
        }

        source += "\n        ";
    }

    source += "    }\n";
    source += "    return { a = 1, b = 2, c = 3 }\n";
    source += "end\n";
    source += "return foo().a + foo().b\n";

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    if (codegen && luau_codegen_supported())
        luau_codegen_create(L);

    luaL_openlibs(L);
    luaL_sandbox(L);
    luaL_sandboxthread(L);

    size_t bytecodeSize = 0;
    char* bytecode = luwu_compile(source.data(), source.size(), nullptr, &bytecodeSize);
    int result = luau_load(L, "=HugeConstantTable", bytecode, bytecodeSize, 0);
    free(bytecode);

    REQUIRE(result == 0);

    if (codegen && luau_codegen_supported())
    {
        Luau::CodeGen::CompilationOptions nativeOptions{Luau::CodeGen::CodeGen_ColdFunctions};
        Luau::CodeGen::compile(L, -1, nativeOptions);
    }

    int status = lua_resume(L, nullptr, 0);
    REQUIRE(status == 0);

    CHECK(lua_tonumber(L, -1) == 3);
}

TEST_CASE("LargeNestedClosure")
{
    const int kCount = 2048;
    std::string source;

    source += "local function test()\n";
    source += "local x = 0\n";

    for (int i = 0; i < kCount; ++i)
    {
        std::string n = std::to_string(i + 1);
        source += "    function f" + n + "() x = x + 1; return " + n + " end\n";
    }

    source += "    return f" + std::to_string(kCount) + "\n";
    source += "end\n";
    source += "return test()()\n";

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    if (codegen && luau_codegen_supported())
        luau_codegen_create(L);

    luaL_openlibs(L);
    luaL_sandbox(L);
    luaL_sandboxthread(L);

    size_t bytecodeSize = 0;
    char* bytecode = luwu_compile(source.data(), source.size(), nullptr, &bytecodeSize);
    int result = luau_load(L, "=LargeNestedClosure", bytecode, bytecodeSize, 0);
    free(bytecode);

    REQUIRE(result == 0);

    if (codegen && luau_codegen_supported())
    {
        Luau::CodeGen::CompilationOptions nativeOptions{Luau::CodeGen::CodeGen_ColdFunctions};
        Luau::CodeGen::compile(L, -1, nativeOptions);
    }

    int status = lua_resume(L, nullptr, 0);
    REQUIRE(status == 0);

    CHECK(lua_tonumber(L, -1) == kCount);
}

TEST_CASE("IrInstructionLimit")
{
    if (!codegen || !luau_codegen_supported())
        return;

    ScopedFastInt codegenHeuristicsInstructionLimit{FInt::CodegenHeuristicsInstructionLimit, 50'000};

    std::string source;

    // Generate a hundred fat functions
    for (int fn = 0; fn < 100; fn++)
    {
        source += "local function fn" + std::to_string(fn) + "(...)\n";
        source += "if ... then\n";
        source += "local p1, p2 = ...\n";
        source += "local _ = {\n";

        for (int i = 0; i < 100; ++i)
        {
            source += "p1*0." + std::to_string(i) + ",";
            source += "p2+0." + std::to_string(i) + ",";
        }

        source += "}\n";
        source += "return _\n";
        source += "end\n";
        source += "end\n";
    }

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    luau_codegen_create(L);

    luaL_openlibs(L);
    luaL_sandbox(L);
    luaL_sandboxthread(L);

    size_t bytecodeSize = 0;
    char* bytecode = luwu_compile(source.data(), source.size(), nullptr, &bytecodeSize);
    int result = luau_load(L, "=HugeFunction", bytecode, bytecodeSize, 0);
    free(bytecode);

    REQUIRE(result == 0);

    Luau::CodeGen::CompilationOptions nativeOptions{Luau::CodeGen::CodeGen_ColdFunctions};
    Luau::CodeGen::CompilationStats nativeStats = {};
    Luau::CodeGen::CompilationResult nativeResult = Luau::CodeGen::compile(L, -1, nativeOptions, &nativeStats);

    // Limit is not hit immediately, so with some functions compiled it should be a success
    CHECK(nativeResult.result == Luau::CodeGen::CodeGenCompilationResult::Success);

    // But it has some failed functions
    CHECK(nativeResult.hasErrors());
    REQUIRE(!nativeResult.protoFailures.empty());

    CHECK(nativeResult.protoFailures.front().result == Luau::CodeGen::CodeGenCompilationResult::CodeGenOverflowInstructionLimit);
    CHECK(nativeResult.protoFailures.front().line != -1);
    CHECK(nativeResult.protoFailures.front().debugname != "");

    // We should be able to compile at least one of our functions
    CHECK(nativeStats.functionsCompiled > 0);

    // But because of the limit, not all of them (101 because there's an extra global function)
    CHECK(nativeStats.functionsCompiled < 101);
}

TEST_CASE("BytecodeDistributionPerFunctionTest")
{
    const char* source = R"(
local function first(n, p)
  local t = {}
  for i=1,p do t[i] = i*10 end

  local function inner(_,n)
    if n > 0 then
      n = n-1
      return n, unpack(t)
    end
  end
  return inner, nil, n
end

local function second(x)
 return x[1]
end
)";

    auto totalCount = [](const Luau::CodeGen::FunctionBytecodeSummary& summary)
    {
        unsigned total = 0;
        for (unsigned c : summary.getCounts(0))
            total += c;
        return total;
    };

    std::vector<Luau::CodeGen::FunctionBytecodeSummary> summaries(analyzeFile(source, 0, 1));

    CHECK_EQ(summaries[0].getName(), "inner");
    CHECK_EQ(summaries[0].getLine(), 6);
    CHECK_EQ(summaries[0].getCount(0, LOP_LOADN), 1);
    CHECK_EQ(summaries[0].getCount(0, LOP_MOVE), 1);
    CHECK_EQ(summaries[0].getCount(0, LOP_GETUPVAL), 1);
    CHECK_EQ(summaries[0].getCount(0, LOP_GETIMPORT), 1);
    CHECK_EQ(summaries[0].getCount(0, LOP_CALL), 1);
    CHECK_EQ(summaries[0].getCount(0, LOP_RETURN), 2);
    CHECK_EQ(summaries[0].getCount(0, LOP_JUMPIFNOTLT), 1);
    CHECK_EQ(summaries[0].getCount(0, LOP_SUBK), 1);
    CHECK_EQ(summaries[0].getCount(0, LOP_FASTCALL1), 1);
    CHECK_EQ(totalCount(summaries[0]), 10u);

    CHECK_EQ(summaries[1].getName(), "first");
    CHECK_EQ(summaries[1].getLine(), 2);
    CHECK_EQ(summaries[1].getCount(0, LOP_LOADNIL), 1);
    CHECK_EQ(summaries[1].getCount(0, LOP_LOADN), 2);
    CHECK_EQ(summaries[1].getCount(0, LOP_MOVE), 3);
    CHECK_EQ(summaries[1].getCount(0, LOP_SETTABLE), 1);
    CHECK_EQ(summaries[1].getCount(0, LOP_NEWCLOSURE), 1);
    CHECK_EQ(summaries[1].getCount(0, LOP_RETURN), 1);
    CHECK_EQ(summaries[1].getCount(0, LOP_MULK), 1);
    CHECK_EQ(summaries[1].getCount(0, LOP_NEWTABLE), 1);
    CHECK_EQ(summaries[1].getCount(0, LOP_FORNPREP), 1);
    CHECK_EQ(summaries[1].getCount(0, LOP_FORNLOOP), 1);
    CHECK_EQ(summaries[1].getCount(0, LOP_CAPTURE), 1);
    CHECK_EQ(totalCount(summaries[1]), 14u);

    CHECK_EQ(summaries[2].getName(), "second");
    CHECK_EQ(summaries[2].getLine(), 15);
    CHECK_EQ(summaries[2].getCount(0, LOP_GETTABLEN), 1);
    CHECK_EQ(summaries[2].getCount(0, LOP_RETURN), 1);
    CHECK_EQ(totalCount(summaries[2]), 2u);

    CHECK_EQ(summaries[3].getName(), "");
    CHECK_EQ(summaries[3].getLine(), 1);
    CHECK_EQ(summaries[3].getCount(0, LOP_RETURN), 1);
    CHECK_EQ(summaries[3].getCount(0, LOP_DUPCLOSURE), 2);
    CHECK_EQ(summaries[3].getCount(0, LOP_PREPVARARGS), 1);
    CHECK_EQ(totalCount(summaries[3]), 4u);
}

TEST_CASE("NativeAttribute")
{
    if (!codegen || !luau_codegen_supported())
        return;

    std::string source = R"R(
        @native
        local function sum(x, y)
            local function sumHelper(z)
                return (x+y+z)
            end
            return sumHelper
        end

        local function sub(x, y)
            @native
            local function subHelper(z)
                return (x+y-z)
            end
            return subHelper
        end)R";

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    luau_codegen_create(L);

    luaL_openlibs(L);
    luaL_sandbox(L);
    luaL_sandboxthread(L);

    size_t bytecodeSize = 0;
    char* bytecode = luwu_compile(source.data(), source.size(), nullptr, &bytecodeSize);
    int result = luau_load(L, "=Code", bytecode, bytecodeSize, 0);
    free(bytecode);

    REQUIRE(result == 0);

    Luau::CodeGen::CompilationOptions nativeOptions{Luau::CodeGen::CodeGen_ColdFunctions};
    Luau::CodeGen::CompilationStats nativeStats = {};
    Luau::CodeGen::CompilationResult nativeResult = Luau::CodeGen::compile(L, -1, nativeOptions, &nativeStats);

    CHECK(nativeResult.result == Luau::CodeGen::CodeGenCompilationResult::Success);

    CHECK(!nativeResult.hasErrors());
    REQUIRE(nativeResult.protoFailures.empty());

    // We should be able to compile at least one of our functions
    CHECK_EQ(nativeStats.functionsCompiled, 2);
}

// Without nopPadding, two compilations of the same source must
// produce identical native code (output is fully deterministic).
// This test will be extended to all flags that control codegen randomization.
TEST_CASE("CodegenNopPaddingDeterministicOff")
{
    if (!codegen || !luau_codegen_supported())
        return;

    const char* source = R"(
        local function add(a, b) return a + b end
        return add(1, 2)
    )";

    auto compile = [&]() -> size_t
    {
        StateRef globalState(luaL_newstate(), lua_close);
        lua_State* L = globalState.get();
        luau_codegen_create(L);

        size_t bytecodeSize = 0;
        char* bytecode = luwu_compile(source, strlen(source), nullptr, &bytecodeSize);
        int result = luau_load(L, "=test", bytecode, bytecodeSize, 0);
        free(bytecode);
        REQUIRE(result == 0);

        Luau::CodeGen::CompilationStats stats = {};
        Luau::CodeGen::compile(L, -1, Luau::CodeGen::CompilationOptions{}, &stats);
        return stats.nativeCodeSizeBytes;
    };

    CHECK(compile() == compile());
}

// With LuauCodegenNopPadding enabled, the native code size must be >= the size
// produced without it (NOP sleds only ever add bytes, never remove them).
TEST_CASE("CodegenRandomizeCodeSizeNonDecreasing")
{
    if (!codegen || !luau_codegen_supported())
        return;

    // Multiple branches give the NOP padding more opportunities to fire.
    const char* source = R"(
        local function classify(x)
            if x > 0 then
                return "positive"
            elseif x < 0 then
                return "negative"
            else
                return "zero"
            end
        end
        return classify(1)
    )";

    auto compile = [&](bool nopPadding) -> size_t
    {
        StateRef globalState(luaL_newstate(), lua_close);
        lua_State* L = globalState.get();
        luau_codegen_create(L);

        size_t bytecodeSize = 0;
        char* bytecode = luwu_compile(source, strlen(source), nullptr, &bytecodeSize);
        int result = luau_load(L, "=test", bytecode, bytecodeSize, 0);
        free(bytecode);
        REQUIRE(result == 0);

        Luau::CodeGen::CompilationOptions options{};
        options.nopPadding = nopPadding;
        Luau::CodeGen::CompilationStats stats = {};
        Luau::CodeGen::compile(L, -1, options, &stats);
        return stats.nativeCodeSizeBytes;
    };

    CHECK(compile(true) >= compile(false));
}

// Code compiled with LuauCodegenNopPadding must still execute correctly.
// This test will be extended to all flags that control codegen randomization.
TEST_CASE("CodegenRandomizeFunctionalCorrectness")
{
    if (!codegen || !luau_codegen_supported())
        return;

    const char* source = R"(
        local function add(a, b) return a + b end
        return add(10, 32)
    )";

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luau_codegen_create(L);
    luaL_openlibs(L);
    luaL_sandbox(L);
    luaL_sandboxthread(L);

    size_t bytecodeSize = 0;
    char* bytecode = luwu_compile(source, strlen(source), nullptr, &bytecodeSize);
    int loadResult = luau_load(L, "=test", bytecode, bytecodeSize, 0);
    free(bytecode);
    REQUIRE(loadResult == 0);

    Luau::CodeGen::CompilationOptions nopOptions{};
    nopOptions.nopPadding = true;
    Luau::CodeGen::compile(L, -1, nopOptions);

    int callResult = lua_pcall(L, 0, 1, 0);
    REQUIRE_MESSAGE(callResult == 0, lua_tostring(L, -1));

    CHECK(lua_tonumber(L, -1) == 42.0);
}

TEST_CASE("DefaultArguments")
{
    ScopedFastFlag sff{FFlag::LuwuDefaultArguments, true};

    runConformance("defaultarg.luwu");
}

TEST_CASE("Destructuring")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuDestructuring, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
    };

    runConformance("destructuring.luwu");
}

// Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md)
TEST_CASE("PositionalFields")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuDestructuring, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuNamelessFields, true},
        {FFlag::DebugLuwuClassesInFunctions, true},
    };

    runConformance("positional_fields.luwu");
}

// Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): `b.1 = value` on a bundle
// raises the error of `b[1] = value`
TEST_CASE("PositionalWritesToBundles")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    runConformance("positional_writes_to_bundles.luwu");
}

// Reading a class by position must work or raise after its statement ran out of memory building the position tables
TEST_CASE("PositionalFieldsOutOfMemory")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuDestructuring, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
    };

    struct Heap
    {
        // Growing allocations left before one fails, or -1 when none fail
        long allocationsleft = -1;
        bool failed = false;
    };

    lua_Alloc alloc = [](void* ud, void* ptr, size_t osize, size_t nsize) -> void*
    {
        Heap* heap = static_cast<Heap*>(ud);

        if (nsize == 0)
        {
            free(ptr);
            return nullptr;
        }

        if (nsize > osize && heap->allocationsleft >= 0)
        {
            if (heap->allocationsleft == 0)
            {
                heap->failed = true;
                return nullptr;
            }

            heap->allocationsleft--;
        }

        return realloc(ptr, nsize);
    };

    // 200 positions make each position table too large to share a page of the allocator
    std::string source = "function K_ref() return K end\ntrait T\n";
    for (int i = 1; i <= 200; i++)
        source += "    inherit(classes) position(" + std::to_string(i) + ") f" + std::to_string(i) + " = " + std::to_string(i) + "\n";
    source += "end\nclass K implements T\n    name = 'x'\nend\n";
    const std::string read = "local k = K_ref()\nreturn k.3\n";

    size_t sourcesize = 0;
    char* bytecode = luwu_compile(source.c_str(), source.size(), nullptr, &sourcesize);
    size_t readsize = 0;
    char* readbytecode = luwu_compile(read.c_str(), read.size(), nullptr, &readsize);

    for (long allocation = 0;; allocation++)
    {
        Heap heap;
        StateRef globalState(lua_newstate(alloc, &heap), lua_close);
        lua_State* L = globalState.get();
        luaL_openlibs(L);
        REQUIRE(luau_load(L, "=PositionalFieldsOutOfMemory", bytecode, sourcesize, 0) == 0);

        heap.allocationsleft = allocation;
        int status = lua_pcall(L, 0, 0, 0);
        heap.allocationsleft = -1;

        // the read either finds the position or raises, whichever step of the class statement failed
        REQUIRE(luau_load(L, "=read", readbytecode, readsize, 0) == 0);
        int readstatus = lua_pcall(L, 0, 1, 0);

        if (!heap.failed)
        {
            CHECK(status == LUA_OK);
            CHECK(readstatus == LUA_OK);
            break;
        }
    }

    free(bytecode);
    free(readbytecode);
}

// Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): C code reads a class's
// positions and its primary constructor's parameters by name, and they needn't agree
TEST_CASE("PositionsFromC")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuDestructuring, true},
        {FFlag::LuwuClasses, true},
        {FFlag::DebugLuwuBundles, true},
    };

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    const char* source = R"(
        class Point(public const x: number, private y: number)
            public label = "p"
        end
        class FileNotFound(public position(none) context, public position(2) reason)
            public position(1) path = context.value
        end
        class Plain
            public z = 1
        end
        return Point(1, 2), FileNotFound({ value = "/a" }, "gone"), Plain
    )";
    size_t bytecodeSize = 0;
    char* bytecode = luwu_compile(source, strlen(source), nullptr, &bytecodeSize);
    int loadResult = luau_load(L, "=PositionsFromC", bytecode, bytecodeSize, 0);
    free(bytecode);
    REQUIRE(loadResult == 0);
    REQUIRE(lua_pcall(L, 0, 3, 0) == LUA_OK);

    // a primary constructor gives its parameters their positions, even when the body's field comes first
    REQUIRE(lua_getpositionalcount(L, -3) == 2);
    REQUIRE(lua_getpositionalname(L, -3, 2) == 1);
    CHECK(std::string(lua_tostring(L, -1)) == "y");
    lua_pop(L, 1);
    CHECK(lua_getpositionalname(L, -3, 3) == 0);
    CHECK(lua_getpositionalname(L, -3, 0) == 0);
    // a private field is read from C too
    REQUIRE(lua_getposition(L, -3, 2) == LUA_TNUMBER);
    CHECK(lua_tonumber(L, -1) == 2);
    lua_pop(L, 1);
    CHECK(lua_getposition(L, -3, 3) == LUA_TNONE);

    // construction and positions differ
    REQUIRE(lua_getconstructorcount(L, -2) == 2);
    REQUIRE(lua_getconstructorname(L, -2, 1) == 1);
    CHECK(std::string(lua_tostring(L, -1)) == "context");
    lua_pop(L, 1);
    REQUIRE(lua_getpositionalname(L, -2, 1) == 1);
    CHECK(std::string(lua_tostring(L, -1)) == "path");
    lua_pop(L, 1);
    REQUIRE(lua_getposition(L, -2, 1) == LUA_TSTRING);
    CHECK(std::string(lua_tostring(L, -1)) == "/a");
    lua_pop(L, 1);
    CHECK(lua_getconstructorname(L, -2, 3) == 0);

    CHECK(lua_getpositionalcount(L, -1) == 0);
    CHECK(lua_getconstructorcount(L, -1) == -1);
    lua_pushnumber(L, 1);
    CHECK(lua_getpositionalcount(L, -1) == -1);
    CHECK(lua_getconstructorcount(L, -1) == -1);
    CHECK(lua_getposition(L, -1, 1) == LUA_TNONE);

    // a native class's fields take positions where their placement puts them
    const lua_ClassMember members[] = {
        {"x", LUA_CLASSMEMBER_FIELD | LUA_CLASSMEMBER_POSITIONAL, 2},
        {"y", LUA_CLASSMEMBER_FIELD | LUA_CLASSMEMBER_POSITIONAL, 1},
        {"kind", LUA_CLASSMEMBER_FIELD | LUA_CLASSMEMBER_STATIC | LUA_CLASSMEMBER_POSITIONAL, 1},
    };
    lua_newclass(L, "@test/positions", "Native", members, 3, 0);
    int native = lua_gettop(L);
    lua_pushliteral(L, "native");
    lua_setmemberdefault(L, native, "kind");
    lua_pushvalue(L, native);
    lua_newobject(L, -1);
    REQUIRE(lua_getpositionalcount(L, -1) == 2);
    REQUIRE(lua_getpositionalname(L, -1, 1) == 1);
    CHECK(std::string(lua_tostring(L, -1)) == "y");
    lua_pop(L, 2);
    REQUIRE(lua_getpositionalcount(L, native) == 1);
    REQUIRE(lua_getposition(L, native, 1) == LUA_TSTRING);
    CHECK(std::string(lua_tostring(L, -1)) == "native");
    lua_pop(L, 2);

    // a builtin class's layout is the VM's: a bundle's positions aren't read from C this way
    lua_pushnumber(L, 1);
    lua_pushnumber(L, 2);
    lua_packbundle(L, 2);
    lua_pushcfunction(
        L,
        [](lua_State* L)
        {
            lua_pushnumber(L, lua_getpositionalcount(L, 1));
            return 1;
        },
        "positionalCount"
    );
    lua_insert(L, -2);
    REQUIRE(lua_pcall(L, 1, 1, 0) != LUA_OK);
    CHECK(strstr(lua_tostring(L, -1), "is a builtin class") != nullptr);
}

TEST_CASE("CollectionsUnfolding")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
    };

    runConformance("collections_unfolding.luwu");
}

TEST_CASE("IfLocal")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::LuwuNonePrimitive, true},
    };

    runConformance("if_local.luwu");
}

// Luwu If Local (rfcs/control-flow/if-local.md): `when` chains on `for` and `while`, and destructured `for` bindings
TEST_CASE("LoopWhenChains")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::LuwuTableComprehensions, true},
        {FFlag::LuwuDoExpr, true},
    };

    runConformance("loop_when.luwu");
}

TEST_CASE("DoExpressions")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDefaultArguments, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuClasses, true},
    };

    // the class proofs that a `do` expression can end (V202) only run when the compiler optimizes
    luwu_CompileOptions copts = defaultOptions();
    SUBCASE("O0")
    {
        copts.optimizationLevel = 0;
    }
    SUBCASE("O1")
    {
        copts.optimizationLevel = 1;
    }
    SUBCASE("O2")
    {
        copts.optimizationLevel = 2;
    }

    runConformance("do_expr.luwu", nullptr, nullptr, nullptr, &copts);
}

TEST_CASE("TableComprehensions")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuTableComprehensions, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuIfLocal, true},
    };

    runConformance("table_comprehensions.luwu");

    // only -O2 folds a comprehension into constants
    luwu_CompileOptions copts = defaultOptions();
    copts.optimizationLevel = 2;
    runConformance("table_comprehensions.luwu", nullptr, nullptr, nullptr, &copts);
}

// Luwu Tags (rfcs/tags.md): `is` patterns on tags
TEST_CASE("TagPatterns")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::LuwuDefaultArguments, true},
        {FFlag::DebugLuwuTags, true},
    };

    runConformance("tags_patterns.luwu");
}

TEST_CASE("MatchExpressions")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuBundles, true},
    };

    runConformance("match.luwu");
    runConformance("patterns_without_is.luwu");
    runConformance("table_patterns.luwu");

    luwu_CompileOptions copts = defaultOptions();
    copts.optimizationLevel = 2;
    runConformance("table_patterns.luwu", nullptr, nullptr, nullptr, &copts);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a pattern's field reads keep private access checked
// through inlining, which only -O2 does, and in constructor code
TEST_CASE("MatchPrivatePatterns")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDestructuring, true},
    };

    runConformance("match_private_patterns.luwu");

    luwu_CompileOptions copts = defaultOptions();
    copts.optimizationLevel = 2;
    runConformance("match_private_patterns.luwu", nullptr, nullptr, nullptr, &copts);
}

TEST_CASE("PushPopOperators")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuPoperators, true},
        {FFlag::LuwuClasses, true},
    };

    runConformance("push_pop.luwu");
}

TEST_CASE("TableFunctionFields")
{
    ScopedFastFlag tableFunctions{FFlag::LuwuTableFunctionFields, true};

    runConformance("table_function_fields.luwu");
}

TEST_CASE("DoExpressionsCursed")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuIfLocal, true},
    };

    runConformance("do_expr_cursed.luwu");
}

// Luwu Tags (rfcs/tags.md): bodyless tags that implement traits, as variants or with `implements`
TEST_CASE("TagVariants")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuTags, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    runConformance("tag_variants.luwu");
}

// Luwu Tags (rfcs/tags.md): `tag Meters(value: number) with ... end`
TEST_CASE("TagBodies")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuDefaultArguments, true},
        {FFlag::DebugLuwuTags, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    runConformance("tag_bodies.luwu");
}

// Luwu Tags (rfcs/tags.md): calls of trait functions on known tags, inlined
TEST_CASE("TagsInlining")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuTags, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    luwu_CompileOptions copts = defaultOptions();
    copts.optimizationLevel = 2;
    runConformance("tags_inlining.luwu", nullptr, nullptr, nullptr, &copts);
}

// Luwu Tags (rfcs/tags.md)
TEST_CASE("Tags")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuTags, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuIntegers, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    runConformance("tags.luwu");
}

// Luwu Tags (rfcs/tags.md): `validate_gc` checks the heap, which includes every live tag's declaration
TEST_CASE("TagsGc")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuTags, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    auto setup = [](lua_State* L)
    {
        lua_pushcfunction(
            L,
            [](lua_State* L)
            {
                luaC_validate(L);
                return 0;
            },
            "validate_gc"
        );
        lua_setglobal(L, "validate_gc");
    };

    runConformance("tags_gc.luwu", setup);
}

TEST_CASE("FinalBindings")
{
    ScopedFastFlag finalBindings{FFlag::DebugLuwuFinalBindings, true};
    ScopedFastFlag classes{FFlag::LuwuClasses, true};
    ScopedFastFlag defaultArguments{FFlag::LuwuDefaultArguments, true};

    runConformance("final_bindings.luwu");
}

TEST_CASE("FinalClasses")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuFinalBindings, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuDefaultArguments, true},
        {FFlag::DebugLuwuTags, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::DebugLuwuClassesInFunctions, true},
    };

    runConformance("final_classes.luwu");
}

// load_module(source) compiles a module the way runConformance compiles the test
static int lua_load_module(lua_State* L)
{
    size_t size = 0;
    const char* source = luaL_checklstring(L, 1, &size);
    luwu_CompileOptions options = defaultOptions();

    size_t bytecodeSize = 0;
    char* bytecode = luwu_compile(source, size, &options, &bytecodeSize);
    int status = luau_load(L, "=module", bytecode, bytecodeSize, 0);
    free(bytecode);
    if (status != 0)
        lua_error(L);

    if (codegen && luau_codegen_supported())
        Luau::CodeGen::compile(L, -1, defaultCodegenOptions());
    return 1;
}

TEST_CASE("FinalDestructuring")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuFinalBindings, true},
        {FFlag::LuauExportValueSyntax, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
    };

    runConformance(
        "final_destructuring.luwu",
        [](lua_State* L)
        {
            lua_pushcfunction(L, lua_load_module, "load_module");
            lua_setglobal(L, "load_module");
        }
    );
}

TEST_CASE("FinalExports")
{
    ScopedFastFlag finalBindings{FFlag::DebugLuwuFinalBindings, true};
    ScopedFastFlag exportValues{FFlag::LuauExportValueSyntax, true};
    ScopedFastFlag classes{FFlag::LuwuClasses, true};
    ScopedFastFlag defaultArguments{FFlag::LuwuDefaultArguments, true};

    runConformance(
        "final_exports.luwu",
        [](lua_State* L)
        {
            lua_pushcfunction(L, lua_load_module, "load_module");
            lua_setglobal(L, "load_module");
        }
    );
}

// Luwu Tags (rfcs/tags.md): `.0` and positions on tags
TEST_CASE("TagPositions")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuTags, true},
    };

    runConformance("tags_positions.luwu");
}

TEST_CASE("None")
{
    ScopedFastFlag sff{FFlag::LuwuNonePrimitive, true};

    runConformance("none.luwu");
}

TEST_CASE("lua_findunuseduserdatatag")
{
    ScopedFastFlag directFieldGet{FFlag::LuauDirectFieldGet, true};

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    lua_createtable(L, 0, 0);
    lua_setuserdatametatable(L, 0);
    lua_setuserdatadtor(L, 1, [](lua_State*, void*){});
    lua_registeruserdatadirectfieldget(L, 2, "hina", [](lua_State*, void*, void*){});

    int available = lua_findunuseduserdatatag(L);
    CHECK_EQ(available, 3);

    // Consume all remaining public tags up to LUA_UTAG_RESERVED_START
    for (int tag = 3; tag < LUA_UTAG_RESERVED_START; tag++)
        lua_setuserdatadtor(L, tag, [](lua_State*, void*){});

    CHECK_EQ(lua_findunuseduserdatatag(L), -1);
}

TEST_CASE("lua_findlightuserdatatag")
{
    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    lua_setlightuserdataname(L, 0, "ferris");

    int available = lua_findunusedlightuserdatatag(L);
    CHECK_EQ(available, 1);

    // Consume all remaining public lightuserdata tags up to LUA_LUTAG_RESERVED_START
    for (int tag = 1; tag < LUA_LUTAG_RESERVED_START; tag++)
        lua_setlightuserdataname(L, tag, "reserved");

    CHECK_EQ(lua_findunusedlightuserdatatag(L), -1);
}

struct StateChangeTestState
{
    bool called = false;
    int status = -1;
    std::string topString;
};

static void test_statechange(lua_State* L, int status)
{
    auto state = (StateChangeTestState*)lua_callbacks(L)->userdata;
    state->called = true;
    state->status = status;
    int top = lua_gettop(L);
    if (top > 0 && lua_isstring(L, -1))
        state->topString = lua_tostring(L, -1);
    else
        state->topString = "";
}

TEST_CASE("UserThreadStateChange")
{
    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    StateChangeTestState cbState;
    lua_callbacks(L)->userdata = &cbState;

    const char* source = R"(
        coroutine.yield("yielded")
        error("errored")
    )";

    luaL_openlibs(L);
    lua_State* T = lua_newthread(L);
    lua_setthreadstatechangecb(T, test_statechange);

    size_t bytecodeSize = 0;
    char* bytecode = luwu_compile(source, strlen(source), nullptr, &bytecodeSize);
    REQUIRE(luau_load(T, "=test", bytecode, bytecodeSize, 0) == 0);
    free(bytecode);

    cbState.called = false;
    int resumeStatus = lua_resume(T, L, 0);
    REQUIRE(resumeStatus == LUA_YIELD);
    CHECK(cbState.called);
    CHECK(cbState.status == LUA_YIELD);
    CHECK(cbState.topString == "yielded");

    cbState.called = false;
    resumeStatus = lua_resume(T, L, 0);
    REQUIRE(resumeStatus == LUA_ERRRUN);
    CHECK(cbState.called);
    CHECK(cbState.status == LUA_ERRRUN);
    CHECK(cbState.topString.find("errored") != std::string::npos);

    // Test a normal return
    const char* source2 = R"(
        return "success"
    )";
    lua_State* T2 = lua_newthread(L);
    lua_setthreadstatechangecb(T2, test_statechange);
    char* bytecode2 = luwu_compile(source2, strlen(source2), nullptr, &bytecodeSize);
    REQUIRE(luau_load(T2, "=test2", bytecode2, bytecodeSize, 0) == 0);
    free(bytecode2);

    cbState.called = false;
    resumeStatus = lua_resume(T2, L, 0);
    REQUIRE(resumeStatus == LUA_OK);
    CHECK(cbState.called);
    CHECK(cbState.status == LUA_OK);
    CHECK(cbState.topString == "success");

    cbState.called = false;
    lua_resetthread(T2);
    CHECK(cbState.called);
    CHECK(cbState.status == LUA_OK);
    CHECK(cbState.topString == "");
}

// Luwu bytecode versioning: rewrites a Luwu blob's header as legacy Luau bytecode version 12, whose layout Luwu bytecode shares
static std::string asLegacyBytecode(std::string bytecode)
{
    REQUIRE(bytecode.size() > LWBC_HEADER_SIZE);
    REQUIRE(uint8_t(bytecode[0]) == LWBC_MAGIC);
    return char(LBC_VERSION_MAX) + bytecode.substr(2);
}

// Returns the load error for `bytecode`, or an empty string when it loads
static std::string getLoadError(const std::string& bytecode)
{
    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    if (luau_load(L, "=bytecode", bytecode.data(), bytecode.size(), 0) == 0)
        return "";

    const char* error = lua_tostring(L, -1);
    return error ? error : "(no message)";
}

static bool contains(const std::string& haystack, const std::string& needle)
{
    return haystack.find(needle) != std::string::npos;
}

TEST_CASE("LuwuBytecodeHeader")
{
    {
        // a WIP feature's flag switches the version to LWBC_VERSION_WIP
        ScopedFastFlag luwuClassesOff{FFlag::LuwuClasses, false};
        ScopedFastFlag destructuringOff{FFlag::LuwuDestructuring, false};
        ScopedFastFlag comprehensionsOff{FFlag::LuwuTableComprehensions, false};
        ScopedFastFlag formatFastcallOff{FFlag::LuwuStringFormatFastcall, false};
        std::string bytecode = Luau::compile("return 1");
        REQUIRE(bytecode.size() > LWBC_HEADER_SIZE);
        CHECK(uint8_t(bytecode[0]) == LWBC_MAGIC);
        CHECK(uint8_t(bytecode[1]) == LWBC_VERSION_TARGET);
        CHECK(getLoadError(bytecode) == "");

        // -O2 code is WIP bytecode because it lists the calls the compiler inlined
        Luau::CompileOptions options;
        options.optimizationLevel = 2;
        std::string optimized = Luau::compile("local function f() return 1 end return (f())", options);
        REQUIRE(optimized.size() > LWBC_HEADER_SIZE);
        CHECK(uint8_t(optimized[1]) == LWBC_VERSION_WIP);
        CHECK(getLoadError(optimized) == "");

        // Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): their opcodes are WIP bytecode too
        ScopedFastFlag comprehensions{FFlag::LuwuTableComprehensions, true};
        std::string withComprehensions = Luau::compile("return 1");
        REQUIRE(withComprehensions.size() > LWBC_HEADER_SIZE);
        CHECK(uint8_t(withComprehensions[1]) == LWBC_VERSION_WIP);
    }

    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    std::string wip = Luau::compile("return 1");
    REQUIRE(wip.size() > LWBC_HEADER_SIZE);
    CHECK(uint8_t(wip[1]) == LWBC_VERSION_WIP);
    CHECK(getLoadError(wip) == "");

    wip[1] = char(LWBC_VERSION_MAX + 1);
    CHECK(contains(getLoadError(wip), "Luwu bytecode version " + std::to_string(LWBC_VERSION_MAX + 1) + " is newer than this Luwu loads"));
}

TEST_CASE("LegacyBytecodeLoadsWithMluauAdditions")
{
    // The mluau-vendored Luau that preceded Luwu emitted LBF_BUFFER_ISFROZEN and LBC_TYPE_SYMNONE under legacy
    // version numbers, so legacy bytecode containing them keeps loading
    ScopedFastFlag isfrozen{FFlag::LuwuBufferIsFrozen, true};
    // legacy bytecode has no TAILCALL
    ScopedFastFlag noTailCalls{FFlag::DebugLuwuProperTailCalls, false};

    Luau::CompileOptions options;
    options.optimizationLevel = 1;
    options.typeInfoLevel = 1;

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
    Luau::compileOrThrow(bcb, "local function f(x: none, b: buffer) return buffer.isfrozen(b) end return f", options);

    // the blob really carries the builtin, or this proves nothing
    CHECK(contains(bcb.dumpEverything(), "FASTCALL1 " + std::to_string(LBF_BUFFER_ISFROZEN) + " "));
    CHECK(getLoadError(asLegacyBytecode(bcb.getBytecode())) == "");

    // the same function typed with a Luwu-only tag is refused, so the parameter's tag really is in the blob (`object`
    // only names the object type when classes are on)
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    std::string object = asLegacyBytecode(Luau::compile("local function f(x: object, b: buffer) return buffer.isfrozen(b) end return f", options));
    CHECK(contains(getLoadError(object), "uses type tag " + std::to_string(LBC_TYPE_OBJECT)));
}

TEST_CASE("LegacyBytecodeRefusesLuwuAdditions")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    Luau::CompileOptions options;
    options.optimizationLevel = 1;

    // a builtin past LBC_LEGACY_LAST_BUILTIN
    std::string builtin = asLegacyBytecode(Luau::compile("local a, b = ... return class.isinstance(a, b)", options));
    CHECK(contains(getLoadError(builtin), "uses builtin function id " + std::to_string(LBF_CLASS_ISINSTANCE)));

    // an opcode past LBC_LEGACY_LAST_OPCODE
    std::string opcode = asLegacyBytecode(Luau::compile("class A x: number = 1 end local a = A() return a", options));
    CHECK(contains(getLoadError(opcode), "uses opcode"));

    // a class shape, whatever its layout. A compiled class also has a constructor using NEWOBJECT, which the loader
    // refuses first, so this chunk holds the shape and nothing else.
    Luau::BytecodeBuilder bcb;
    uint32_t main = bcb.beginFunction(0, /* isvararg= */ true);
    Luau::BytecodeBuilder::ClassShape classShape;
    classShape.className = bcb.addConstantString(Luau::BytecodeBuilder::StringRef{"A", 1});
    REQUIRE(bcb.addClassShape(classShape) >= 0);
    bcb.emitABC(LOP_RETURN, 0, 1, 0);
    bcb.endFunction(1, 0);
    bcb.setMainFunction(main);
    bcb.finalize();

    std::string shape = asLegacyBytecode(bcb.getBytecode());
    CHECK(contains(getLoadError(shape), "contains classes"));
}

TEST_CASE("UpstreamOnlyBytecodeVersionsAreNamed")
{
    std::string bytecode = Luau::compile("return 1");
    REQUIRE(bytecode.size() > LWBC_HEADER_SIZE);

    bytecode[0] = char(13);
    CHECK(contains(getLoadError(bytecode), "Luau bytecode version 13 (double-precision vector constants) comes from a newer upstream Luau"));

    bytecode[0] = char(14);
    CHECK(contains(getLoadError(bytecode), "(FASTPCALL)"));

    bytecode[0] = char(100);
    CHECK(contains(getLoadError(bytecode), "(upstream Luau's work-in-progress classes)"));

    bytecode[0] = char(50);
    CHECK(contains(getLoadError(bytecode), "Luau bytecode version 50 comes from a newer upstream Luau"));

    bytecode[0] = char(2);
    CHECK(contains(getLoadError(bytecode), "bytecode version mismatch (expected [3..12] or Luwu bytecode, got 2)"));
}

TEST_CASE("ClassesNativeMemberSlotCacheSkipsWideOffsets")
{
    // Luwu Classes (rfcs/classes): the member slot cache is GETTABLEKS's 8-bit operand C. The native
    // fallback patches it for a member at offset 44, and leaves it alone for offset 300, which would
    // truncate to 44 and cache some other member.
    if (!luau_codegen_supported())
        return;

    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    constexpr int kMembers = 301; // f0 .. f300, each at the offset in its name

    std::string source = "class Wide\n";
    for (int i = 0; i < kMembers; i++)
        source += "    public f" + std::to_string(i) + ": number = " + std::to_string(i) + "\n";
    source += "end\n\n";
    // `o` is untyped, so each read takes the table guard's miss into the object path and its fallback
    source += "function near(o) return o.f44 end\n";
    source += "function far(o) return o.f300 end\n";
    source += "wide = Wide()\n";

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);
    luau_codegen_create(L);

    luwu_CompileOptions compileOptions = {};
    compileOptions.optimizationLevel = 2;
    size_t bytecodeSize = 0;
    char* bytecode = luwu_compile(source.data(), source.size(), &compileOptions, &bytecodeSize);
    int loadResult = luau_load(L, "=ClassesNativeMemberSlotCacheSkipsWideOffsets", bytecode, bytecodeSize, 0);
    free(bytecode);
    REQUIRE(loadResult == 0);

    Luau::CodeGen::CompilationResult nativeResult = Luau::CodeGen::compile(L, -1, defaultCodegenOptions());
    REQUIRE(nativeResult.result == Luau::CodeGen::CodeGenCompilationResult::Success);
    REQUIRE(lua_pcall(L, 0, 0, 0) == LUA_OK);

    auto getTableKsSlot = [](const Proto* proto) -> Instruction*
    {
        for (int pc = 0; pc < proto->sizecode; pc++)
        {
            if (LUAU_INSN_OP(proto->code[pc]) == LOP_GETTABLEKS)
                return &proto->code[pc];
        }
        return nullptr;
    };

    auto run = [&](const char* fn, double expected) -> Instruction*
    {
        lua_getglobal(L, fn);
        Proto* proto = static_cast<const Closure*>(lua_topointer(L, -1))->l.p;
        REQUIRE(proto->execdata != nullptr);

        Instruction* insn = getTableKsSlot(proto);
        REQUIRE(insn != nullptr);

        lua_getglobal(L, "wide");
        REQUIRE(lua_pcall(L, 1, 1, 0) == LUA_OK);
        CHECK(lua_tonumber(L, -1) == expected);
        lua_pop(L, 1);
        return insn;
    };

    lua_getglobal(L, "far");
    Instruction* farInsn = getTableKsSlot(static_cast<const Closure*>(lua_topointer(L, -1))->l.p);
    lua_pop(L, 1);
    REQUIRE(farInsn != nullptr);
    uint8_t farHint = LUAU_INSN_C(*farInsn);
    // the compiler's hint must not already be the truncated offset, or the test could not tell
    REQUIRE(farHint != uint8_t(300));

    Instruction* nearInsn = run("near", 44);
    CHECK(LUAU_INSN_C(*nearInsn) == 44);

    run("far", 300);
    CHECK(LUAU_INSN_C(*farInsn) == farHint);
}

TEST_CASE("ClassesInterpreterMemberSlotCacheSkipsWideOffsets")
{
    // Luwu Classes (rfcs/classes): the interpreter's side of ClassesNativeMemberSlotCacheSkipsWideOffsets.
    // GETTABLEKS and NAMECALL cache a member at offset 44 in operand C, and leave it alone for offsets 300
    // and 301, which would truncate and cache some other member.
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    constexpr int kMembers = 301; // f0 .. f300, each at the offset in its name; method `m` is at 301

    std::string source = "class Wide\n";
    for (int i = 0; i < kMembers; i++)
        source += "    public f" + std::to_string(i) + ": number = " + std::to_string(i) + "\n";
    source += "    public function m(self) return 301 end\n";
    source += "end\n\n";
    source += "function near(o) return o.f44 end\n";
    source += "function far(o) return o.f300 end\n";
    source += "function farcall(o) return o:m() end\n";
    source += "wide = Wide()\n";

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    luwu_CompileOptions compileOptions = {};
    compileOptions.optimizationLevel = 1;
    size_t bytecodeSize = 0;
    char* bytecode = luwu_compile(source.data(), source.size(), &compileOptions, &bytecodeSize);
    int loadResult = luau_load(L, "=ClassesInterpreterMemberSlotCacheSkipsWideOffsets", bytecode, bytecodeSize, 0);
    free(bytecode);
    REQUIRE(loadResult == 0);
    REQUIRE(lua_pcall(L, 0, 0, 0) == LUA_OK);

    auto findInsn = [&](const char* fn, LuauOpcode op) -> Instruction*
    {
        lua_getglobal(L, fn);
        Proto* proto = static_cast<const Closure*>(lua_topointer(L, -1))->l.p;
        lua_pop(L, 1);
        for (int pc = 0; pc < proto->sizecode; pc++)
        {
            if (LUAU_INSN_OP(proto->code[pc]) == op)
                return &proto->code[pc];
        }
        return nullptr;
    };

    auto run = [&](const char* fn, double expected)
    {
        lua_getglobal(L, fn);
        lua_getglobal(L, "wide");
        REQUIRE(lua_pcall(L, 1, 1, 0) == LUA_OK);
        CHECK(lua_tonumber(L, -1) == expected);
        lua_pop(L, 1);
    };

    Instruction* nearInsn = findInsn("near", LOP_GETTABLEKS);
    Instruction* farInsn = findInsn("far", LOP_GETTABLEKS);
    Instruction* farCallInsn = findInsn("farcall", LOP_NAMECALL);
    REQUIRE(nearInsn);
    REQUIRE(farInsn);
    REQUIRE(farCallInsn);
    uint8_t farHint = LUAU_INSN_C(*farInsn);
    uint8_t farCallHint = LUAU_INSN_C(*farCallInsn);
    // the compiler's hints must not already be the truncated offsets, or the test could not tell
    REQUIRE(farHint != uint8_t(300));
    REQUIRE(farCallHint != uint8_t(301));

    run("near", 44);
    CHECK(LUAU_INSN_C(*nearInsn) == 44);

    run("far", 300);
    CHECK(LUAU_INSN_C(*farInsn) == farHint);

    run("farcall", 301);
    CHECK(LUAU_INSN_C(*farCallInsn) == farCallHint);
}

TEST_CASE("RuntimeTypes")
{
    ScopedFastFlag runtimeTypes{FFlag::DebugLuwuRuntimeTypesLibrary, true};

    runConformance("runtime_types.luau");
}

TEST_CASE("RuntimeTypesIsNilWithoutItsFlag")
{
    ScopedFastFlag runtimeTypes{FFlag::DebugLuwuRuntimeTypesLibrary, false};

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    lua_getglobal(L, "types");
    CHECK(lua_isnil(L, -1));
}

// Luwu: luau_setfflagpreset names presets by string; FlagPresets.test.cpp tests what each one turns on
TEST_CASE("FlagPresetsByName")
{
    std::vector<std::pair<Luau::FValue<bool>*, bool>> saved;
    for (Luau::FValue<bool>* flag = Luau::FValue<bool>::list; flag; flag = flag->next)
        saved.push_back({flag, flag->value});

    CHECK(luau_setfflagpreset("fixes") > 0);
    CHECK_EQ(luau_setfflagpreset("everything"), -1);

    for (const auto& [flag, value] : saved)
        flag->value = value;
}

static int classDataShapeOfArgument(lua_State* L)
{
    int hasmethods = 0;
    lua_pushinteger(L, lua_getclassdatashape(L, 1, &hasmethods));
    return 1;
}

// Luwu object notation: how lua_getclassdatashape describes a class
TEST_CASE("ClassDataShape")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
    };

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    SUBCASE("A value that isn't a class or an object raises")
    {
        lua_pushcfunction(L, classDataShapeOfArgument, "classDataShapeOfArgument");
        lua_pushnumber(L, 1);
        REQUIRE(lua_pcall(L, 1, 1, 0) == LUA_ERRRUN);
        CHECK(std::string(lua_tostring(L, -1)).find("expected a class or object, got number") != std::string::npos);
    }

    SUBCASE("A trait's scoped field doesn't keep a primary constructor from covering the fields")
    {
        const char* source = R"(
            trait Counted
                scoped count = 0
            end
            class Tally(public x: number) implements Counted
            end
            return Tally
        )";
        REQUIRE(runNativeClassSource(L, source, 1) == LUA_OK);

        int hasmethods = 0;
        REQUIRE(lua_getclassdatashape(L, -1, &hasmethods) == LUA_CLASSDATA_POSITIONAL);
        CHECK(lua_objlen(L, -1) == 1);
        lua_rawgeti(L, -1, 1);
        CHECK(strcmp(lua_tostring(L, -1), "x") == 0);
    }
}

static void pushZeroVector(lua_State* L)
{
#if LUA_VECTOR_SIZE == 4
    lua_pushvector(L, 0.0f, 0.0f, 0.0f, 0.0f);
#else
    lua_pushvector(L, 0.0f, 0.0f, 0.0f);
#endif
}

TEST_CASE("SandboxFreezesVectorMetatable")
{
    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    pushZeroVector(L);

    luaL_newmetatable(L, "Vector7");
    lua_pushboolean(L, true);
    lua_setfield(L, -2, "Supported");

    lua_setmetatable(L, -2);

    luaL_sandbox(L);

    pushZeroVector(L);

    CHECK(lua_getmetatable(L, -1));
    CHECK(lua_getreadonly(L, -1));
}

// A weak ref whose value was collected still owns its slot until lua_weakunref, so a new weak ref must not take it
TEST_CASE("WeakRefSlotsOutliveCollectedValues")
{
    ScopedFastFlag gcTraceUdata{FFlag::LuauGcTraceUdata, true};

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    lua_newtable(L);
    int first = lua_weakref(L, -1);
    lua_newtable(L);
    int second = lua_weakref(L, -1);

    // the third table is only weakly referenced, so a full collection clears its slot
    lua_newtable(L);
    int third = lua_weakref(L, -1);
    lua_pop(L, 1);
    lua_gc(L, LUA_GCCOLLECT, 0);
    CHECK_EQ(lua_getweakref(L, third), LUA_TNIL);
    lua_pop(L, 1);

    lua_newtable(L);
    int fourth = lua_weakref(L, -1);
    CHECK_NE(fourth, third);

    lua_weakunref(L, third);

    CHECK_EQ(lua_getweakref(L, fourth), LUA_TTABLE);
    CHECK(lua_rawequal(L, -1, -2));
    lua_pop(L, 1);

    CHECK_EQ(lua_getweakref(L, first), LUA_TTABLE);
    CHECK_EQ(lua_getweakref(L, second), LUA_TTABLE);
}

// Luwu unified AST walk: turns on every Luau and Luwu flag, and with `debugLuwu` every DebugLuwu flag too, until the
// scope ends. Syntax behind a DebugLuwu flag only parses with `debugLuwu`.
struct ScopedLanguageFlags
{
    explicit ScopedLanguageFlags(bool debugLuwu)
    {
        for (Luau::FValue<bool>* flag = Luau::FValue<bool>::list; flag; flag = flag->next)
        {
            bool languageFlag = strncmp(flag->name, "Luau", 4) == 0 || strncmp(flag->name, "Luwu", 4) == 0;
            bool debugLuwuFlag = debugLuwu && strncmp(flag->name, "DebugLuwu", 9) == 0;
            if (!languageFlag && !debugLuwuFlag)
                continue;

            saved.push_back({flag, flag->value});
            flag->value = true;
        }
    }

    ~ScopedLanguageFlags()
    {
        for (const auto& [flag, value] : saved)
            flag->value = value;
    }

    std::vector<std::pair<Luau::FValue<bool>*, bool>> saved;
};

// The first file each fact and node kind fell back in
using FactsFallbacksByFile = std::vector<std::pair<Luau::Compile::FactsFallback, std::string>>;

static void checkNoFactsFallbacks(const FactsFallbacksByFile& fallbacks)
{
    for (const auto& [fallback, file] : fallbacks)
    {
        // INFO captures by reference, which C++17 doesn't allow for structured bindings
        const Luau::Compile::FactsFallback& logged = fallback;
        const std::string& loggedFile = file;
        INFO(
            std::string(logged.fact) << " fell back on " << std::string(Luau::Compile::nodeKindName(logged.classIndex)) << " in " << loggedFile
                                     << ", line " << logged.location.begin.line + 1
        );
        CHECK(false);
    }
}

// Luwu unified AST walk: every compiler fact classifies every node kind the conformance suite has, at every optimization
// level with every flag on. A fact that meets a kind it doesn't classify treats it conservatively, which can hide a missed
// optimization or, for a new kind, a missed write.
TEST_CASE("CompilerFactsNeverFallBack")
{
    ScopedLanguageFlags flags{/* debugLuwu= */ false};

    std::string dir = conformanceSourceDir();
    std::vector<std::string> files;
    bool listed = traverseDirectory(
        dir,
        [&](const std::string& name)
        {
            if (hasFileExtension(name, {".luau", ".lua", ".luwu"}))
                files.push_back(name);
        }
    );
    REQUIRE(listed);
    REQUIRE(!files.empty());

    FactsFallbacksByFile fallbacks;

    for (const std::string& file : files)
    {
        std::optional<std::string> source = readFile(file);
        REQUIRE(source);

        Luau::Compile::clearFactsFallbacks();
        for (int level = 0; level <= 2; ++level)
        {
            luwu_CompileOptions options = defaultOptions();
            options.optimizationLevel = level;

            size_t bytecodeSize = 0;
            char* bytecode = luwu_compile(source->data(), source->size(), &options, &bytecodeSize);
            free(bytecode);
        }

        for (const Luau::Compile::FactsFallback& fallback : Luau::Compile::getFactsFallbacks())
            fallbacks.push_back({fallback, file});
    }

    checkNoFactsFallbacks(fallbacks);
}

// Visits every node, type annotations included, and attributes without their arguments as the compiler's facts do
struct EveryNodeVisitor : Luau::AstVisitor
{
    std::vector<Luau::AstNode*> nodes;

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the walk reaches the clauses a pattern makes, so this
    // visitor does too
    bool visitsPatternClauses() const override
    {
        return true;
    }

    bool visit(Luau::AstAttr* node) override
    {
        nodes.push_back(node);
        return false;
    }

    bool visit(Luau::AstNode* node) override
    {
        nodes.push_back(node);
        return true;
    }

    bool visit(Luau::AstType* node) override
    {
        return visit(static_cast<Luau::AstNode*>(node));
    }

    bool visit(Luau::AstTypePack* node) override
    {
        return visit(static_cast<Luau::AstNode*>(node));
    }
};

// A fact that sees every node, type annotations included, and handles none
struct EveryNodeFact
{
    static constexpr const char* kName = "EveryNodeFact";
    static constexpr bool kSeesTypes = true;

    using Handles = Luau::Compile::NodeKinds<>;
    using Ignores = Luau::Compile::AllNodeKinds;

    void fallback(Luau::AstNode*, Luau::Compile::WalkContext&, bool) {}
};

// The parse of one corpus file. Each compile gets a fresh parse, because compiling numbers and synthesizes nodes.
struct CorpusParse
{
    CorpusParse(const std::string& source, bool definitions)
        : names(allocator)
    {
        Luau::ParseOptions options;
        options.allowDeclarationSyntax = definitions;
        options.language = Luau::Language::Luwu;
        result = Luau::Parser::parse(source.data(), source.size(), names, allocator, options);
    }

    Luau::Allocator allocator;
    Luau::AstNameTable names;
    Luau::ParseResult result;
};

// Luwu unified AST walk: the files in tests/ast-coverage hold every AST node kind that parsing builds from code without
// errors. On each file, the facts walk must reach the nodes a plain AstVisitor reaches in the same order, and compiling
// must not fall back in any fact. Declarations go in `.d.luwu` files, which aren't compiled. A branch that adds a node kind adds a file named after the branch with code that
// builds it, so every walk over the AST is checked against the new kind.
TEST_CASE("AstWalkCoverage")
{
    ScopedLanguageFlags flags{/* debugLuwu= */ true};

    std::string dir = conformanceSourceDir() + "/../ast-coverage";
    std::vector<std::string> files;
    bool listed = traverseDirectory(
        dir,
        [&](const std::string& name)
        {
            if (hasFileExtension(name, {".luwu"}))
                files.push_back(name);
        }
    );
    REQUIRE(listed);
    REQUIRE(!files.empty());

    std::vector<bool> seen(size_t(Luau::gAstRttiIndex) + 1, false);
    FactsFallbacksByFile fallbacks;

    for (const std::string& file : files)
    {
        std::optional<std::string> source = readFile(file);
        REQUIRE(source);

        bool definitions = hasFileExtension(file, {".d.luwu"});
        CorpusParse walked{*source, definitions};
        for (const Luau::ParseError& error : walked.result.errors)
        {
            INFO(file << ":" << error.getLocation().begin.line + 1 << ": " << error.getMessage());
            CHECK(false);
        }
        REQUIRE(walked.result.errors.empty());

        EveryNodeVisitor visitor;
        walked.result.root->visit(&visitor);
        for (Luau::AstNode* node : visitor.nodes)
            seen[node->classIndex] = true;

        Luau::Compile::NodeIndex index;
        EveryNodeFact fact;
        Luau::Compile::FactsWalk<EveryNodeFact> walk{index, fact};
        walk.run(walked.result.root);

        INFO(file);
        REQUIRE(index.nodes().size() == visitor.nodes.size());
        for (size_t i = 0; i < visitor.nodes.size(); ++i)
            CHECK(index.nodes()[i].node == visitor.nodes[i]);

        if (definitions)
            continue;

        Luau::Compile::clearFactsFallbacks();
        for (int level = 0; level <= 2; ++level)
        {
            CorpusParse compiled{*source, definitions};
            Luau::CompileOptions options;
            options.optimizationLevel = level;

            Luau::BytecodeBuilder bytecode;
            Luau::compileOrThrow(bytecode, compiled.result, compiled.names, options);
        }

        for (const Luau::Compile::FactsFallback& fallback : Luau::Compile::getFactsFallbacks())
            fallbacks.push_back({fallback, file});
    }

    std::vector<int> unseenKinds = {
        // Parsing builds these only for code with errors
        Luau::AstExprError::ClassIndex(),
        Luau::AstStatError::ClassIndex(),
        Luau::AstTypeError::ClassIndex(),
    };

    std::string missing;
#define LUWU_NOTE_MISSING_KIND(Class) \
    if (!seen[Luau::Class::ClassIndex()] && std::find(unseenKinds.begin(), unseenKinds.end(), Luau::Class::ClassIndex()) == unseenKinds.end()) \
        missing += std::string(missing.empty() ? "" : ", ") + #Class;
    LUWU_AST_NODE_KINDS(LUWU_NOTE_MISSING_KIND)
#undef LUWU_NOTE_MISSING_KIND

    INFO("no file in tests/ast-coverage has: " << missing);
    CHECK(missing.empty());

    checkNoFactsFallbacks(fallbacks);
}

TEST_CASE("LuwuNoFenv")
{
    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    {
        ScopedFastFlag sff{FFlag::LuwuNoFenv, true};

        std::string sourceGet = "getfenv()";
        size_t bytecodeSize = 0;
        char* bytecode = luau_compile(sourceGet.data(), sourceGet.size(), nullptr, &bytecodeSize);
        REQUIRE(bytecode);
        REQUIRE(luau_load(L, "=getfenv_test", bytecode, bytecodeSize, 0) == 0);
        free(bytecode);
        CHECK(lua_pcall(L, 0, 0, 0) == LUA_ERRRUN);
        CHECK(strstr(lua_tostring(L, -1), "'getfenv' is disabled"));
        lua_pop(L, 1);

        std::string sourceSet = "setfenv(1, {})";
        bytecode = luau_compile(sourceSet.data(), sourceSet.size(), nullptr, &bytecodeSize);
        REQUIRE(bytecode);
        REQUIRE(luau_load(L, "=setfenv_test", bytecode, bytecodeSize, 0) == 0);
        free(bytecode);
        CHECK(lua_pcall(L, 0, 0, 0) == LUA_ERRRUN);
        CHECK(strstr(lua_tostring(L, -1), "'setfenv' is disabled"));
        lua_pop(L, 1);

        // Direct C API calls also raise a Lua error when FFlag::LuwuNoFenv is enabled
        lua_pushcfunction(L, [](lua_State* L) -> int {
            lua_pushthread(L);
            lua_getfenv(L, -1);
            return 1;
        }, nullptr);
        CHECK(lua_pcall(L, 0, 1, 0) == LUA_ERRRUN);
        CHECK(strstr(lua_tostring(L, -1), "'getfenv' is disabled"));
        lua_pop(L, 1);

        lua_pushcfunction(L, [](lua_State* L) -> int {
            lua_pushthread(L);
            lua_newtable(L);
            lua_setfenv(L, -2);
            return 0;
        }, nullptr);
        CHECK(lua_pcall(L, 0, 0, 0) == LUA_ERRRUN);
        CHECK(strstr(lua_tostring(L, -1), "'setfenv' is disabled"));
        lua_pop(L, 1);
    }

    {
        ScopedFastFlag sff{FFlag::LuwuNoFenv, false};

        std::string sourceGet = "return type(getfenv()) == 'table'";
        size_t bytecodeSize = 0;
        char* bytecode = luau_compile(sourceGet.data(), sourceGet.size(), nullptr, &bytecodeSize);
        REQUIRE(bytecode);
        REQUIRE(luau_load(L, "=getfenv_test_enabled", bytecode, bytecodeSize, 0) == 0);
        free(bytecode);
        CHECK(lua_pcall(L, 0, 1, 0) == LUA_OK);
        CHECK(lua_toboolean(L, -1) == 1);
        lua_pop(L, 1);

        lua_pushcfunction(L, [](lua_State* L) -> int {
            lua_pushthread(L);
            lua_getfenv(L, -1);
            return 1;
        }, nullptr);
        CHECK(lua_pcall(L, 0, 1, 0) == LUA_OK);
        CHECK(lua_istable(L, -1));
        lua_pop(L, 1);
    }
}

TEST_CASE("ProperTailCallsInlined")
{
    ScopedFastFlag flags[] = {
        {FFlag::LuwuNoFenv, true},
        {FFlag::DebugLuwuProperTailCalls, true},
    };

    // -O2 compiles the returned calls to `double`, `math.abs`, and `read` without a TAILCALL. `loop` still needs one.
    std::string source = R"(
local function double(n)
    return n * 2
end
local function read(get)
    local value = get()
    return value
end
local function loop(n, kind)
    if n > 0 then
        return loop(n - 1, kind)
    end
    if kind == "inlined" then
        return double(21)
    elseif kind == "builtin" then
        return math.abs(-7)
    end
    local captured = 5
    local function get()
        captured += 1
        return captured
    end
    return read(get)
end
assert(select("#", loop(0, "inlined")) == 1)
assert(select("#", loop(0, "builtin")) == 1)
return loop(1000000, "inlined"), loop(1000000, "builtin"), (loop(1000000, "captured"))
)";

    for (bool native : {false, true})
    {
        if (native && !luau_codegen_supported())
            continue;

        for (int optimizationLevel : {0, 1, 2})
        {
            CAPTURE(native);
            CAPTURE(optimizationLevel);

            StateRef globalState(luaL_newstate(), lua_close);
            lua_State* L = globalState.get();
            if (native)
                luau_codegen_create(L);
            luaL_openlibs(L);

            lua_CompileOptions options = {};
            options.optimizationLevel = optimizationLevel;
            size_t bytecodeSize = 0;
            char* bytecode = luau_compile(source.data(), source.size(), &options, &bytecodeSize);
            REQUIRE(bytecode);
            int loadResult = luau_load(L, "=tail_inline", bytecode, bytecodeSize, 0);
            free(bytecode);
            REQUIRE(loadResult == 0);
            if (native)
                luau_codegen_compile(L, -1);

            REQUIRE(lua_pcall(L, 0, 3, 0) == LUA_OK);
            CHECK(lua_tonumber(L, -3) == 42);
            CHECK(lua_tonumber(L, -2) == 7);
            CHECK(lua_tonumber(L, -1) == 6);
        }
    }
}

// Luwu proper tail calls: a TAILCALL that runs out of memory growing the stack leaves the caller's frame whole. An
// xpcall handler then reads the caller's line, not the callee's line table at the caller's pc
static long tailCallAllocationsLeft = -1;

static void* tailCallRealloc(void* ud, void* ptr, size_t osize, size_t nsize)
{
    if (nsize == 0)
    {
        free(ptr);
        return nullptr;
    }

    // fails one allocation and allocates normally after it
    if (nsize > osize && tailCallAllocationsLeft >= 0 && tailCallAllocationsLeft-- == 0)
        return nullptr;

    return realloc(ptr, nsize);
}

TEST_CASE("ProperTailCallsOutOfMemory")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuNoFenv, true},
        {FFlag::DebugLuwuProperTailCalls, true},
        {FFlag::LuauCIProto, false},
    };

    std::string locals;
    for (int i = 1; i <= 200; i++)
        locals += (i > 1 ? ", a" : "a") + std::to_string(i);

    // the TAILCALL grows the stack: the callee's frame needs far more of it than a new coroutine has
    std::string source = "local function big(...)\n    local " + locals + R"( = ...
    return a1
end

local function g(x)
    local pad = x + 1
    return big(pad)
end

local failures = 0
for n = 0, 40 do
    local co = coroutine.create(function()
        failallocationsafter(n)
        local ok, info = xpcall(g, function(e)
            failallocationsafter(-1)
            return { name = debug.info(2, "n"), line = debug.info(2, "l") }
        end, 1)
        failallocationsafter(-1)
        return ok, info
    end)
    local resumed, ok, info = coroutine.resume(co)
    failallocationsafter(-1)
    if resumed and not ok and type(info) == "table" and info.name == "g" then
        assert(info.line == 8, `line {info.line}`)
        failures += 1
    end
end
assert(failures > 0)
return "OK"
)";

    for (bool native : {false, true})
    {
        if (native && !(codegen && luau_codegen_supported()))
            continue;

        INFO("native " << native);

        StateRef globalState(lua_newstate(tailCallRealloc, nullptr), lua_close);
        lua_State* L = globalState.get();
        if (native)
            luau_codegen_create(L);
        luaL_openlibs(L);

        lua_pushcfunction(
            L,
            [](lua_State* L)
            {
                tailCallAllocationsLeft = long(luaL_checkinteger(L, 1));
                return 0;
            },
            "failallocationsafter"
        );
        lua_setglobal(L, "failallocationsafter");

        size_t bytecodeSize = 0;
        char* bytecode = luau_compile(source.data(), source.size(), nullptr, &bytecodeSize);
        int loaded = luau_load(L, "=tail_call_oom", bytecode, bytecodeSize, 0);
        free(bytecode);
        REQUIRE(loaded == 0);

        if (native)
            luau_codegen_compile(L, -1);

        int status = lua_pcall(L, 0, 1, 0);
        tailCallAllocationsLeft = -1;
        REQUIRE_MESSAGE(status == LUA_OK, lua_tostring(L, -1));
        CHECK_EQ(std::string(lua_tostring(L, -1)), "OK");
    }
}

// Luwu proper tail calls: a TAILCALL to a function with a runtime-inlined version makes room for that version, whose
// frame can be larger
TEST_CASE("ProperTailCallsToOptimizedProto")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuNoFenv, true},
        {FFlag::DebugLuwuProperTailCalls, true},
        {FFlag::LuauCIProto, true},
        {FFlag::LuauPromoteProto, true},
    };

    std::string locals;
    for (int i = 1; i <= 180; i++)
        locals += (i > 1 ? ", a" : "a") + std::to_string(i);

    std::string source = R"(
local function caller(f, x)
    return f(x)
end
local function small(x)
    return x
end
local function large(x)
    local )" + locals + R"( = x
    a180 = a1
    return a180
end
return caller, small, large
)";

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();

    size_t bytecodeSize = 0;
    char* bytecode = luau_compile(source.data(), source.size(), nullptr, &bytecodeSize);
    int loaded = luau_load(L, "=tail_call_optimized", bytecode, bytecodeSize, 0);
    free(bytecode);
    REQUIRE(loaded == 0);
    REQUIRE(lua_pcall(L, 0, 3, 0) == LUA_OK);

    // Link the two protos the way the runtime inliner links a function to its inlined version. The collector stays off
    // because these links have no GC barrier.
    lua_gc(L, LUA_GCSTOP, 0);
    Proto* small = static_cast<const Closure*>(lua_topointer(L, 2))->l.p;
    Proto* large = static_cast<const Closure*>(lua_topointer(L, 3))->l.p;
    small->optimized = large;
    large->deoptimized = small;

    // a new coroutine's stack is too small for `large`
    lua_State* co = lua_newthread(L);
    REQUIRE(co->stacksize < large->maxstacksize);
    lua_pushvalue(L, 1);
    lua_pushvalue(L, 2);
    lua_pushnumber(L, 7);
    lua_xmove(L, co, 3);

    REQUIRE(lua_resume(co, nullptr, 2) == LUA_OK);
    CHECK(lua_tonumber(co, -1) == 7);
    CHECK(static_cast<const Closure*>(lua_topointer(L, 2))->l.p == large);
    CHECK(co->stacksize > large->maxstacksize);
}

// Luwu proper tail calls: `return obj:Method()` on userdata with direct access returns what the host's namecall handler
// returned
TEST_CASE("ProperTailCallsToUserdataMethods")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuNoFenv, true},
        {FFlag::DebugLuwuProperTailCalls, true},
    };

    const std::string source = R"(
local function dot(a, b)
    return a:Dot(b)
end
for i = 1, 20 do
    assert(dot(vec2(i, 2), vec2(3, 4)) == i * 3 + 8)
    assert(select("#", dot(vec2(i, 2), vec2(3, 4))) == 1)
end
return "OK"
)";

    for (bool native : {false, true})
    {
        if (native && !(codegen && luau_codegen_supported()))
            continue;

        INFO("native " << native);

        StateRef globalState(luaL_newstate(), lua_close);
        lua_State* L = globalState.get();
        if (native)
            luau_codegen_create(L);
        luaL_openlibs(L);

        nameToAtom.clear();
        nextAtomId = 1;
        atomToDirectSlot.clear();
        lua_callbacks(L)->useratom = [](lua_State* L, const char* s, size_t l) -> int16_t
        {
            return getOrCreateAtom(std::string(s, l));
        };
        setupVectorHelpers(L);
        setupUserdataHelpers(L);
        REQUIRE(lua_registeruserdatadirectaccess(L, kTagVec2, vec2DirectIndex, vec2DirectNewindex, vec2DirectNamecall) == 1);

        size_t bytecodeSize = 0;
        char* bytecode = luau_compile(source.data(), source.size(), nullptr, &bytecodeSize);
        int loaded = luau_load(L, "=tail_call_userdata", bytecode, bytecodeSize, 0);
        free(bytecode);
        REQUIRE(loaded == 0);

        if (native)
            luau_codegen_compile(L, -1);

        int status = lua_pcall(L, 0, 1, 0);
        REQUIRE_MESSAGE(status == LUA_OK, lua_tostring(L, -1));
        CHECK_EQ(std::string(lua_tostring(L, -1)), "OK");
    }
}

// Luwu proper tail calls: runs `source` at every optimization level, natively too when codegen is on, and checks that it
// returns "OK"
static void checkTailCallsAtEveryLevel(const char* chunkname, const std::string& source)
{
    for (int level = 0; level <= 2; level++)
    {
        INFO("optimization level " << level);

        StateRef globalState(luaL_newstate(), lua_close);
        lua_State* L = globalState.get();
        if (codegen && luau_codegen_supported())
            luau_codegen_create(L);
        luaL_openlibs(L);

        luwu_CompileOptions options = defaultOptions();
        options.optimizationLevel = level;
        size_t bytecodeSize = 0;
        char* bytecode = luwu_compile(source.data(), source.size(), &options, &bytecodeSize);
        int loaded = luau_load(L, chunkname, bytecode, bytecodeSize, 0);
        free(bytecode);
        REQUIRE(loaded == 0);

        if (codegen && luau_codegen_supported())
            luau_codegen_compile(L, -1);

        int status = lua_pcall(L, 0, 1, 0);
        REQUIRE_MESSAGE(status == LUA_OK, lua_tostring(L, -1));
        CHECK_EQ(std::string(lua_tostring(L, -1)), "OK");
    }
}

// Luwu proper tail calls: a return of a fast method's call (a collection's `get`, or any method named like one) runs
// the method inline or tail calls it
TEST_CASE("ProperTailCallsToFastMethodNames")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::LuwuNoFenv, true},
        {FFlag::DebugLuwuProperTailCalls, true},
    };

    checkTailCallsAtEveryLevel("=fast_methods", R"(
local v = collections.Vec.from({ 10, 20, 30 })
local function get(i)
    return v:get(i)
end
for i = 1, 3 do
    assert(get(i) == i * 10 and select("#", get(i)) == 1)
end

-- native code guesses at the untyped `other` and has to keep the call a tail call
class Ping
    function has(self, other, n: number): number
        if n == 0 then
            return 7
        end
        return other:has(self, n - 1)
    end
end
assert(Ping():has(Ping(), 100000) == 7)

-- `get` with one argument compiles to the collection builtin's fastcall, whose fallback has to be a tail call
class Counter
    function get(self, n: number): number
        if n == 0 then
            return 7
        end
        return self:get(n - 1)
    end
end
assert(Counter():get(100000) == 7)
return "OK"
)");
}

// Luwu proper tail calls: a return inside a tail call's arguments (a do expression's or a match arm's) compiles a tail
// call of its own, and the outer return still gets its RETURN
TEST_CASE("ProperTailCallsWithReturnsInArguments")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuDoExpr, true},
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuStringExtensions, true},
        {FFlag::LuwuNoFenv, true},
        {FFlag::DebugLuwuProperTailCalls, true},
    };

    checkTailCallsAtEveryLevel("=returns_in_arguments", R"(
local function id(x)
    return x
end

local function len(c)
    return ("" .. tostring(id(do
        if c then
            return id(1)
        end
        give 22))):len()
end
assert(len(false) == 2 and len(true) == 1)

local function arm(v)
    return ("" .. tostring(id(match v
        case is 1 then do
            return id(10)
        else 333))):len()
end
assert(arm(1) == 10 and arm(2) == 3)
return "OK"
)");
}

// Luwu proper tail calls: a return of an integer bit method's call (`band`, or any method named like one) runs the
// builtin or tail calls the method
TEST_CASE("ProperTailCallsToIntegerMethodNames")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::DebugLuwuIntegers, true},
        {FFlag::LuwuNoFenv, true},
        {FFlag::DebugLuwuProperTailCalls, true},
    };

    checkTailCallsAtEveryLevel("=integer_methods", R"(
local function low(i)
    return i:band(10int)
end
assert(low(12int) == 8int and select("#", low(12int)) == 1)

class Mask
    function band(self, n: number): number
        if n == 0 then
            return 7
        end
        return self:band(n - 1)
    end
end
assert(Mask():band(100000) == 7)
return "OK"
)");
}

// Luwu proper tail calls: a return of a string method's call (`contains`, or any method named like one) runs the
// builtin or tail calls the method
TEST_CASE("ProperTailCallsToStringMethodNames")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuStringExtensions, true},
        {FFlag::LuwuNoFenv, true},
        {FFlag::DebugLuwuProperTailCalls, true},
    };

    checkTailCallsAtEveryLevel("=string_methods", R"(
local function has(s, part)
    return s:contains(part)
end
assert(has("hello", "ell") == true and select("#", has("hello", "ell")) == 1)

class Text
    function contains(self, n: number): number
        if n == 0 then
            return 7
        end
        return self:contains(n - 1)
    end
end
assert(Text():contains(100000) == 7)
return "OK"
)");
}

// Luwu proper tail calls: a tail call to a C function that raises an error raises it. A build with LUWU_RAISE_BY_RETURN
// reports the error in the function's return value, where a yield is reported too.
TEST_CASE("ProperTailCallsThatRaise")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuNoFenv, true},
        {FFlag::DebugLuwuProperTailCalls, true},
    };

    checkTailCallsAtEveryLevel("=raising_tail_calls", R"(
local function fail(value)
    return error(value)
end

local function fail_argument()
    return string.rep()
end

local function check(f, expected, ...)
    local ok, message = pcall(f, ...)
    assert(not ok and string.find(tostring(message), expected, 1, true), tostring(message))
end

for i = 1, 20 do
    check(fail, "boom", "boom")
    check(fail_argument, "missing argument")

    local value = {}
    local ok, raised = pcall(fail, value)
    assert(not ok and raised == value)

    local handled
    assert(not xpcall(fail, function(message) handled = message end, "handled"))
    assert(string.find(handled, "handled", 1, true))

    local thread = coroutine.create(fail)
    local resumed, message = coroutine.resume(thread, "in a coroutine")
    assert(not resumed and string.find(message, "in a coroutine", 1, true))
    assert(coroutine.status(thread) == "dead")

    check(coroutine.wrap(fail), "wrapped", "wrapped")
    check(function() local ok = fail("nested") return ok end, "nested")
end

return "OK"
)");
}

// Luwu proper tail calls: `return Step(1)` on a tag returns the new tag. Making a tag calls no function that could take
// over the frame.
TEST_CASE("ProperTailCallsThatMakeTags")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuDefaultArguments, true},
        {FFlag::DebugLuwuTags, true},
        {FFlag::LuwuNoFenv, true},
        {FFlag::DebugLuwuProperTailCalls, true},
    };

    checkTailCallsAtEveryLevel("=make_tags", R"(
tag Step(n: unknown)
tag Count(n: number = 5)

-- the recursive call keeps -O2 from inlining the function
local function step(n, again)
    if again then
        return step(n, false)
    end
    local a, b, c = "stale", "stale", "stale"
    return Step(n)
end

local function count(again)
    if again then
        return count(false)
    end
    return Count()
end

local function nested(again)
    if again then
        return nested(false)
    end
    return Step(Step(1))
end

-- leaves values where the frames below had theirs
local function dirty()
    local a, b, c, d, e, f, g, h = {}, {}, {}, {}, {}, {}, {}, {}
    return #a + #b + #c + #d + #e + #f + #g + #h
end

for i = 1, 20 do
    dirty()
    assert(select("#", step(i, true)) == 1)
    dirty()
    assert(step(i, true) == Step(i))
    dirty()
    assert(select("#", count(true)) == 1 and count(true) == Count(5))
    dirty()
    assert(select("#", nested(true)) == 1 and nested(true) == Step(Step(1)))
end

-- the tag's own argument is still a call
local function id(x)
    return x
end
local function wrapped(n)
    if n == 0 then
        return Step(id("done"))
    end
    return wrapped(n - 1)
end
assert(wrapped(100000) == Step("done"))
return "OK"
)");
}

// Luwu proper tail calls: a return inside a try range is a plain call: the range has to catch what the callee raises
TEST_CASE("ProperTailCallsInTryRanges")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuNoFenv, true},
        {FFlag::DebugLuwuProperTailCalls, true},
    };

    // runConformance turns off LuwuNoFenv and with it proper tail calls
    std::ifstream stream(conformanceSourcePath("try_tail_calls.luwu"), std::ios::binary);
    REQUIRE(stream);
    std::string source((std::istreambuf_iterator<char>(stream)), {});

    for (int level = 0; level <= 2; level++)
    {
        INFO("optimization level " << level);

        StateRef globalState(luaL_newstate(), lua_close);
        lua_State* L = globalState.get();
        if (codegen && luau_codegen_supported())
            luau_codegen_create(L);
        luaL_openlibs(L);

        luwu_CompileOptions options = defaultOptions();
        options.optimizationLevel = level;
        size_t bytecodeSize = 0;
        char* bytecode = luwu_compile(source.data(), source.size(), &options, &bytecodeSize);
        int loaded = luau_load(L, "=try_tail_calls", bytecode, bytecodeSize, 0);
        free(bytecode);
        REQUIRE(loaded == 0);

        if (codegen && luau_codegen_supported())
            luau_codegen_compile(L, -1);

        int status = lua_pcall(L, 0, 1, 0);
        REQUIRE_MESSAGE(status == LUA_OK, lua_tostring(L, -1));
        CHECK_EQ(std::string(lua_tostring(L, -1)), "OK");
    }
}

TEST_CASE("ProperTailCallsRuntime")
{
    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    auto runSource = [&](const std::string& source, int expectedResults = 0) -> int {
        size_t bytecodeSize = 0;
        char* bytecode = luau_compile(source.data(), source.size(), nullptr, &bytecodeSize);
        REQUIRE(bytecode);
        int loadRes = luau_load(L, "=tco_test", bytecode, bytecodeSize, 0);
        free(bytecode);
        REQUIRE(loadRes == 0);
        return lua_pcall(L, 0, expectedResults, 0);
    };

    // 1. Gating verification: without flags, 100,000 recursive calls overflow stack
    {
        ScopedFastFlag sff1{FFlag::LuwuNoFenv, true};
        ScopedFastFlag sff2{FFlag::DebugLuwuProperTailCalls, false};

        std::string source = R"(
local function loop(n)
    if n <= 0 then return "done" end
    return loop(n - 1)
end
return loop(100000)
)";
        CHECK(runSource(source, 1) == LUA_ERRRUN);
        CHECK(strstr(lua_tostring(L, -1), "stack overflow"));
        lua_pop(L, 1);
    }

    // 2. With both flags enabled, 1,000,000 recursive calls execute in O(1) stack space
    {
        ScopedFastFlag sff1{FFlag::LuwuNoFenv, true};
        ScopedFastFlag sff2{FFlag::DebugLuwuProperTailCalls, true};

        std::string source = R"(
local function loop(n)
    if n <= 0 then return "done", 42 end
    return loop(n - 1)
end
return loop(1000000)
)";
        CHECK(runSource(source, 2) == LUA_OK);
        CHECK_EQ(std::string(lua_tostring(L, -2)), "done");
        CHECK_EQ(lua_tonumber(L, -1), 42);
        lua_pop(L, 2);

        // Mutual recursion
        std::string mutual = R"(
local is_even, is_odd
function is_even(n)
    if n == 0 then return true end
    return is_odd(n - 1)
end
function is_odd(n)
    if n == 0 then return false end
    return is_even(n - 1)
end
return is_even(1000000), is_odd(1000001)
)";
        CHECK(runSource(mutual, 2) == LUA_OK);
        CHECK(lua_toboolean(L, -2) == 1);
        CHECK(lua_toboolean(L, -1) == 1);
        lua_pop(L, 2);

        // Upvalues closed properly before frame reuse
        std::string upvalues = R"(
local function make(val)
    local a = val
    local b = val * 2
    local function get() return a + b end
    local function recurse(n, fn)
        if n <= 0 then return fn() end
        return recurse(n - 1, fn)
    end
    return recurse(100, get)
end
return make(5)
)";
        CHECK(runSource(upvalues, 1) == LUA_OK);
        CHECK_EQ(lua_tonumber(L, -1), 15);
        lua_pop(L, 1);

        // Variadic forwarding & multret
        std::string variadic = R"(
local function sum_four(a, b, c, d)
    return a + b + c + d
end
local function forward(...)
    return sum_four(...)
end
local function multret()
    return 3, 4
end
local function with_multret(a, b)
    return sum_four(a, b, multret())
end
return forward(1, 2, 3, 4), with_multret(1, 2)
)";
        CHECK(runSource(variadic, 2) == LUA_OK);
        CHECK_EQ(lua_tonumber(L, -2), 10);
        CHECK_EQ(lua_tonumber(L, -1), 10);
        lua_pop(L, 2);

        // Method call
        std::string method = R"(
local obj = { base = 100 }
function obj:add(x, y)
    return self.base + x + y
end
local function caller(o, x, y)
    return o:add(x, y)
end
return caller(obj, 10, 20)
)";
        CHECK(runSource(method, 1) == LUA_OK);
        CHECK_EQ(lua_tonumber(L, -1), 130);
        lua_pop(L, 1);

        // lua_debugtrace marks the frame a tail call replaced
        lua_pushcfunction(
            L,
            [](lua_State* L)
            {
                lua_pushstring(L, lua_debugtrace(L));
                return 1;
            },
            "debugtrace"
        );
        lua_setglobal(L, "debugtrace");

        std::string trace = R"(
local function leaf()
    local trace = debugtrace()
    return trace
end
local function middle(n)
    if n == 0 then return leaf() end
    return middle(n - 1)
end
local trace = middle(3)
return trace
)";
        CHECK(runSource(trace, 1) == LUA_OK);
        CHECK_EQ(std::string(lua_tostring(L, -1)), "[C] function debugtrace\ntco_test:3 function leaf\n(...tail calls...)\ntco_test:7 function middle\ntco_test:10\n");
        lua_pop(L, 1);

        // C function tail call & metamethod __call
        std::string cfunc = R"(
local function tail_pcall(fn, arg)
    return pcall(fn, arg)
end
local ok, res = tail_pcall(function(x) return x * 2 end, 21)

local callable = setmetatable({}, {
    __call = function(self, x, y)
        return x * y
    end
})
local function call_obj(o, x, y)
    return o(x, y)
end

return ok, res, call_obj(callable, 6, 7)
)";
        CHECK(runSource(cfunc, 3) == LUA_OK);
        CHECK(lua_toboolean(L, -3) == 1);
        CHECK_EQ(lua_tonumber(L, -2), 42);
        CHECK_EQ(lua_tonumber(L, -1), 42);
        lua_pop(L, 3);

        // Disqualification: parenthesized return truncates to single value
        std::string disqual = R"(
local function pair() return 10, 20 end
local function paren() return (pair()) end
local r1, r2 = paren()
return r1, r2
)";
        CHECK(runSource(disqual, 2) == LUA_OK);
        CHECK_EQ(lua_tonumber(L, -2), 10);
        CHECK(lua_isnil(L, -1));
        lua_pop(L, 2);

        // C callee with > 20 arguments
        std::string c_many_args = R"(
local function call_c_many()
    return math.max(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25)
end
return call_c_many()
)";
        CHECK(runSource(c_many_args, 1) == LUA_OK);
        CHECK_EQ(lua_tonumber(L, -1), 25);
        lua_pop(L, 1);

        // Coroutine yield across C tail call
        std::string coyield = R"(
local function worker()
    return coroutine.yield("from_yield", 99)
end
local co = coroutine.create(worker)
local ok1, r1, r2 = coroutine.resume(co)
local ok2, r3 = coroutine.resume(co, "resumed_val")
return ok1, r1, r2, ok2, r3
)";
        CHECK(runSource(coyield, 5) == LUA_OK);
        CHECK(lua_toboolean(L, -5) == 1);
        CHECK_EQ(std::string(lua_tostring(L, -4)), "from_yield");
        CHECK_EQ(lua_tonumber(L, -3), 99);
        CHECK(lua_toboolean(L, -2) == 1);
        CHECK_EQ(std::string(lua_tostring(L, -1)), "resumed_val");
        lua_pop(L, 5);

        // Error position preservation for C tail call
        std::string err_pos = R"(
local function fails()
    return error("err_msg", 1)
end
local ok, err = pcall(fails)
return ok, err
)";
        CHECK(runSource(err_pos, 2) == LUA_OK);
        CHECK(lua_toboolean(L, -2) == 0);
        CHECK(strstr(lua_tostring(L, -1), ":3: err_msg"));
        lua_pop(L, 2);

        // Frame isTail / istailcall marking via debug.info
        std::string tail_mark = R"(
local function target()
    return debug.info(1, "t")
end
local function normal_call()
    local res = target()
    return res
end
local function tail_call()
    return target()
end
return normal_call(), tail_call()
)";
        CHECK(runSource(tail_mark, 2) == LUA_OK);
        CHECK(lua_toboolean(L, -2) == 0);
        CHECK(lua_toboolean(L, -1) == 1);
        lua_pop(L, 2);

        // Traceback includes (...tail calls...) and materializes the last tail-called frame
        std::string tb_test = R"(
local function err_leaf()
    error("tail_err")
end
local function intermediate()
    return err_leaf()
end
local function top_caller()
    return intermediate()
end
local ok, trace = xpcall(top_caller, function(e)
    return debug.traceback(e, 1)
end)
return ok, trace
)";
        CHECK(runSource(tb_test, 2) == LUA_OK);
        CHECK(lua_toboolean(L, -2) == 0);
        const char* trace_str = lua_tostring(L, -1);
        CHECK(strstr(trace_str, "function err_leaf"));
        CHECK(strstr(trace_str, "(...tail calls...)"));
        CHECK(strstr(trace_str, "function intermediate"));
        CHECK(!strstr(trace_str, "function top_caller"));
        lua_pop(L, 2);

        // Shadow frame materialization in debug.info (single tail call, 'f' pushes nil, 'e' marks elided, outer caller preserved)
        std::string shadow_test = R"(
local function target()
    local s1, l1, n1, p1, v1, t1, e1 = debug.info(1, "slnate")
    local s2, l2, n2, p2, v2, t2, e2, f2 = debug.info(2, "slnatef")
    local n3, e3 = debug.info(3, "ne")
    return s1, n1, t1, e1, s2, l2, n2, p2, v2, t2, e2, f2 == nil, n3, e3
end
local function tail_caller(a, b, ...)
    return target()
end
local function outer()
    local r1, r2, r3, r4, r5, r6, r7, r8, r9, r10, r11, r12, r13, r14 = tail_caller(1, 2, 3)
    return r1, r2, r3, r4, r5, r6, r7, r8, r9, r10, r11, r12, r13, r14
end
return outer()
)";
        CHECK(runSource(shadow_test, 14) == LUA_OK);
        CHECK_EQ(std::string(lua_tostring(L, -14)), "tco_test");
        CHECK_EQ(std::string(lua_tostring(L, -13)), "target");
        CHECK(lua_toboolean(L, -12) == 1); // t1
        CHECK(lua_toboolean(L, -11) == 0); // e1
        CHECK_EQ(std::string(lua_tostring(L, -10)), "tco_test");
        CHECK_EQ(lua_tointeger(L, -9), 9);
        CHECK_EQ(std::string(lua_tostring(L, -8)), "tail_caller");
        CHECK_EQ(lua_tointeger(L, -7), 2);
        CHECK(lua_toboolean(L, -6) == 1);
        CHECK(lua_toboolean(L, -5) == 0); // t2
        CHECK(lua_toboolean(L, -4) == 1); // e2
        CHECK(lua_toboolean(L, -3) == 1); // f2 == nil
        CHECK_EQ(std::string(lua_tostring(L, -2)), "outer");
        CHECK(lua_toboolean(L, -1) == 0); // e3
        lua_pop(L, 14);

        // Cross-thread debug.info with 'f' and 'e' on a yielded tail-called coroutine
        std::string co_shadow_test = R"(
local function callee()
    coroutine.yield()
end
local function tail_caller()
    return callee()
end
local co = coroutine.create(tail_caller)
coroutine.resume(co)
local n1, t1, e1 = debug.info(co, 1, "nte")
local s2, l2, n2, e2, f2 = debug.info(co, 2, "slnef")
local n3 = debug.info(co, 3, "n")
return n1, t1, e1, s2, l2, n2, e2, f2 == nil, n3 == nil
)";
        CHECK(runSource(co_shadow_test, 9) == LUA_OK);
        CHECK_EQ(std::string(lua_tostring(L, -9)), "callee");
        CHECK(lua_toboolean(L, -8) == 1); // t1
        CHECK(lua_toboolean(L, -7) == 0); // e1
        CHECK_EQ(std::string(lua_tostring(L, -6)), "tco_test");
        CHECK_EQ(lua_tointeger(L, -5), 6);
        CHECK_EQ(std::string(lua_tostring(L, -4)), "tail_caller");
        CHECK(lua_toboolean(L, -3) == 1); // e2
        CHECK(lua_toboolean(L, -2) == 1); // f2 == nil
        CHECK(lua_toboolean(L, -1) == 1); // n3 == nil
        lua_pop(L, 9);

        // GC safety: tailp stays alive across full GC cycle even when caller closure is unreachable
        lua_pushcfunction(
            L,
            [](lua_State* L) -> int {
                lua_gc(L, LUA_GCCOLLECT, 0);
                return 0;
            },
            "force_gc"
        );
        lua_setglobal(L, "force_gc");

        std::string gc_shadow_test = R"(
local function inspect()
    force_gc()
    return debug.info(2, "snl")
end
local function run()
    local f = function()
        return inspect()
    end
    local r1, r2, r3 = f()
    return r1, r2, r3
end
return run()
)";
        CHECK(runSource(gc_shadow_test, 3) == LUA_OK);
        CHECK_EQ(std::string(lua_tostring(L, -3)), "tco_test");
        CHECK_EQ(std::string(lua_tostring(L, -2)), "");
        CHECK_EQ(lua_tointeger(L, -1), 8);
        lua_pop(L, 3);

        // Native codegen tail call shadow frame
        if (luau_codegen_supported())
        {
            StateRef nativeState(luaL_newstate(), lua_close);
            lua_State* NL = nativeState.get();
            luaL_openlibs(NL);
            luau_codegen_create(NL);

            size_t bytecodeSize = 0;
            char* bytecode = luau_compile(shadow_test.data(), shadow_test.size(), nullptr, &bytecodeSize);
            REQUIRE(bytecode);
            int loadRes = luau_load(NL, "=tco_test", bytecode, bytecodeSize, 0);
            free(bytecode);
            REQUIRE(loadRes == 0);
            luau_codegen_compile(NL, -1);

            CHECK(lua_pcall(NL, 0, 14, 0) == LUA_OK);
            CHECK_EQ(std::string(lua_tostring(NL, -14)), "tco_test");
            CHECK_EQ(std::string(lua_tostring(NL, -13)), "target");
            CHECK(lua_toboolean(NL, -12) == 1);
            CHECK(lua_toboolean(NL, -11) == 0);
            CHECK_EQ(std::string(lua_tostring(NL, -10)), "tco_test");
            CHECK_EQ(lua_tointeger(NL, -9), 9);
            CHECK_EQ(std::string(lua_tostring(NL, -8)), "tail_caller");
            CHECK_EQ(lua_tointeger(NL, -7), 2);
            CHECK(lua_toboolean(NL, -6) == 1);
            CHECK(lua_toboolean(NL, -5) == 0);
            CHECK(lua_toboolean(NL, -4) == 1);
            CHECK(lua_toboolean(NL, -3) == 1);
            CHECK_EQ(std::string(lua_tostring(NL, -2)), "outer");
            CHECK(lua_toboolean(NL, -1) == 0);
            lua_pop(NL, 14);
        }
    }
}

TEST_CASE("SaltedInterningTable")
{
    extern unsigned int luaS_hash(const char* str, size_t len); // internal function, declared in lstring.h

    // every one of these strings hashes to the same low bits and lands in one bucket of an unsalted table
    std::vector<std::string> colliding;
    for (unsigned int i = 0; colliding.size() < 500; i++)
    {
        std::string s = "s" + std::to_string(i);
        if ((luaS_hash(s.data(), s.size()) & 0xfff) == 0)
            colliding.push_back(s);
    }

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    lua_createtable(L, int(colliding.size()), 0);

    std::vector<const char*> pointers;
    for (size_t i = 0; i < colliding.size(); i++)
    {
        lua_pushlstring(L, colliding[i].data(), colliding[i].size());
        pointers.push_back(lua_tostring(L, -1));
        lua_rawseti(L, -2, int(i) + 1);
    }

    lua_setpointerencodekey(L, 111111, 222222, 333333, 444444);

    // interning still finds the strings made before the key was set
    for (size_t i = 0; i < colliding.size(); i++)
    {
        lua_pushlstring(L, colliding[i].data(), colliding[i].size());
        CHECK(lua_tostring(L, -1) == pointers[i]);
        lua_pop(L, 1);
    }

    int longest = 0;
    for (int i = 0; i < L->global->strt.size; i++)
    {
        int length = 0;
        for (TString* s = L->global->strt.hash[i]; s; s = s->next)
            length++;
        longest = length > longest ? length : longest;
    }
    CHECK(longest < 16);

    // the collector unlinks strings from their salted buckets, and the table shrinks
    lua_pop(L, 1);
    lua_gc(L, LUA_GCCOLLECT, 0);
    lua_gc(L, LUA_GCCOLLECT, 0);
    lua_pushlstring(L, colliding[0].data(), colliding[0].size());
    CHECK(colliding[0] == lua_tostring(L, -1));
}

TEST_SUITE_END();

// Luwu bundles: an embedder packs and unpacks bundles with no Lua frame
TEST_CASE("BundleCApi")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
    };

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    lua_pushnumber(L, 1);
    lua_pushstring(L, "x");
    lua_packbundle(L, 2);
    REQUIRE(lua_gettop(L) == 1);
    CHECK(std::string(lua_getclassname(L, -1)) == "Bundle2");
    CHECK(std::string(luaL_tolstring(L, -1, nullptr)) == ".(1, \"x\")");
    lua_pop(L, 1);

    REQUIRE(lua_unpackbundle(L, -1) == 2);
    CHECK(lua_tonumber(L, -2) == 1);
    CHECK(std::string(lua_tostring(L, -1)) == "x");
    lua_settop(L, 0);

    // anything else isn't a bundle, and pushes nothing
    lua_newtable(L);
    CHECK(!lua_isbundle(L, -1));
    CHECK(lua_unpackbundle(L, -1) == -1);
    CHECK(lua_gettop(L) == 1);
    lua_settop(L, 0);

    lua_packbundle(L, 0);
    CHECK(lua_isbundle(L, -1));
    CHECK(lua_unpackbundle(L, -1) == 0);
    lua_settop(L, 0);

    // past six values, any size is a `BigBundle`
    for (int i = 0; i < 13; i++)
        lua_pushnumber(L, i);
    lua_packbundle(L, 13);
    CHECK(std::string(lua_getclassname(L, -1)) == "BigBundle");
    REQUIRE(lua_unpackbundle(L, -1) == 13);
    CHECK(lua_tonumber(L, -1) == 12);
    lua_settop(L, 0);

    std::string tooMany = classesCApiProtected(
        L,
        [](lua_State* L)
        {
            lua_checkstack(L, 1025);
            for (int i = 0; i < 1025; i++)
                lua_pushnumber(L, i);
            lua_packbundle(L, 1025);
        }
    );
    CHECK(tooMany == "lua_packbundle: a bundle holds at most 1024 values, but got 1025");
}

// Luwu bundles: an embedder can open the bundle library while a collection is marking, and its classes survive the cycle
TEST_CASE("BundleLibraryOpenedMidCollection")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::LuwuNonePrimitive, true},
    };

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    {
        ScopedFastFlag noBundles{FFlag::DebugLuwuBundles, false};
        luaL_openlibs(L);
    }
    ScopedFastFlag bundles{FFlag::DebugLuwuBundles, true};

    lua_gc(L, LUA_GCSETSTEPSIZE, 1);
    while (L->global->gcstate != GCSpropagate)
        lua_gc(L, LUA_GCSTEP, 0);

    lua_pushcfunction(L, luaopen_bundle, nullptr);
    lua_call(L, 0, 0);

    while (L->global->gcstate != GCSpause)
        lua_gc(L, LUA_GCSTEP, 0);

    // a freed class's block starts with the allocator's free list link instead of its header
    for (int i = 0; i < LUWU_BUILTIN__COUNT; i++)
    {
        if (Class* cls = L->global->builtinclasses[i])
            CHECK(cls->tt == LUA_TCLASS);
    }

    lua_getglobal(L, "bundle");
    lua_getfield(L, -1, "pack");
    lua_pushnumber(L, 1);
    lua_pushnumber(L, 2);
    lua_call(L, 2, 1);
    CHECK(strcmp(luaL_tolstring(L, -1, nullptr), ".(1, 2)") == 0);
}

// Luwu collections: a host writes entries straight into a `Vec`'s storage and reads them through a view that a later
// change doesn't touch
TEST_CASE("CollectionsHostCApi")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuRuntimeTypesLibrary, true},
    };

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    SUBCASE("lua_newvec gives storage the host fills, and Luwu code reads it")
    {
        double* numbers = static_cast<double*>(lua_newvec(L, LUA_VECNUMBER, 1000));
        REQUIRE(numbers);
        for (int i = 0; i < 1000; i++)
            numbers[i] = i + 1;
        lua_setveccount(L, -1, 1000);
        lua_setglobal(L, "numbers");

        REQUIRE(runNativeClassSource(L, "numbers:push(1001) return numbers:sum(), #numbers, typeof(numbers), numbers.type == types.number", 4) == LUA_OK);
        CHECK(lua_tonumber(L, -4) == 1001 * 1002 / 2);
        CHECK(lua_tonumber(L, -3) == 1001);
        CHECK(strcmp(lua_tostring(L, -2), "vec") == 0);
        CHECK(lua_toboolean(L, -1));

        CHECK(lua_newvec(L, 99, 4) == nullptr);
        CHECK(lua_newvec(L, LUA_VECNUMBER, -1) == nullptr);
    }

    SUBCASE("lua_vecdata appends to a container, a wrapped VecDeque included")
    {
        const char* source = R"(
            local ring = collections.VecDeque()
            for i = 1, 6 do ring:pushback(i) end
            for _ = 1, 3 do ring:popfront() end
            for i = 7, 9 do ring:pushback(i) end
            ring:pushfront(3)
            return ring, collections.Vec("a"), collections.Vec()
        )";
        REQUIRE(runNativeClassSource(L, source, 3) == LUA_OK);

        int count = 0;
        double* numbers = static_cast<double*>(lua_vecdata(L, -3, LUA_VECNUMBER, 100, &count));
        REQUIRE(numbers);
        REQUIRE(count == 7);
        for (int i = 0; i < count; i++)
            CHECK(numbers[i] == i + 3);
        for (int i = count; i < 100; i++)
            numbers[i] = i + 3;
        lua_setveccount(L, -3, 100);

        CHECK(lua_vecdata(L, -2, LUA_VECNUMBER, 4, &count) == nullptr);
        double* fresh = static_cast<double*>(lua_vecdata(L, -1, LUA_VECNUMBER, 2, &count));
        REQUIRE(fresh);
        CHECK(count == 0);
        fresh[0] = 0.5;
        lua_setveccount(L, -1, 1);

        lua_setglobal(L, "fresh");
        lua_pop(L, 1);
        lua_setglobal(L, "ring");
        REQUIRE(runNativeClassSource(L, "return ring:sum(), ring:back(), fresh:at(1), fresh.type == types.number", 4) == LUA_OK);
        CHECK(lua_tonumber(L, -4) == (3 + 102) * 100 / 2);
        CHECK(lua_tonumber(L, -3) == 102);
        CHECK(lua_tonumber(L, -2) == 0.5);
        CHECK(lua_toboolean(L, -1));
    }

    SUBCASE("a view keeps its entries while Luwu code changes the container, and outlives it")
    {
        REQUIRE(runNativeClassSource(L, "return collections.Vec(1, 2, 3)", 1) == LUA_OK);
        lua_VecView view;
        REQUIRE(lua_vecview(L, -1, LUA_VECNUMBER, &view));
        REQUIRE(view.count == 3);
        lua_setglobal(L, "numbers");

        REQUIRE(runNativeClassSource(L, "numbers:set(1, 10) numbers:fill(7) numbers:push(4) return numbers:sum()", 1) == LUA_OK);
        CHECK(lua_tonumber(L, -1) == 25);
        const double* data = static_cast<const double*>(view.data);
        CHECK((data[0] == 1 && data[1] == 2 && data[2] == 3));

        lua_pushnil(L);
        lua_setglobal(L, "numbers");
        lua_gc(L, LUA_GCCOLLECT, 0);
        CHECK(data[2] == 3);
        lua_releasevecview(L, &view);
        CHECK(view.data == nullptr);

        lua_VecView empty;
        REQUIRE(runNativeClassSource(L, "return collections.Vec(), collections.Vec('a')", 2) == LUA_OK);
        CHECK(lua_vecview(L, -2, LUA_VECNUMBER, &empty));
        CHECK(empty.count == 0);
        lua_releasevecview(L, &empty);
        CHECK(!lua_vecview(L, -1, LUA_VECNUMBER, &empty));
    }
}

// Luwu Tags (rfcs/tags.md): lua_newobject has nothing that finishes a tag's constructor after a yield
TEST_CASE("TagConstructorCannotYieldOutOfNewObject")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::LuwuDefaultArguments, true}, {FFlag::DebugLuwuTags, true}};

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    const char* source = "tag Wait(value: unknown = coroutine.yield())\nWait_ = Wait\n";
    size_t bytecodeSize = 0;
    char* bytecode = luwu_compile(source, strlen(source), nullptr, &bytecodeSize);
    int loadResult = luau_load(L, "=YieldingConstruction", bytecode, bytecodeSize, 0);
    free(bytecode);
    REQUIRE(loadResult == 0);
    REQUIRE(lua_pcall(L, 0, 0, 0) == LUA_OK);

    lua_State* T = lua_newthread(L);
    lua_pushcclosurek(
        T,
        [](lua_State* T)
        {
            lua_newobject(T, 1);
            return 1;
        },
        "construct",
        0,
        [](lua_State* T, int)
        {
            return 1;
        }
    );
    lua_getglobal(T, "Wait_");
    CHECK(lua_resume(T, nullptr, 1) == LUA_ERRRUN);
    CHECK(strstr(lua_tostring(T, -1), "yield") != nullptr);
}

// Calls `call` on a stack holding only the global `value` and expects an error containing `message`
static void checkHostCallRaises(lua_State* L, lua_CFunction call, const char* message)
{
    int top = lua_gettop(L);
    lua_pushcfunction(L, call, "call");
    lua_getglobal(L, "value");
    REQUIRE(lua_pcall(L, 1, 0, 0) == LUA_ERRRUN);
    CAPTURE(lua_tostring(L, -1));
    CHECK(strstr(lua_tostring(L, -1), message) != nullptr);
    lua_settop(L, top);
}

// Luwu collections: a host can't reach a container's storage block or have an `OrderedMap` read as a table
TEST_CASE("CollectionsHostCannotCorruptStorage")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
    };

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    const char* source = R"(
        value = collections.OrderedMap()
        for i = 1, 300 do value:set(`k{i}`, i) end
        value:remove("k7")
        class Copy storage = 0 end
        Copier = Copy
        function verify()
            assert(#value == 299 and value:at(7) == "k8" and value:get("k300") == 300 and value:index("k300") == 299)
            local count = 0
            for key, entry in value do
                count += 1
                assert(key == `k{entry}`)
            end
            assert(count == 299)
        end
    )";
    REQUIRE(runNativeClassSource(L, source, 0) == LUA_OK);

    SUBCASE("the storage field can't be read, written, or copied")
    {
        for (const char* made : {"value = value", "value = collections.Vec(1, 2)", "value = collections.VecDeque(1, 2)"})
        {
            REQUIRE(runNativeClassSource(L, made, 0) == LUA_OK);
            const char* message = "'storage' is a private member";
            checkHostCallRaises(L, [](lua_State* L) { return lua_getfield(L, 1, "storage"), 0; }, message);
            checkHostCallRaises(
                L,
                [](lua_State* L)
                {
                    lua_pushstring(L, "storage");
                    return lua_gettable(L, 1), 0;
                },
                message
            );
            checkHostCallRaises(
                L,
                [](lua_State* L)
                {
                    lua_pushnil(L);
                    return lua_setfield(L, 1, "storage"), 0;
                },
                message
            );
            checkHostCallRaises(
                L,
                [](lua_State* L)
                {
                    lua_pushstring(L, "storage");
                    lua_pushlightuserdata(L, L);
                    return lua_settable(L, 1), 0;
                },
                message
            );
            checkHostCallRaises(
                L,
                [](lua_State* L)
                {
                    lua_getglobal(L, "Copier");
                    lua_pushvalue(L, 1);
                    return lua_newobject(L, -2), 0;
                },
                message
            );
        }
    }

    SUBCASE("a function for tables raises")
    {
        const lua_CFunction calls[] = {
            [](lua_State* L)
            {
                lua_pushnil(L);
                return lua_next(L, 1), 0;
            },
            [](lua_State* L) { return lua_rawiter(L, 1, 0), 0; },
            [](lua_State* L)
            {
                lua_pushstring(L, "k1");
                return lua_rawget(L, 1), 0;
            },
            [](lua_State* L) { return lua_rawgeti(L, 1, 1), 0; },
            [](lua_State* L) { return lua_rawgetfield(L, 1, "k1"), 0; },
            [](lua_State* L) { return lua_rawgetptagged(L, 1, L, 0), 0; },
            [](lua_State* L)
            {
                lua_pushstring(L, "k1");
                lua_pushnumber(L, 1);
                return lua_rawset(L, 1), 0;
            },
            [](lua_State* L)
            {
                lua_pushnumber(L, 1);
                return lua_rawseti(L, 1, 1), 0;
            },
            [](lua_State* L)
            {
                lua_pushnumber(L, 1);
                return lua_rawsetfield(L, 1, "k1"), 0;
            },
            [](lua_State* L)
            {
                lua_pushnumber(L, 1);
                return lua_rawsetptagged(L, 1, L, 0), 0;
            },
            [](lua_State* L) { return lua_setreadonly(L, 1, true), 0; },
            [](lua_State* L) { return lua_getreadonly(L, 1), 0; },
            [](lua_State* L) { return lua_setsafeenv(L, 1, true), 0; },
            [](lua_State* L) { return lua_cleartable(L, 1), 0; },
            [](lua_State* L) { return lua_clonetable(L, 1), 0; },
            [](lua_State* L)
            {
                lua_newtable(L);
                lua_pushvalue(L, 1);
                return lua_setmetatable(L, -2), 0;
            },
            [](lua_State* L)
            {
                lua_pushcfunction(L, [](lua_State*) { return 0; }, "f");
                lua_pushvalue(L, 1);
                return lua_setfenv(L, -2), 0;
            },
            [](lua_State* L) { return lua_replace(L, LUA_GLOBALSINDEX), 0; },
        };
        for (lua_CFunction call : calls)
            checkHostCallRaises(L, call, "expected a table, got orderedmap");

        checkHostCallRaises(
            L,
            [](lua_State* L)
            {
                lua_newtable(L);
                return lua_setmetatable(L, 1), 0;
            },
            "cannot set the metatable"
        );
        checkHostCallRaises(L, [](lua_State* L) { return luaL_checktype(L, 1, LUA_TTABLE), 0; }, "table expected, got orderedmap");
        checkHostCallRaises(L, [](lua_State* L) { return luaL_checkudata(L, 1, "Handle"), 0; }, "Handle expected, got orderedmap");
        checkHostCallRaises(L, [](lua_State* L) { return luaL_checkbuffer(L, 1, nullptr), 0; }, "buffer expected, got orderedmap");
        checkHostCallRaises(L, [](lua_State* L) { return lua_getfieldcount(L, 1), 0; }, "is a builtin class");
        checkHostCallRaises(L, [](lua_State* L) { return lua_getfieldslot(L, 1, 1), 0; }, "is a builtin class");
        checkHostCallRaises(
            L,
            [](lua_State* L)
            {
                lua_pushnil(L);
                return lua_setfieldslot(L, 1, 1), 0;
            },
            "is a builtin class"
        );

        lua_getglobal(L, "value");
        int count = 0;
        lua_VecView view;
        CHECK(lua_touserdata(L, -1) == nullptr);
        CHECK(lua_tolightuserdata(L, -1) == nullptr);
        CHECK(lua_tonativeobject(L, -1) == nullptr);
        CHECK(lua_tobuffer(L, -1, nullptr) == nullptr);
        CHECK(lua_unpackbundle(L, -1) == -1);
        CHECK(lua_vecdata(L, -1, LUA_VECNUMBER, 4, &count) == nullptr);
        CHECK(!lua_vecview(L, -1, LUA_VECNUMBER, &view));
        CHECK(!lua_getmetatable(L, -1));
        lua_pop(L, 1);
        REQUIRE(runNativeClassSource(L, "verify()", 0) == LUA_OK);
    }

    SUBCASE("lua_newobject runs the constructor")
    {
        lua_getglobal(L, "collections");
        lua_getfield(L, -1, "OrderedMap");
        lua_pushstring(L, "key");
        lua_pushnumber(L, 5);
        lua_packbundle(L, 2);
        lua_newobject(L, -2);
        lua_setglobal(L, "made");
        REQUIRE(runNativeClassSource(L, "made:set(1, 2) assert(made:get('key') == 5 and #made == 2)", 0) == LUA_OK);
    }

    SUBCASE("light userdata keys with different tags are different keys, as in a table")
    {
        static char bytes[64];
        for (int i = 0; i < 64; i++)
        {
            for (int tag = 0; tag < 3; tag++)
            {
                lua_getglobal(L, "value");
                lua_getfield(L, -1, "set");
                lua_insert(L, -2);
                lua_pushlightuserdatatagged(L, bytes + i, tag);
                lua_pushnumber(L, i * 3 + tag);
                REQUIRE(lua_pcall(L, 3, 0, 0) == LUA_OK);
            }
        }
        for (int i = 0; i < 64; i++)
        {
            for (int tag = 0; tag < 4; tag++)
            {
                lua_getglobal(L, "value");
                lua_getfield(L, -1, "get");
                lua_insert(L, -2);
                lua_pushlightuserdatatagged(L, bytes + i, tag);
                REQUIRE(lua_pcall(L, 2, 1, 0) == LUA_OK);
                CHECK(lua_isnil(L, -1) == (tag == 3));
                CHECK((tag == 3 || lua_tonumber(L, -1) == i * 3 + tag));
                lua_pop(L, 1);
            }
        }
    }

    SUBCASE("opening the library again leaves the old maps usable or raises")
    {
        REQUIRE(runNativeClassSource(L, "old = value oldset = value.set", 0) == LUA_OK);
        lua_pushcfunction(L, luaopen_collections, "open");
        REQUIRE(lua_pcall(L, 0, 0, 0) == LUA_OK);
        lua_gc(L, LUA_GCCOLLECT, 0);
        const char* source = R"(
            for i = 1, 40 do pcall(oldset, old, i, i) pcall(function() old:set(i, i) old:remove(i) for _ in old do end end) end
            local map = collections.OrderedMap()
            map:set(old, map)
            assert(map:get(old) == map)
        )";
        REQUIRE(runNativeClassSource(L, source, 0) == LUA_OK);
    }

    // a full collection validates the heap in a build with HARDMEMTESTS
    lua_gc(L, LUA_GCCOLLECT, 0);
}

// Luwu collections: the collector frees the block of an `OrderedMap` and removed keys and values, and nothing a map still holds
TEST_CASE("CollectionsOrderedMapMemory")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
    };

    static int alive;
    alive = 0;

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);
    lua_pushcfunction(
        L,
        [](lua_State* L)
        {
            alive++;
            lua_newuserdatadtor(L, 16, [](lua_State*, void*) { alive--; });
            return 1;
        },
        "tracked"
    );
    lua_setglobal(L, "tracked");
    lua_pushcfunction(
        L,
        [](lua_State* L)
        {
            lua_pushnumber(L, alive);
            return 1;
        },
        "alive"
    );
    lua_setglobal(L, "alive");
    lua_pushcfunction(
        L,
        [](lua_State* L)
        {
            lua_gc(L, luaL_optboolean(L, 1, false) ? LUA_GCCOLLECT : LUA_GCSTEP, 0);
            return 0;
        },
        "collect"
    );
    lua_setglobal(L, "collect");

    SUBCASE("memory returns to where it was, in the category the map was made in")
    {
        const char* make = R"(
            for round = 1, 3 do
                for _, size in { 0, 1, 3, 8, 9, 16, 17, 129, 300, 1100 } do
                    local map = collections.OrderedMap()
                    for i = 1, size do map:set(if i % 2 == 0 then i else {}, map) end
                    for i = 2, size, 4 do map:remove(i) end
                    for i = 4, size, 4 do map:move(i, 1) end
                    map:set(map, bundle.pack(map))
                end
            end
        )";
        // the first run interns the strings and grows what stays
        REQUIRE(runNativeClassSource(L, make, 0) == LUA_OK);
        lua_gc(L, LUA_GCCOLLECT, 0);
        lua_gc(L, LUA_GCCOLLECT, 0);
        size_t before = lua_totalbytes(L, -1);
        for (int i = 0; i < 5; i++)
        {
            lua_setmemcat(L, 5 + i);
            REQUIRE(runNativeClassSource(L, make, 0) == LUA_OK);
            CHECK(lua_totalbytes(L, 5 + i) > 0);
            lua_setmemcat(L, 0);
            lua_gc(L, LUA_GCCOLLECT, 0);
            lua_gc(L, LUA_GCCOLLECT, 0);
            CHECK(lua_totalbytes(L, 5 + i) == 0);
        }
        CHECK(lua_totalbytes(L, -1) <= before);
    }

    SUBCASE("a map made in one category grows in it while another one is active")
    {
        lua_setmemcat(L, 9);
        REQUIRE(runNativeClassSource(L, "map = collections.OrderedMap() map:set(1, 1)", 0) == LUA_OK);
        lua_setmemcat(L, 0);
        size_t small = lua_totalbytes(L, 9);
        REQUIRE(runNativeClassSource(L, "for i = 1, 1000 do map:set(i, i) end", 0) == LUA_OK);
        CHECK(lua_totalbytes(L, 9) > small + 32000);
        REQUIRE(runNativeClassSource(L, "map = nil", 0) == LUA_OK);
        lua_gc(L, LUA_GCCOLLECT, 0);
        lua_gc(L, LUA_GCCOLLECT, 0);
        CHECK(lua_totalbytes(L, 9) == 0);
    }

    SUBCASE("keys and values live exactly as long as their entries, whatever the collector is doing")
    {
        // each write path gets a value nothing else holds between two steps of a collection
        const char* source = R"(
            local function run(size)
                local map = collections.OrderedMap()
                collect(true)
                local base = alive()
                for i = 1, size do
                    collect()
                    map:set(tracked(), tracked())
                    collect()
                    map:set(i, 0)
                    map:set(i, tracked())
                    collect()
                    map.set(map, i, tracked())
                    map:insert(math.random(#map), bundle.pack(tracked()), tracked())
                    collect()
                    map:insert(1, i, tracked())
                    if i % 5 == 0 then
                        map:move(i, #map)
                        map:swap(i, i - 1)
                    end
                end
                collect(true)
                assert(#map == size * 3 and alive() - base == size * 5, `{alive() - base} alive of {size * 5}`)
                for key, value in map do
                    assert(type(value) == "userdata")
                    assert(type(key) == "number" or type(key) == "userdata" or type(key[1]) == "userdata")
                end
                for i = 1, size do
                    assert(type(map:remove(i)) == "userdata")
                end
                collect(true)
                assert(alive() - base == size * 4, "removed values stay alive")
                while #map > 0 do
                    local key = map:at(math.random(#map))
                    assert(type(map:remove(key)) == "userdata")
                    key = nil
                end
                collect(true)
                assert(alive() == base, "removed keys stay alive")
            end
            for _, size in { 1, 3, 9, 45, 130, 400 } do run(size) end
        )";
        int status = runNativeClassSource(L, source, 0);
        if (status != LUA_OK)
            MESSAGE(lua_tostring(L, -1));
        REQUIRE(status == LUA_OK);
    }
}

// Luwu Native Classes: lua_implementtraits has nothing that finishes the class after an `__implemented` hook yields
TEST_CASE("ImplementedHookCannotYieldOutOfImplementTraits")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::LuwuNonePrimitive, true}};

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    const char* source = "trait Hooked\n    final function __implemented(cls)\n        coroutine.yield()\n    end\nend\nHooked_ = Hooked\n";
    size_t bytecodeSize = 0;
    char* bytecode = luwu_compile(source, strlen(source), nullptr, &bytecodeSize);
    int loadResult = luau_load(L, "=YieldingConstruction", bytecode, bytecodeSize, 0);
    free(bytecode);
    REQUIRE(loadResult == 0);
    REQUIRE(lua_pcall(L, 0, 0, 0) == LUA_OK);

    lua_State* T = lua_newthread(L);
    lua_pushcclosurek(
        T,
        [](lua_State* T)
        {
            lua_newclass(T, "@test/yield", "Gadget", nullptr, 0, 0);
            lua_getglobal(T, "Hooked_");
            lua_implementtraits(T, -2, 1);
            return 1;
        },
        "construct",
        0,
        [](lua_State* T, int)
        {
            return 1;
        }
    );
    CHECK(lua_resume(T, nullptr, 0) == LUA_ERRRUN);
    CHECK(strstr(lua_tostring(T, -1), "yield") != nullptr);
}

// Luwu Traits (rfcs/classes/traits.md): lua_newobject has nothing that finishes `__create` after a yield
TEST_CASE("TraitCreateCannotYieldOutOfNewObject")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    const char* source = "trait Make\n    function __create()\n        return coroutine.yield()\n    end\nend\nMake_ = Make\n";
    size_t bytecodeSize = 0;
    char* bytecode = luwu_compile(source, strlen(source), nullptr, &bytecodeSize);
    int loadResult = luau_load(L, "=YieldingConstruction", bytecode, bytecodeSize, 0);
    free(bytecode);
    REQUIRE(loadResult == 0);
    REQUIRE(lua_pcall(L, 0, 0, 0) == LUA_OK);

    lua_State* T = lua_newthread(L);
    lua_pushcclosurek(
        T,
        [](lua_State* T)
        {
            lua_newobject(T, 1);
            return 1;
        },
        "construct",
        0,
        [](lua_State* T, int)
        {
            return 1;
        }
    );
    lua_getglobal(T, "Make_");
    CHECK(lua_resume(T, nullptr, 1) == LUA_ERRRUN);
    CHECK(strstr(lua_tostring(T, -1), "yield") != nullptr);
}

// Luwu Text: a host makes a `Text` from its UTF-8 bytes and appends more without making a string per piece
TEST_CASE("TextHostCApi")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuIntegers, true},
        {FFlag::DebugLuwuUnicodeText, true},
    };

    StateRef globalState(luaL_newstate(), lua_close);
    lua_State* L = globalState.get();
    luaL_openlibs(L);

    REQUIRE(lua_newtext(L, "caf\xC3\xA9", 5) == 1);
    CHECK(lua_textpush(L, -1, " e\xCC\x81", 4) == 1);
    CHECK(lua_textpush(L, -1, "", 0) == 1);
    lua_setglobal(L, "text");

    REQUIRE(runNativeClassSource(L, "return typeof(text), tostring(text), #text, text:at(6)", 4) == LUA_OK);
    CHECK(strcmp(lua_tostring(L, -4), "text") == 0);
    CHECK(strcmp(lua_tostring(L, -3), "caf\xC3\xA9 e\xCC\x81") == 0);
    CHECK(lua_tonumber(L, -2) == 6);
    CHECK(strcmp(lua_tostring(L, -1), "e\xCC\x81") == 0);
    lua_settop(L, 0);

    // invalid UTF-8 and values that aren't Texts change nothing
    lua_getglobal(L, "text");
    CHECK(lua_textpush(L, -1, "\xFF", 1) == 0);
    CHECK(lua_newtext(L, "a\xC3", 2) == 0);
    CHECK(lua_gettop(L) == 1);
    lua_pushstring(L, "plain");
    CHECK(lua_textpush(L, -1, "x", 1) == 0);
    REQUIRE(runNativeClassSource(L, "return tostring(text)", 1) == LUA_OK);
    CHECK(strcmp(lua_tostring(L, -1), "caf\xC3\xA9 e\xCC\x81") == 0);
}

TEST_CASE("TablePresizingLearnsFromTheLastTableOfASite")
{
    // Luwu table presizing: a NEWTABLE starts its table as long as the last table it made got, as long as that table
    // is alive. A collected last table is forgotten.
    const std::string source = R"(
local function make(n)
    local t = {}
    for i = 1, n do
        t[i] = i
    end
    return t
end
local filled = make(100)
local after_filled = make(0)
local after_empty = make(0)
local after_collected = (function()
    make(100)
    collect()
    return make(0)
end)()
-- a full collection that abandons an incremental mark halfway (luaC_fullgc) still forgets the dead table
local after_abandoned_mark = (function()
    step()
    make(100)
    collect()
    return make(0)
end)()
return filled, after_filled, after_empty, after_collected, after_abandoned_mark
)";

    for (bool native : {false, true})
    {
        if (native && !luau_codegen_supported())
            continue;

        StateRef globalState(luaL_newstate(), lua_close);
        lua_State* L = globalState.get();
        luaL_openlibs(L);

        lua_pushcfunction(
            L,
            [](lua_State* L)
            {
                lua_gc(L, LUA_GCCOLLECT, 0);
                return 0;
            },
            "collect"
        );
        lua_setglobal(L, "collect");
        lua_pushcfunction(
            L,
            [](lua_State* L)
            {
                lua_gc(L, LUA_GCSTEP, 1);
                return 0;
            },
            "step"
        );
        lua_setglobal(L, "step");

        size_t bytecodeSize = 0;
        char* bytecode = luwu_compile(source.data(), source.size(), nullptr, &bytecodeSize);
        int result = luau_load(L, "=TablePresizing", bytecode, bytecodeSize, 0);
        free(bytecode);
        REQUIRE(result == LUA_OK);

        if (native)
        {
            luau_codegen_create(L);
            luau_codegen_compile(L, -1);
        }

        int status = lua_pcall(L, 0, 5, 0);
        INFO(native);
        std::string error = status == LUA_OK ? "" : lua_tostring(L, -1);
        INFO(error);
        REQUIRE(status == LUA_OK);

        auto sizeArray = [&](int index)
        {
            return static_cast<const LuaTable*>(lua_topointer(L, index))->sizearray;
        };

        CHECK(sizeArray(-5) >= 100);
        CHECK(sizeArray(-4) >= 100);
        CHECK(sizeArray(-3) == 0);
        CHECK(sizeArray(-2) == 0);
        CHECK(sizeArray(-1) == 0);
    }
}
