// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "lua.h"
#include "lualib.h"
#include "luacode.h"

#include "Luau/BytecodeBuilder.h"
#include "Luau/CodeGen.h"
#include "Luau/Compiler.h"
#include "Luau/Parser.h"
#include "Luau/IrAnalysis.h"
#include "Luau/IrBuilder.h"
#include "Luau/IrDump.h"

#include "doctest.h"
#include "ScopedFlags.h"
#include "ConformanceIrHooks.h"

#include <memory>
#include <regex>
#include <sstream>
#include <string_view>

LUAU_FASTFLAG(DebugLuwuIntegers)
LUAU_FASTFLAG(LuauIntegerType2)
LUAU_FASTFLAG(LuwuClasses)
LUAU_FASTFLAG(DebugLuwuTags)
LUAU_FASTFLAG(LuwuNonePrimitive)
LUAU_FASTFLAG(LuwuTraits)
LUAU_FASTFLAG(DebugLuwuBuiltinClasses)
LUAU_FASTFLAG(DebugLuwuCompilerTrustsTypeAnnotations)
LUAU_FASTFLAG(DebugLuwuTryExpressions)
LUAU_FASTFLAG(DebugLuwuNestedDeclarations)
LUAU_FASTFLAG(DebugLuwuProperTailCalls)

#define ensureVectorSize3() \
    if constexpr (LUA_VECTOR_SIZE != 3) \
    return
#define ensureVectorFloat() \
    if constexpr (LUA_VECTOR_DOUBLE == 1) \
    return

// Luwu Classes (rfcs/classes): with classes on, an untyped table access also gets an object path in a fallback block.
// The table path is unchanged, but the extra blocks and values shift the numbering these expectations pin.
#define numberBlocksWithoutClasses() ScopedFastFlag luwuClassesOff{FFlag::LuwuClasses, false}

static void luauLibraryConstantLookup(const char* library, const char* member, Luau::CompileConstant* constant)
{
    // While 'vector' library constants are a Luau built-in, their constant value depends on the embedder LUA_VECTOR_SIZE value
    if (strcmp(library, "vector") == 0)
    {
        if (strcmp(member, "zero") == 0)
            return Luau::setCompileConstantVector(constant, 0.0f, 0.0f, 0.0f, 0.0f);

        if (strcmp(member, "one") == 0)
            return Luau::setCompileConstantVector(constant, 1.0f, 1.0f, 1.0f, 0.0f);
    }

    if (strcmp(library, "Vector3") == 0)
    {
        if (strcmp(member, "xAxis") == 0)
            return Luau::setCompileConstantVector(constant, 1.0f, 0.0f, 0.0f, 0.0f);

        if (strcmp(member, "yAxis") == 0)
            return Luau::setCompileConstantVector(constant, 0.0f, 1.0f, 0.0f, 0.0f);
    }

    if (strcmp(library, "test") == 0)
    {
        if (strcmp(member, "some_nil") == 0)
            return luau_set_compile_constant_nil(constant);

        if (strcmp(member, "some_boolean") == 0)
            return luau_set_compile_constant_boolean(constant, 1);

        if (strcmp(member, "some_number") == 0)
            return luau_set_compile_constant_number(constant, 4.75);

        if (strcmp(member, "some_vector") == 0)
            return luau_set_compile_constant_vector(constant, 1.0f, 2.0f, 4.0f, 8.0f);

        if (strcmp(member, "some_string") == 0)
            return luau_set_compile_constant_string(constant, "test", 4);
    }
}

static int luauLibraryTypeLookup(const char* library, const char* member)
{
    if (strcmp(library, "Vector3") == 0)
    {
        if (strcmp(member, "xAxis") == 0)
            return LuauBytecodeType::LBC_TYPE_VECTOR;

        if (strcmp(member, "yAxis") == 0)
            return LuauBytecodeType::LBC_TYPE_VECTOR;
    }

    return LuauBytecodeType::LBC_TYPE_ANY;
}

class LoweringFixture
{
public:
    LoweringFixture()
    {
        static const char* kUserdataCompileTypes[] = {"vec2", "color", "mat3", "vertex", nullptr};
        static const char* kLibrariesWithConstants[] = {"vector", "Vector3", "test", nullptr};

        compilationOptions.optimizationLevel = 2;
        compilationOptions.debugLevel = 1;
        compilationOptions.typeInfoLevel = 1;
        compilationOptions.vectorCtor = "vector";
        compilationOptions.vectorType = "vector";
        compilationOptions.vectorPrecision = 0;
        compilationOptions.userdataTypes = kUserdataCompileTypes;
        compilationOptions.librariesWithKnownMembers = kLibrariesWithConstants;
        compilationOptions.libraryMemberTypeCb = luauLibraryTypeLookup;
        compilationOptions.libraryMemberConstantCb = luauLibraryConstantLookup;

        compilationOptionsC.optimizationLevel = 2;
        compilationOptionsC.debugLevel = 1;
        compilationOptionsC.typeInfoLevel = 1;
        compilationOptionsC.vectorCtor = "vector";
        compilationOptionsC.vectorType = "vector";
        compilationOptionsC.vectorPrecision = 0;
        compilationOptionsC.userdataTypes = kUserdataCompileTypes;
        compilationOptionsC.librariesWithKnownMembers = kLibrariesWithConstants;
        compilationOptionsC.libraryMemberTypeCb = luauLibraryTypeLookup;
        compilationOptionsC.libraryMemberConstantCb = luauLibraryConstantLookup;

        assemblyOptions.compilationOptions.hooks.vectorAccessBytecodeType = vectorAccessBytecodeType;
        assemblyOptions.compilationOptions.hooks.vectorNamecallBytecodeType = vectorNamecallBytecodeType;
        assemblyOptions.compilationOptions.hooks.vectorAccess = vectorAccess;
        assemblyOptions.compilationOptions.hooks.vectorNamecall = vectorNamecall;

        assemblyOptions.compilationOptions.hooks.userdataAccessBytecodeType = userdataAccessBytecodeType;
        assemblyOptions.compilationOptions.hooks.userdataMetamethodBytecodeType = userdataMetamethodBytecodeType;
        assemblyOptions.compilationOptions.hooks.userdataNamecallBytecodeType = userdataNamecallBytecodeType;
        assemblyOptions.compilationOptions.hooks.userdataAccess = userdataAccess;
        assemblyOptions.compilationOptions.hooks.userdataMetamethod = userdataMetamethod;
        assemblyOptions.compilationOptions.hooks.userdataNamecall = userdataNamecall;

        // Runtime mapping is specifically created to NOT match the compilation mapping
        assemblyOptions.compilationOptions.userdataTypes = kUserdataRunTypes;

        assemblyOptions.outputBinary = false;
        assemblyOptions.includeAssembly = false;
        assemblyOptions.includeIr = true;
        assemblyOptions.includeOutlinedCode = false;
        assemblyOptions.includeIrTypes = false;
        assemblyOptions.includeRegSpills = false;

        assemblyOptions.includeIrPrefix = Luau::CodeGen::IncludeIrPrefix::No;
        assemblyOptions.includeUseInfo = Luau::CodeGen::IncludeUseInfo::No;
        assemblyOptions.includeCfgInfo = Luau::CodeGen::IncludeCfgInfo::No;
        assemblyOptions.includeRegFlowInfo = Luau::CodeGen::IncludeRegFlowInfo::No;
    }

    Luau::CompileOptions compilationOptions = {};
    luwu_CompileOptions compilationOptionsC = {};

    Luau::CodeGen::AssemblyOptions assemblyOptions = {};

    void initializeCodegen(lua_State* L)
    {
        if (Luau::CodeGen::isSupported())
        {
            // Type remapper requires the codegen runtime
            Luau::CodeGen::create(L);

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
        }
    }

    std::string getCodegenAssembly(
        const char* source,
        bool includeIrTypes = false,
        int debugLevel = 1,
        int optimizationLevel = 2,
        bool clipToFirstReturn = false
    )
    {
        // TODO: move this into a per-test setup
        compilationOptions.optimizationLevel = optimizationLevel;
        compilationOptions.debugLevel = debugLevel;
        assemblyOptions.includeIrTypes = includeIrTypes;

        Luau::Allocator allocator;
        Luau::AstNameTable names(allocator);
        Luau::ParseResult result = Luau::Parser::parse(source, strlen(source), names, allocator);

        if (!result.errors.empty())
            throw Luau::ParseErrors(result.errors);

        Luau::BytecodeBuilder bcb;
        Luau::compileOrThrow(bcb, result, names, compilationOptions);

        std::string bytecode = bcb.getBytecode();
        std::unique_ptr<lua_State, void (*)(lua_State*)> globalState(luaL_newstate(), lua_close);
        lua_State* L = globalState.get();

        initializeCodegen(L);

        if (luau_load(L, "name", bytecode.data(), bytecode.size(), 0) == 0)
        {
            // For IR, we don't care about assembly, but we want a stable target
            assemblyOptions.target = Luau::CodeGen::AssemblyOptions::Target::X64_SystemV;

            std::string result = Luau::CodeGen::getAssembly(L, -1, assemblyOptions, nullptr);

            if (Luau::CodeGen::isSupported())
            {
                // Checking that other target lower correctly as well
                assemblyOptions.target = Luau::CodeGen::AssemblyOptions::Target::A64;

                Luau::CodeGen::getAssembly(L, -1, assemblyOptions, nullptr);
            }

            if (clipToFirstReturn)
            {
                if (auto pos = result.find("RETURN"); pos != std::string::npos)
                {
                    if (auto newLine = result.find('\n', pos); newLine != std::string::npos)
                        return result.substr(0, newLine + 1);
                }
            }

            return result;
        }

        FAIL("Failed to load bytecode");
        return "";
    }

    std::string getCodegenAssemblyUsingCApi(const char* source, bool includeIrTypes = false, int debugLevel = 1)
    {
        // TODO: move this into a per-test setup
        compilationOptionsC.debugLevel = debugLevel;
        assemblyOptions.includeIrTypes = includeIrTypes;

        size_t bytecodeSize = 0;
        char* bytecode = luwu_compile(source, strlen(source), &compilationOptionsC, &bytecodeSize);
        REQUIRE(bytecode);

        std::unique_ptr<lua_State, void (*)(lua_State*)> globalState(luaL_newstate(), lua_close);
        lua_State* L = globalState.get();

        initializeCodegen(L);

        if (luau_load(L, "name", bytecode, bytecodeSize, 0) == 0)
        {
            free(bytecode);

            // For IR, we don't care about assembly, but we want a stable target
            assemblyOptions.target = Luau::CodeGen::AssemblyOptions::Target::X64_SystemV;

            return Luau::CodeGen::getAssembly(L, -1, assemblyOptions, nullptr);
        }

        free(bytecode);

        FAIL("Failed to load bytecode");
        return "";
    }

    std::string getCodegenHeader(const char* source)
    {
        std::string assembly = getCodegenAssembly(source, /* includeIrTypes */ true, /* debugLevel */ 2);

        // Skip functions until we get the last one
        while (assembly.find("; function ", 1) != std::string::npos)
            assembly = assembly.substr(assembly.find("; function ", 1));

        auto bytecodeStart = assembly.find("bb_bytecode_0:");

        if (bytecodeStart == std::string::npos)
            bytecodeStart = assembly.find("bb_0:");

        REQUIRE(bytecodeStart != std::string::npos);

        return assembly.substr(0, bytecodeStart);
    }
};

TEST_SUITE_BEGIN("IrLowering");

TEST_CASE_FIXTURE(LoweringFixture, "VectorReciprocal")
{
    ensureVectorFloat();

    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function vecrcp(a: vector)
    return 1 / a
end
)"),
        R"(
; function vecrcp(a) line 2
bb_0:
  CHECK_TAG R0, tvector, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %7 = FLOAT_TO_VEC 1
  %8 = LOAD_TVALUE R0, 0i, tvector
  %9 = DIV_VEC %7, %8
  %10 = TAG_VECTOR %9
  STORE_TVALUE R1, %10
  INTERRUPT 1u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "VectorComponentRead")
{
    ensureVectorFloat();
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function compsum(a: vector)
    return a.X + a.Y + a.Z
end
)"),
        R"(
; function compsum(a) line 2
bb_0:
  CHECK_TAG R0, tvector, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %6 = LOAD_FLOAT R0, 0i
  %7 = FLOAT_TO_NUM %6
  %12 = LOAD_FLOAT R0, 4i
  %13 = FLOAT_TO_NUM %12
  %22 = ADD_NUM %7, %13
  %27 = LOAD_FLOAT R0, 8i
  %28 = FLOAT_TO_NUM %27
  %37 = ADD_NUM %22, %28
  STORE_DOUBLE R1, %37
  STORE_TAG R1, tnumber
  INTERRUPT 8u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "VectorAdd")
{
    ensureVectorFloat();

    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function vec3add(a: vector, b: vector)
    return a + b
end
)"),
        R"(
; function vec3add(a, b) line 2
bb_0:
  CHECK_TAG R0, tvector, exit(entry)
  CHECK_TAG R1, tvector, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %10 = LOAD_TVALUE R0, 0i, tvector
  %11 = LOAD_TVALUE R1, 0i, tvector
  %12 = ADD_VEC %10, %11
  %13 = TAG_VECTOR %12
  STORE_TVALUE R2, %13
  INTERRUPT 1u
  RETURN R2, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "VectorMinus")
{
    ensureVectorFloat();

    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function vec3minus(a: vector)
    return -a
end
)"),
        R"(
; function vec3minus(a) line 2
bb_0:
  CHECK_TAG R0, tvector, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %6 = LOAD_TVALUE R0, 0i, tvector
  %7 = UNM_VEC %6
  %8 = TAG_VECTOR %7
  STORE_TVALUE R1, %8
  INTERRUPT 1u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "VectorSubMulDiv")
{
    ensureVectorFloat();

    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function vec3combo(a: vector, b: vector, c: vector, d: vector)
    return a * b - c / d
end
)"),
        R"(
; function vec3combo(a, b, c, d) line 2
bb_0:
  CHECK_TAG R0, tvector, exit(entry)
  CHECK_TAG R1, tvector, exit(entry)
  CHECK_TAG R2, tvector, exit(entry)
  CHECK_TAG R3, tvector, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %14 = LOAD_TVALUE R0, 0i, tvector
  %15 = LOAD_TVALUE R1, 0i, tvector
  %16 = MUL_VEC %14, %15
  %23 = LOAD_TVALUE R2, 0i, tvector
  %24 = LOAD_TVALUE R3, 0i, tvector
  %25 = DIV_VEC %23, %24
  %34 = SUB_VEC %16, %25
  %35 = TAG_VECTOR %34
  STORE_TVALUE R4, %35
  INTERRUPT 3u
  RETURN R4, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "VectorSubMulDiv2")
{
    ensureVectorFloat();

    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function vec3combo(a: vector)
    local tmp = a * a
    return (tmp - tmp) / (tmp + tmp)
end
)"),
        R"(
; function vec3combo(a) line 2
bb_0:
  CHECK_TAG R0, tvector, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %8 = LOAD_TVALUE R0, 0i, tvector
  %10 = MUL_VEC %8, %8
  %19 = SUB_VEC %10, %10
  %28 = ADD_VEC %10, %10
  %37 = DIV_VEC %19, %28
  %38 = TAG_VECTOR %37
  STORE_TVALUE R2, %38
  INTERRUPT 4u
  RETURN R2, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "VectorMulDivMixed")
{
    ensureVectorFloat();

    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function vec3combo(a: vector, b: vector, c: vector, d: vector)
    return a * 2 + b / 4 + 0.5 * c + 40 / d
end
)"),
        R"(
; function vec3combo(a, b, c, d) line 2
bb_0:
  CHECK_TAG R0, tvector, exit(entry)
  CHECK_TAG R1, tvector, exit(entry)
  CHECK_TAG R2, tvector, exit(entry)
  CHECK_TAG R3, tvector, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %12 = LOAD_TVALUE R0, 0i, tvector
  %14 = FLOAT_TO_VEC 2
  %15 = MUL_VEC %12, %14
  %20 = LOAD_TVALUE R1, 0i, tvector
  %22 = FLOAT_TO_VEC 4
  %23 = DIV_VEC %20, %22
  %32 = ADD_VEC %15, %23
  %37 = LOAD_TVALUE R2, 0i, tvector
  %39 = FLOAT_TO_VEC 0.5
  %40 = MUL_VEC %37, %39
  %49 = ADD_VEC %32, %40
  %55 = FLOAT_TO_VEC 40
  %56 = LOAD_TVALUE R3, 0i, tvector
  %57 = DIV_VEC %55, %56
  %66 = ADD_VEC %49, %57
  %67 = TAG_VECTOR %66
  STORE_TVALUE R4, %67
  INTERRUPT 7u
  RETURN R4, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "VectorLerp")
{
    ensureVectorFloat();

    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function vec3lerp(a: vector, b: vector, t: number)
    return vector.lerp(a, b, t)
end
)"),
        R"(
; function vec3lerp(a, b, t) line 2
bb_0:
  CHECK_TAG R0, tvector, exit(entry)
  CHECK_TAG R1, tvector, exit(entry)
  CHECK_TAG R2, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %18 = LOAD_TVALUE R0, 0i, tvector
  %19 = LOAD_TVALUE R1, 0i, tvector
  %20 = LOAD_DOUBLE R2
  %21 = NUM_TO_FLOAT %20
  %22 = FLOAT_TO_VEC %21
  %23 = FLOAT_TO_VEC 1
  %24 = SUB_VEC %19, %18
  %25 = MUL_VEC %24, %22
  %26 = ADD_VEC %25, %18
  %27 = SELECT_VEC %26, %19, %22, %23
  %28 = TAG_VECTOR %27
  STORE_TVALUE R3, %28
  INTERRUPT 8u
  RETURN R3, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "VectorMinMax")
{
    ensureVectorFloat();

    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function vecops(a: vector, b: vector)
    return vector.min(a, b), vector.max(a, b)
end
)"),
        R"(
; function vecops(a, b) line 2
bb_0:
  CHECK_TAG R0, tvector, exit(entry)
  CHECK_TAG R1, tvector, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %13 = LOAD_TVALUE R0, 0i, tvector
  %14 = LOAD_TVALUE R1, 0i, tvector
  %15 = MIN_VEC %14, %13
  %16 = TAG_VECTOR %15
  STORE_TVALUE R2, %16
  %28 = MAX_VEC %14, %13
  %29 = TAG_VECTOR %28
  STORE_TVALUE R3, %29
  INTERRUPT 14u
  RETURN R2, 2i
)"
    );
}
TEST_CASE_FIXTURE(LoweringFixture, "VectorFloorCeilAbs")
{
    ensureVectorFloat();

    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function vecops(a: vector)
    return vector.abs(a), vector.floor(a), vector.ceil(a)
end
)"),
        R"(
; function vecops(a) line 2
bb_0:
  CHECK_TAG R0, tvector, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %8 = LOAD_TVALUE R0, 0i, tvector
  %9 = ABS_VEC %8
  %10 = TAG_VECTOR %9
  STORE_TVALUE R1, %10
  %18 = FLOOR_VEC %8
  %19 = TAG_VECTOR %18
  STORE_TVALUE R2, %19
  %27 = CEIL_VEC %8
  %28 = TAG_VECTOR %27
  STORE_TVALUE R3, %28
  INTERRUPT 15u
  RETURN R1, 3i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "ExtraMathMemoryOperands")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(a: number, b: number, c: number, d: number, e: number)
    return math.floor(a) + math.ceil(b) + math.round(c) + math.sqrt(d) + math.abs(e)
end
)"),
        R"(
; function foo(a, b, c, d, e) line 2
bb_0:
  CHECK_TAG R0, tnumber, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  CHECK_TAG R2, tnumber, exit(entry)
  CHECK_TAG R3, tnumber, exit(entry)
  CHECK_TAG R4, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %17 = FLOOR_NUM R0
  %26 = CEIL_NUM R1
  %36 = ADD_NUM %17, %26
  %44 = ROUND_NUM R2
  %54 = ADD_NUM %36, %44
  %62 = SQRT_NUM R3
  %72 = ADD_NUM %54, %62
  %80 = ABS_NUM R4
  %90 = ADD_NUM %72, %80
  STORE_DOUBLE R5, %90
  STORE_TAG R5, tnumber
  INTERRUPT 29u
  RETURN R5, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "MathClampFallbackArguments")
{
    assemblyOptions.includeOutlinedCode = true;

    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function clamp(a: number, b: number)
    return math.clamp(0, a + 1, b - 1)
end
)"),
        R"(
; function clamp(a, b) line 2
bb_0:
  CHECK_TAG R0, tnumber, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  STORE_DOUBLE R3, 0
  STORE_TAG R3, tnumber
  %10 = LOAD_DOUBLE R0
  %11 = ADD_NUM %10, 1
  STORE_DOUBLE R4, %11
  STORE_TAG R4, tnumber
  %16 = LOAD_DOUBLE R1
  %17 = SUB_NUM %16, 1
  STORE_DOUBLE R5, %17
  STORE_TAG R5, tnumber
  CHECK_CMP_NUM %11, %17, le, bb_fallback_3
  %32 = MAX_NUM %11, 0
  %33 = MIN_NUM %17, %32
  STORE_DOUBLE R2, %33
  STORE_TAG R2, tnumber
  JUMP bb_4
bb_4:
  INTERRUPT 7u
  RETURN R2, 1i
bb_fallback_3:
  implicit CHECK_SAFE_ENV exit(3)
  GET_CACHED_IMPORT R2, K3 (nil), 2148534272u ('math'.'clamp'), 5u
  INTERRUPT 6u
  SET_SAVEDPC 7u
  CALL R2, 3i, 1i
  JUMP bb_4
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "AssertArgumentsLiveAtExit")
{
    assemblyOptions.includeOutlinedCode = true;
    assemblyOptions.includeRegFlowInfo = Luau::CodeGen::IncludeRegFlowInfo::Yes;

    // R6-R8 must stay live across argument preparation for the safeenv and assert exits
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
--!optimize 2
local function f(c)
  for i = 1, 2 do
    assert(c, i, i .. i or zz, {["x"] = assert})
  end
end
)"),
        R"(
; function f(c) line 3
bb_bytecode_0:
; in regs: R0
; out regs: R0, R1, R2, R3
  STORE_DOUBLE R3, 1
  STORE_TAG R3, tnumber
  STORE_DOUBLE R1, 2
  STORE_TAG R1, tnumber
  STORE_DOUBLE R2, 1
  STORE_TAG R2, tnumber
  JUMP bb_bytecode_1
bb_bytecode_1:
; in regs: R0, R1, R2, R3
; out regs: R0, R1, R2, R3, R5, R6, R7
  INTERRUPT 4u
  %14 = LOAD_TVALUE R0
  STORE_TVALUE R5, %14
  %16 = LOAD_TVALUE R3
  STORE_TVALUE R6, %16
  STORE_TVALUE R8, %16
  STORE_TVALUE R9, %16
  CHECK_TAG R3, tobject, bb_fallback_4
  %24 = LOAD_POINTER R3
  CHECK_STORAGE %24, 32i, bb_fallback_4
  TEXT_PUSH %24, R9, 1i, bb_fallback_4
  STORE_SPLIT_TVALUE R7, tobject, %24
  JUMP bb_5
bb_5:
; in regs: R0, R1, R2, R3, R5, R6, R7
; out regs: R0, R1, R2, R3, R5, R6, R7
  JUMP_IF_TRUTHY R7, bb_bytecode_2, bb_6
bb_6:
; in regs: R0, R1, R2, R3, R5, R6
; out regs: R0, R1, R2, R3, R5, R6, R7
  implicit CHECK_SAFE_ENV exit(10)
  GET_CACHED_IMPORT R7, K1 (nil), 1073741824u ('zz'), 11u
  JUMP bb_bytecode_2
bb_bytecode_2:
; in regs: R0, R1, R2, R3, R5, R6, R7
; out regs: R0, R1, R2, R3, R5, R6, R7, R8
  implicit CHECK_SAFE_ENV exit(12)
  SET_SAVEDPC 13u
  %41 = NEW_TABLE 0u, 1u
  STORE_POINTER R8, %41
  STORE_TAG R8, ttable
  CHECK_GC
  GET_CACHED_IMPORT R9, K3 (nil), 1075838976u ('assert'), 15u
  %49 = LOAD_POINTER R8
  %50 = GET_SLOT_NODE_ADDR %49, 16u, K4 ('x')
  CHECK_SLOT_MATCH %50, K4 ('x'), bb_fallback_7
  CHECK_READONLY %49, bb_fallback_7
  %53 = LOAD_TVALUE R9
  STORE_TVALUE %50, %53, 0i
  BARRIER_TABLE_FORWARD %49, R9, undef
  JUMP bb_8
bb_8:
; in regs: R0, R1, R2, R3, R5, R6, R7, R8
; out regs: R0, R1, R2, R3
  implicit CHECK_SAFE_ENV exit(18)
  CHECK_TRUTHY R5, R5, exit(19)
  JUMP bb_10
bb_10:
; in regs: R0, R1, R2, R3
; out regs: R0, R1, R2, R3
  CHECK_GC
  %73 = LOAD_DOUBLE R1
  %74 = LOAD_DOUBLE R3
  %75 = ADD_NUM %74, 1
  STORE_DOUBLE R3, %75
  JUMP_CMP_NUM %75, %73, le, bb_bytecode_1, bb_bytecode_3
bb_bytecode_3:
  INTERRUPT 23u
  RETURN R0, 0i
bb_fallback_4:
; in regs: R0, R1, R2, R3, R5, R6, R8, R9
; out regs: R0, R1, R2, R3, R5, R6, R7
  SET_SAVEDPC 9u
  CONCAT R8, 2u
  %32 = LOAD_TVALUE R8
  STORE_TVALUE R7, %32
  CHECK_GC
  JUMP bb_5
bb_fallback_7:
; in regs: R0, R1, R2, R3, R5, R6, R7, R8, R9
; out regs: R0, R1, R2, R3, R5, R6, R7, R8
  FALLBACK_SETTABLEKS 16u, R9, R8, K4 ('x')
  JUMP bb_8
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "MathClampConstantArgumentFallback")
{
    // Constant 'max' argument is not read by the fast path, but the fallback call reads it from the stack
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(x: number, lo: number)
    return math.clamp(x, lo, 2)
end
)"),
        R"(
; function foo(x, lo) line 2
bb_0:
  CHECK_TAG R0, tnumber, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  STORE_DOUBLE R5, 2
  STORE_TAG R5, tnumber
  %18 = LOAD_DOUBLE R1
  CHECK_CMP_NUM %18, 2, le, bb_fallback_3
  %22 = MAX_NUM %18, R0
  %23 = MIN_NUM 2, %22
  STORE_DOUBLE R2, %23
  STORE_TAG R2, tnumber
  JUMP bb_4
bb_4:
  INTERRUPT 8u
  RETURN R2, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "DseInitialStackState")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo()
    while {} do
        local _ = not _,{}
        _ = nil
    end
end
)"),
        R"(
; function foo() line 2
bb_bytecode_0:
  SET_SAVEDPC 1u
  %1 = NEW_TABLE 0u, 0u
  STORE_POINTER R0, %1
  STORE_TAG R0, ttable
  CHECK_GC
  JUMP bb_2
bb_2:
  implicit CHECK_SAFE_ENV exit(3)
  GET_CACHED_IMPORT R1, K1 (nil), 1073741824u ('_'), 4u
  SET_SAVEDPC 7u
  %14 = NEW_TABLE 0u, 0u
  STORE_POINTER R1, %14
  STORE_TAG R1, ttable
  STORE_TAG R0, tnil
  INTERRUPT 9u
  JUMP bb_bytecode_0
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "DseInitialStackState2")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(a)
    math.frexp(a)
    return a
end
)"),
        R"(
; function foo(a) line 2
bb_bytecode_0:
  implicit CHECK_SAFE_ENV exit(0)
  CHECK_TAG R0, tnumber, exit(1)
  FASTCALL 14u, R1, R0, 2i
  INTERRUPT 5u
  RETURN R0, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "StringCompare")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(a)
    return a == "test"
end
)"
               ),
        R"(
; function foo(a) line 2
bb_bytecode_0:
  %0 = LOAD_TAG R0
  %1 = LOAD_POINTER R0
  %2 = LOAD_POINTER K0 ('test')
  %3 = CMP_SPLIT_TVALUE %0, tstring, %1, %2, eq
  STORE_TAG R1, tboolean
  STORE_INT R1, %3
  JUMP bb_bytecode_2
bb_bytecode_2:
  INTERRUPT 4u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "StringCompareAnnotated")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(a: string)
    return a == "test"
end
)"
               ),
        R"(
; function foo(a) line 2
bb_0:
  CHECK_TAG R0, tstring, exit(entry)
  JUMP bb_4
bb_4:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %5 = LOAD_POINTER R0
  %6 = LOAD_POINTER K0 ('test')
  %7 = CMP_SPLIT_TVALUE tstring, tstring, %5, %6, eq
  STORE_TAG R1, tboolean
  STORE_INT R1, %7
  JUMP bb_bytecode_3
bb_bytecode_3:
  INTERRUPT 4u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "NilCompare")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(a)
    return a == nil
end
)"
               ),
        R"(
; function foo(a) line 2
bb_bytecode_0:
  %0 = LOAD_TAG R0
  %1 = CMP_TAG %0, tnil, eq
  STORE_TAG R1, tboolean
  STORE_INT R1, %1
  JUMP bb_bytecode_2
bb_bytecode_2:
  INTERRUPT 4u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "BooleanCompare")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(a)
    return { a == true, a == false, a ~= true, a ~= false }
end
)"
               ),
        R"(
; function foo(a) line 2
bb_bytecode_0:
  SET_SAVEDPC 1u
  %1 = NEW_TABLE 4u, 0u
  STORE_POINTER R1, %1
  STORE_TAG R1, ttable
  CHECK_GC
  %5 = LOAD_TAG R0
  %6 = LOAD_INT R0
  %7 = CMP_SPLIT_TVALUE %5, tboolean, %6, 1i, eq
  STORE_TAG R2, tboolean
  STORE_INT R2, %7
  JUMP bb_bytecode_2
bb_bytecode_2:
  %16 = CMP_SPLIT_TVALUE %5, tboolean, %6, 0i, eq
  STORE_TAG R3, tboolean
  STORE_INT R3, %16
  JUMP bb_bytecode_4
bb_bytecode_4:
  %25 = CMP_SPLIT_TVALUE %5, tboolean, %6, 1i, not_eq
  STORE_TAG R4, tboolean
  STORE_INT R4, %25
  JUMP bb_bytecode_6
bb_bytecode_6:
  %34 = CMP_SPLIT_TVALUE %5, tboolean, %6, 0i, not_eq
  STORE_TAG R5, tboolean
  STORE_INT R5, %34
  JUMP bb_bytecode_8
bb_bytecode_8:
  SETLIST 18u, R1, R2, 4i, 1u, 4u
  INTERRUPT 20u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "NumberCompare")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(a)
    return { a == 4.0, a ~= 3.0 }
end
)"
               ),
        R"(
; function foo(a) line 2
bb_bytecode_0:
  SET_SAVEDPC 1u
  %1 = NEW_TABLE 2u, 0u
  STORE_POINTER R1, %1
  STORE_TAG R1, ttable
  CHECK_GC
  %5 = LOAD_TAG R0
  %6 = LOAD_DOUBLE R0
  %7 = CMP_SPLIT_TVALUE %5, tnumber, %6, 4, eq
  STORE_TAG R2, tboolean
  STORE_INT R2, %7
  JUMP bb_bytecode_2
bb_bytecode_2:
  %16 = CMP_SPLIT_TVALUE %5, tnumber, %6, 3, not_eq
  STORE_TAG R3, tboolean
  STORE_INT R3, %16
  JUMP bb_bytecode_4
bb_bytecode_4:
  SETLIST 10u, R1, R2, 2i, 1u, 2u
  INTERRUPT 12u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "NumberCompare2")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(a, b, c)
    return { a == b, a ~= c }
end
)"
               ),
        R"(
; function foo(a, b, c) line 2
bb_bytecode_0:
  SET_SAVEDPC 1u
  %1 = NEW_TABLE 2u, 0u
  STORE_POINTER R3, %1
  STORE_TAG R3, ttable
  CHECK_GC
  CHECK_TAG R0, tnumber, bb_fallback_5
  CHECK_TAG R1, tnumber, bb_fallback_5
  %9 = LOAD_DOUBLE R0
  %10 = LOAD_DOUBLE R1
  %11 = CMP_SPLIT_TVALUE tnumber, tnumber, %9, %10, eq
  STORE_INT R4, %11
  STORE_TAG R4, tboolean
  JUMP bb_bytecode_2
bb_bytecode_2:
  CHECK_TAG R0, tnumber, bb_fallback_6
  CHECK_TAG R2, tnumber, bb_fallback_6
  %27 = LOAD_DOUBLE R0
  %28 = LOAD_DOUBLE R2
  %29 = CMP_SPLIT_TVALUE tnumber, tnumber, %27, %28, not_eq
  STORE_INT R5, %29
  STORE_TAG R5, tboolean
  JUMP bb_bytecode_4
bb_bytecode_4:
  SETLIST 10u, R3, R4, 2i, 1u, undef
  INTERRUPT 12u
  RETURN R3, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "NumberCompare3")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(a: number, b: number, c: number)
    return { a == b, a ~= c }
end
)"
               ),
        R"(
; function foo(a, b, c) line 2
bb_0:
  CHECK_TAG R0, tnumber, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  CHECK_TAG R2, tnumber, exit(entry)
  JUMP bb_6
bb_6:
  JUMP bb_bytecode_1
bb_bytecode_1:
  SET_SAVEDPC 1u
  %9 = NEW_TABLE 2u, 0u
  STORE_POINTER R3, %9
  STORE_TAG R3, ttable
  CHECK_GC
  %17 = LOAD_DOUBLE R0
  %18 = LOAD_DOUBLE R1
  %19 = CMP_SPLIT_TVALUE tnumber, tnumber, %17, %18, eq
  STORE_INT R4, %19
  STORE_TAG R4, tboolean
  JUMP bb_bytecode_3
bb_bytecode_3:
  %31 = LOAD_DOUBLE R2
  %32 = CMP_SPLIT_TVALUE tnumber, tnumber, %17, %31, not_eq
  STORE_INT R5, %32
  STORE_TAG R5, tboolean
  JUMP bb_bytecode_5
bb_bytecode_5:
  SETLIST 10u, R3, R4, 2i, 1u, 2u
  INTERRUPT 12u
  RETURN R3, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "TypeCompare")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(a)
    return type(a) == "number"
end
)"
               ),
        R"(
; function foo(a) line 2
bb_bytecode_0:
  implicit CHECK_SAFE_ENV exit(0)
  %2 = LOAD_TAG R0
  %10 = CMP_TAG %2, tnumber, eq
  STORE_TAG R1, tboolean
  STORE_INT R1, %10
  JUMP bb_bytecode_2
bb_bytecode_2:
  INTERRUPT 9u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "TypeofCompare")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(a)
    return typeof(a) == "number"
end
)"
               ),
        R"(
; function foo(a) line 2
bb_bytecode_0:
  implicit CHECK_SAFE_ENV exit(0)
  %9 = CMP_TAG R0, tnumber, eq
  STORE_TAG R1, tboolean
  STORE_INT R1, %9
  JUMP bb_bytecode_2
bb_bytecode_2:
  INTERRUPT 9u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "TypeofCompareCustom")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(a)
    return typeof(a) == "User"
end
)"
               ),
        R"(
; function foo(a) line 2
bb_bytecode_0:
  implicit CHECK_SAFE_ENV exit(0)
  %2 = GET_TYPEOF R0
  %8 = LOAD_POINTER K2 ('User')
  %9 = CMP_SPLIT_TVALUE tstring, tstring, %2, %8, eq
  STORE_TAG R1, tboolean
  STORE_INT R1, %9
  JUMP bb_bytecode_2
bb_bytecode_2:
  INTERRUPT 9u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "TypeCondition")
{
    // TODO: opportunity - bb_4 already made sure %1 == R0.tag is a number, check in bb_3 can be removed
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(a, b)
    if type(a) == "number" then
        return a + b
    end
    return nil
end
)"
               ),
        R"(
; function foo(a, b) line 2
bb_bytecode_0:
  implicit CHECK_SAFE_ENV exit(0)
  JUMP bb_4
bb_4:
  JUMP_EQ_TAG R0, tnumber, bb_3, bb_bytecode_1
bb_3:
  CHECK_TAG R0, tnumber, bb_fallback_5
  CHECK_TAG R1, tnumber, bb_fallback_5
  %16 = LOAD_DOUBLE R0
  %18 = ADD_NUM %16, R1
  STORE_DOUBLE R2, %18
  STORE_TAG R2, tnumber
  JUMP bb_6
bb_6:
  INTERRUPT 8u
  RETURN R2, 1i
bb_bytecode_1:
  STORE_TAG R2, tnil
  INTERRUPT 10u
  RETURN R2, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "TypeCondition2")
{
    // TODO: opportunity - bb_4 already made sure env is safe, check in bb_3 can be removed
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(a, b)
    if type(a) == "number" and type(b) == "number" then
        return a + b
    end
    return nil
end
)"
               ),
        R"(
; function foo(a, b) line 2
bb_bytecode_0:
  implicit CHECK_SAFE_ENV exit(0)
  JUMP bb_4
bb_4:
  JUMP_EQ_TAG R0, tnumber, bb_3, bb_bytecode_1
bb_3:
  implicit CHECK_SAFE_ENV exit(7)
  JUMP bb_7
bb_7:
  JUMP_EQ_TAG R1, tnumber, bb_6, bb_bytecode_1
bb_6:
  CHECK_TAG R0, tnumber, bb_fallback_8
  CHECK_TAG R1, tnumber, bb_fallback_8
  %28 = LOAD_DOUBLE R0
  %30 = ADD_NUM %28, R1
  STORE_DOUBLE R2, %30
  STORE_TAG R2, tnumber
  JUMP bb_9
bb_9:
  INTERRUPT 15u
  RETURN R2, 1i
bb_bytecode_1:
  STORE_TAG R2, tnil
  INTERRUPT 17u
  RETURN R2, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "AssertTypeGuard")
{
    // TODO: opportunity - CHECK_TRUTHY indirectly establishes that %1 is a number for CHECK_TAG in bb_5
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(a)
    assert(type(a) == "number")
    return a * 2
end
)"
               ),
        R"(
; function foo(a) line 2
bb_bytecode_0:
  implicit CHECK_SAFE_ENV exit(0)
  %2 = LOAD_TAG R0
  %3 = GET_TYPE %2, R0
  STORE_POINTER R3, %3
  STORE_TAG R3, tstring
  %10 = CMP_TAG %2, tnumber, eq
  STORE_TAG R2, tboolean
  STORE_INT R2, %10
  JUMP bb_bytecode_2
bb_bytecode_2:
  CHECK_TRUTHY tboolean, %10, exit(10)
  JUMP bb_5
bb_5:
  CHECK_TAG %2, tnumber, bb_fallback_6
  %32 = LOAD_DOUBLE R0
  %33 = ADD_NUM %32, %32
  STORE_DOUBLE R1, %33
  STORE_TAG R1, tnumber
  JUMP bb_7
bb_7:
  INTERRUPT 14u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "VectorConstantTag")
{
    ensureVectorFloat();

    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function vecrcp(a: vector)
    return vector(1, 2, 3) + a
end
)"),
        R"(
; function vecrcp(a) line 2
bb_0:
  CHECK_TAG R0, tvector, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %4 = LOAD_TVALUE K0 (1, 2, 3), 0i, tvector
  %11 = LOAD_TVALUE R0, 0i, tvector
  %12 = ADD_VEC %4, %11
  %13 = TAG_VECTOR %12
  STORE_TVALUE R1, %13
  INTERRUPT 2u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "VectorNamecall")
{
    // `return a:Abs()` lowers to a TAILCALL with proper tail calls on
    ScopedFastFlag noTailCalls{FFlag::DebugLuwuProperTailCalls, false};

    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function abs(a: vector)
    return a:Abs()
end
)"),
        R"(
; function abs(a) line 2
bb_0:
  CHECK_TAG R0, tvector, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  FALLBACK_NAMECALL 0u, R1, R0, K0 ('Abs')
  INTERRUPT 2u
  SET_SAVEDPC 3u
  CALL R1, 1i, -1i
  INTERRUPT 3u
  RETURN R1, -1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "VectorRandomProp")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(a: vector)
    return a.XX + a.YY + a.ZZ
end
)"),
        R"(
; function foo(a) line 2
bb_0:
  CHECK_TAG R0, tvector, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  FALLBACK_GETTABLEKS 0u, R3, R0, K0 ('XX')
  FALLBACK_GETTABLEKS 2u, R4, R0, K1 ('YY')
  CHECK_TAG R3, tnumber, bb_fallback_3
  CHECK_TAG R4, tnumber, bb_fallback_3
  %14 = LOAD_DOUBLE R3
  %16 = ADD_NUM %14, R4
  STORE_DOUBLE R2, %16
  STORE_TAG R2, tnumber
  JUMP bb_4
bb_4:
  FALLBACK_GETTABLEKS 5u, R3, R0, K2 ('ZZ')
  CHECK_TAG R2, tnumber, bb_fallback_5
  CHECK_TAG R3, tnumber, bb_fallback_5
  %30 = LOAD_DOUBLE R2
  %32 = ADD_NUM %30, R3
  STORE_DOUBLE R1, %32
  STORE_TAG R1, tnumber
  JUMP bb_6
bb_6:
  INTERRUPT 8u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "VectorCustomAccess")
{
    ensureVectorFloat();

    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function vec3magn(a: vector)
    return a.Magnitude * 3
end
)"),
        R"(
; function vec3magn(a) line 2
bb_0:
  CHECK_TAG R0, tvector, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %6 = LOAD_FLOAT R0, 0i
  %7 = LOAD_FLOAT R0, 4i
  %8 = LOAD_FLOAT R0, 8i
  %9 = MUL_FLOAT %6, %6
  %10 = MUL_FLOAT %7, %7
  %11 = MUL_FLOAT %8, %8
  %12 = ADD_FLOAT %9, %10
  %13 = ADD_FLOAT %12, %11
  %14 = SQRT_FLOAT %13
  %15 = FLOAT_TO_NUM %14
  %21 = MUL_NUM %15, 3
  STORE_DOUBLE R1, %21
  STORE_TAG R1, tnumber
  INTERRUPT 3u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "VectorCustomNamecall")
{
    ensureVectorFloat();


    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function vec3dot(a: vector, b: vector)
    return (a:Dot(b))
end
)"),
        R"(
; function vec3dot(a, b) line 2
bb_0:
  CHECK_TAG R0, tvector, exit(entry)
  CHECK_TAG R1, tvector, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %6 = LOAD_TVALUE R1, 0i, tvector
  %12 = LOAD_FLOAT R0, 0i
  %13 = EXTRACT_VEC %6, 0i
  %14 = MUL_FLOAT %12, %13
  %15 = LOAD_FLOAT R0, 4i
  %16 = EXTRACT_VEC %6, 1i
  %17 = MUL_FLOAT %15, %16
  %18 = LOAD_FLOAT R0, 8i
  %19 = EXTRACT_VEC %6, 2i
  %20 = MUL_FLOAT %18, %19
  %21 = ADD_FLOAT %14, %17
  %22 = ADD_FLOAT %21, %20
  %23 = FLOAT_TO_NUM %22
  STORE_DOUBLE R2, %23
  STORE_TAG R2, tnumber
  INTERRUPT 5u
  RETURN R2, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "VectorCustomNamecall2")
{
    ensureVectorFloat();


    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function vec3dot(a: vector)
    return (a:Dot(vector.create(1, 2, 3)))
end
)"),
        R"(
; function vec3dot(a) line 2
bb_0:
  CHECK_TAG R0, tvector, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %10 = LOAD_FLOAT R0, 0i
  %13 = LOAD_FLOAT R0, 4i
  %15 = ADD_FLOAT %13, %13
  %16 = LOAD_FLOAT R0, 8i
  %18 = MUL_FLOAT %16, 3
  %19 = ADD_FLOAT %10, %15
  %20 = ADD_FLOAT %19, %18
  %21 = FLOAT_TO_NUM %20
  STORE_DOUBLE R1, %21
  STORE_TAG R1, tnumber
  INTERRUPT 5u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "VectorCustomAccessChain")
{
    ensureVectorFloat();

    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(a: vector, b: vector)
    return a.Unit * b.Magnitude
end
)"),
        R"(
; function foo(a, b) line 2
bb_0:
  CHECK_TAG R0, tvector, exit(entry)
  CHECK_TAG R1, tvector, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %8 = LOAD_FLOAT R0, 0i
  %9 = LOAD_FLOAT R0, 4i
  %10 = LOAD_FLOAT R0, 8i
  %11 = MUL_FLOAT %8, %8
  %12 = MUL_FLOAT %9, %9
  %13 = MUL_FLOAT %10, %10
  %14 = ADD_FLOAT %11, %12
  %15 = ADD_FLOAT %14, %13
  %16 = SQRT_FLOAT %15
  %17 = DIV_FLOAT 1, %16
  %18 = MUL_FLOAT %8, %17
  %19 = MUL_FLOAT %9, %17
  %20 = MUL_FLOAT %10, %17
  STORE_VECTOR R3, %18, %19, %20
  STORE_TAG R3, tvector
  %25 = LOAD_FLOAT R1, 0i
  %26 = LOAD_FLOAT R1, 4i
  %27 = LOAD_FLOAT R1, 8i
  %28 = MUL_FLOAT %25, %25
  %29 = MUL_FLOAT %26, %26
  %30 = MUL_FLOAT %27, %27
  %31 = ADD_FLOAT %28, %29
  %32 = ADD_FLOAT %31, %30
  %33 = SQRT_FLOAT %32
  %41 = LOAD_TVALUE R3, 0i, tvector
  %44 = FLOAT_TO_VEC %33
  %45 = MUL_VEC %41, %44
  %46 = TAG_VECTOR %45
  STORE_TVALUE R2, %46
  INTERRUPT 5u
  RETURN R2, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "VectorCustomNamecallChain")
{
    ensureVectorFloat();


    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(n: vector, b: vector, t: vector)
    return n:Cross(t):Dot(b) + 1
end
)"),
        R"(
; function foo(n, b, t) line 2
bb_0:
  CHECK_TAG R0, tvector, exit(entry)
  CHECK_TAG R1, tvector, exit(entry)
  CHECK_TAG R2, tvector, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %8 = LOAD_TVALUE R2, 0i, tvector
  %14 = LOAD_FLOAT R0, 0i
  %15 = EXTRACT_VEC %8, 0i
  %16 = LOAD_FLOAT R0, 4i
  %17 = EXTRACT_VEC %8, 1i
  %18 = LOAD_FLOAT R0, 8i
  %19 = EXTRACT_VEC %8, 2i
  %20 = MUL_FLOAT %16, %19
  %21 = MUL_FLOAT %18, %17
  %22 = SUB_FLOAT %20, %21
  %23 = MUL_FLOAT %18, %15
  %24 = MUL_FLOAT %14, %19
  %25 = SUB_FLOAT %23, %24
  %26 = MUL_FLOAT %14, %17
  %27 = MUL_FLOAT %16, %15
  %28 = SUB_FLOAT %26, %27
  STORE_VECTOR R4, %22, %25, %28
  STORE_TAG R4, tvector
  %31 = LOAD_TVALUE R1, 0i, tvector
  %37 = LOAD_FLOAT R4, 0i
  %38 = EXTRACT_VEC %31, 0i
  %39 = MUL_FLOAT %37, %38
  %40 = LOAD_FLOAT R4, 4i
  %41 = EXTRACT_VEC %31, 1i
  %42 = MUL_FLOAT %40, %41
  %43 = LOAD_FLOAT R4, 8i
  %44 = EXTRACT_VEC %31, 2i
  %45 = MUL_FLOAT %43, %44
  %46 = ADD_FLOAT %39, %42
  %47 = ADD_FLOAT %46, %45
  %48 = FLOAT_TO_NUM %47
  %54 = ADD_NUM %48, 1
  STORE_DOUBLE R3, %54
  STORE_TAG R3, tnumber
  INTERRUPT 11u
  RETURN R3, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "VectorCustomNamecallChain2")
{
    ensureVectorFloat();


    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
type Vertex = {n: vector, b: vector}

local function foo(v: Vertex, t: vector)
    return v.n:Cross(t):Dot(v.b) + 1
end
)"),
        R"(
; function foo(v, t) line 4
bb_0:
  CHECK_TAG R0, ttable, exit(entry)
  CHECK_TAG R1, tvector, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %8 = LOAD_POINTER R0
  %9 = GET_SLOT_NODE_ADDR %8, 0u, K1 ('n')
  CHECK_SLOT_MATCH %9, K1 ('n'), bb_fallback_3
  %11 = LOAD_TVALUE %9, 0i
  STORE_TVALUE R3, %11
  JUMP bb_4
bb_4:
  %16 = LOAD_TVALUE R1, 0i, tvector
  CHECK_TAG R3, tvector, bb_exit_7
   ; exit sync: R5, {%16}
  %22 = LOAD_FLOAT R3, 0i
  %23 = EXTRACT_VEC %16, 0i
  %24 = LOAD_FLOAT R3, 4i
  %25 = EXTRACT_VEC %16, 1i
  %26 = LOAD_FLOAT R3, 8i
  %27 = EXTRACT_VEC %16, 2i
  %28 = MUL_FLOAT %24, %27
  %29 = MUL_FLOAT %26, %25
  %30 = SUB_FLOAT %28, %29
  %31 = MUL_FLOAT %26, %23
  %32 = MUL_FLOAT %22, %27
  %33 = SUB_FLOAT %31, %32
  %34 = MUL_FLOAT %22, %25
  %35 = MUL_FLOAT %24, %23
  %36 = SUB_FLOAT %34, %35
  STORE_VECTOR R3, %30, %33, %36
  %41 = LOAD_POINTER R0
  %42 = GET_SLOT_NODE_ADDR %41, 7u, K3 ('b')
  CHECK_SLOT_MATCH %42, K3 ('b'), bb_fallback_5
  %44 = LOAD_TVALUE %42, 0i
  STORE_TVALUE R5, %44
  JUMP bb_6
bb_6:
  CHECK_TAG R5, tvector, exit(9)
  %53 = LOAD_FLOAT R3, 0i
  %54 = LOAD_FLOAT R5, 0i
  %55 = MUL_FLOAT %53, %54
  %56 = LOAD_FLOAT R3, 4i
  %57 = LOAD_FLOAT R5, 4i
  %58 = MUL_FLOAT %56, %57
  %59 = LOAD_FLOAT R3, 8i
  %60 = LOAD_FLOAT R5, 8i
  %61 = MUL_FLOAT %59, %60
  %62 = ADD_FLOAT %55, %58
  %63 = ADD_FLOAT %62, %61
  %64 = FLOAT_TO_NUM %63
  %70 = ADD_NUM %64, 1
  STORE_DOUBLE R2, %70
  STORE_TAG R2, tnumber
  INTERRUPT 14u
  RETURN R2, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "VectorLoadFloatPropagation")
{
    ensureVectorFloat();
    ensureVectorSize3();

    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(t: vector)
    t = t * 2
    return vector.create(t.x, t.y, t.x)
end
)"),
        R"(
; function foo(t) line 2
bb_0:
  CHECK_TAG R0, tvector, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %6 = LOAD_TVALUE R0, 0i, tvector
  %8 = FLOAT_TO_VEC 2
  %9 = MUL_VEC %6, %8
  %14 = EXTRACT_VEC %9, 0i
  %20 = EXTRACT_VEC %9, 1i
  STORE_VECTOR R1, %14, %20, %14
  STORE_TAG R1, tvector
  INTERRUPT 11u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "VectorLibraryChain")
{
    ensureVectorFloat();

    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(a: vector, b: vector)
    return vector.normalize(a) * (vector.magnitude(b) + vector.dot(a, b))
end
)"),
        R"(
; function foo(a, b) line 2
bb_0:
  CHECK_TAG R0, tvector, exit(entry)
  CHECK_TAG R1, tvector, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %10 = LOAD_TVALUE R0, 0i, tvector
  %11 = DOT_VEC %10, %10
  %12 = SQRT_FLOAT %11
  %13 = DIV_FLOAT 1, %12
  %14 = FLOAT_TO_VEC %13
  %15 = MUL_VEC %10, %14
  %23 = LOAD_TVALUE R1, 0i, tvector
  %24 = DOT_VEC %23, %23
  %25 = SQRT_FLOAT %24
  %26 = FLOAT_TO_NUM %25
  %39 = DOT_VEC %10, %23
  %40 = FLOAT_TO_NUM %39
  %50 = ADD_NUM %26, %40
  %59 = NUM_TO_FLOAT %50
  %60 = FLOAT_TO_VEC %59
  %61 = MUL_VEC %15, %60
  %62 = TAG_VECTOR %61
  STORE_TVALUE R2, %62
  INTERRUPT 19u
  RETURN R2, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "VectorIdiv")
{
    ensureVectorFloat();
    ensureVectorSize3();

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(x: vector): vector
    x *= 1.5
    x -= x // 1
    x -= vector.create(0.5, 0.5, 0.5)
    return x
end
)"
               ),
        R"(
; function foo(x) line 2
bb_0:
  CHECK_TAG R0, tvector, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %6 = LOAD_TVALUE R0, 0i, tvector
  %8 = FLOAT_TO_VEC 1.5
  %9 = MUL_VEC %6, %8
  %16 = FLOAT_TO_VEC 1
  %17 = IDIV_VEC %9, %16
  %26 = SUB_VEC %9, %17
  %29 = LOAD_TVALUE K2 (0.5, 0.5, 0.5), 0i, tvector
  %37 = SUB_VEC %26, %29
  %38 = TAG_VECTOR %37
  STORE_TVALUE R0, %38
  INTERRUPT 5u
  RETURN R0, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "VectorNumberMixed1")
{
    ensureVectorFloat();

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(vectors: {vector}, i)
    local t = i / 100
    return vectors[i] * (1 - t)
end
)",
                   false,
                   1,
                   2,
                   true
               ),
        R"(
; function foo(vectors, i) line 2
bb_0:
  CHECK_TAG R0, ttable, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  CHECK_TAG R1, tnumber, bb_fallback_3
  %6 = LOAD_DOUBLE R1
  %7 = DIV_NUM %6, 100
  STORE_DOUBLE R2, %7
  STORE_TAG R2, tnumber
  JUMP bb_linear_11
bb_linear_11:
  %60 = LOAD_POINTER R0
  %62 = TRY_NUM_TO_INDEX %6, bb_fallback_5
  %63 = SUB_INT %62, 1i
  CHECK_ARRAY_SIZE %60, %63, bb_fallback_5
  CHECK_NO_METATABLE %60, bb_fallback_5
  %66 = GET_ARR_ADDR %60, %63
  %67 = LOAD_TVALUE %66
  STORE_TVALUE R4, %67
  %73 = SUB_NUM 1, %7
  CHECK_TAG R4, tvector, bb_exit_12
   ; exit sync: R5, {%73}
  %83 = NUM_TO_FLOAT %73
  %84 = FLOAT_TO_VEC %83
  %85 = MUL_VEC %67, %84
  %86 = TAG_VECTOR %85
  STORE_TVALUE R3, %86
  INTERRUPT 4u
  RETURN R3, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "VectorNumberMixed2")
{
    ensureVectorFloat();

    assemblyOptions.includeOutlinedCode = true;

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(vectors: {vector}, i: string, t: {})
    return vectors[i] * (1 - t)
end
)"
               ),
        R"(
; function foo(vectors, i, t) line 2
bb_0:
  CHECK_TAG R0, ttable, exit(entry)
  CHECK_TAG R1, tstring, exit(entry)
  CHECK_TAG R2, ttable, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  SET_SAVEDPC 1u
  GET_TABLE R4, R0, R1
  JUMP bb_fallback_3
bb_4:
  CHECK_TAG R4, tvector, exit(2)
  CHECK_TAG R5, tnumber, bb_fallback_5
  %24 = LOAD_TVALUE R4, 0i, tvector
  %25 = LOAD_DOUBLE R5
  %26 = NUM_TO_FLOAT %25
  %27 = FLOAT_TO_VEC %26
  %28 = MUL_VEC %24, %27
  %29 = TAG_VECTOR %28
  STORE_TVALUE R3, %29
  JUMP bb_6
bb_6:
  INTERRUPT 3u
  RETURN R3, 1i
bb_fallback_3:
  SET_SAVEDPC 2u
  DO_ARITH R5, K0 (1), R2, 9i
  JUMP bb_4
bb_fallback_5:
  SET_SAVEDPC 3u
  DO_ARITH R3, R4, R5, 10i
  JUMP bb_6
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "VectorReverseOps")
{
    ensureVectorFloat();

    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function vecrcp(a: vector)
    return vector(1, 2, 3) + a
end
)"),
        R"(
; function vecrcp(a) line 2
bb_0:
  CHECK_TAG R0, tvector, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %4 = LOAD_TVALUE K0 (1, 2, 3), 0i, tvector
  %11 = LOAD_TVALUE R0, 0i, tvector
  %12 = ADD_VEC %4, %11
  %13 = TAG_VECTOR %12
  STORE_TVALUE R1, %13
  INTERRUPT 2u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "UserDataGetIndex")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function getxy(a: Point)
    return a.x + a.y
end
)"),
        R"(
; function getxy(a) line 2
bb_0:
  CHECK_TAG R0, tuserdata, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  FALLBACK_GETTABLEKS 0u, R2, R0, K0 ('x')
  FALLBACK_GETTABLEKS 2u, R3, R0, K1 ('y')
  CHECK_TAG R2, tnumber, bb_fallback_3
  CHECK_TAG R3, tnumber, bb_fallback_3
  %14 = LOAD_DOUBLE R2
  %16 = ADD_NUM %14, R3
  STORE_DOUBLE R1, %16
  STORE_TAG R1, tnumber
  JUMP bb_4
bb_4:
  INTERRUPT 5u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "UserDataSetIndex")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function setxy(a: Point)
    a.x = 3
    a.y = 4
end
)"),
        R"(
; function setxy(a) line 2
bb_0:
  CHECK_TAG R0, tuserdata, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  STORE_DOUBLE R1, 3
  STORE_TAG R1, tnumber
  FALLBACK_SETTABLEKS 1u, R1, R0, K0 ('x')
  STORE_DOUBLE R1, 4
  FALLBACK_SETTABLEKS 4u, R1, R0, K1 ('y')
  INTERRUPT 6u
  RETURN R0, 0i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "UserDataNamecall")
{

    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function getxy(a: Point)
    return a:GetX() + a:GetY()
end
)"),
        R"(
; function getxy(a) line 2
bb_0:
  CHECK_TAG R0, tuserdata, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  FALLBACK_NAMECALL 0u, R2, R0, K0 ('GetX')
  INTERRUPT 2u
  SET_SAVEDPC 4u
  CALL R2, 1i, 1i
  FALLBACK_NAMECALL 4u, R3, R0, K1 ('GetY')
  INTERRUPT 6u
  SET_SAVEDPC 8u
  CALL R3, 1i, 1i
  CHECK_TAG R2, tnumber, bb_fallback_3
  CHECK_TAG R3, tnumber, bb_fallback_3
  %20 = LOAD_DOUBLE R2
  %22 = ADD_NUM %20, R3
  STORE_DOUBLE R1, %22
  STORE_TAG R1, tnumber
  JUMP bb_4
bb_4:
  INTERRUPT 9u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "EntryBlockChecksAreNotInferred")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
function eq(a: number, b: number, limit)
  if not limit then limit = 0.125 end
  return math.abs(a - b) <= limit
end
)"
               ),
        R"(
; function eq(a, b, limit) line 2
bb_0:
  CHECK_TAG R0, tnumber, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  JUMP bb_5
bb_5:
  JUMP bb_bytecode_1
bb_bytecode_1:
  JUMP_IF_TRUTHY R2, bb_bytecode_2, bb_6
bb_6:
  STORE_DOUBLE R2, 0.125
  STORE_TAG R2, tnumber
  JUMP bb_bytecode_2
bb_bytecode_2:
  implicit CHECK_SAFE_ENV exit(2)
  %14 = LOAD_DOUBLE R0
  %16 = SUB_NUM %14, R1
  %24 = ABS_NUM %16
  STORE_DOUBLE R4, %24
  STORE_TAG R4, tnumber
  CHECK_TAG R2, tnumber, bb_fallback_9
  %33 = LOAD_DOUBLE R2
  JUMP_CMP_NUM %24, %33, le, bb_bytecode_3, bb_8
bb_8:
  STORE_INT R3, 0i
  STORE_TAG R3, tboolean
  JUMP bb_bytecode_4
bb_bytecode_3:
  STORE_INT R3, 1i
  STORE_TAG R3, tboolean
  JUMP bb_bytecode_4
bb_bytecode_4:
  INTERRUPT 11u
  RETURN R3, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "EntryBlockChecksWithOptional1")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
function eq(a: number?, b: number)
  return if a ~= nil then a + b else b
end
)"
               ),
        R"(
; function eq(a, b) line 2
bb_0:
  %0 = LOAD_TAG R0
  JUMP_EQ_TAG %0, tnil, bb_3, bb_4
bb_4:
  CHECK_TAG %0, tnumber, exit(entry)
  JUMP bb_3
bb_3:
  CHECK_TAG R1, tnumber, exit(entry)
  JUMP bb_5
bb_5:
  JUMP bb_bytecode_1
bb_bytecode_1:
  JUMP_EQ_TAG R0, tnil, bb_bytecode_2, bb_6
bb_6:
  CHECK_TAG R0, tnumber, exit(2)
  %14 = LOAD_DOUBLE R0
  %16 = ADD_NUM %14, R1
  STORE_DOUBLE R2, %16
  STORE_TAG R2, tnumber
  INTERRUPT 3u
  RETURN R2, 1i
bb_bytecode_2:
  %21 = LOAD_TVALUE R1, 0i, tnumber
  STORE_TVALUE R2, %21
  INTERRUPT 5u
  RETURN R2, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "EntryBlockChecksWithOptional2")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
function eq(a: number, b: number?)
  return if b ~= nil then a + b else a
end
)"
               ),
        R"(
; function eq(a, b) line 2
bb_0:
  CHECK_TAG R0, tnumber, exit(entry)
  %2 = LOAD_TAG R1
  JUMP_EQ_TAG %2, tnil, bb_3, bb_4
bb_4:
  CHECK_TAG %2, tnumber, exit(entry)
  JUMP bb_3
bb_3:
  JUMP bb_bytecode_1
bb_bytecode_1:
  JUMP_EQ_TAG R1, tnil, bb_bytecode_2, bb_5
bb_5:
  CHECK_TAG R1, tnumber, exit(2)
  %13 = LOAD_DOUBLE R0
  %15 = ADD_NUM %13, R1
  STORE_DOUBLE R2, %15
  STORE_TAG R2, tnumber
  INTERRUPT 3u
  RETURN R2, 1i
bb_bytecode_2:
  %20 = LOAD_TVALUE R0, 0i, tnumber
  STORE_TVALUE R2, %20
  INTERRUPT 5u
  RETURN R2, 1i
)"
    );
}

// This test captures how R4 check was previously incorrectly removed
TEST_CASE_FIXTURE(LoweringFixture, "EntryBlockChecksWithOptional3")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
function eq(a: string, b: string?, c: {string}?, d: number?, e: {x: number}, f: number?)
  if b then
    return a
  else
    return c
  end
end
)"
               ),
        R"(
; function eq(a, b, c, d, e, f) line 2
bb_0:
  CHECK_TAG R0, tstring, exit(entry)
  %2 = LOAD_TAG R1
  JUMP_EQ_TAG %2, tnil, bb_3, bb_4
bb_4:
  CHECK_TAG %2, tstring, exit(entry)
  JUMP bb_3
bb_3:
  %6 = LOAD_TAG R2
  JUMP_EQ_TAG %6, tnil, bb_5, bb_6
bb_6:
  CHECK_TAG %6, ttable, exit(entry)
  JUMP bb_5
bb_5:
  %10 = LOAD_TAG R3
  JUMP_EQ_TAG %10, tnil, bb_7, bb_8
bb_8:
  CHECK_TAG %10, tnumber, exit(entry)
  JUMP bb_7
bb_7:
  CHECK_TAG R4, ttable, exit(entry)
  %16 = LOAD_TAG R5
  JUMP_EQ_TAG %16, tnil, bb_9, bb_10
bb_10:
  CHECK_TAG %16, tnumber, exit(entry)
  JUMP bb_9
bb_9:
  JUMP bb_bytecode_1
bb_bytecode_1:
  JUMP_IF_FALSY R1, bb_bytecode_2, bb_11
bb_11:
  INTERRUPT 1u
  RETURN R0, 1i
bb_bytecode_2:
  INTERRUPT 2u
  RETURN R2, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "ExplicitUpvalueAndLocalTypes")
{
    ensureVectorFloat();

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local y: vector = ...

local function getsum(t)
    local x: vector = t
    return x.X + x.Y + y.X + y.Y
end
)",
                   /* includeIrTypes */ true
               ),
        R"(
; function getsum(t) line 4
; U0: vector ['y']
; R0: vector from 0 to 14 [local 't']
bb_bytecode_0:
  CHECK_TAG R0, tvector, exit(0)
  %2 = LOAD_FLOAT R0, 0i
  %3 = FLOAT_TO_NUM %2
  %8 = LOAD_FLOAT R0, 4i
  %9 = FLOAT_TO_NUM %8
  %18 = ADD_NUM %3, %9
  %21 = GET_UPVALUE U0
  STORE_TVALUE R4, %21
  CHECK_TAG R4, tvector, bb_exit_1
   ; exit sync: R5, R3, {%9, %18}
  %25 = EXTRACT_VEC %21, 0i
  %26 = FLOAT_TO_NUM %25
  %35 = ADD_NUM %18, %26
  STORE_TVALUE R3, %21
  %42 = EXTRACT_VEC %21, 1i
  %43 = FLOAT_TO_NUM %42
  %52 = ADD_NUM %35, %43
  STORE_DOUBLE R1, %52
  STORE_TAG R1, tnumber
  INTERRUPT 13u
  RETURN R1, 1i
)"
    );
}

// In this test, we are able to only load t[n] and u[n] once, since there are no modifications
// Our fast-path lowering checks that there is no metatable and all accesses are in bounds
TEST_CASE_FIXTURE(LoweringFixture, "DuplicateArrayLoads1")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(n: number, t: {number}, u: {number})
    return t[n] * t[n] + u[n] * u[n]
end
)",
                   false,
                   1,
                   2,
                   true
               ),
        R"(
; function foo(n, t, u) line 2
bb_0:
  CHECK_TAG R0, tnumber, exit(entry)
  CHECK_TAG R1, ttable, exit(entry)
  CHECK_TAG R2, ttable, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %12 = LOAD_POINTER R1
  %13 = LOAD_DOUBLE R0
  %14 = TRY_NUM_TO_INDEX %13, bb_fallback_3
  %15 = SUB_INT %14, 1i
  CHECK_ARRAY_SIZE %12, %15, bb_fallback_3
  CHECK_NO_METATABLE %12, bb_fallback_3
  %18 = GET_ARR_ADDR %12, %15
  %19 = LOAD_TVALUE %18
  STORE_TVALUE R5, %19
  JUMP bb_linear_17
bb_linear_17:
  STORE_TVALUE R6, %19
  CHECK_TAG R5, tnumber, bb_fallback_7
  %131 = LOAD_DOUBLE R5
  %133 = MUL_NUM %131, %131
  STORE_DOUBLE R4, %133
  STORE_TAG R4, tnumber
  %137 = LOAD_POINTER R2
  CHECK_ARRAY_SIZE %137, %15, bb_fallback_9
  CHECK_NO_METATABLE %137, bb_fallback_9
  %143 = GET_ARR_ADDR %137, %15
  %144 = LOAD_TVALUE %143
  STORE_TVALUE R6, %144
  STORE_TVALUE R7, %144
  CHECK_TAG R6, tnumber, bb_fallback_13
  %161 = LOAD_DOUBLE R6
  %163 = MUL_NUM %161, %161
  %173 = ADD_NUM %133, %163
  STORE_DOUBLE R3, %173
  STORE_TAG R3, tnumber
  INTERRUPT 7u
  RETURN R3, 1i
)"
    );
}

// In this test, we only load t[a][b] once, since there are no modifications
// Our fast-path lowering checks that there is no metatable and all accesses are in bounds
TEST_CASE_FIXTURE(LoweringFixture, "DuplicateArrayLoads2")
{
    numberBlocksWithoutClasses();

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function test(t, a: number, b: number)
    return t[a][b].x + t[a][b].y + t[a][b].z
end
)",
                   false,
                   1,
                   2,
                   true
               ),
        R"(
; function test(t, a, b) line 2
bb_0:
  CHECK_TAG R1, tnumber, exit(entry)
  CHECK_TAG R2, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  CHECK_TAG R0, ttable, bb_fallback_3
  %10 = LOAD_POINTER R0
  %11 = LOAD_DOUBLE R1
  %12 = TRY_NUM_TO_INDEX %11, bb_fallback_3
  %13 = SUB_INT %12, 1i
  CHECK_ARRAY_SIZE %10, %13, bb_fallback_3
  CHECK_NO_METATABLE %10, bb_fallback_3
  %16 = GET_ARR_ADDR %10, %13
  %17 = LOAD_TVALUE %16
  STORE_TVALUE R6, %17
  JUMP bb_linear_25
bb_linear_25:
  CHECK_TAG R6, ttable, bb_fallback_5
  %168 = LOAD_POINTER R6
  %169 = LOAD_DOUBLE R2
  %170 = TRY_NUM_TO_INDEX %169, bb_fallback_5
  %171 = SUB_INT %170, 1i
  CHECK_ARRAY_SIZE %168, %171, bb_fallback_5
  CHECK_NO_METATABLE %168, bb_fallback_5
  %174 = GET_ARR_ADDR %168, %171
  %175 = LOAD_TVALUE %174
  STORE_TVALUE R5, %175
  CHECK_TAG R5, ttable, bb_fallback_7
  %180 = LOAD_POINTER R5
  %181 = GET_SLOT_NODE_ADDR %180, 2u, K0 ('x')
  CHECK_SLOT_MATCH %181, K0 ('x'), bb_fallback_7
  %183 = LOAD_TVALUE %181, 0i
  STORE_TVALUE R5, %183
  STORE_TVALUE R6, %175
  %213 = GET_SLOT_NODE_ADDR %180, 6u, K1 ('y')
  CHECK_SLOT_MATCH %213, K1 ('y'), bb_fallback_13
  %215 = LOAD_TVALUE %213, 0i
  STORE_TVALUE R6, %215
  CHECK_TAG R5, tnumber, bb_fallback_15
  CHECK_TAG R6, tnumber, bb_fallback_15
  %222 = LOAD_DOUBLE R5
  %224 = ADD_NUM %222, R6
  STORE_DOUBLE R4, %224
  STORE_TAG R4, tnumber
  STORE_TVALUE R5, %175
  %255 = GET_SLOT_NODE_ADDR %180, 11u, K2 ('z')
  CHECK_SLOT_MATCH %255, K2 ('z'), bb_fallback_21
  %257 = LOAD_TVALUE %255, 0i
  STORE_TVALUE R5, %257
  CHECK_TAG R5, tnumber, bb_fallback_23
  %266 = ADD_NUM %224, R5
  STORE_DOUBLE R3, %266
  STORE_TAG R3, tnumber
  INTERRUPT 14u
  RETURN R3, 1i
)"
    );
}

// This test shows that writes to separate array elements do not interfere with each other
// Our fast-path lowering checks that there is no metatable and all accesses are in bounds
TEST_CASE_FIXTURE(LoweringFixture, "DuplicateArrayLoads3")
{
    ensureVectorSize3();

    // TODO: opportunity - only one array size check should be enough here
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function test(t: { x: number, y: number }, a: number)
    t[1] += a
    t[2] += a * a

    t[1] = t[1] - t[2]
end
)",
                   false,
                   1,
                   2,
                   true
               ),
        R"(
; function test(t, a) line 2
bb_0:
  CHECK_TAG R0, ttable, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %8 = LOAD_POINTER R0
  CHECK_ARRAY_SIZE %8, 0i, bb_fallback_3
  CHECK_NO_METATABLE %8, bb_fallback_3
  %11 = GET_ARR_ADDR %8, 0i
  %12 = LOAD_TVALUE %11, 0i
  STORE_TVALUE R2, %12
  JUMP bb_linear_23
bb_linear_23:
  CHECK_TAG R2, tnumber, bb_fallback_5
  %144 = LOAD_DOUBLE R2
  %145 = LOAD_DOUBLE R1
  %146 = ADD_NUM %144, %145
  STORE_DOUBLE R2, %146
  CHECK_READONLY %8, bb_fallback_7
  STORE_SPLIT_TVALUE %11, tnumber, %146, 0i
  CHECK_ARRAY_SIZE %8, 1i, bb_fallback_9
  %162 = LOAD_TVALUE %11, 16i
  STORE_TVALUE R2, %162
  %166 = MUL_NUM %145, %145
  STORE_DOUBLE R3, %166
  STORE_TAG R3, tnumber
  CHECK_TAG R2, tnumber, bb_fallback_11
  %171 = LOAD_DOUBLE R2
  %172 = ADD_NUM %171, %166
  STORE_SPLIT_TVALUE %11, tnumber, %172, 16i
  %204 = SUB_NUM %146, %172
  STORE_SPLIT_TVALUE %11, tnumber, %204, 0i
  INTERRUPT 11u
  RETURN R0, 0i
)"
    );
}

// This test shows that writes to separate array elements using non-constant expressions don't have enough analysis to not interfere
// Our fast-path lowering checks that there is no metatable and all accesses are in bounds
TEST_CASE_FIXTURE(LoweringFixture, "DuplicateArrayLoads4")
{
    // TODO: opportunity 1 - if we can figure out that i+1 is exactly 1 integer slot away, we can reduce arithmetic
    // TODO: opportunity 2 - store at [i + 1] shouldn't invalidate value at [i]
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function test(t: { x: number, y: number }, a: number, i: number)
    t[i] += a
    t[i + 1] += a * a

    t[i] = t[i] - t[i + 1]
end
)",
                   false,
                   1,
                   2,
                   true
               ),
        R"(
; function test(t, a, i) line 2
bb_0:
  CHECK_TAG R0, ttable, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  CHECK_TAG R2, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %12 = LOAD_POINTER R0
  %13 = LOAD_DOUBLE R2
  %14 = TRY_NUM_TO_INDEX %13, bb_fallback_3
  %15 = SUB_INT %14, 1i
  CHECK_ARRAY_SIZE %12, %15, bb_fallback_3
  CHECK_NO_METATABLE %12, bb_fallback_3
  %18 = GET_ARR_ADDR %12, %15
  %19 = LOAD_TVALUE %18
  STORE_TVALUE R3, %19
  JUMP bb_linear_23
bb_linear_23:
  CHECK_TAG R3, tnumber, bb_fallback_5
  %193 = LOAD_DOUBLE R3
  %194 = LOAD_DOUBLE R1
  %195 = ADD_NUM %193, %194
  STORE_DOUBLE R3, %195
  CHECK_READONLY %12, bb_fallback_7
  STORE_SPLIT_TVALUE %18, tnumber, %195
  %211 = ADD_NUM %13, 1
  STORE_DOUBLE R3, %211
  %215 = TRY_NUM_TO_INDEX %211, bb_fallback_9
  %216 = SUB_INT %215, 1i
  CHECK_ARRAY_SIZE %12, %216, bb_fallback_9
  %219 = GET_ARR_ADDR %12, %216
  %220 = LOAD_TVALUE %219
  STORE_TVALUE R4, %220
  %224 = MUL_NUM %194, %194
  STORE_DOUBLE R5, %224
  STORE_TAG R5, tnumber
  CHECK_TAG R4, tnumber, bb_fallback_11
  %229 = LOAD_DOUBLE R4
  %230 = ADD_NUM %229, %224
  STORE_SPLIT_TVALUE %219, tnumber, %230
  %252 = LOAD_TVALUE %18
  STORE_TVALUE R4, %252
  %265 = LOAD_TVALUE %219
  STORE_TVALUE R5, %265
  CHECK_TAG R4, tnumber, bb_fallback_19
  %272 = LOAD_DOUBLE R4
  %274 = SUB_NUM %272, %230
  STORE_SPLIT_TVALUE %18, tnumber, %274
  INTERRUPT 13u
  RETURN R0, 0i
)"
    );
}

// This test checks that in case of known constants, we propagate them in full and can recover the constant difference
// Our fast-path lowering checks that there is no metatable and all accesses are in bounds
TEST_CASE_FIXTURE(LoweringFixture, "DuplicateArrayLoads5")
{
    ensureVectorSize3();

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function test(t: { x: number, y: number })
    t[1] = 14
    t[2] = 28

    t[1] = t[1] - t[2]
end
)",
                   false,
                   1,
                   2,
                   true
               ),
        R"(
; function test(t) line 2
bb_0:
  CHECK_TAG R0, ttable, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  STORE_DOUBLE R1, 14
  STORE_TAG R1, tnumber
  %8 = LOAD_POINTER R0
  CHECK_ARRAY_SIZE %8, 0i, bb_fallback_3
  CHECK_NO_METATABLE %8, bb_fallback_3
  CHECK_READONLY %8, bb_fallback_3
  %12 = GET_ARR_ADDR %8, 0i
  STORE_SPLIT_TVALUE %12, tnumber, 14, 0i
  JUMP bb_linear_15
bb_linear_15:
  STORE_DOUBLE R1, 28
  CHECK_ARRAY_SIZE %8, 1i, bb_fallback_5
  STORE_SPLIT_TVALUE %12, tnumber, 28, 16i
  STORE_SPLIT_TVALUE %12, tnumber, -14, 0i
  INTERRUPT 8u
  RETURN R0, 0i
)"
    );
}

// This test checks that writing to constant index after an unknown one invalidates it
TEST_CASE_FIXTURE(LoweringFixture, "DuplicateArrayLoads6")
{
    ensureVectorSize3();

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function test(t: { x: number, y: number }, a: number, i: number)
    t[i] = 2
    t[2] = 4
    return t[i] * 2
end
)",
                   false,
                   1,
                   2,
                   true
               ),
        R"(
; function test(t, a, i) line 2
bb_0:
  CHECK_TAG R0, ttable, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  CHECK_TAG R2, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  STORE_DOUBLE R3, 2
  STORE_TAG R3, tnumber
  %14 = LOAD_POINTER R0
  %15 = LOAD_DOUBLE R2
  %16 = TRY_NUM_TO_INDEX %15, bb_fallback_3
  %17 = SUB_INT %16, 1i
  CHECK_ARRAY_SIZE %14, %17, bb_fallback_3
  CHECK_NO_METATABLE %14, bb_fallback_3
  CHECK_READONLY %14, bb_fallback_3
  %21 = GET_ARR_ADDR %14, %17
  STORE_SPLIT_TVALUE %21, tnumber, 2
  JUMP bb_linear_11
bb_linear_11:
  STORE_DOUBLE R3, 4
  CHECK_ARRAY_SIZE %14, 1i, bb_fallback_5
  %80 = GET_ARR_ADDR %14, 0i
  STORE_SPLIT_TVALUE %80, tnumber, 4, 16i
  %90 = LOAD_TVALUE %21
  STORE_TVALUE R4, %90
  CHECK_TAG R4, tnumber, bb_fallback_9
  %95 = LOAD_DOUBLE R4
  %96 = ADD_NUM %95, %95
  STORE_DOUBLE R3, %96
  INTERRUPT 6u
  RETURN R3, 1i
)"
    );
}

// This test checks that loads from the same keys are removed
// Note that CHECK_SLOT_MATCH ensures that key is in mainposition and not nil, so metatable is not triggered
TEST_CASE_FIXTURE(LoweringFixture, "TableNodeLoadStoreProp1")
{
    numberBlocksWithoutClasses();

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function test(t: { u: number, a: { b: number, c: { x: number, y: number } } })
    return t.a.b + t.a.c.x + t.a.c.y
end
)",
                   false,
                   1,
                   2,
                   true
               ),
        R"(
; function test(t) line 2
bb_0:
  CHECK_TAG R0, ttable, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %6 = LOAD_POINTER R0
  %7 = GET_SLOT_NODE_ADDR %6, 0u, K0 ('a')
  CHECK_SLOT_MATCH %7, K0 ('a'), bb_fallback_3
  %9 = LOAD_TVALUE %7, 0i
  STORE_TVALUE R3, %9
  JUMP bb_linear_23
bb_linear_23:
  CHECK_TAG R3, ttable, bb_fallback_5
  %114 = LOAD_POINTER R3
  %115 = GET_SLOT_NODE_ADDR %114, 2u, K1 ('b')
  CHECK_SLOT_MATCH %115, K1 ('b'), bb_fallback_5
  %117 = LOAD_TVALUE %115, 0i
  STORE_TVALUE R3, %117
  STORE_TVALUE R4, %9
  %129 = GET_SLOT_NODE_ADDR %114, 6u, K2 ('c')
  CHECK_SLOT_MATCH %129, K2 ('c'), bb_fallback_9
  %131 = LOAD_TVALUE %129, 0i
  STORE_TVALUE R4, %131
  CHECK_TAG R4, ttable, bb_fallback_11
  %136 = LOAD_POINTER R4
  %137 = GET_SLOT_NODE_ADDR %136, 8u, K3 ('x')
  CHECK_SLOT_MATCH %137, K3 ('x'), bb_fallback_11
  %139 = LOAD_TVALUE %137, 0i
  STORE_TVALUE R4, %139
  CHECK_TAG R3, tnumber, bb_fallback_13
  CHECK_TAG R4, tnumber, bb_fallback_13
  %146 = LOAD_DOUBLE R3
  %148 = ADD_NUM %146, R4
  STORE_DOUBLE R2, %148
  STORE_TAG R2, tnumber
  STORE_TVALUE R3, %131
  %169 = GET_SLOT_NODE_ADDR %136, 15u, K4 ('y')
  CHECK_SLOT_MATCH %169, K4 ('y'), bb_fallback_19
  %171 = LOAD_TVALUE %169, 0i
  STORE_TVALUE R3, %171
  CHECK_TAG R3, tnumber, bb_fallback_21
  %180 = ADD_NUM %148, R3
  STORE_DOUBLE R1, %180
  STORE_TAG R1, tnumber
  INTERRUPT 18u
  RETURN R1, 1i
)"
    );
}

// This test checks that stores to distinct keys do not interfere with each other
// If the table pointers were different, they cannot have the same storage, if they are the same, slots are different
// Additionally, because we know that 'nil' is not stored, we do not have to recheck that with CHECK_NODE_VALUE
// Note that CHECK_SLOT_MATCH ensures that key is in mainposition and not nil, so metatable is not triggered
TEST_CASE_FIXTURE(LoweringFixture, "TableNodeLoadStoreProp2")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function test(t: { x: number, y: number }, a: number)
    t.x += a
    t.y += a * a

    t.x = t.x - t.y
end
)",
                   false,
                   1,
                   2,
                   true
               ),
        R"(
; function test(t, a) line 2
bb_0:
  CHECK_TAG R0, ttable, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %8 = LOAD_POINTER R0
  %9 = GET_SLOT_NODE_ADDR %8, 0u, K0 ('x')
  CHECK_SLOT_MATCH %9, K0 ('x'), bb_fallback_3
  %11 = LOAD_TVALUE %9, 0i
  STORE_TVALUE R2, %11
  JUMP bb_linear_23
bb_linear_23:
  CHECK_TAG R2, tnumber, bb_fallback_5
  %130 = LOAD_DOUBLE R2
  %131 = LOAD_DOUBLE R1
  %132 = ADD_NUM %130, %131
  STORE_DOUBLE R2, %132
  CHECK_READONLY %8, bb_fallback_7
  STORE_SPLIT_TVALUE %9, tnumber, %132, 0i
  %144 = GET_SLOT_NODE_ADDR %8, 5u, K1 ('y')
  CHECK_SLOT_MATCH %144, K1 ('y'), bb_fallback_9
  %146 = LOAD_TVALUE %144, 0i
  STORE_TVALUE R2, %146
  %150 = MUL_NUM %131, %131
  STORE_DOUBLE R3, %150
  STORE_TAG R3, tnumber
  CHECK_TAG R2, tnumber, bb_fallback_11
  %155 = LOAD_DOUBLE R2
  %156 = ADD_NUM %155, %150
  STORE_SPLIT_TVALUE %144, tnumber, %156, 0i
  %185 = SUB_NUM %132, %156
  STORE_SPLIT_TVALUE %9, tnumber, %185, 0i
  INTERRUPT 18u
  RETURN R0, 0i
)"
    );
}

// In this test we write an unknown key and t.x can be affected and has to be reloaded
TEST_CASE_FIXTURE(LoweringFixture, "TableNodeLoadStoreProp3")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function test(t: { x: number, y: number }, a: string)
    t.x = 2
    t[a] = 4
    return t.x * 2
end
)",
                   false,
                   1,
                   2,
                   true
               ),
        R"(
; function test(t, a) line 2
bb_0:
  CHECK_TAG R0, ttable, exit(entry)
  CHECK_TAG R1, tstring, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  STORE_DOUBLE R2, 2
  STORE_TAG R2, tnumber
  %10 = LOAD_POINTER R0
  %11 = GET_SLOT_NODE_ADDR %10, 1u, K0 ('x')
  CHECK_SLOT_MATCH %11, K0 ('x'), bb_fallback_3
  CHECK_READONLY %10, bb_fallback_3
  STORE_SPLIT_TVALUE %11, tnumber, 2, 0i
  JUMP bb_linear_9
bb_linear_9:
  STORE_DOUBLE R2, 4
  SET_SAVEDPC 5u
  SET_TABLE R2, R0, R1
  %50 = LOAD_POINTER R0
  %51 = GET_SLOT_NODE_ADDR %50, 5u, K0 ('x')
  CHECK_SLOT_MATCH %51, K0 ('x'), bb_fallback_5
  %53 = LOAD_TVALUE %51, 0i
  STORE_TVALUE R3, %53
  CHECK_TAG R3, tnumber, bb_fallback_7
  %58 = LOAD_DOUBLE R3
  %59 = ADD_NUM %58, %58
  STORE_DOUBLE R2, %59
  INTERRUPT 8u
  RETURN R2, 1i
)"
    );
}

// In this test, write to an array part cannot affect the node part
// Our fast-path lowering checks that there is no metatable and all accesses are in bounds, so rehash is not possible
TEST_CASE_FIXTURE(LoweringFixture, "TableNodeLoadStoreProp4")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function test(t: { x: number, y: number }, a: string)
    t.x = 2
    t[1] = nil
    return t.x * 2
end
)",
                   false,
                   1,
                   2,
                   true
               ),
        R"(
; function test(t, a) line 2
bb_0:
  CHECK_TAG R0, ttable, exit(entry)
  CHECK_TAG R1, tstring, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  STORE_DOUBLE R2, 2
  STORE_TAG R2, tnumber
  %10 = LOAD_POINTER R0
  %11 = GET_SLOT_NODE_ADDR %10, 1u, K0 ('x')
  CHECK_SLOT_MATCH %11, K0 ('x'), bb_fallback_3
  CHECK_READONLY %10, bb_fallback_3
  STORE_SPLIT_TVALUE %11, tnumber, 2, 0i
  JUMP bb_linear_11
bb_linear_11:
  STORE_TAG R2, tnil
  CHECK_ARRAY_SIZE %10, 0i, bb_fallback_5
  CHECK_NO_METATABLE %10, bb_fallback_5
  %62 = GET_ARR_ADDR %10, 0i
  %63 = LOAD_TVALUE R2, 0i, tnil
  STORE_TVALUE %62, %63, 0i
  STORE_DOUBLE R2, 4
  STORE_TAG R2, tnumber
  INTERRUPT 8u
  RETURN R2, 1i
)"
    );
}

// This test is based on an example of texture bilinear interpolation, t.w/t.h only have to be loaded once
TEST_CASE_FIXTURE(LoweringFixture, "TableNodeLoadStoreProp5")
{
    ensureVectorFloat();
    ensureVectorSize3();

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function test(t: { w: number, h: number, data: {vector} }, uv: vector)
    uv *= vector.create(t.w, t.h)
    uv -= vector.create(0.5,0.5)
    local uv0 = vector.floor(uv)
    local uv1 = vector.ceil(uv)
    local a = uv - uv0
    local x0 = uv0.x % t.w
    local x1 = uv1.x % t.w
    local y0 = (uv0.y % t.h) * t.w
    local y1 = (uv1.y % t.h) * t.w
    return a, x0, x1, y0, y1
end
)",
                   false,
                   1,
                   2,
                   true
               ),
        R"(
; function test(t, uv) line 2
bb_0:
  CHECK_TAG R0, ttable, exit(entry)
  CHECK_TAG R1, tvector, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %8 = LOAD_POINTER R0
  %9 = GET_SLOT_NODE_ADDR %8, 0u, K0 ('w')
  CHECK_SLOT_MATCH %9, K0 ('w'), bb_fallback_3
  %11 = LOAD_TVALUE %9, 0i
  STORE_TVALUE R3, %11
  JUMP bb_linear_34
bb_linear_34:
  %252 = GET_SLOT_NODE_ADDR %8, 2u, K1 ('h')
  CHECK_SLOT_MATCH %252, K1 ('h'), bb_fallback_5
  %254 = LOAD_TVALUE %252, 0i
  STORE_TVALUE R4, %254
  CHECK_SAFE_ENV exit(4)
  CHECK_TAG R3, tnumber, exit(6)
  CHECK_TAG R4, tnumber, exit(6)
  %264 = LOAD_DOUBLE R3
  %265 = LOAD_DOUBLE R4
  %266 = NUM_TO_FLOAT %264
  %267 = NUM_TO_FLOAT %265
  STORE_VECTOR R2, %266, %267, 0
  STORE_TAG R2, tvector
  %271 = LOAD_TVALUE R1, 0i, tvector
  %272 = LOAD_TVALUE R2, 0i, tvector
  %273 = MUL_VEC %271, %272
  %276 = LOAD_TVALUE K5 (0.5, 0.5, 0), 0i, tvector
  %278 = SUB_VEC %273, %276
  %282 = FLOOR_VEC %278
  %287 = CEIL_VEC %278
  %291 = SUB_VEC %278, %282
  %292 = TAG_VECTOR %291
  STORE_TVALUE R4, %292
  %294 = EXTRACT_VEC %282, 0i
  %295 = FLOAT_TO_NUM %294
  STORE_TVALUE R7, %11
  %308 = MOD_NUM %295, %264
  STORE_DOUBLE R5, %308
  STORE_TAG R5, tnumber
  %312 = EXTRACT_VEC %287, 0i
  %313 = FLOAT_TO_NUM %312
  STORE_DOUBLE R7, %313
  STORE_TVALUE R8, %11
  %326 = MOD_NUM %313, %264
  STORE_SPLIT_TVALUE R6, tnumber, %326
  %330 = EXTRACT_VEC %282, 1i
  %331 = FLOAT_TO_NUM %330
  STORE_TVALUE R10, %254
  %344 = MOD_NUM %331, %265
  STORE_DOUBLE R8, %344
  STORE_TVALUE R9, %11
  %360 = MUL_NUM %344, %264
  STORE_DOUBLE R7, %360
  %364 = EXTRACT_VEC %287, 1i
  %365 = FLOAT_TO_NUM %364
  STORE_DOUBLE R10, %365
  %378 = MOD_NUM %365, %265
  STORE_DOUBLE R9, %378
  %394 = MUL_NUM %378, %264
  STORE_DOUBLE R8, %394
  INTERRUPT 49u
  RETURN R4, 5i
)"
    );
}

// This test checks that in case of known constants, we propagate them in full and can recover the constant difference
TEST_CASE_FIXTURE(LoweringFixture, "TableNodeLoadStoreProp6")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function test(t: { x: number, y: number })
    t.x = 14
    t.y = 28

    t.x = t.x - t.y
end
)",
                   false,
                   1,
                   2,
                   true
               ),
        R"(
; function test(t) line 2
bb_0:
  CHECK_TAG R0, ttable, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  STORE_DOUBLE R1, 14
  STORE_TAG R1, tnumber
  %8 = LOAD_POINTER R0
  %9 = GET_SLOT_NODE_ADDR %8, 1u, K0 ('x')
  CHECK_SLOT_MATCH %9, K0 ('x'), bb_fallback_3
  CHECK_READONLY %8, bb_fallback_3
  STORE_SPLIT_TVALUE %9, tnumber, 14, 0i
  JUMP bb_linear_15
bb_linear_15:
  STORE_DOUBLE R1, 28
  %82 = GET_SLOT_NODE_ADDR %8, 4u, K1 ('y')
  CHECK_SLOT_MATCH %82, K1 ('y'), bb_fallback_5
  STORE_SPLIT_TVALUE %82, tnumber, 28, 0i
  STORE_SPLIT_TVALUE %9, tnumber, -14, 0i
  INTERRUPT 13u
  RETURN R0, 0i
)"
    );
}

// This test shows a table key swap
// Invalidating CHECK_SLOT_MATCH of one key with nil does not cause CHECK_NODE_VALUE of the other
TEST_CASE_FIXTURE(LoweringFixture, "TableNodeLoadStoreProp7")
{
    // TODO: opportunity - table barrier is not needed when values come from the same table
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function test(t: { x: number, y: number })
    t.x, t.y = t.y, t.x
end
)",
                   false,
                   1,
                   2,
                   true
               ),
        R"(
; function test(t) line 2
bb_0:
  CHECK_TAG R0, ttable, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %6 = LOAD_POINTER R0
  %7 = GET_SLOT_NODE_ADDR %6, 0u, K0 ('y')
  CHECK_SLOT_MATCH %7, K0 ('y'), bb_fallback_3
  %9 = LOAD_TVALUE %7, 0i
  STORE_TVALUE R1, %9
  JUMP bb_linear_11
bb_linear_11:
  %51 = GET_SLOT_NODE_ADDR %6, 2u, K1 ('x')
  CHECK_SLOT_MATCH %51, K1 ('x'), bb_fallback_5
  %53 = LOAD_TVALUE %51, 0i
  STORE_TVALUE R2, %53
  CHECK_READONLY %6, bb_fallback_7
  STORE_TVALUE %51, %9, 0i
  BARRIER_TABLE_FORWARD %6, R1, undef
  STORE_TVALUE %7, %53, 0i
  BARRIER_TABLE_FORWARD %6, R2, undef
  INTERRUPT 8u
  RETURN R0, 0i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "LoadEnvReuse")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(a: number, b: number)
    x = a
    y = b
    x = b
end
)",
                   false,
                   1,
                   2,
                   true
               ),
        R"(
; function foo(a, b) line 2
bb_0:
  CHECK_TAG R0, tnumber, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %6 = LOAD_ENV
  %7 = GET_SLOT_NODE_ADDR %6, 0u, K0 ('x')
  CHECK_SLOT_MATCH %7, K0 ('x'), bb_fallback_3
  CHECK_READONLY %6, bb_fallback_3
  %10 = LOAD_TVALUE R0, 0i, tnumber
  STORE_TVALUE %7, %10, 0i
  JUMP bb_linear_9
bb_linear_9:
  %39 = GET_SLOT_NODE_ADDR %6, 2u, K1 ('y')
  CHECK_SLOT_MATCH %39, K1 ('y'), bb_fallback_5
  %42 = LOAD_TVALUE R1, 0i, tnumber
  STORE_TVALUE %39, %42, 0i
  STORE_TVALUE %7, %42, 0i
  INTERRUPT 6u
  RETURN R0, 0i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "CheckReadonlyEliminationOnSsaValues")
{
    numberBlocksWithoutClasses();

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(t: { y: { a: number, b: number, c: number } })
    t.y.a = t.y.b -- this kills 'readonly' state tracking through VM RegisterLink
    t.y.c = 3
end
)",
                   false,
                   1,
                   2,
                   true
               ),
        R"(
; function foo(t) line 2
bb_0:
  CHECK_TAG R0, ttable, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %6 = LOAD_POINTER R0
  %7 = GET_SLOT_NODE_ADDR %6, 0u, K0 ('y')
  CHECK_SLOT_MATCH %7, K0 ('y'), bb_fallback_3
  %9 = LOAD_TVALUE %7, 0i
  STORE_TVALUE R1, %9
  JUMP bb_linear_15
bb_linear_15:
  STORE_TVALUE R2, %9
  CHECK_TAG R2, ttable, bb_fallback_7
  %80 = LOAD_POINTER R2
  %81 = GET_SLOT_NODE_ADDR %80, 4u, K1 ('b')
  CHECK_SLOT_MATCH %81, K1 ('b'), bb_fallback_7
  %83 = LOAD_TVALUE %81, 0i
  STORE_TVALUE R2, %83
  %89 = GET_SLOT_NODE_ADDR %80, 6u, K2 ('a')
  CHECK_SLOT_MATCH %89, K2 ('a'), bb_fallback_9
  CHECK_READONLY %80, bb_fallback_9
  STORE_TVALUE %89, %83, 0i
  BARRIER_TABLE_FORWARD %80, R2, undef
  STORE_DOUBLE R2, 3
  STORE_TAG R2, tnumber
  %107 = GET_SLOT_NODE_ADDR %80, 11u, K3 ('c')
  CHECK_SLOT_MATCH %107, K3 ('c'), bb_fallback_13
  STORE_SPLIT_TVALUE %107, tnumber, 3, 0i
  INTERRUPT 13u
  RETURN R0, 0i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "CheckNoMetatableEliminationOnSsaValues")
{
    numberBlocksWithoutClasses();
    ensureVectorSize3();

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(t: { y: { z: number } })
    t.y[1] = t.y.z
    t.y[2] = 20
end
)",
                   false,
                   1,
                   2,
                   true
               ),
        R"(
; function foo(t) line 2
bb_0:
  CHECK_TAG R0, ttable, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %6 = LOAD_POINTER R0
  %7 = GET_SLOT_NODE_ADDR %6, 0u, K0 ('y')
  CHECK_SLOT_MATCH %7, K0 ('y'), bb_fallback_3
  %9 = LOAD_TVALUE %7, 0i
  STORE_TVALUE R1, %9
  JUMP bb_linear_15
bb_linear_15:
  STORE_TVALUE R2, %9
  CHECK_TAG R2, ttable, bb_fallback_7
  %84 = LOAD_POINTER R2
  %85 = GET_SLOT_NODE_ADDR %84, 4u, K1 ('z')
  CHECK_SLOT_MATCH %85, K1 ('z'), bb_fallback_7
  %87 = LOAD_TVALUE %85, 0i
  STORE_TVALUE R2, %87
  CHECK_ARRAY_SIZE %84, 0i, bb_fallback_9
  CHECK_NO_METATABLE %84, bb_fallback_9
  CHECK_READONLY %84, bb_fallback_9
  %96 = GET_ARR_ADDR %84, 0i
  STORE_TVALUE %96, %87, 0i
  BARRIER_TABLE_FORWARD %84, R2, undef
  STORE_DOUBLE R2, 20
  STORE_TAG R2, tnumber
  CHECK_ARRAY_SIZE %84, 1i, bb_fallback_13
  STORE_SPLIT_TVALUE %96, tnumber, 20, 16i
  INTERRUPT 11u
  RETURN R0, 0i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "CheckNoMetatableSsaElim")
{
    numberBlocksWithoutClasses();
    ensureVectorSize3();

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(t: { y: { z: number } })
    t.y[1] = t.y.z
    t.y[2] = 20
end
)",
                   false,
                   1,
                   2,
                   true
               ),
        R"(
; function foo(t) line 2
bb_0:
  CHECK_TAG R0, ttable, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %6 = LOAD_POINTER R0
  %7 = GET_SLOT_NODE_ADDR %6, 0u, K0 ('y')
  CHECK_SLOT_MATCH %7, K0 ('y'), bb_fallback_3
  %9 = LOAD_TVALUE %7, 0i
  STORE_TVALUE R1, %9
  JUMP bb_linear_15
bb_linear_15:
  STORE_TVALUE R2, %9
  CHECK_TAG R2, ttable, bb_fallback_7
  %84 = LOAD_POINTER R2
  %85 = GET_SLOT_NODE_ADDR %84, 4u, K1 ('z')
  CHECK_SLOT_MATCH %85, K1 ('z'), bb_fallback_7
  %87 = LOAD_TVALUE %85, 0i
  STORE_TVALUE R2, %87
  CHECK_ARRAY_SIZE %84, 0i, bb_fallback_9
  CHECK_NO_METATABLE %84, bb_fallback_9
  CHECK_READONLY %84, bb_fallback_9
  %96 = GET_ARR_ADDR %84, 0i
  STORE_TVALUE %96, %87, 0i
  BARRIER_TABLE_FORWARD %84, R2, undef
  STORE_DOUBLE R2, 20
  STORE_TAG R2, tnumber
  CHECK_ARRAY_SIZE %84, 1i, bb_fallback_13
  STORE_SPLIT_TVALUE %96, tnumber, 20, 16i
  INTERRUPT 11u
  RETURN R0, 0i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "TableStoreForwardUnknownTag")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(t: {}, v, w)
    t.x = v
    t.y = w
    return t.x
end
)",
                   false,
                   1,
                   2,
                   true
               ),
        R"(
; function foo(t, v, w) line 2
bb_0:
  CHECK_TAG R0, ttable, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %6 = LOAD_POINTER R0
  %7 = GET_SLOT_NODE_ADDR %6, 0u, K0 ('x')
  CHECK_SLOT_MATCH %7, K0 ('x'), bb_fallback_3
  CHECK_READONLY %6, bb_fallback_3
  %10 = LOAD_TVALUE R1
  STORE_TVALUE %7, %10, 0i
  BARRIER_TABLE_FORWARD %6, R1, undef
  JUMP bb_linear_9
bb_linear_9:
  %41 = GET_SLOT_NODE_ADDR %6, 2u, K1 ('y')
  CHECK_SLOT_MATCH %41, K1 ('y'), bb_fallback_5
  %44 = LOAD_TVALUE R2
  STORE_TVALUE %41, %44, 0i
  BARRIER_TABLE_FORWARD %6, R2, undef
  CHECK_NODE_VALUE %7, bb_fallback_7
  STORE_TVALUE R3, %10
  INTERRUPT 6u
  RETURN R3, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "TableArrayStoreForwardUnknownTag")
{
    ensureVectorSize3();

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(t: {}, v, w)
    t[1] = v
    t[2] = w
    return t[1]
end
)",
                   false,
                   1,
                   2,
                   true
               ),
        R"(
; function foo(t, v, w) line 2
bb_0:
  CHECK_TAG R0, ttable, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %6 = LOAD_POINTER R0
  CHECK_ARRAY_SIZE %6, 0i, bb_fallback_3
  CHECK_NO_METATABLE %6, bb_fallback_3
  CHECK_READONLY %6, bb_fallback_3
  %10 = GET_ARR_ADDR %6, 0i
  %11 = LOAD_TVALUE R1
  STORE_TVALUE %10, %11, 0i
  BARRIER_TABLE_FORWARD %6, R1, undef
  JUMP bb_linear_9
bb_linear_9:
  CHECK_ARRAY_SIZE %6, 1i, bb_fallback_5
  %51 = LOAD_TVALUE R2
  STORE_TVALUE %10, %51, 16i
  BARRIER_TABLE_FORWARD %6, R2, undef
  STORE_TVALUE R3, %11
  INTERRUPT 3u
  RETURN R3, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "FastcallTypeInferThroughLocal")
{
    ensureVectorFloat();
    ensureVectorSize3();

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function getsum(x, c)
    local v = vector(x, 2, 3)
    if c then
        return v.X + v.Y
    else
        return v.Z
    end
end
)",
                   /* includeIrTypes */ true
               ),
        R"(
; function getsum(x, c) line 2
; R2: vector from 0 to 18 [local 'v']
bb_bytecode_0:
  implicit CHECK_SAFE_ENV exit(0)
  CHECK_TAG R0, tnumber, bb_exit_4
   ; exit sync: R5, R4, {}
  %14 = LOAD_DOUBLE R0
  %17 = NUM_TO_FLOAT %14
  STORE_VECTOR R2, %17, 2, 3
  STORE_TAG R2, tvector
  JUMP_IF_FALSY R1, bb_bytecode_1, bb_3
bb_3:
  %26 = LOAD_FLOAT R2, 0i
  %27 = FLOAT_TO_NUM %26
  %32 = LOAD_FLOAT R2, 4i
  %33 = FLOAT_TO_NUM %32
  %42 = ADD_NUM %27, %33
  STORE_DOUBLE R3, %42
  STORE_TAG R3, tnumber
  INTERRUPT 14u
  RETURN R3, 1i
bb_bytecode_1:
  %49 = LOAD_FLOAT R2, 8i
  %50 = FLOAT_TO_NUM %49
  STORE_DOUBLE R3, %50
  STORE_TAG R3, tnumber
  INTERRUPT 17u
  RETURN R3, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "FastcallTypeInferThroughUpvalue")
{
    ensureVectorFloat();
    ensureVectorSize3();

    // TODO: opportunity - bb_3 and bb_bytecode_1 have only one predecessor, so they should know that the upvalue u0 is already in r2
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local v = ...

local function getsum(x, c)
    v = vector(x, 2, 3)
    if c then
        return v.X + v.Y
    else
        return v.Z
    end
end
)",
                   /* includeIrTypes */ true
               ),
        R"(
; function getsum(x, c) line 4
; U0: vector ['v']
bb_bytecode_0:
  implicit CHECK_SAFE_ENV exit(0)
  CHECK_TAG R0, tnumber, bb_exit_4
   ; exit sync: R5, R4, {}
  %14 = LOAD_DOUBLE R0
  %17 = NUM_TO_FLOAT %14
  STORE_VECTOR R2, %17, 2, 3
  STORE_TAG R2, tvector
  %23 = LOAD_TVALUE R2, 0i, tvector
  SET_UPVALUE U0, %23, tvector
  JUMP_IF_FALSY R1, bb_bytecode_1, bb_3
bb_3:
  %26 = GET_UPVALUE U0
  STORE_TVALUE R3, %26
  CHECK_TAG R3, tvector, exit(11)
  %30 = EXTRACT_VEC %26, 0i
  %31 = FLOAT_TO_NUM %30
  STORE_TVALUE R4, %26
  %38 = EXTRACT_VEC %26, 1i
  %39 = FLOAT_TO_NUM %38
  %48 = ADD_NUM %31, %39
  STORE_DOUBLE R2, %48
  STORE_TAG R2, tnumber
  INTERRUPT 17u
  RETURN R2, 1i
bb_bytecode_1:
  %53 = GET_UPVALUE U0
  STORE_TVALUE R2, %53
  CHECK_TAG R2, tvector, exit(19)
  %57 = EXTRACT_VEC %53, 2i
  %58 = FLOAT_TO_NUM %57
  STORE_DOUBLE R2, %58
  STORE_TAG R2, tnumber
  INTERRUPT 21u
  RETURN R2, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "LoadAndMoveTypePropagation")
{

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function getsum(n)
    local seqsum = 0
    for i = 1,n do
        if i < 10 then
            seqsum += i
        else
            seqsum *= i
        end
    end

    return seqsum
end
)",
                   /* includeIrTypes */ true
               ),
        R"(
; function getsum(n) line 2
; R1: number from 0 to 13 [local 'seqsum']
; R4: number from 1 to 11 [local 'i']
bb_bytecode_0:
  STORE_DOUBLE R1, 0
  STORE_TAG R1, tnumber
  STORE_DOUBLE R4, 1
  STORE_TAG R4, tnumber
  %4 = LOAD_TVALUE R0
  STORE_TVALUE R2, %4
  STORE_DOUBLE R3, 1
  STORE_TAG R3, tnumber
  CHECK_TAG R0, tnumber, exit(4)
  %12 = LOAD_DOUBLE R0
  JUMP_CMP_NUM 1, %12, not_le, bb_bytecode_4, bb_bytecode_1
bb_bytecode_1:
  INTERRUPT 5u
  STORE_DOUBLE R5, 10
  STORE_TAG R5, tnumber
  CHECK_TAG R4, tnumber, bb_fallback_6
  JUMP_CMP_NUM R4, 10, not_lt, bb_bytecode_2, bb_5
bb_5:
  CHECK_TAG R1, tnumber, exit(8)
  CHECK_TAG R4, tnumber, exit(8)
  %32 = LOAD_DOUBLE R1
  %34 = ADD_NUM %32, R4
  STORE_DOUBLE R1, %34
  JUMP bb_bytecode_3
bb_bytecode_2:
  CHECK_TAG R1, tnumber, exit(10)
  CHECK_TAG R4, tnumber, exit(10)
  %41 = LOAD_DOUBLE R1
  %43 = MUL_NUM %41, R4
  STORE_DOUBLE R1, %43
  JUMP bb_bytecode_3
bb_bytecode_3:
  CHECK_GC
  %47 = LOAD_DOUBLE R2
  %48 = LOAD_DOUBLE R4
  %49 = ADD_NUM %48, 1
  STORE_DOUBLE R4, %49
  JUMP_CMP_NUM %49, %47, le, bb_bytecode_1, bb_bytecode_4
bb_bytecode_4:
  INTERRUPT 12u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "ArgumentTypeRefinement")
{
    ensureVectorFloat();
    ensureVectorSize3();

    // Luwu: `x` is known to be a vector only inside the block that writes it, and that is all the IR needs.
    // The parameter's own type stays unknown, because the value it arrives with is unknown (see
    // updateLocalTypeCandidates in BytecodeAnalysis.cpp). Upstream records `; R0: vector [argument]`, which
    // every block then assumes on entry.
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function getsum(x, y)
    x = vector(1, y, 3)
    return x.Y + x.Z
end
)",
                   /* includeIrTypes */ true
               ),
        R"(
; function getsum(x, y) line 2
bb_bytecode_0:
  implicit CHECK_SAFE_ENV exit(0)
  CHECK_TAG R1, tnumber, bb_exit_2
   ; exit sync: R5, R3, {}
  %15 = LOAD_DOUBLE R1
  %18 = NUM_TO_FLOAT %15
  STORE_VECTOR R2, 1, %18, 3
  STORE_TAG R2, tvector
  %28 = FLOAT_TO_NUM %18
  %43 = ADD_NUM %28, 3
  STORE_DOUBLE R2, %43
  STORE_TAG R2, tnumber
  INTERRUPT 14u
  RETURN R2, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "InlineFunctionType")
{
    ensureVectorFloat();

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function inl(v: vector, s: number)
    return v.Y * s
end

local function getsum(x)
    return inl(x, 3) + inl(x, 5)
end
-- Luwu: reading it keeps the inlined function's body, which nothing would call otherwise
return inl
)",
                   /* includeIrTypes */ true
               ),
        R"(
; function inl(v, s) line 2
; R0: vector [argument 'v']
; R1: number [argument 's']
bb_0:
  CHECK_TAG R0, tvector, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %8 = LOAD_FLOAT R0, 4i
  %9 = FLOAT_TO_NUM %8
  %18 = MUL_NUM %9, R1
  STORE_DOUBLE R2, %18
  STORE_TAG R2, tnumber
  INTERRUPT 3u
  RETURN R2, 1i
; function getsum(v) line 6
; R0: vector from 0 to 3 [local 'v']
; R0: vector from 3 to 6 [local 'v']
bb_bytecode_0:
  CHECK_TAG R0, tvector, exit(0)
  %2 = LOAD_FLOAT R0, 4i
  %3 = FLOAT_TO_NUM %2
  %9 = MUL_NUM %3, 3
  %21 = MUL_NUM %3, 5
  %30 = ADD_NUM %9, %21
  STORE_DOUBLE R1, %30
  STORE_TAG R1, tnumber
  INTERRUPT 7u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "ResolveTablePathTypes")
{
    ensureVectorFloat();

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
type Vertex = {pos: vector, normal: vector}

local function foo(arr: {Vertex}, i)
    local v = arr[i]

    return v.pos.Y
end
)",
                   /* includeIrTypes */ true,
                   /* debugLevel */ 2
               ),
        R"(
; function foo(arr, i) line 4
; R0: table [argument 'arr']
; R2: table from 0 to 6 [local 'v']
; R3: vector from 3 to 5
bb_0:
  CHECK_TAG R0, ttable, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  CHECK_TAG R1, tnumber, bb_fallback_3
  %8 = LOAD_POINTER R0
  %9 = LOAD_DOUBLE R1
  %10 = TRY_NUM_TO_INDEX %9, bb_fallback_3
  %11 = SUB_INT %10, 1i
  CHECK_ARRAY_SIZE %8, %11, bb_fallback_3
  CHECK_NO_METATABLE %8, bb_fallback_3
  %14 = GET_ARR_ADDR %8, %11
  %15 = LOAD_TVALUE %14
  STORE_TVALUE R2, %15
  JUMP bb_4
bb_4:
  CHECK_TAG R2, ttable, exit(1)
  %23 = LOAD_POINTER R2
  %24 = GET_SLOT_NODE_ADDR %23, 1u, K0 ('pos')
  CHECK_SLOT_MATCH %24, K0 ('pos'), bb_fallback_5
  %26 = LOAD_TVALUE %24, 0i
  STORE_TVALUE R3, %26
  JUMP bb_6
bb_6:
  CHECK_TAG R3, tvector, exit(3)
  %33 = LOAD_FLOAT R3, 4i
  %34 = FLOAT_TO_NUM %33
  STORE_DOUBLE R3, %34
  STORE_TAG R3, tnumber
  INTERRUPT 5u
  RETURN R3, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "ResolvableSimpleMath")
{
    CHECK_EQ(
        "\n" + getCodegenHeader(R"(
type Vertex = { p: vector, uv: vector, n: vector, t: vector, b: vector, h: number }
local mesh: { vertices: {Vertex}, indices: {number} } = ...

local function compute()
    for i = 1,#mesh.indices,3 do
        local a = mesh.vertices[mesh.indices[i]]
        local b = mesh.vertices[mesh.indices[i + 1]]
        local c = mesh.vertices[mesh.indices[i + 2]]

        local vba = b.p - a.p
        local vca = c.p - a.p

        local uvba = b.uv - a.uv
        local uvca = c.uv - a.uv

        local r = 1.0 / (uvba.X * uvca.Y - uvca.X * uvba.Y);

        local sdir = (uvca.Y * vba - uvba.Y * vca) * r

        a.t += sdir
    end
end
)"),
        R"(
; function compute() line 5
; U0: table ['mesh']
; R2: number from 0 to 78 [local 'i']
; R3: table from 7 to 78 [local 'a']
; R4: table from 15 to 78 [local 'b']
; R5: table from 24 to 78 [local 'c']
; R6: vector from 33 to 78 [local 'vba']
; R7: vector from 37 to 38
; R7: vector from 38 to 78 [local 'vca']
; R8: vector from 37 to 38
; R8: vector from 42 to 43
; R8: vector from 43 to 78 [local 'uvba']
; R9: vector from 42 to 43
; R9: vector from 47 to 48
; R9: vector from 48 to 78 [local 'uvca']
; R10: vector from 47 to 48
; R10: vector from 52 to 53
; R10: number from 53 to 78 [local 'r']
; R11: vector from 52 to 53
; R11: vector from 65 to 78 [local 'sdir']
; R12: vector from 72 to 73
; R12: vector from 75 to 76
; R13: vector from 71 to 72
; R14: vector from 71 to 72
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "ResolvableFunctionReturns")
{
    CHECK_EQ(
        "\n" + getCodegenHeader(R"(
type Vertex = { p: vector, uv: vector, n: vector, t: vector, b: vector, h: number }
local mesh: { vertices: {Vertex}, indices: {number} } = ...

local function temp(b: vector, c: vector) : number
    return 1 / (b.X * c.Y - c.X * b.Y)
end

local function compute()
    for i = 1,#mesh.indices,3 do
        local a = mesh.vertices[mesh.indices[i]]
        local b = mesh.vertices[mesh.indices[i + 1]]
        local c = mesh.vertices[mesh.indices[i + 2]]

        local uvba = b.uv - a.uv
        local uvca = c.uv - a.uv

        local r = temp(uvba, uvca);

        a.t += a.p * r
    end
end
)"),
        R"(
; function compute() line 9
; U0: table ['mesh']
; R2: number from 0 to 63 [local 'i']
; R3: table from 7 to 63 [local 'a']
; R4: table from 15 to 63 [local 'b']
; R5: table from 24 to 63 [local 'c']
; R6: vector from 43 to 55 [local 'b']
; R6: vector from 33 to 63 [local 'uvba']
; R7: vector from 37 to 38
; R7: vector from 43 to 55 [local 'c']
; R7: vector from 38 to 63 [local 'uvca']
; R8: vector from 37 to 38
; R8: vector from 42 to 43
; R8: number from 43 to 63 [local 'r']
; R9: vector from 42 to 43
; R9: vector from 60 to 61
; R10: vector from 60 to 61
; R11: vector from 59 to 60
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "ResolveVectorNamecalls")
{
    numberBlocksWithoutClasses();
    ensureVectorFloat();

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
type Vertex = {pos: vector, normal: vector}

local function foo(arr: {Vertex}, i)
    return arr[i].normal:Dot(vector(0.707, 0, 0.707))
end
)",
                   /* includeIrTypes */ true
               ),
        R"(
; function foo(arr, i) line 4
; R0: table [argument 'arr']
; R2: vector from 4 to 6
bb_0:
  CHECK_TAG R0, ttable, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  CHECK_TAG R1, tnumber, bb_fallback_3
  %8 = LOAD_POINTER R0
  %9 = LOAD_DOUBLE R1
  %10 = TRY_NUM_TO_INDEX %9, bb_fallback_3
  %11 = SUB_INT %10, 1i
  CHECK_ARRAY_SIZE %8, %11, bb_fallback_3
  CHECK_NO_METATABLE %8, bb_fallback_3
  %14 = GET_ARR_ADDR %8, %11
  %15 = LOAD_TVALUE %14
  STORE_TVALUE R2, %15
  JUMP bb_4
bb_4:
  CHECK_TAG R2, ttable, bb_fallback_5
  %23 = LOAD_POINTER R2
  %24 = GET_SLOT_NODE_ADDR %23, 1u, K0 ('normal')
  CHECK_SLOT_MATCH %24, K0 ('normal'), bb_fallback_5
  %26 = LOAD_TVALUE %24, 0i
  STORE_TVALUE R2, %26
  JUMP bb_6
bb_6:
  %31 = LOAD_TVALUE K1 (0.707000017, 0, 0.707000017), 0i, tvector
  STORE_TVALUE R4, %31
  CHECK_TAG R2, tvector, exit(4)
  %37 = LOAD_FLOAT R2, 0i
  %39 = MUL_FLOAT %37, 0.7070000171661377
  %40 = LOAD_FLOAT R2, 4i
  %42 = MUL_FLOAT %40, 0
  %43 = LOAD_FLOAT R2, 8i
  %45 = MUL_FLOAT %43, 0.7070000171661377
  %46 = ADD_FLOAT %39, %42
  %47 = ADD_FLOAT %46, %45
  %48 = FLOAT_TO_NUM %47
  STORE_DOUBLE R2, %48
  STORE_TAG R2, tnumber
  ADJUST_STACK_TO_REG R2, 1i
  INTERRUPT 7u
  RETURN R2, -1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "ImmediateTypeAnnotationHelp")
{
    ensureVectorFloat();

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(arr, i)
    return (arr[i] :: vector) / 5
end
)",
                   /* includeIrTypes */ true
               ),
        R"(
; function foo(arr, i) line 2
; R3: vector from 1 to 2
bb_bytecode_0:
  CHECK_TAG R0, ttable, bb_fallback_1
  CHECK_TAG R1, tnumber, bb_fallback_1
  %4 = LOAD_POINTER R0
  %5 = LOAD_DOUBLE R1
  %6 = TRY_NUM_TO_INDEX %5, bb_fallback_1
  %7 = SUB_INT %6, 1i
  CHECK_ARRAY_SIZE %4, %7, bb_fallback_1
  CHECK_NO_METATABLE %4, bb_fallback_1
  %10 = GET_ARR_ADDR %4, %7
  %11 = LOAD_TVALUE %10
  STORE_TVALUE R3, %11
  JUMP bb_2
bb_2:
  CHECK_TAG R3, tvector, exit(1)
  %19 = LOAD_TVALUE R3, 0i, tvector
  %21 = FLOAT_TO_VEC 5
  %22 = DIV_VEC %19, %21
  %23 = TAG_VECTOR %22
  STORE_TVALUE R2, %23
  INTERRUPT 2u
  RETURN R2, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "UnaryTypeResolve")
{
    ensureVectorSize3();

    CHECK_EQ(
        "\n" + getCodegenHeader(R"(
local function foo(a, b: vector, c)
    local d = not a
    local e = -b
    local f = #c
    return (if d then e else vector(f, 2, 3)).X
end
)"),
        R"(
; function foo(a, b, c) line 2
; R1: vector [argument 'b']
; R3: boolean from 0 to 17 [local 'd']
; R4: vector from 1 to 17 [local 'e']
; R5: number from 2 to 17 [local 'f']
; R6: vector from 14 to 16
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "ForInManualAnnotation")
{
    ensureVectorFloat();


    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
type Vertex = {pos: vector, normal: vector}

local function foo(a: {Vertex})
    local sum = 0
    for k, v: Vertex in ipairs(a) do
        sum += v.pos.X
    end
    return sum
end
)",
                   /* includeIrTypes */ true,
                   /* debugLevel */ 2
               ),
        R"(
; function foo(a) line 4
; R0: table [argument 'a']
; R1: number from 0 to 15 [local 'sum']
; R5: number from 6 to 12 [local 'k']
; R6: table from 6 to 12 [local 'v']
; R7: vector from 9 to 11
bb_0:
  CHECK_TAG R0, ttable, exit(entry)
  JUMP bb_4
bb_4:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  STORE_DOUBLE R1, 0
  STORE_TAG R1, tnumber
  GET_CACHED_IMPORT R2, K1 (nil), 1073741824u ('ipairs'), 2u
  %8 = LOAD_TVALUE R0, 0i, ttable
  STORE_TVALUE R3, %8
  INTERRUPT 4u
  SET_SAVEDPC 6u
  CALL R2, 1i, 3i
  CHECK_SAFE_ENV exit(6)
  CHECK_TAG R3, ttable, bb_fallback_5
  CHECK_TAG R4, tnumber, bb_fallback_5
  JUMP_CMP_NUM R4, 0, not_eq, bb_fallback_5, bb_6
bb_6:
  STORE_TAG R2, tnil
  STORE_POINTER R4, 0i
  STORE_EXTRA R4, 144i
  STORE_TAG R4, tlightuserdata
  JUMP bb_bytecode_3
bb_bytecode_2:
  CHECK_TAG R6, ttable, exit(7)
  %28 = LOAD_POINTER R6
  %29 = GET_SLOT_NODE_ADDR %28, 7u, K2 ('pos')
  CHECK_SLOT_MATCH %29, K2 ('pos'), bb_fallback_7
  %31 = LOAD_TVALUE %29, 0i
  STORE_TVALUE R7, %31
  JUMP bb_8
bb_8:
  CHECK_TAG R7, tvector, exit(9)
  %38 = LOAD_FLOAT R7, 0i
  %39 = FLOAT_TO_NUM %38
  STORE_DOUBLE R7, %39
  STORE_TAG R7, tnumber
  CHECK_TAG R1, tnumber, exit(11)
  %46 = LOAD_DOUBLE R1
  %48 = ADD_NUM %46, %39
  STORE_DOUBLE R1, %48
  JUMP bb_bytecode_3
bb_bytecode_3:
  INTERRUPT 12u
  CHECK_GC
  CHECK_TAG R2, tnil, bb_fallback_10
  %55 = LOAD_POINTER R3
  %56 = LOAD_INT R4
  %57 = GET_ARR_ADDR %55, %56
  CHECK_ARRAY_SIZE %55, %56, bb_9
  %59 = LOAD_TAG %57
  JUMP_EQ_TAG %59, tnil, bb_9, bb_11
bb_11:
  %61 = ADD_INT %56, 1i
  STORE_INT R4, %61
  %63 = INT_TO_NUM %61
  STORE_DOUBLE R5, %63
  STORE_TAG R5, tnumber
  %66 = LOAD_TVALUE %57
  STORE_TVALUE R6, %66
  JUMP bb_bytecode_2
bb_9:
  INTERRUPT 14u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "ForInAutoAnnotationIpairs")
{

    CHECK_EQ(
        "\n" + getCodegenHeader(R"(
type Vertex = {pos: vector, normal: vector}

local function foo(a: {Vertex})
    local sum = 0
    for k, v in ipairs(a) do
        local n = v.pos.X
        sum += n
    end
    return sum
end
)"),
        R"(
; function foo(a) line 4
; R0: table [argument 'a']
; R1: number from 0 to 15 [local 'sum']
; R5: number from 6 to 12 [local 'k']
; R6: table from 6 to 12 [local 'v']
; R7: vector from 9 to 11
; R7: number from 7 to 12 [local 'n']
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "ForInAutoAnnotationPairs")
{

    CHECK_EQ(
        "\n" + getCodegenHeader(R"(
type Vertex = {pos: vector, normal: vector}

local function foo(a: {[string]: Vertex})
    local sum = 0
    for k, v in pairs(a) do
        local n = v.pos.X
        sum += n
    end
    return sum
end
)"),
        R"(
; function foo(a) line 4
; R0: table [argument 'a']
; R1: number from 0 to 15 [local 'sum']
; R5: string from 6 to 12 [local 'k']
; R6: table from 6 to 12 [local 'v']
; R7: vector from 9 to 11
; R7: number from 7 to 12 [local 'n']
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "ForInAutoAnnotationGeneric")
{
    CHECK_EQ(
        "\n" + getCodegenHeader(R"(
type Vertex = {pos: vector, normal: vector}

local function foo(a: {Vertex})
    local sum = 0
    for k, v in a do
        local n = v.pos.X
        sum += n
    end
    return sum
end
)"),
        R"(
; function foo(a) line 4
; R0: table [argument 'a']
; R1: number from 0 to 13 [local 'sum']
; R5: number from 4 to 10 [local 'k']
; R6: table from 4 to 10 [local 'v']
; R7: vector from 7 to 9
; R7: number from 5 to 10 [local 'n']
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "CustomUserdataTypes")
{
    // This test requires runtime component to be present
    if (!Luau::CodeGen::isSupported())
        return;

    CHECK_EQ(
        "\n" + getCodegenHeader(R"(
local function foo(v: vec2, x: mat3)
    return v.X * x
end
)"),
        R"(
; function foo(v, x) line 2
; R0: vec2 [argument 'v']
; R1: mat3 [argument 'x']
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "CustomUserdataPropertyAccess")
{
    // This test requires runtime component to be present
    if (!Luau::CodeGen::isSupported())
        return;

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(v: vec2)
    return v.X + v.Y
end
)",
                   /* includeIrTypes */ true
               ),
        R"(
; function foo(v) line 2
; R0: vec2 [argument 'v']
bb_0:
  CHECK_TAG R0, tuserdata, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %6 = LOAD_POINTER R0
  CHECK_USERDATA_TAG %6, 12i, exit(0)
  %8 = BUFFER_READF32 %6, 0i, tuserdata
  %9 = FLOAT_TO_NUM %8
  %16 = BUFFER_READF32 %6, 4i, tuserdata
  %17 = FLOAT_TO_NUM %16
  %26 = ADD_NUM %9, %17
  STORE_DOUBLE R1, %26
  STORE_TAG R1, tnumber
  INTERRUPT 5u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "CustomUserdataPropertyAccess2")
{
    ensureVectorFloat();

    // This test requires runtime component to be present
    if (!Luau::CodeGen::isSupported())
        return;

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(a: mat3)
    return a.Row1 * a.Row2
end
)",
                   /* includeIrTypes */ true
               ),
        R"(
; function foo(a) line 2
; R0: mat3 [argument 'a']
bb_0:
  CHECK_TAG R0, tuserdata, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  FALLBACK_GETTABLEKS 0u, R2, R0, K0 ('Row1')
  FALLBACK_GETTABLEKS 2u, R3, R0, K1 ('Row2')
  CHECK_TAG R2, tvector, exit(4)
  CHECK_TAG R3, tvector, exit(4)
  %14 = LOAD_TVALUE R2, 0i, tvector
  %15 = LOAD_TVALUE R3, 0i, tvector
  %16 = MUL_VEC %14, %15
  %17 = TAG_VECTOR %16
  STORE_TVALUE R1, %17
  INTERRUPT 5u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "CustomUserdataNamecall1")
{
    // This test requires runtime component to be present
    if (!Luau::CodeGen::isSupported())
        return;

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(a: vec2, b: vec2)
    return a:Dot(b)
end
)",
                   /* includeIrTypes */ true
               ),
        R"(
; function foo(a, b) line 2
; R0: vec2 [argument 'a']
; R1: vec2 [argument 'b']
bb_0:
  CHECK_TAG R0, tuserdata, exit(entry)
  CHECK_TAG R1, tuserdata, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %6 = LOAD_TVALUE R1, 0i, tuserdata
  STORE_TVALUE R4, %6
  %10 = LOAD_POINTER R0
  CHECK_USERDATA_TAG %10, 12i, exit(1)
  %14 = LOAD_POINTER R1
  CHECK_USERDATA_TAG %14, 12i, exit(1)
  %16 = BUFFER_READF32 %10, 0i, tuserdata
  %17 = BUFFER_READF32 %14, 0i, tuserdata
  %18 = FLOAT_TO_NUM %16
  %19 = FLOAT_TO_NUM %17
  %20 = MUL_NUM %18, %19
  %21 = BUFFER_READF32 %10, 4i, tuserdata
  %22 = BUFFER_READF32 %14, 4i, tuserdata
  %23 = FLOAT_TO_NUM %21
  %24 = FLOAT_TO_NUM %22
  %25 = MUL_NUM %23, %24
  %26 = ADD_NUM %20, %25
  STORE_DOUBLE R2, %26
  STORE_TAG R2, tnumber
  ADJUST_STACK_TO_REG R2, 1i
  INTERRUPT 4u
  RETURN R2, -1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "CustomUserdataNamecall2")
{
    // This test requires runtime component to be present
    if (!Luau::CodeGen::isSupported())
        return;

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(a: vec2, b: vec2)
    return a:Min(b)
end
)",
                   /* includeIrTypes */ true
               ),
        R"(
; function foo(a, b) line 2
; R0: vec2 [argument 'a']
; R1: vec2 [argument 'b']
bb_0:
  CHECK_TAG R0, tuserdata, exit(entry)
  CHECK_TAG R1, tuserdata, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %6 = LOAD_TVALUE R1, 0i, tuserdata
  STORE_TVALUE R4, %6
  %10 = LOAD_POINTER R0
  CHECK_USERDATA_TAG %10, 12i, exit(1)
  %14 = LOAD_POINTER R1
  CHECK_USERDATA_TAG %14, 12i, exit(1)
  %16 = BUFFER_READF32 %10, 0i, tuserdata
  %17 = BUFFER_READF32 %14, 0i, tuserdata
  %18 = FLOAT_TO_NUM %16
  %19 = FLOAT_TO_NUM %17
  %20 = MIN_NUM %18, %19
  %21 = BUFFER_READF32 %10, 4i, tuserdata
  %22 = BUFFER_READF32 %14, 4i, tuserdata
  %23 = FLOAT_TO_NUM %21
  %24 = FLOAT_TO_NUM %22
  %25 = MIN_NUM %23, %24
  %26 = NUM_TO_FLOAT %20
  %27 = NUM_TO_FLOAT %25
  %28 = NEW_USERDATA 8i, 12i
  BUFFER_WRITEF32 %28, 0i, %26, tuserdata
  BUFFER_WRITEF32 %28, 4i, %27, tuserdata
  STORE_POINTER R2, %28
  STORE_TAG R2, tuserdata
  ADJUST_STACK_TO_REG R2, 1i
  INTERRUPT 4u
  RETURN R2, -1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "CustomUserdataMetamethodDirectFlow")
{
    // This test requires runtime component to be present
    if (!Luau::CodeGen::isSupported())
        return;

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(a: mat3, b: mat3)
    return a * b
end
)",
                   /* includeIrTypes */ true
               ),
        R"(
; function foo(a, b) line 2
; R0: mat3 [argument 'a']
; R1: mat3 [argument 'b']
bb_0:
  CHECK_TAG R0, tuserdata, exit(entry)
  CHECK_TAG R1, tuserdata, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  SET_SAVEDPC 1u
  DO_ARITH R2, R0, R1, 10i
  INTERRUPT 1u
  RETURN R2, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "CustomUserdataMetamethodDirectFlow2")
{
    // This test requires runtime component to be present
    if (!Luau::CodeGen::isSupported())
        return;

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(a: mat3)
    return -a
end
)",
                   /* includeIrTypes */ true
               ),
        R"(
; function foo(a) line 2
; R0: mat3 [argument 'a']
bb_0:
  CHECK_TAG R0, tuserdata, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  SET_SAVEDPC 1u
  DO_ARITH R1, R0, R0, 15i
  INTERRUPT 1u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "CustomUserdataMetamethodDirectFlow3")
{
    // This test requires runtime component to be present
    if (!Luau::CodeGen::isSupported())
        return;

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(a: sequence)
    return #a
end
)",
                   /* includeIrTypes */ true
               ),
        R"(
; function foo(a) line 2
; R0: userdata [argument 'a']
bb_0:
  CHECK_TAG R0, tuserdata, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  SET_SAVEDPC 1u
  DO_LEN R1, R0
  INTERRUPT 1u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "CustomUserdataMetamethod")
{
    // This test requires runtime component to be present
    if (!Luau::CodeGen::isSupported())
        return;

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(a: vec2, b: vec2, c: vec2)
    return -c + a * b
end
)",
                   /* includeIrTypes */ true
               ),
        R"(
; function foo(a, b, c) line 2
; R0: vec2 [argument 'a']
; R1: vec2 [argument 'b']
; R2: vec2 [argument 'c']
bb_0:
  CHECK_TAG R0, tuserdata, exit(entry)
  CHECK_TAG R1, tuserdata, exit(entry)
  CHECK_TAG R2, tuserdata, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %10 = LOAD_POINTER R2
  CHECK_USERDATA_TAG %10, 12i, exit(0)
  %12 = BUFFER_READF32 %10, 0i, tuserdata
  %13 = BUFFER_READF32 %10, 4i, tuserdata
  %14 = UNM_FLOAT %12
  %15 = UNM_FLOAT %13
  %16 = NEW_USERDATA 8i, 12i
  BUFFER_WRITEF32 %16, 0i, %14, tuserdata
  BUFFER_WRITEF32 %16, 4i, %15, tuserdata
  %25 = LOAD_POINTER R0
  CHECK_USERDATA_TAG %25, 12i, bb_exit_3
   ; exit sync: R4, {%16}
  %27 = LOAD_POINTER R1
  CHECK_USERDATA_TAG %27, 12i, bb_exit_4
   ; exit sync: R4, {%16}
  %29 = BUFFER_READF32 %25, 0i, tuserdata
  %30 = BUFFER_READF32 %27, 0i, tuserdata
  %31 = MUL_FLOAT %29, %30
  %32 = BUFFER_READF32 %25, 4i, tuserdata
  %33 = BUFFER_READF32 %27, 4i, tuserdata
  %34 = MUL_FLOAT %32, %33
  %50 = ADD_FLOAT %14, %31
  %53 = ADD_FLOAT %15, %34
  %54 = NEW_USERDATA 8i, 12i
  BUFFER_WRITEF32 %54, 0i, %50, tuserdata
  BUFFER_WRITEF32 %54, 4i, %53, tuserdata
  STORE_POINTER R3, %54
  STORE_TAG R3, tuserdata
  INTERRUPT 3u
  RETURN R3, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "CustomUserdataMapping")
{

    // This test requires runtime component to be present
    if (!Luau::CodeGen::isSupported())
        return;

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(a: mat3)
    print(a, vec2.create(0, 0))
end
)",
                   /* includeIrTypes */ true
               ),
        R"(
; function foo(a) line 2
; R0: mat3 [argument 'a']
bb_0:
  CHECK_TAG R0, tuserdata, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  GET_CACHED_IMPORT R1, K1 (nil), 1073741824u ('print'), 1u
  %6 = LOAD_TVALUE R0, 0i, tuserdata
  STORE_TVALUE R2, %6
  GET_CACHED_IMPORT R3, K4 (nil), 2149583872u ('vec2'.'create'), 4u
  STORE_DOUBLE R4, 0
  STORE_TAG R4, tnumber
  STORE_DOUBLE R5, 0
  STORE_TAG R5, tnumber
  INTERRUPT 7u
  SET_SAVEDPC 8u
  CALL R3, 2i, -1i
  INTERRUPT 8u
  SET_SAVEDPC 9u
  CALL R1, -1i, 0i
  INTERRUPT 9u
  RETURN R0, 0i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "LibraryFieldTypesAndConstants")
{
    ensureVectorFloat();

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(a: vector)
    return Vector3.xAxis * a + Vector3.yAxis
end
)",
                   /* includeIrTypes */ true
               ),
        R"(
; function foo(a) line 2
; R0: vector [argument 'a']
; R2: vector from 3 to 4
; R3: vector from 1 to 2
; R3: vector from 3 to 4
bb_0:
  CHECK_TAG R0, tvector, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %4 = LOAD_TVALUE K0 (1, 0, 0), 0i, tvector
  %11 = LOAD_TVALUE R0, 0i, tvector
  %12 = MUL_VEC %4, %11
  %15 = LOAD_TVALUE K1 (0, 1, 0), 0i, tvector
  %23 = ADD_VEC %12, %15
  %24 = TAG_VECTOR %23
  STORE_TVALUE R1, %24
  INTERRUPT 4u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "LibraryFieldTypesAndConstants")
{
    ensureVectorFloat();

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(a: vector)
    local x = vector.zero
    x += a
    return x
end
)",
                   /* includeIrTypes */ true
               ),
        R"(
; function foo(a) line 2
; R0: vector [argument 'a']
; R1: vector from 0 to 3 [local 'x']
bb_0:
  CHECK_TAG R0, tvector, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %4 = LOAD_TVALUE K0 (0, 0, 0), 0i, tvector
  %11 = LOAD_TVALUE R0, 0i, tvector
  %12 = ADD_VEC %4, %11
  %13 = TAG_VECTOR %12
  STORE_TVALUE R1, %13
  INTERRUPT 2u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "LibraryFieldTypesAndConstantsCApi")
{
    ensureVectorSize3();

    CHECK_EQ(
        "\n" + getCodegenAssemblyUsingCApi(
                   R"(
local function foo()
    return test.some_nil, test.some_boolean, test.some_number, test.some_vector, test.some_string
end
)",
                   /* includeIrTypes */ true
               ),
        R"(
; function foo() line 2
bb_bytecode_0:
  STORE_TAG R0, tnil
  STORE_INT R1, 1i
  STORE_TAG R1, tboolean
  STORE_DOUBLE R2, 4.75
  STORE_TAG R2, tnumber
  %5 = LOAD_TVALUE K1 (1, 2, 4), 0i, tvector
  STORE_TVALUE R3, %5
  %7 = LOAD_TVALUE K2 ('test'), 0i, tstring
  STORE_TVALUE R4, %7
  INTERRUPT 5u
  RETURN R0, 5i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "MathIsNan")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(a: number)
    return math.isnan(a)
end
)"),
        R"(
; function foo(a) line 2
bb_0:
  CHECK_TAG R0, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %8 = LOAD_DOUBLE R0
  %9 = CMP_SPLIT_TVALUE tnumber, tnumber, %8, %8, not_eq
  STORE_INT R1, %9
  STORE_TAG R1, tboolean
  INTERRUPT 5u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "Bit32BtestDirect")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(a: number)
    return bit32.btest(a, 0x1f)
end
)"),
        R"(
; function foo(a) line 2
bb_0:
  CHECK_TAG R0, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %8 = LOAD_DOUBLE R0
  %9 = NUM_TO_UINT %8
  %11 = BITAND_UINT %9, 31i
  %12 = CMP_INT %11, 0i, not_eq
  STORE_INT R1, %12
  STORE_TAG R1, tboolean
  INTERRUPT 7u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "Bit32ReplaceDirect")
{
    ensureVectorFloat();
    ensureVectorSize3();

    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(a: number, b: number)
    local x = bit32.band(a, 0x003FFFFF)
    local y = bit32.band(b, 0x003FFFFF)
    local z = bit32.replace(bit32.rshift(a, 22), bit32.rshift(b, 22), 10, 10)

    local v = vector.create(x, y, z)
    return v, v.x + v.y -- tests UINT_TO_FLOAT propagation as well
end
)"),
        R"(
; function foo(a, b) line 2
bb_0:
  CHECK_TAG R0, tnumber, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %10 = LOAD_DOUBLE R0
  %11 = NUM_TO_UINT %10
  %13 = BITAND_UINT %11, 4194303i
  %22 = LOAD_DOUBLE R1
  %23 = NUM_TO_UINT %22
  %25 = BITAND_UINT %23, 4194303i
  %36 = BITRSHIFT_UINT %11, 22i
  %47 = BITRSHIFT_UINT %23, 22i
  %84 = BITAND_UINT %36, -1047553i
  %85 = BITAND_UINT %47, 1023i
  %86 = BITLSHIFT_UINT %85, 10i
  %87 = BITOR_UINT %84, %86
  %105 = UINT_TO_FLOAT %13
  %106 = UINT_TO_FLOAT %25
  %107 = UINT_TO_FLOAT %87
  STORE_VECTOR R5, %105, %106, %107, tvector
  %111 = LOAD_TVALUE R5, 0i, tvector
  STORE_TVALUE R6, %111
  %116 = FLOAT_TO_NUM %105
  %122 = FLOAT_TO_NUM %106
  %131 = ADD_NUM %116, %122
  STORE_SPLIT_TVALUE R7, tnumber, %131
  INTERRUPT 48u
  RETURN R6, 2i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "Bit32ExtractDirect")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(a: number, b: number)
    return bit32.extract(a, b, 4)
end
)"),
        R"(
; function foo(a, b) line 2
bb_0:
  CHECK_TAG R0, tnumber, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %16 = LOAD_DOUBLE R0
  %17 = LOAD_DOUBLE R1
  %18 = NUM_TO_UINT %16
  %19 = NUM_TO_INT %17
  %24 = ADD_INT %19, 4i
  CHECK_CMP_INT %19, 32i, u_le, bb_exit_4
   ; exit sync: R5, {}
  CHECK_CMP_INT %24, 32i, le, bb_exit_5
   ; exit sync: R5, {}
  %32 = BITRSHIFT_UINT %18, %19
  %33 = BITAND_UINT %32, 15i
  %34 = UINT_TO_NUM %33
  STORE_DOUBLE R2, %34
  STORE_TAG R2, tnumber
  INTERRUPT 8u
  RETURN R2, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "Bit32SingleArg")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(a: number, b: number, c: number)
    return bit32.band(a) + bit32.bor(b) + bit32.bxor(c)
end
)"),
        R"(
; function foo(a, b, c) line 2
bb_0:
  CHECK_TAG R0, tnumber, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  CHECK_TAG R2, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %12 = LOAD_DOUBLE R0
  %13 = NUM_TO_UINT %12
  %14 = UINT_TO_NUM %13
  %22 = LOAD_DOUBLE R1
  %23 = NUM_TO_UINT %22
  %24 = UINT_TO_NUM %23
  %34 = ADD_NUM %14, %24
  %41 = LOAD_DOUBLE R2
  %42 = NUM_TO_UINT %41
  %43 = UINT_TO_NUM %42
  %53 = ADD_NUM %34, %43
  STORE_DOUBLE R3, %53
  STORE_TAG R3, tnumber
  INTERRUPT 17u
  RETURN R3, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "Bit32SingleArgBtest")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(a: number)
    return bit32.btest(a)
end
)"),
        R"(
; function foo(a) line 2
bb_0:
  CHECK_TAG R0, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %8 = LOAD_DOUBLE R0
  %9 = NUM_TO_UINT %8
  %10 = CMP_INT %9, 0i, not_eq
  STORE_INT R1, %10
  STORE_TAG R1, tboolean
  INTERRUPT 5u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "VectorLoadReuse")
{
    ensureVectorFloat();

    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function shuffle(v: vector)
    return v.x * v.x + v.y * v.y
end
)"),
        R"(
; function shuffle(v) line 2
bb_0:
  CHECK_TAG R0, tvector, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %6 = LOAD_FLOAT R0, 0i
  %7 = FLOAT_TO_NUM %6
  %22 = MUL_NUM %7, %7
  %27 = LOAD_FLOAT R0, 4i
  %28 = FLOAT_TO_NUM %27
  %43 = MUL_NUM %28, %28
  %52 = ADD_NUM %22, %43
  STORE_DOUBLE R1, %52
  STORE_TAG R1, tnumber
  INTERRUPT 11u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "VectorShuffle1")
{
    ensureVectorFloat();
    ensureVectorSize3();

    // TODO: opportunity - if we introduce a separate vector shuffle instruction, this can be done in a single shuffle (+/- load and store)
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function shuffle(v: vector)
    return vector.create(v.z, v.x, v.y)
end
)"),
        R"(
; function shuffle(v) line 2
bb_0:
  CHECK_TAG R0, tvector, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %6 = LOAD_FLOAT R0, 8i
  %12 = LOAD_FLOAT R0, 0i
  %18 = LOAD_FLOAT R0, 4i
  STORE_VECTOR R1, %6, %12, %18
  STORE_TAG R1, tvector
  INTERRUPT 10u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "VectorShuffle2")
{
    ensureVectorFloat();
    ensureVectorSize3();

    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function crossshuffle(v: vector, t: vector)
    local tmp1 = vector.create(v.x, v.x, v.z)
    local tmp2 = vector.create(t.y, t.z, t.x)
    return vector.create(tmp1.z, tmp2.x, tmp1.y)
end
)"),
        R"(
; function crossshuffle(v, t) line 2
bb_0:
  CHECK_TAG R0, tvector, exit(entry)
  CHECK_TAG R1, tvector, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %8 = LOAD_FLOAT R0, 0i
  %20 = LOAD_FLOAT R0, 8i
  %43 = LOAD_FLOAT R1, 4i
  STORE_VECTOR R4, %20, %43, %8, tvector
  INTERRUPT 30u
  RETURN R4, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "VectorShuffleFromComposite1")
{
    ensureVectorFloat();

    // This test requires runtime component to be present
    if (!Luau::CodeGen::isSupported())
        return;

    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function test(v: vertex)
    return v.normal.X * v.normal.X + v.normal.Y * v.normal.Y
end
)"),
        R"(
; function test(v) line 2
bb_0:
  CHECK_TAG R0, tuserdata, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %6 = LOAD_POINTER R0
  CHECK_USERDATA_TAG %6, 13i, exit(0)
  %8 = BUFFER_READF32 %6, 12i, tuserdata
  %9 = BUFFER_READF32 %6, 16i, tuserdata
  %16 = FLOAT_TO_NUM %8
  %40 = MUL_NUM %16, %16
  %55 = FLOAT_TO_NUM %9
  %79 = MUL_NUM %55, %55
  %88 = ADD_NUM %40, %79
  STORE_DOUBLE R1, %88
  STORE_TAG R1, tnumber
  INTERRUPT 19u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "VectorShuffleFromComposite2")
{
    // This test requires runtime component to be present
    if (!Luau::CodeGen::isSupported())
        return;

    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function test(v: vertex)
    return v.uv.X * v.uv.Y
end
)"),
        R"(
; function test(v) line 2
bb_0:
  CHECK_TAG R0, tuserdata, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %6 = LOAD_POINTER R0
  CHECK_USERDATA_TAG %6, 13i, exit(0)
  %8 = BUFFER_READF32 %6, 24i, tuserdata
  %9 = BUFFER_READF32 %6, 28i, tuserdata
  %20 = FLOAT_TO_NUM %8
  %39 = FLOAT_TO_NUM %9
  %48 = MUL_NUM %20, %39
  STORE_DOUBLE R1, %48
  STORE_TAG R1, tnumber
  INTERRUPT 9u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "VectorCreateXY")
{
    ensureVectorFloat();
    ensureVectorSize3();

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(a: number): vector
    return vector.create(a, a * 2.0)
end
)"
               ),
        R"(
; function foo(a) line 2
bb_0:
  CHECK_TAG R0, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %6 = LOAD_DOUBLE R0
  %7 = ADD_NUM %6, %6
  %19 = NUM_TO_FLOAT %6
  %20 = NUM_TO_FLOAT %7
  STORE_VECTOR R1, %19, %20, 0
  STORE_TAG R1, tvector
  INTERRUPT 7u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "VectorComparison1")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(a: vector, b: vector)
    return a == b
end
)"),
        R"(
; function foo(a, b) line 2
bb_0:
  CHECK_TAG R0, tvector, exit(entry)
  CHECK_TAG R1, tvector, exit(entry)
  JUMP bb_4
bb_4:
  JUMP bb_bytecode_1
bb_bytecode_1:
  SET_SAVEDPC 1u
  %7 = CMP_ANY R0, R1, eq
  STORE_INT R2, %7
  STORE_TAG R2, tboolean
  JUMP bb_bytecode_3
bb_bytecode_3:
  INTERRUPT 4u
  RETURN R2, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "VectorComparison2")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(a: vector, b)
    return a == b
end
)"),
        R"(
; function foo(a, b) line 2
bb_0:
  CHECK_TAG R0, tvector, exit(entry)
  JUMP bb_4
bb_4:
  JUMP bb_bytecode_1
bb_bytecode_1:
  SET_SAVEDPC 1u
  %5 = CMP_ANY R0, R1, eq
  STORE_INT R2, %5
  STORE_TAG R2, tboolean
  JUMP bb_bytecode_3
bb_bytecode_3:
  INTERRUPT 4u
  RETURN R2, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "ComparisonPropagationWall")
{
    // After CMP_ANY 'z' cannot reuse any SSA registers before
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(a, b)
    local x = type(b)
    local y = (not a) ~= b
    local z = type(b)
    return x, y, z
end
)"),
        R"(
; function foo(a, b) line 2
bb_bytecode_0:
  implicit CHECK_SAFE_ENV exit(0)
  %2 = LOAD_TAG R1
  %3 = GET_TYPE %2, R1
  STORE_POINTER R2, %3
  STORE_TAG R2, tstring
  %7 = LOAD_TAG R0
  %8 = LOAD_INT R0
  %9 = NOT_ANY %7, %8
  STORE_INT R4, %9
  STORE_TAG R4, tboolean
  SET_SAVEDPC 7u
  %13 = CMP_ANY R4, R1, eq
  %14 = SUB_INT 1i, %13
  STORE_INT R3, %14
  STORE_TAG R3, tboolean
  JUMP bb_bytecode_2
bb_bytecode_2:
  implicit CHECK_SAFE_ENV exit(10)
  %23 = LOAD_TAG R1
  %24 = GET_TYPE %23, R1
  STORE_POINTER R4, %24
  STORE_TAG R4, tstring
  INTERRUPT 15u
  RETURN R2, 3i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "VectorLoadStoreOnlySamePrecision")
{
    ensureVectorFloat();
    ensureVectorSize3();

    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function test(x: number, y: number)
    local vec = vector.create(x, y, 0)
    return vec.X + vec.Y + vec.Z
end
)"),
        R"(
; function test(x, y) line 2
bb_0:
  CHECK_TAG R0, tnumber, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %18 = LOAD_DOUBLE R0
  %19 = LOAD_DOUBLE R1
  %21 = NUM_TO_FLOAT %18
  %22 = NUM_TO_FLOAT %19
  %30 = FLOAT_TO_NUM %21
  %36 = FLOAT_TO_NUM %22
  %45 = ADD_NUM %30, %36
  %60 = ADD_NUM %45, 0
  STORE_DOUBLE R3, %60
  STORE_TAG R3, tnumber
  INTERRUPT 16u
  RETURN R3, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "NonNumericalComparison1")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(a: string, b: string, c: {}, d: {})
    return a == b and c == d
end
)"),
        R"(
; function foo(a, b, c, d) line 2
bb_0:
  CHECK_TAG R0, tstring, exit(entry)
  CHECK_TAG R1, tstring, exit(entry)
  CHECK_TAG R2, ttable, exit(entry)
  CHECK_TAG R3, ttable, exit(entry)
  JUMP bb_4
bb_4:
  JUMP bb_bytecode_1
bb_bytecode_1:
  STORE_INT R4, 0i
  STORE_TAG R4, tboolean
  SET_SAVEDPC 2u
  %13 = CMP_ANY R0, R1, eq
  JUMP_CMP_INT %13, 0i, eq, bb_bytecode_3, bb_5
bb_5:
  SET_SAVEDPC 4u
  %16 = CMP_ANY R2, R3, eq
  STORE_INT R4, %16
  STORE_TAG R4, tboolean
  JUMP bb_bytecode_3
bb_bytecode_3:
  INTERRUPT 7u
  RETURN R4, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "NonNumericalComparison2")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(a: string, b: string, c: {}, d: {})
    return a > b and c > d
end
)"),
        R"(
; function foo(a, b, c, d) line 2
bb_0:
  CHECK_TAG R0, tstring, exit(entry)
  CHECK_TAG R1, tstring, exit(entry)
  CHECK_TAG R2, ttable, exit(entry)
  CHECK_TAG R3, ttable, exit(entry)
  JUMP bb_4
bb_4:
  JUMP bb_bytecode_1
bb_bytecode_1:
  STORE_INT R4, 0i
  STORE_TAG R4, tboolean
  SET_SAVEDPC 2u
  %13 = CMP_ANY R1, R0, lt
  JUMP_CMP_INT %13, 0i, eq, bb_bytecode_3, bb_5
bb_5:
  SET_SAVEDPC 4u
  %16 = CMP_ANY R3, R2, lt
  JUMP_CMP_INT %16, 0i, eq, bb_6, bb_bytecode_2
bb_6:
  STORE_INT R4, 0i
  STORE_TAG R4, tboolean
  JUMP bb_bytecode_3
bb_bytecode_2:
  STORE_INT R4, 1i
  STORE_TAG R4, tboolean
  JUMP bb_bytecode_3
bb_bytecode_3:
  INTERRUPT 7u
  RETURN R4, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "BufferRelatedIndicesPositiveBase")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(buf: buffer, a: number)
    return buffer.readi32(buf, a) + buffer.readi32(buf, a + 4) + buffer.readi32(buf, a + 8)
end
)"),
        R"(
; function foo(buf, a) line 2
bb_0:
  CHECK_TAG R0, tbuffer, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %13 = LOAD_POINTER R0
  %14 = LOAD_DOUBLE R1
  %15 = NUM_TO_INT %14
  CHECK_BUFFER_LEN %13, %15, 0i, 12i, %14, exit(2)
  %17 = LOAD_BUFFER_DATA %13
  %18 = BUFFER_READI32 %17, %15, tbuffer
  %19 = INT_TO_NUM %18
  %38 = ADD_INT %15, 4i
  %41 = BUFFER_READI32 %17, %38, tbuffer
  %42 = INT_TO_NUM %41
  %52 = ADD_NUM %19, %42
  %70 = ADD_INT %15, 8i
  %73 = BUFFER_READI32 %17, %70, tbuffer
  %74 = INT_TO_NUM %73
  %84 = ADD_NUM %52, %74
  STORE_DOUBLE R2, %84
  STORE_TAG R2, tnumber
  INTERRUPT 23u
  RETURN R2, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "BufferRelatedIndicesPositiveBaseInverted")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(buf: buffer, a: number)
    return buffer.readi32(buf, a + 8) + buffer.readi32(buf, a + 4) + buffer.readi32(buf, a + 0)
end
)"),
        R"(
; function foo(buf, a) line 2
bb_0:
  CHECK_TAG R0, tbuffer, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %8 = LOAD_DOUBLE R1
  %9 = ADD_NUM %8, 8
  %19 = LOAD_POINTER R0
  %21 = NUM_TO_INT %9
  CHECK_BUFFER_LEN %19, %21, -8i, 4i, %8, bb_exit_6
   ; exit sync: R6, {%9}
  %23 = LOAD_BUFFER_DATA %19
  %24 = BUFFER_READI32 %23, %21, tbuffer
  %25 = INT_TO_NUM %24
  %44 = ADD_INT %21, -4i
  %47 = BUFFER_READI32 %23, %44, tbuffer
  %48 = INT_TO_NUM %47
  %58 = ADD_NUM %25, %48
  %76 = ADD_INT %21, -8i
  %79 = BUFFER_READI32 %23, %76, tbuffer
  %80 = INT_TO_NUM %79
  %90 = ADD_NUM %58, %80
  STORE_DOUBLE R2, %90
  STORE_TAG R2, tnumber
  INTERRUPT 23u
  RETURN R2, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "BufferRelatedIndicesPositiveDynamicBase")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(index: buffer, data: buffer, a: number)
    local i = buffer.readi32(index, a)
    return buffer.readf32(data, i + 0) * buffer.readf32(data, i + 4) * buffer.readf32(data, i + 8)
end
)"),
        R"(
; function foo(index, data, a) line 2
bb_0:
  CHECK_TAG R0, tbuffer, exit(entry)
  CHECK_TAG R1, tbuffer, exit(entry)
  CHECK_TAG R2, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %15 = LOAD_POINTER R0
  %16 = LOAD_DOUBLE R2
  %17 = NUM_TO_INT %16
  CHECK_BUFFER_LEN %15, %17, 0i, 4i, undef, exit(2)
  %19 = LOAD_BUFFER_DATA %15
  %20 = BUFFER_READI32 %19, %17, tbuffer
  %21 = INT_TO_NUM %20
  %38 = LOAD_POINTER R1
  %40 = NUM_TO_INT %21
  CHECK_BUFFER_LEN %38, %40, 0i, 12i, %21, bb_exit_7
   ; exit sync: R8, R3, {%21}
  %42 = LOAD_BUFFER_DATA %38
  %43 = BUFFER_READF32 %42, %40, tbuffer
  %44 = FLOAT_TO_NUM %43
  %63 = ADD_INT %40, 4i
  %66 = BUFFER_READF32 %42, %63, tbuffer
  %67 = FLOAT_TO_NUM %66
  %77 = MUL_NUM %44, %67
  %95 = ADD_INT %40, 8i
  %98 = BUFFER_READF32 %42, %95, tbuffer
  %99 = FLOAT_TO_NUM %98
  %109 = MUL_NUM %77, %99
  STORE_DOUBLE R4, %109
  STORE_TAG R4, tnumber
  INTERRUPT 30u
  RETURN R4, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "BufferRelatedIndicesPositiveLoopRangeBase")
{

    // TODO: opportunity 1 - buffer.len is not a fastcall, but under safe env we can treat it like one and read buffer len field
    // TODO: opportunity 2 - range of 'i' is known, we can check it in loop header
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(buf: buffer, a: number)
    local s = 0
    for i = 0, buffer.len(buf) - 1, 12 do
        s += buffer.readf32(buf, i) * buffer.readf32(buf, i + 4) * buffer.readf32(buf, i + 8)
    end
    return s
end
)"),
        R"(
; function foo(buf, a) line 2
bb_0:
  CHECK_TAG R0, tbuffer, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  JUMP bb_4
bb_4:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  STORE_DOUBLE R2, 0
  STORE_TAG R2, tnumber
  STORE_DOUBLE R5, 0
  STORE_TAG R5, tnumber
  GET_CACHED_IMPORT R6, K3 (nil), 2148534272u ('buffer'.'len'), 3u
  %12 = LOAD_TVALUE R0, 0i, tbuffer
  STORE_TVALUE R7, %12
  INTERRUPT 5u
  SET_SAVEDPC 7u
  CALL R6, 1i, 1i
  CHECK_TAG R6, tnumber, bb_fallback_5
  %19 = LOAD_DOUBLE R6
  %20 = SUB_NUM %19, 1
  STORE_DOUBLE R3, %20
  STORE_TAG R3, tnumber
  JUMP bb_6
bb_6:
  STORE_DOUBLE R4, 12
  STORE_TAG R4, tnumber
  CHECK_TAG R3, tnumber, exit(9)
  %33 = LOAD_DOUBLE R3
  JUMP_CMP_NUM R5, %33, not_le, bb_bytecode_3, bb_bytecode_2
bb_bytecode_2:
  implicit CHECK_SAFE_ENV exit(10)
  INTERRUPT 10u
  CHECK_TAG R5, tnumber, exit(12)
  %44 = LOAD_POINTER R0
  %45 = LOAD_DOUBLE R5
  %46 = NUM_TO_INT %45
  CHECK_BUFFER_LEN %44, %46, 0i, 12i, %45, exit(12)
  %48 = LOAD_BUFFER_DATA %44
  %49 = BUFFER_READF32 %48, %46, tbuffer
  %50 = FLOAT_TO_NUM %49
  %69 = ADD_INT %46, 4i
  %72 = BUFFER_READF32 %48, %69, tbuffer
  %73 = FLOAT_TO_NUM %72
  %83 = MUL_NUM %50, %73
  %101 = ADD_INT %46, 8i
  %104 = BUFFER_READF32 %48, %101, tbuffer
  %105 = FLOAT_TO_NUM %104
  %115 = MUL_NUM %83, %105
  CHECK_TAG R2, tnumber, bb_exit_10
   ; exit sync: R8, R7, R6, {%105, %83, %115}
  %122 = LOAD_DOUBLE R2
  %124 = ADD_NUM %122, %115
  STORE_DOUBLE R2, %124
  CHECK_GC
  %127 = LOAD_DOUBLE R3
  %129 = ADD_NUM %45, 12
  STORE_DOUBLE R5, %129
  JUMP_CMP_NUM %129, %127, le, bb_bytecode_2, bb_bytecode_3
bb_bytecode_3:
  INTERRUPT 35u
  RETURN R2, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "BufferRelatedIndicesPositiveAdvancingBase")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(buf: buffer, pos: number, a: number, b: number, c: number)
    buffer.writei32(buf, pos, a)
    pos += 4
    buffer.writei32(buf, pos, b)
    pos += 4
    buffer.writei32(buf, pos, c)
    pos += 4

    return pos
end
)"),
        R"(
; function foo(buf, pos, a, b, c) line 2
bb_0:
  CHECK_TAG R0, tbuffer, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  CHECK_TAG R2, tnumber, exit(entry)
  CHECK_TAG R3, tnumber, exit(entry)
  CHECK_TAG R4, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %22 = LOAD_POINTER R0
  %23 = LOAD_DOUBLE R1
  %24 = NUM_TO_INT %23
  CHECK_BUFFER_LEN %22, %24, 0i, 12i, %23, exit(2)
  CHECK_BUFFER_MUTABLE %22, exit(2)
  %27 = LOAD_BUFFER_DATA %22
  %28 = LOAD_DOUBLE R2
  %29 = NUM_TO_UINT %28
  BUFFER_WRITEI32 %27, %24, %29, tbuffer
  %35 = ADD_NUM %23, 4
  %49 = ADD_INT %24, 4i
  %53 = LOAD_DOUBLE R3
  %54 = NUM_TO_UINT %53
  BUFFER_WRITEI32 %27, %49, %54, tbuffer
  %60 = ADD_NUM %35, 4
  %74 = ADD_INT %24, 8i
  %78 = LOAD_DOUBLE R4
  %79 = NUM_TO_UINT %78
  BUFFER_WRITEI32 %27, %74, %79, tbuffer
  %85 = ADD_NUM %60, 4
  STORE_DOUBLE R1, %85
  INTERRUPT 27u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "BufferRelatedIndicesNegativeBase")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(buf: buffer, a: number)
    return buffer.readi32(buf, a - 8) + buffer.readi32(buf, a - 4) + buffer.readi32(buf, a - 0)
end
)"),
        R"(
; function foo(buf, a) line 2
bb_0:
  CHECK_TAG R0, tbuffer, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %8 = LOAD_DOUBLE R1
  %9 = SUB_NUM %8, 8
  %19 = LOAD_POINTER R0
  %21 = NUM_TO_INT %9
  CHECK_BUFFER_LEN %19, %21, 0i, 12i, %8, bb_exit_6
   ; exit sync: R6, {%9}
  %23 = LOAD_BUFFER_DATA %19
  %24 = BUFFER_READI32 %23, %21, tbuffer
  %25 = INT_TO_NUM %24
  %44 = ADD_INT %21, 4i
  %47 = BUFFER_READI32 %23, %44, tbuffer
  %48 = INT_TO_NUM %47
  %58 = ADD_NUM %25, %48
  %76 = ADD_INT %21, 8i
  %79 = BUFFER_READI32 %23, %76, tbuffer
  %80 = INT_TO_NUM %79
  %90 = ADD_NUM %58, %80
  STORE_DOUBLE R2, %90
  STORE_TAG R2, tnumber
  INTERRUPT 23u
  RETURN R2, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "BufferRelatedIndicesMixedBase")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(buf: buffer, a: number)
    return buffer.readi32(buf, a) + buffer.readi32(buf, a - 4) + buffer.readi32(buf, a + 4)
end
)"),
        R"(
; function foo(buf, a) line 2
bb_0:
  CHECK_TAG R0, tbuffer, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %13 = LOAD_POINTER R0
  %14 = LOAD_DOUBLE R1
  %15 = NUM_TO_INT %14
  CHECK_BUFFER_LEN %13, %15, -4i, 8i, %14, exit(2)
  %17 = LOAD_BUFFER_DATA %13
  %18 = BUFFER_READI32 %17, %15, tbuffer
  %19 = INT_TO_NUM %18
  %38 = ADD_INT %15, -4i
  %41 = BUFFER_READI32 %17, %38, tbuffer
  %42 = INT_TO_NUM %41
  %52 = ADD_NUM %19, %42
  %70 = ADD_INT %15, 4i
  %73 = BUFFER_READI32 %17, %70, tbuffer
  %74 = INT_TO_NUM %73
  %84 = ADD_NUM %52, %74
  STORE_DOUBLE R2, %84
  STORE_TAG R2, tnumber
  INTERRUPT 23u
  RETURN R2, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "BufferSanityPositive")
{
    const char* source = R"(
local function foo(zero: number, b1: buffer, b2: buffer)
    buffer.writei8(b1, zero + 0, buffer.readi8(b1, zero + 0))
    buffer.writeu8(b1, zero + 0, buffer.readu8(b1, zero + 0))

    buffer.writei8(b2, zero + 0, buffer.readi8(b2, zero + 0))
    buffer.writeu8(b2, zero + 0, buffer.readu8(b2, zero + 0))
    buffer.writei8(b2, zero + 1, buffer.readi8(b2, zero + 1))
    buffer.writeu8(b2, zero + 1, buffer.readu8(b2, zero + 1))
    buffer.writei16(b2, zero + 0, buffer.readi16(b2, zero + 0))
    buffer.writeu16(b2, zero + 0, buffer.readu16(b2, zero + 0))
end
)";

    // The dead store optimizer drops the redundant `zero + 0` (%11) and reuses %10 directly at every exit sync site.
    CHECK_EQ(
        "\n" + getCodegenAssembly(source),
        R"(
; function foo(zero, b1, b2) line 2
bb_0:
  CHECK_TAG R0, tnumber, exit(entry)
  CHECK_TAG R1, tbuffer, exit(entry)
  CHECK_TAG R2, tbuffer, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %10 = LOAD_DOUBLE R0
  %27 = LOAD_POINTER R1
  %29 = NUM_TO_INT %10
  CHECK_BUFFER_LEN %27, %29, 0i, 1i, undef, bb_exit_19
   ; exit sync: R8, R5, {%10}
  %31 = LOAD_BUFFER_DATA %27
  %32 = BUFFER_READI8 %31, %29, tbuffer
  CHECK_BUFFER_MUTABLE %27, bb_exit_20
   ; exit sync: R6, R5, {%32, %10}
  BUFFER_WRITEI8 %31, %29, %32, tbuffer
  %81 = BUFFER_READU8 %31, %29, tbuffer
  BUFFER_WRITEI8 %31, %29, %81, tbuffer
  %125 = LOAD_POINTER R2
  CHECK_BUFFER_LEN %125, %29, 0i, 2i, %10, bb_exit_21
   ; exit sync: R8, R5, {%10}
  %129 = LOAD_BUFFER_DATA %125
  %130 = BUFFER_READI8 %129, %29, tbuffer
  CHECK_BUFFER_MUTABLE %125, bb_exit_22
   ; exit sync: R6, R5, {%130, %10}
  BUFFER_WRITEI8 %129, %29, %130, tbuffer
  %179 = BUFFER_READU8 %129, %29, tbuffer
  BUFFER_WRITEI8 %129, %29, %179, tbuffer
  %225 = ADD_INT %29, 1i
  %228 = BUFFER_READI8 %129, %225, tbuffer
  BUFFER_WRITEI8 %129, %225, %228, tbuffer
  %277 = BUFFER_READU8 %129, %225, tbuffer
  BUFFER_WRITEI8 %129, %225, %277, tbuffer
  %326 = BUFFER_READI16 %129, %29, tbuffer
  BUFFER_WRITEI16 %129, %29, %326, tbuffer
  %375 = BUFFER_READU16 %129, %29, tbuffer
  BUFFER_WRITEI16 %129, %29, %375, tbuffer
  INTERRUPT 112u
  RETURN R0, 0i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "BufferSanityNegative")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(one: number, b1: buffer, b2: buffer)
    buffer.writei8(b1, one - 1, buffer.readi8(b1, one - 1))
    buffer.writeu8(b1, one - 1, buffer.readu8(b1, one - 1))

    buffer.writei8(b2, one - 1, buffer.readi8(b2, one - 1))
    buffer.writeu8(b2, one - 1, buffer.readu8(b2, one - 1))
    buffer.writei8(b2, one - 0, buffer.readi8(b2, one - 0))
    buffer.writeu8(b2, one - 0, buffer.readu8(b2, one - 0))
    buffer.writei16(b2, one - 1, buffer.readi16(b2, one - 1))
    buffer.writeu16(b2, one - 1, buffer.readu16(b2, one - 1))
end
)"),
        R"(
; function foo(one, b1, b2) line 2
bb_0:
  CHECK_TAG R0, tnumber, exit(entry)
  CHECK_TAG R1, tbuffer, exit(entry)
  CHECK_TAG R2, tbuffer, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %10 = LOAD_DOUBLE R0
  %11 = SUB_NUM %10, 1
  %27 = LOAD_POINTER R1
  %29 = NUM_TO_INT %11
  CHECK_BUFFER_LEN %27, %29, 0i, 1i, undef, bb_exit_19
   ; exit sync: R8, R5, {%11}
  %31 = LOAD_BUFFER_DATA %27
  %32 = BUFFER_READI8 %31, %29, tbuffer
  CHECK_BUFFER_MUTABLE %27, bb_exit_20
   ; exit sync: R6, R5, {%11, %32}
  BUFFER_WRITEI8 %31, %29, %32, tbuffer
  %81 = BUFFER_READU8 %31, %29, tbuffer
  BUFFER_WRITEI8 %31, %29, %81, tbuffer
  %125 = LOAD_POINTER R2
  CHECK_BUFFER_LEN %125, %29, 0i, 2i, %10, bb_exit_21
   ; exit sync: R8, R5, {%11}
  %129 = LOAD_BUFFER_DATA %125
  %130 = BUFFER_READI8 %129, %29, tbuffer
  CHECK_BUFFER_MUTABLE %125, bb_exit_22
   ; exit sync: R6, R5, {%11, %130}
  BUFFER_WRITEI8 %129, %29, %130, tbuffer
  %179 = BUFFER_READU8 %129, %29, tbuffer
  BUFFER_WRITEI8 %129, %29, %179, tbuffer
  %225 = ADD_INT %29, 1i
  %228 = BUFFER_READI8 %129, %225, tbuffer
  BUFFER_WRITEI8 %129, %225, %228, tbuffer
  %277 = BUFFER_READU8 %129, %225, tbuffer
  BUFFER_WRITEI8 %129, %225, %277, tbuffer
  %326 = BUFFER_READI16 %129, %29, tbuffer
  BUFFER_WRITEI16 %129, %29, %326, tbuffer
  %375 = BUFFER_READU16 %129, %29, tbuffer
  BUFFER_WRITEI16 %129, %29, %375, tbuffer
  INTERRUPT 112u
  RETURN R0, 0i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "NumericConversionReplacementCheck")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(buf: buffer, a: number)
    math.ldexp(a, a) -- generate NUM_TO_INT early

    -- range checks cannot make NUM_TO_INT exit to VM at a later location
    return buffer.readi32(buf, a) + buffer.readi32(buf, a + 4)
end
)"),
        R"(
; function foo(buf, a) line 2
bb_0:
  CHECK_TAG R0, tbuffer, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %13 = LOAD_DOUBLE R1
  %15 = NUM_TO_INT %13
  %27 = LOAD_POINTER R0
  CHECK_BUFFER_LEN %27, %15, 0i, 8i, %13, bb_exit_6
   ; exit sync: R2, {%13, %15}
  %31 = LOAD_BUFFER_DATA %27
  %32 = BUFFER_READI32 %31, %15, tbuffer
  %33 = INT_TO_NUM %32
  %52 = ADD_INT %15, 4i
  %55 = BUFFER_READI32 %31, %52, tbuffer
  %56 = INT_TO_NUM %55
  %66 = ADD_NUM %33, %56
  STORE_SPLIT_TVALUE R2, tnumber, %66
  INTERRUPT 22u
  RETURN R2, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "BufferRelatedIndicesPositiveMultBase")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(buf: buffer, a: number)
    return buffer.readi32(buf, a * 4) + buffer.readi32(buf, (a + 1) * 4) + buffer.readi32(buf, (a + 2) * 4)
end
)"),
        R"(
; function foo(buf, a) line 2
bb_0:
  CHECK_TAG R0, tbuffer, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %8 = LOAD_DOUBLE R1
  %9 = MUL_NUM %8, 4
  %19 = LOAD_POINTER R0
  %21 = NUM_TO_INT %9
  CHECK_BUFFER_LEN %19, %21, 0i, 12i, %8, bb_exit_6
   ; exit sync: R6, {%9}
  %23 = LOAD_BUFFER_DATA %19
  %24 = BUFFER_READI32 %23, %21, tbuffer
  %25 = INT_TO_NUM %24
  %50 = ADD_INT %21, 4i
  %53 = BUFFER_READI32 %23, %50, tbuffer
  %54 = INT_TO_NUM %53
  %64 = ADD_NUM %25, %54
  %88 = ADD_INT %21, 8i
  %91 = BUFFER_READI32 %23, %88, tbuffer
  %92 = INT_TO_NUM %91
  %102 = ADD_NUM %64, %92
  STORE_DOUBLE R2, %102
  STORE_TAG R2, tnumber
  INTERRUPT 25u
  RETURN R2, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "BufferRelatedIndicesPositiveMultBase2")
{
    // Different index multipliers are not merged
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(buf: buffer, a: number)
    return buffer.readi32(buf, a * 4) + buffer.readi32(buf, (a + 1) * 8)
end
)"),
        R"(
; function foo(buf, a) line 2
bb_0:
  CHECK_TAG R0, tbuffer, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %8 = LOAD_DOUBLE R1
  %9 = MUL_NUM %8, 4
  %19 = LOAD_POINTER R0
  %21 = NUM_TO_INT %9
  CHECK_BUFFER_LEN %19, %21, 0i, 4i, undef, bb_exit_5
   ; exit sync: R5, {%9}
  %23 = LOAD_BUFFER_DATA %19
  %24 = BUFFER_READI32 %23, %21, tbuffer
  %25 = INT_TO_NUM %24
  %32 = ADD_NUM %8, 1
  %38 = MUL_NUM %32, 8
  %50 = NUM_TO_INT %38
  CHECK_BUFFER_LEN %19, %50, 0i, 4i, undef, bb_exit_6
   ; exit sync: R7, R6, R3, {%32, %38, %25}
  %53 = BUFFER_READI32 %23, %50, tbuffer
  %54 = INT_TO_NUM %53
  %64 = ADD_NUM %25, %54
  STORE_DOUBLE R2, %64
  STORE_TAG R2, tnumber
  INTERRUPT 16u
  RETURN R2, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "BufferRelatedIndicesPositiveMultBaseInt")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(buf: buffer, a: number)
    -- trying to be helpful
    local t1 = bit32.bor(a, 0)
    local t2 = bit32.bor(t1 + 8, 0)
    local t3 = bit32.bor(t1 + 16, 0)
    return buffer.readf64(buf, t1) + buffer.readf64(buf, t2) + buffer.readf64(buf, t3)
end
)"),
        R"(
; function foo(buf, a) line 2
bb_0:
  CHECK_TAG R0, tbuffer, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %10 = LOAD_DOUBLE R1
  %11 = NUM_TO_UINT %10
  %29 = ADD_INT %11, 8i
  %47 = ADD_INT %11, 16i
  %61 = LOAD_POINTER R0
  %63 = TRUNCATE_UINT %11
  CHECK_BUFFER_LEN %61, %63, 0i, 24i, undef, bb_exit_9
   ; exit sync: R4, R3, R2, {%47, %29, %11}
  %65 = LOAD_BUFFER_DATA %61
  %66 = BUFFER_READF64 %65, %63, tbuffer
  %82 = BUFFER_READF64 %65, %29, tbuffer
  %92 = ADD_NUM %66, %82
  %107 = BUFFER_READF64 %65, %47, tbuffer
  %117 = ADD_NUM %92, %107
  STORE_SPLIT_TVALUE R5, tnumber, %117
  INTERRUPT 44u
  RETURN R5, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "BufferRelatedIndicesMixedSizes")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(buf: buffer, a: number)
    return buffer.readi8(buf, a) + buffer.readi8(buf, a + 4) + buffer.readf64(buf, a - 1)
end
)"),
        R"(
; function foo(buf, a) line 2
bb_0:
  CHECK_TAG R0, tbuffer, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %13 = LOAD_POINTER R0
  %14 = LOAD_DOUBLE R1
  %15 = NUM_TO_INT %14
  CHECK_BUFFER_LEN %13, %15, -1i, 7i, %14, exit(2)
  %17 = LOAD_BUFFER_DATA %13
  %18 = BUFFER_READI8 %17, %15, tbuffer
  %19 = INT_TO_NUM %18
  %38 = ADD_INT %15, 4i
  %41 = BUFFER_READI8 %17, %38, tbuffer
  %42 = INT_TO_NUM %41
  %52 = ADD_NUM %19, %42
  %70 = ADD_INT %15, -1i
  %73 = BUFFER_READF64 %17, %70, tbuffer
  %83 = ADD_NUM %52, %73
  STORE_DOUBLE R2, %83
  STORE_TAG R2, tnumber
  INTERRUPT 23u
  RETURN R2, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "BufferVmExitSync")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(buf: buffer, a: number, b: number, c: number)
    local x = buffer.readu8(buf, a * b)
    local y = buffer.readu8(buf, a * b + c)
    return x, y
end
)"),
        R"(
; function foo(buf, a, b, c) line 2
bb_0:
  CHECK_TAG R0, tbuffer, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  CHECK_TAG R2, tnumber, exit(entry)
  CHECK_TAG R3, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %14 = LOAD_DOUBLE R1
  %16 = MUL_NUM %14, R2
  %26 = LOAD_POINTER R0
  %28 = NUM_TO_INT %16
  CHECK_BUFFER_LEN %26, %28, 0i, 1i, undef, bb_exit_5
   ; exit sync: R6, {%16}
  %30 = LOAD_BUFFER_DATA %26
  %31 = BUFFER_READU8 %30, %28, tbuffer
  %32 = INT_TO_NUM %31
  STORE_DOUBLE R4, %32
  STORE_TAG R4, tnumber
  %51 = ADD_NUM %16, R3
  %63 = NUM_TO_INT %51
  CHECK_BUFFER_LEN %26, %63, 0i, 1i, undef, bb_exit_6
   ; exit sync: R8, R7, {%16, %51}
  %66 = BUFFER_READU8 %30, %63, tbuffer
  %67 = INT_TO_NUM %66
  STORE_DOUBLE R5, %67
  STORE_TAG R5, tnumber
  INTERRUPT 15u
  RETURN R4, 2i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "BufferVmExitSyncMultiUseSink")
{
    // This test captures that 'a * b' is only needed for the VM exit to display the 'expected' value of 's' if buffer read throws an exception
    // If the compiler output makes this test outdated, it can be removed as we have IR builder tests covering this as well
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(buf: buffer, a: number, b: number, p: number, q: number)
    local s = a * b
    local v1 = buffer.readi32(buf, p)
    local v2 = buffer.readi32(buf, q)
    s = v1 + v2
    return s
end
)"),
        R"(
; function foo(buf, a, b, p, q) line 2
bb_0:
  CHECK_TAG R0, tbuffer, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  CHECK_TAG R2, tnumber, exit(entry)
  CHECK_TAG R3, tnumber, exit(entry)
  CHECK_TAG R4, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %16 = LOAD_DOUBLE R1
  %17 = LOAD_DOUBLE R2
  %28 = LOAD_POINTER R0
  %29 = LOAD_DOUBLE R3
  %30 = NUM_TO_INT %29
  CHECK_BUFFER_LEN %28, %30, 0i, 4i, undef, bb_exit_5
   ; exit sync: R5, {%16, %17}
  %32 = LOAD_BUFFER_DATA %28
  %33 = BUFFER_READI32 %32, %30, tbuffer
  %34 = INT_TO_NUM %33
  %46 = LOAD_DOUBLE R4
  %47 = NUM_TO_INT %46
  CHECK_BUFFER_LEN %28, %47, 0i, 4i, undef, bb_exit_6
   ; exit sync: R6, R5, {%34, %16, %17}
  %50 = BUFFER_READI32 %32, %47, tbuffer
  %51 = INT_TO_NUM %50
  %61 = ADD_NUM %34, %51
  STORE_SPLIT_TVALUE R5, tnumber, %61
  INTERRUPT 16u
  RETURN R5, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "BufferEffects")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(buf: buffer)
    buffer.writef64(buf, 0, 3.14)
    local u1 = buffer.writeu8(buf, 4, 170)
    local u2 = buffer.writeu8(buf, 5, 187)
    local u3 = buffer.writeu8(buf, 0, 255)
    return buffer.readf64(buf, 0), u1, u2, u3
end
)",
                   false,
                   1,
                   2,
                   true
               ),
        R"(
; function foo(buf) line 2
bb_0:
  CHECK_TAG R0, tbuffer, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %18 = LOAD_POINTER R0
  CHECK_BUFFER_LEN %18, 0i, 0i, 8i, undef, bb_exit_12
   ; exit sync: R4, R3, {}
  CHECK_BUFFER_MUTABLE %18, bb_exit_13
   ; exit sync: R4, R3, {}
  %23 = LOAD_BUFFER_DATA %18
  BUFFER_WRITEF64 %23, 0i, 3.1400000000000001, tbuffer
  STORE_SPLIT_TVALUE R3, tnumber, 4
  STORE_SPLIT_TVALUE R4, tnumber, 170
  SET_SAVEDPC 12u
  %36 = INVOKE_FASTCALL 67u, R1, R0, R3, R4, 3i, 1i
  CHECK_FASTCALL_RES %36, bb_fallback_4
  JUMP bb_linear_11
bb_linear_11:
  STORE_DOUBLE R4, 5
  STORE_TAG R4, tnumber
  STORE_DOUBLE R5, 187
  STORE_TAG R5, tnumber
  SET_SAVEDPC 20u
  %116 = INVOKE_FASTCALL 67u, R2, R0, R4, R5, 3i, 1i
  CHECK_FASTCALL_RES %116, bb_fallback_6
  STORE_DOUBLE R5, 0
  STORE_TAG R5, tnumber
  STORE_DOUBLE R6, 255
  STORE_TAG R6, tnumber
  SET_SAVEDPC 28u
  %128 = INVOKE_FASTCALL 67u, R3, R0, R5, R6, 3i, 1i
  CHECK_FASTCALL_RES %128, bb_fallback_8
  CHECK_BUFFER_LEN %18, 0i, 0i, 8i, undef, exit(34)
  %136 = BUFFER_READF64 %23, 0i, tbuffer
  STORE_DOUBLE R4, %136
  STORE_TAG R4, tnumber
  %140 = LOAD_TVALUE R1
  STORE_TVALUE R5, %140
  %142 = LOAD_TVALUE R2
  STORE_TVALUE R6, %142
  %144 = LOAD_TVALUE R3
  STORE_TVALUE R7, %144
  INTERRUPT 42u
  RETURN R4, 4i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "Bit32NoDoubleTemporariesAdd")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(a: number, b: number)
    local a = bit32.band(bit32.bor(a, 0) + bit32.bor(b, 0), 0xffff)
    local b = bit32.band(bit32.bor(a, 0) + 127, 0xffff)
    local c = bit32.band(254 + bit32.bor(a, 1), 0xffff)
    return a, b, c
end
)"),
        R"(
; function foo(a, b) line 2
bb_0:
  CHECK_TAG R0, tnumber, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %10 = LOAD_DOUBLE R0
  %11 = NUM_TO_UINT %10
  %22 = LOAD_DOUBLE R1
  %23 = NUM_TO_UINT %22
  %44 = ADD_INT %11, %23
  %46 = BITAND_UINT %44, 65535i
  %47 = UINT_TO_NUM %46
  STORE_DOUBLE R2, %47
  STORE_TAG R2, tnumber
  %74 = ADD_INT %46, 127i
  %76 = BITAND_UINT %74, 65535i
  %77 = UINT_TO_NUM %76
  STORE_SPLIT_TVALUE R3, tnumber, %77
  %88 = BITOR_UINT %46, 1i
  %104 = ADD_INT %88, 254i
  %106 = BITAND_UINT %104, 65535i
  %107 = UINT_TO_NUM %106
  STORE_SPLIT_TVALUE R4, tnumber, %107
  INTERRUPT 49u
  RETURN R2, 3i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "Bit32HasToUseDoubleTemporariesAdd")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(a: number, b: number)
    local a = bit32.band(bit32.bor(a, 0) + 0.75, 0xffff)
    local b = bit32.band(bit32.bor(a, 0) + 1e30, 0xffff)
    local c = bit32.band(1e30 + bit32.bor(a, 1), 0xffff)
    return a, b, c
end
)"),
        R"(
; function foo(a, b) line 2
bb_0:
  CHECK_TAG R0, tnumber, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %10 = LOAD_DOUBLE R0
  %11 = NUM_TO_UINT %10
  %14 = UINT_TO_NUM %11
  %21 = ADD_NUM %14, 0.75
  %29 = NUM_TO_UINT %21
  %31 = BITAND_UINT %29, 65535i
  %32 = UINT_TO_NUM %31
  STORE_DOUBLE R2, %32
  STORE_TAG R2, tnumber
  %51 = ADD_NUM %32, 1e+30
  %59 = NUM_TO_UINT %51
  %61 = BITAND_UINT %59, 65535i
  %62 = UINT_TO_NUM %61
  STORE_SPLIT_TVALUE R3, tnumber, %62
  %73 = BITOR_UINT %31, 1i
  %74 = UINT_TO_NUM %73
  %81 = ADD_NUM %74, 1e+30
  %89 = NUM_TO_UINT %81
  %91 = BITAND_UINT %89, 65535i
  %92 = UINT_TO_NUM %91
  STORE_SPLIT_TVALUE R4, tnumber, %92
  INTERRUPT 42u
  RETURN R2, 3i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "Bit32NoDoubleTemporariesSub")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(a: number, b: number)
    local a = bit32.band(bit32.bor(a, 0) - bit32.bor(b, 0), 0xffff)
    local b = bit32.band(bit32.bor(a, 0) - 127, 0xffff)
    local c = bit32.band(254 - bit32.bor(a, 1), 0xffff)
    return a, b, c
end
)"),
        R"(
; function foo(a, b) line 2
bb_0:
  CHECK_TAG R0, tnumber, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %10 = LOAD_DOUBLE R0
  %11 = NUM_TO_UINT %10
  %22 = LOAD_DOUBLE R1
  %23 = NUM_TO_UINT %22
  %44 = SUB_INT %11, %23
  %46 = BITAND_UINT %44, 65535i
  %47 = UINT_TO_NUM %46
  STORE_DOUBLE R2, %47
  STORE_TAG R2, tnumber
  %74 = SUB_INT %46, 127i
  %76 = BITAND_UINT %74, 65535i
  %77 = UINT_TO_NUM %76
  STORE_SPLIT_TVALUE R3, tnumber, %77
  %88 = BITOR_UINT %46, 1i
  %104 = SUB_INT 254i, %88
  %106 = BITAND_UINT %104, 65535i
  %107 = UINT_TO_NUM %106
  STORE_SPLIT_TVALUE R4, tnumber, %107
  INTERRUPT 49u
  RETURN R2, 3i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "Bit32HasToUseDoubleTemporariesSub")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(a: number, b: number)
    local a = bit32.band(bit32.bor(a, 0) - 0.75, 0xffff)
    local b = bit32.band(bit32.bor(a, 0) - 1e30, 0xffff)
    local c = bit32.band(1e30 - bit32.bor(a, 1), 0xffff)
    return a, b, c
end
)"),
        R"(
; function foo(a, b) line 2
bb_0:
  CHECK_TAG R0, tnumber, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %10 = LOAD_DOUBLE R0
  %11 = NUM_TO_UINT %10
  %14 = UINT_TO_NUM %11
  %21 = SUB_NUM %14, 0.75
  %29 = NUM_TO_UINT %21
  %31 = BITAND_UINT %29, 65535i
  %32 = UINT_TO_NUM %31
  STORE_DOUBLE R2, %32
  STORE_TAG R2, tnumber
  %51 = SUB_NUM %32, 1e+30
  %59 = NUM_TO_UINT %51
  %61 = BITAND_UINT %59, 65535i
  %62 = UINT_TO_NUM %61
  STORE_SPLIT_TVALUE R3, tnumber, %62
  %73 = BITOR_UINT %31, 1i
  %74 = UINT_TO_NUM %73
  %81 = SUB_NUM 1e+30, %74
  %89 = NUM_TO_UINT %81
  %91 = BITAND_UINT %89, 65535i
  %92 = UINT_TO_NUM %91
  STORE_SPLIT_TVALUE R4, tnumber, %92
  INTERRUPT 42u
  RETURN R2, 3i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "OptionalOr")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(a, b)
    a = a or 0
    b = b or 0
    return a + b
end
-- when a function like 'foo' is inlined, those 'default values' collapse
local function bar()
    return foo(3, 4)
end
-- Luwu: reading it keeps the inlined function's body, which nothing would call otherwise
return foo
)"),
        R"(
; function foo(a, b) line 2
bb_bytecode_0:
  %0 = LOAD_TVALUE R0
  %1 = LOAD_TVALUE K0 (0)
  %2 = SELECT_IF_TRUTHY %0, %0, %1
  STORE_TVALUE R0, %2
  %4 = LOAD_TVALUE R1
  %5 = LOAD_TVALUE K0 (0)
  %6 = SELECT_IF_TRUTHY %4, %4, %5
  STORE_TVALUE R1, %6
  CHECK_TAG R0, tnumber, bb_fallback_1
  CHECK_TAG R1, tnumber, bb_fallback_1
  %12 = LOAD_DOUBLE R0
  %14 = ADD_NUM %12, R1
  STORE_DOUBLE R2, %14
  STORE_TAG R2, tnumber
  JUMP bb_2
bb_2:
  INTERRUPT 3u
  RETURN R2, 1i
; function bar() line 8
bb_bytecode_0:
  STORE_DOUBLE R0, 7
  STORE_TAG R0, tnumber
  INTERRUPT 5u
  RETURN R0, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "LinearAndOr")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(a, b)
    return a and b, a or b
end
local function bar()
    local a, b = foo(3, 4)
    return a, b
end
-- Luwu: reading it keeps the inlined function's body, which nothing would call otherwise
return foo
)"),
        R"(
; function foo(a, b) line 2
bb_bytecode_0:
  %0 = LOAD_TVALUE R0
  %1 = LOAD_TVALUE R1
  %2 = SELECT_IF_TRUTHY %0, %1, %0
  STORE_TVALUE R2, %2
  %6 = SELECT_IF_TRUTHY %0, %0, %1
  STORE_TVALUE R3, %6
  INTERRUPT 2u
  RETURN R2, 2i
; function bar() line 5
bb_bytecode_0:
  STORE_DOUBLE R0, 4
  STORE_TAG R0, tnumber
  STORE_DOUBLE R1, 3
  STORE_TAG R1, tnumber
  INTERRUPT 2u
  RETURN R0, 2i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "OldStyleConditional")
{
    // TODO: opportunity - this can be done in two SELECT_IF_TRUTHY, but we cannot match such complex sequences right now
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(a: boolean, b: number, c: number)
    local x = a and b or c
    return x + 1
end
)"),
        R"(
; function foo(a, b, c) line 2
bb_0:
  CHECK_TAG R0, tboolean, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  CHECK_TAG R2, tnumber, exit(entry)
  JUMP bb_4
bb_4:
  JUMP bb_bytecode_1
bb_bytecode_1:
  JUMP_IF_FALSY R0, bb_bytecode_2, bb_5
bb_5:
  %9 = LOAD_TVALUE R1, 0i, tnumber
  STORE_TVALUE R3, %9
  JUMP bb_bytecode_3
bb_bytecode_2:
  %12 = LOAD_TVALUE R2, 0i, tnumber
  STORE_TVALUE R3, %12
  JUMP bb_bytecode_3
bb_bytecode_3:
  CHECK_TAG R3, tnumber, exit(4)
  %17 = LOAD_DOUBLE R3
  %18 = ADD_NUM %17, 1
  STORE_DOUBLE R4, %18
  STORE_TAG R4, tnumber
  INTERRUPT 5u
  RETURN R4, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "NewStyleConditional")
{
    // TODO: opportunity - this can be done in one SELECT_IF_TRUTHY, but this is also hard to detect in current system
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function foo(a: boolean, b: number, c: number)
    local x = if a then b else c
    return x + 1
end
)"),
        R"(
; function foo(a, b, c) line 2
bb_0:
  CHECK_TAG R0, tboolean, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  CHECK_TAG R2, tnumber, exit(entry)
  JUMP bb_4
bb_4:
  JUMP bb_bytecode_1
bb_bytecode_1:
  JUMP_IF_FALSY R0, bb_bytecode_2, bb_5
bb_5:
  %9 = LOAD_TVALUE R1, 0i, tnumber
  STORE_TVALUE R3, %9
  JUMP bb_bytecode_3
bb_bytecode_2:
  %12 = LOAD_TVALUE R2, 0i, tnumber
  STORE_TVALUE R3, %12
  JUMP bb_bytecode_3
bb_bytecode_3:
  CHECK_TAG R3, tnumber, exit(4)
  %17 = LOAD_DOUBLE R3
  %18 = ADD_NUM %17, 1
  STORE_DOUBLE R4, %18
  STORE_TAG R4, tnumber
  INTERRUPT 5u
  RETURN R4, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "RecursiveRemoval1")
{
    // Check that this compiles with no assertions
    CHECK(
        getCodegenAssembly(R"(
repeat
local _ = # {} < # {} < _ < _ < _ ^ _ ^ ""
until ""
)")
            .size() > 0
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "RecursiveRemoval2")
{
    // Check that this compiles with no assertions
    CHECK(
        getCodegenAssembly(R"(
local _

for l0={[1]=(_),},_ do
    _ += _
    for l0={[1]=(_),},_ do
        break
    end
end
)")
            .size() > 0
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "RecursiveRemoval3")
{
    // Check that this compiles with no assertions
    CHECK(
        getCodegenAssembly(R"(
while {_,} do
    local _
    repeat
        _ = "x",_ or {}
    until "x"
end
return l0
)")
            .size() > 0
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "RecursiveRemoval4")
{
    // Check that this compiles with no assertions
    CHECK(
        getCodegenAssembly(R"(
local _ = 5633,5633
while "" do
    _ += bit32.replace(_,function() end,0)
    for l0=_,{_,} do
        do
            _ += bit32.replace(_,nil,0)
            local _
        end
    end
end
)")
            .size() > 0
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "FuzzTagsAcrossChains")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function f(...)
    if bit32.btest(538976288,4,4,4,262144) then
    elseif bit32.btest(538976288,4,_,4,67108864) then
    end
end
)",
                   false,
                   1,
                   1
               ),
        R"(
; function f() line 2
bb_bytecode_0:
  implicit CHECK_SAFE_ENV exit(0)
  FALLBACK_PREPVARARGS 0u, 0i
  STORE_INT R0, 0i
  STORE_TAG R0, tboolean
  JUMP_IF_FALSY R0, bb_bytecode_1, bb_4
bb_4:
  INTERRUPT 11u
  RETURN R0, 0i
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(12)
  GET_CACHED_IMPORT R3, K6 (nil), 1078984704u ('_'), 15u
  CHECK_TAG R3, tnumber, bb_exit_6
   ; exit sync: R5, R4, R2, R1, {}
  STORE_INT R0, 0i
  STORE_TAG R0, tboolean
  JUMP_IF_FALSY R0, bb_bytecode_2, bb_bytecode_2
bb_bytecode_2:
  INTERRUPT 23u
  RETURN R0, 0i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "FuzzTest1")
{
    // Check that this compiles with no assertions
    CHECK(
        getCodegenAssembly(R"(
local _ = 5633,5633
while _ do
    _ ^= _
    for l0=_,_,{[# {}]=_,} do
        repeat
        until _
    end
end
)")
            .size() > 0
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "FuzzTest2")
{
    // Check that this compiles with no assertions
    CHECK(
        getCodegenAssembly(R"(
local _
while true ~= _ do
    _ = nil
end
_ = _,{},16711935 ~= _,{["" ~= _]=16711935,},_ ~= _
while {} ~= _ do
    _ = nil
end
)")
            .size() > 0
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "FuzzTest3")
{
    // Check that this compiles with no assertions
    CHECK(
        getCodegenAssembly(R"(
local function f(...)
    local _ = ``,_
    _ ..= _(_()(_(_ and (...),_ .. _),_(_)),_(_(_(_(_ .. _,- _),_(_)),_()(_)),_(_,_._)))
    _(_)
end
)")
            .size() > 0
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "FuzzTest4")
{
    // Check that this compiles with no assertions
    CHECK(
        getCodegenAssembly(R"(
local _ = math.exp,_(),_
local _ = math._,_(_(_),_(_ and _),_(_(_),_,_,_()),`{nil}`),_
for l41=_,_ do
end
l0 -= _(0,_(# _,_(_),_(_(_),_(_),_,_()),`{nil}`))
)")
            .size() > 0
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "FuzzTest5")
{
    ensureVectorSize3();

    // Check that this compiles with no assertions
    CHECK(
        getCodegenAssembly(R"(
local _ = 32768
while "" do
    n0 ..= 0
    for l0=`{-2013233152}`,65535 do
        local l0 = vector.create(`{-2013233152}`,-2147450880,_,_)
        _ = _,_ // 0,_ // _
    end
end
)")
            .size() > 0
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "FuzzTest6")
{
    // Check that this compiles with no assertions
    CHECK(
        getCodegenAssembly(R"(
local l0:any = _(393216),# 0,n0
while vector.sign(_ and true) do
_ ..= nil
do end
for l0=_,_,vector.sign(_ + - _) do
for l0=_,_,vector.sign() do
do end
end
end
end
)")
            .size() > 0
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "FuzzTest7")
{
    ensureVectorSize3();

    // Check that this compiles with no assertions
    CHECK(
        getCodegenAssembly(R"(
for l0=0,32768 do end

local _ = vector.create(14941,14941,14848)

local function l0() end

_,l0,_,_,_G,_ = vector.clamp(_,_ / _,_),- - _
)")
            .size() > 0
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "FuzzTest8")
{
    // Check that this compiles with no assertions
    CHECK(
        getCodegenAssembly(R"(
local function f(...)
    local _ = bit32.arshift
    local _ = (_),_(_(# # true,0),30),_(l158(true,_),0),_(_(l9,8258560),_)(_),_ + _,_
end
)")
            .size() > 0
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "FuzzTest9")
{
    // Check that this compiles with no assertions
    CHECK(
        getCodegenAssembly(R"(
local function f(...)
    local _ = bit32.lshift
    local _ = nil,bit32(l0(_(_(8200202,0,_),nil),_),_),_(_,1752395619),{_=_(_,0),},_(_(_(8200202,0,_),0,""),0),_[_]
end
)")
            .size() > 0
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "FuzzTest10")
{
    // Check that this compiles with no assertions
    CHECK(
        getCodegenAssembly(R"(
local function f(...)
    local b, t = ...
    t[buffer.readi8(b, -52436992 * -52436992)] /= buffer.readi8(b, -52436992 * 52436991)
end
)")
            .size() > 0
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "FuzzTest11")
{
    // Check that this compiles with no assertions
    CHECK(
        getCodegenAssembly(R"(
local function f(...)
    local _ = 1024,l0[_],...
    function _(l1, l118, l32, ...)
        for l0,l0,l0 in nil,__index,_ do
        end
        _ = _,vector.min((_),nil),_,nil
        _ = _ + _[l0]
        n0 = nil
    end
    _(_,_,_,_)
end
)")
            .size() > 0
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "FuzzTest12")
{
    // Check that this compiles with no assertions
    CHECK(
        getCodegenAssembly(R"(
local function f(...)
    if buffer.readf64(_, bit32.bxor(0,_,0), function() _ += _ end) then
    elseif ... then
    end
end
)")
            .size() > 0
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "FuzzTest13")
{
    // Check that this compiles with no assertions
    CHECK(
        getCodegenAssembly(R"(
local function f(...)
    local l0 = require(module0)
    buffer.writeu8(l0,1697972224 * 4,function(l0,...)end)
    buffer.writef32(l0,1697972224 * 4,function(l0,...)end)
end
)")
            .size() > 0
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "FuzzTest14")
{
    // Check that this compiles with no assertions
    CHECK(
        getCodegenAssembly(R"(
local function f(...)
    local _ = true
    if tanh then
        l242,_,_,_._ = _,tanh,_,_
        _(...)
        _ = {}
    elseif _ then
        l242,_,_,_._ = _,{_=_,_=_,},_
        _(...)
        _ = {}
    elseif _ then
    end
end
)")
            .size() > 0
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "FuzzTest15")
{
    // Check that this compiles with no assertions
    CHECK(
        getCodegenAssembly(R"(
repeat
for _ in {next=_,},_ do
end
_ = _,_
do end
for l32 in _,{} do
end
until _()
repeat
for _ in next,{_=_,},l0(),_ do
end
_,n0 = l0[_],_,131072 ^ _
for l32 in next,{} do
end
for l32 in next,{sort=_,} do
end
until l0()
)")
            .size() > 0
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "FuzzTest16")
{
    // Check that this compiles with no assertions
    CHECK(
        getCodegenAssembly(R"(
local function f(...)
    local _
    table.insert(_,insert)
    repeat
    table.insert(_,insert)
    local l0 = "",{_=_,_=_,n0=_,n0=_,n0=_,n1=_,_=_,n0=_,}
    _ = nil
    until ...
end
)")
            .size() > 0
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "FuzzTest17")
{
    // Check that this compiles with no assertions
    CHECK(
        getCodegenAssembly(R"(
local function f(...)
    local _ = vector.sign,l0
    _({_,},_,_,_,true,_,_({(if _ then _ else n0._),}),_)
    _(true,vector,_,nil,true,_(- _,l0),n0.sign)
end
)")
            .size() > 0
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "FuzzTest18")
{
    assemblyOptions.compilationOptions.flags = Luau::CodeGen::CodeGen_ColdFunctions;
    compilationOptions.typeInfoLevel = 0;

    // Check that this compiles with no assertions
    CHECK(
        getCodegenAssembly(
            R"(
_[_](_)
local _ = 538976256,_()()
do end
_ = 28672,false,_ ~= _ - _ - _ / _ >= _ - _ - _ / _ - _ - _ - "" - _ - _ - _,not _ - "",not _ - _ - _,_
)",
            false,
            1,
            1
        )
            .size() > 0
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "FuzzTest19")
{
    ensureVectorSize3();

    assemblyOptions.compilationOptions.flags = Luau::CodeGen::CodeGen_ColdFunctions;
    compilationOptions.typeInfoLevel = 0;

    // Check that this compiles with no assertions
    CHECK(
        getCodegenAssembly(
            R"(
local _ = tonumber(159)
_ += _
while 128 do
_,_ = vector.create(_,2304)
do end
while {_,[rawequal(_,_)]=l115,} do
end
end
while {1048576,[rawequal(_,_,_,_ + 128)]=l255,} do
_ = -5
end
_ += _
l0,_ = false,_
do end
)",
            false,
            1,
            1
        )
            .size() > 0
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "FuzzTest20")
{
    ensureVectorSize3();

    // Check that this compiles with no assertions
    CHECK(
        getCodegenAssembly(R"(
local function f(...)
    vector.sign(vector.create(3080192,vector.dot(_,_)))
    vector.sign(vector.create(3080192,vector.dot(_,_)))
end
)")
            .size() > 0
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "FuzzTest21")
{
    // Check that this compiles with no assertions
    CHECK(
        getCodegenAssembly(R"(
local function f(...)
    local _ = (_)._,math.abs(...)._,_._
    local _ = `{string.byte("",0,_)}`,math.abs(...,...).n8,_._
end
)")
            .size() > 0
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "FuzzTest22")
{
    // Check that this compiles with no assertions
    CHECK(
        getCodegenAssembly(
            R"(
local function f(...)
    local _ = _
    for l0=-1,22 do
        for l0=512,187 do
            for l8=16,0 do
                repeat
                until _
                l0 ^= _
                buffer.readi16(_,_)
            end
            integer.min(_.tanh)
            integer.min(_.tanh)
        end
    end
end
)",
            false,
            1,
            1
        )
            .size() > 0
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "FuzzTest23")
{
    CHECK(
        getCodegenAssembly(
            R"(
local _ = ...
for l0=_._,_,... do
repeat
until nil
end
)"
        )
            .size() > 0
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "FuzzTest24")
{
    // Check that this compiles with no assertions
    CHECK(
        getCodegenAssembly(
            R"(
local _ = function(l1,l1)
    local _
    n0,_,_,l0,_._,_[""] = _ == _,``,_,_,_
    _ ""
end
_ ""
while _ {} do end
_ ""
_ {_ == _,}
)"
        )
            .size() > 0
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "FuzzTest25")
{
    CHECK(
        getCodegenAssembly(
            R"(
local _ = ...
local _ = function(l0,l4,l0: ()->())
    local _ = l0,_.n249 + l0
    n0,_,l0 = _,_,{},n0,_
    n0 *= _
    while true do
    end
end
_()
)"
        )
            .size() > 0
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "FuzzTest26")
{
    ScopedFastFlag debugLuwuIntegers{FFlag::DebugLuwuIntegers, true};
    ScopedFastFlag luauIntegerType{FFlag::LuauIntegerType2, true};

    CHECK(
        getCodegenAssembly(
            R"(
local function foo(...)
    local _ = ...
    buffer.readu32(_,_,_,nil,integer.max(0i64,_,_,_,_,_,_,_,_,_,_,_,_,_,nil,- _,_,_),_)
end
)"
        )
            .size() > 0
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "UpvalueAccessLoadStore1")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local m = 1

local function foo(a: number, b: number)
    return m * a + m * b
end

function setm(x) m = x end
)"),
        R"(
; function foo(a, b) line 4
bb_0:
  CHECK_TAG R0, tnumber, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %6 = GET_UPVALUE U0
  STORE_TVALUE R4, %6
  CHECK_TAG R4, tnumber, exit(1)
  %12 = LOAD_DOUBLE R4
  %14 = MUL_NUM %12, R0
  %25 = MUL_NUM %12, R1
  %34 = ADD_NUM %14, %25
  STORE_DOUBLE R2, %34
  STORE_TAG R2, tnumber
  INTERRUPT 5u
  RETURN R2, 1i
; function setm(x) line 8
bb_bytecode_0:
  %0 = LOAD_TVALUE R0
  SET_UPVALUE U0, %0, undef
  INTERRUPT 1u
  RETURN R0, 0i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "UpvalueAccessLoadStore2")
{
    // TODO: opportunity - if the value was just stored to VM register in parts, we can use those parts to store upvalue
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local m

local function foo(a: number, b: number)
    m = a - b
    m = m * a + m * b
    return m + a
end
)"),
        R"(
; function foo(a, b) line 4
bb_0:
  CHECK_TAG R0, tnumber, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %10 = LOAD_DOUBLE R0
  %11 = LOAD_DOUBLE R1
  %12 = SUB_NUM %10, %11
  STORE_DOUBLE R2, %12
  STORE_TAG R2, tnumber
  %15 = LOAD_TVALUE R2, 0i, tnumber
  SET_UPVALUE U0, %15, tnumber
  %25 = MUL_NUM %12, %10
  %36 = MUL_NUM %12, %11
  %45 = ADD_NUM %25, %36
  STORE_DOUBLE R2, %45
  %48 = LOAD_TVALUE R2, 0i, tnumber
  SET_UPVALUE U0, %48, tnumber
  %58 = ADD_NUM %45, %10
  STORE_DOUBLE R2, %58
  INTERRUPT 10u
  RETURN R2, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "UpvalueAccessLoadStore3")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local m = 1

local function foo()
    local a = m
    m = a
    local b = m
    m = b
    return m + a + b
end

function setm(x, y) m = x end
)"),
        R"(
; function foo() line 4
bb_bytecode_0:
  %0 = GET_UPVALUE U0
  SET_UPVALUE U0, %0, undef
  SET_UPVALUE U0, %0, undef
  STORE_TVALUE R4, %0
  CHECK_TAG R4, tnumber, bb_exit_1
   ; exit sync: R1, R0, {%0}
  %14 = LOAD_DOUBLE R4
  %16 = ADD_NUM %14, %14
  %25 = ADD_NUM %16, %14
  STORE_DOUBLE R2, %25
  STORE_TAG R2, tnumber
  INTERRUPT 7u
  RETURN R2, 1i
; function setm(x, y) line 12
bb_bytecode_0:
  %0 = LOAD_TVALUE R0
  SET_UPVALUE U0, %0, undef
  INTERRUPT 1u
  RETURN R0, 0i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "UpvalueAccessLoadStore4")
{

    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local arr: {number}

local function foo(a: number)
    for i = 1,#arr do
        arr[i] = arr[i] + arr[i] * a
    end
end

arr = {1, 2, 3, 4}
)"),
        R"(
; function foo(a) line 4
bb_0:
  CHECK_TAG R0, tnumber, exit(entry)
  JUMP bb_4
bb_4:
  JUMP bb_bytecode_1
bb_bytecode_1:
  STORE_DOUBLE R3, 1
  STORE_TAG R3, tnumber
  %6 = GET_UPVALUE U0
  STORE_TVALUE R4, %6
  CHECK_TAG R4, ttable, exit(2)
  %10 = LOAD_POINTER R4
  CHECK_NO_METATABLE %10, bb_fallback_5
  %12 = TABLE_LEN %10
  %13 = INT_TO_NUM %12
  STORE_DOUBLE R1, %13
  STORE_TAG R1, tnumber
  JUMP bb_6
bb_6:
  STORE_DOUBLE R2, 1
  STORE_TAG R2, tnumber
  %26 = LOAD_DOUBLE R1
  JUMP_CMP_NUM R3, %26, not_le, bb_bytecode_3, bb_bytecode_2
bb_bytecode_2:
  INTERRUPT 5u
  %30 = GET_UPVALUE U0
  STORE_TVALUE R4, %30
  STORE_TVALUE R7, %30
  CHECK_TAG R7, ttable, exit(7)
  %38 = LOAD_POINTER R7
  %39 = LOAD_DOUBLE R3
  %40 = TRY_NUM_TO_INDEX %39, bb_fallback_7
  %41 = SUB_INT %40, 1i
  CHECK_ARRAY_SIZE %38, %41, bb_fallback_7
  CHECK_NO_METATABLE %38, bb_fallback_7
  %44 = GET_ARR_ADDR %38, %41
  %45 = LOAD_TVALUE %44
  STORE_TVALUE R6, %45
  JUMP bb_linear_17
bb_linear_17:
  STORE_TVALUE R8, %45
  CHECK_TAG R8, tnumber, bb_fallback_11
  %140 = LOAD_DOUBLE R8
  %142 = MUL_NUM %140, R0
  %152 = ADD_NUM %140, %142
  STORE_DOUBLE R5, %152
  STORE_TAG R5, tnumber
  CHECK_READONLY %38, bb_fallback_15
  STORE_SPLIT_TVALUE %44, tnumber, %152
  CHECK_GC
  %171 = LOAD_DOUBLE R1
  %173 = ADD_NUM %39, 1
  STORE_DOUBLE R3, %173
  JUMP_CMP_NUM %173, %171, le, bb_bytecode_2, bb_bytecode_3
bb_8:
  %51 = GET_UPVALUE U0
  STORE_TVALUE R9, %51
  CHECK_TAG R9, ttable, exit(9)
  %57 = LOAD_POINTER R9
  %58 = LOAD_DOUBLE R3
  %59 = TRY_NUM_TO_INDEX %58, bb_fallback_9
  %60 = SUB_INT %59, 1i
  CHECK_ARRAY_SIZE %57, %60, bb_fallback_9
  CHECK_NO_METATABLE %57, bb_fallback_9
  %63 = GET_ARR_ADDR %57, %60
  %64 = LOAD_TVALUE %63
  STORE_TVALUE R8, %64
  JUMP bb_10
bb_10:
  CHECK_TAG R8, tnumber, bb_fallback_11
  %74 = LOAD_DOUBLE R8
  %76 = MUL_NUM %74, R0
  STORE_DOUBLE R7, %76
  STORE_TAG R7, tnumber
  JUMP bb_12
bb_12:
  CHECK_TAG R6, tnumber, bb_fallback_13
  CHECK_TAG R7, tnumber, bb_fallback_13
  %87 = LOAD_DOUBLE R6
  %89 = ADD_NUM %87, R7
  STORE_DOUBLE R5, %89
  STORE_TAG R5, tnumber
  JUMP bb_14
bb_14:
  CHECK_TAG R4, ttable, exit(12)
  %100 = LOAD_POINTER R4
  %101 = LOAD_DOUBLE R3
  %102 = TRY_NUM_TO_INDEX %101, bb_fallback_15
  %103 = SUB_INT %102, 1i
  CHECK_ARRAY_SIZE %100, %103, bb_fallback_15
  CHECK_NO_METATABLE %100, bb_fallback_15
  CHECK_READONLY %100, bb_fallback_15
  %107 = GET_ARR_ADDR %100, %103
  %108 = LOAD_TVALUE R5
  STORE_TVALUE %107, %108
  BARRIER_TABLE_FORWARD %100, R5, undef
  JUMP bb_16
bb_16:
  CHECK_GC
  %116 = LOAD_DOUBLE R1
  %117 = LOAD_DOUBLE R3
  %118 = ADD_NUM %117, 1
  STORE_DOUBLE R3, %118
  JUMP_CMP_NUM %118, %116, le, bb_bytecode_2, bb_bytecode_3
bb_bytecode_3:
  INTERRUPT 14u
  RETURN R0, 0i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "BufferLoadStoreProp1")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function test(b: buffer)
    return buffer.readf32(b, 0) * buffer.readf32(b, 0) + buffer.readf32(b, 4) * buffer.readf32(b, 4)
end
)"),
        R"(
; function test(b) line 2
bb_0:
  CHECK_TAG R0, tbuffer, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %8 = LOAD_POINTER R0
  CHECK_BUFFER_LEN %8, 0i, 0i, 8i, undef, exit(2)
  %11 = LOAD_BUFFER_DATA %8
  %12 = BUFFER_READF32 %11, 0i, tbuffer
  %13 = FLOAT_TO_NUM %12
  %36 = MUL_NUM %13, %13
  %47 = BUFFER_READF32 %11, 4i, tbuffer
  %48 = FLOAT_TO_NUM %47
  %71 = MUL_NUM %48, %48
  %80 = ADD_NUM %36, %71
  STORE_DOUBLE R1, %80
  STORE_TAG R1, tnumber
  INTERRUPT 31u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "BufferLoadStoreProp2")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function test(b: buffer)
    buffer.writei8(b, 10, 32)
    assert(buffer.readi8(b, 10) == 32)

    buffer.writei8(b, 14, 4)
    buffer.writei8(b, 13, 3)
    buffer.writei8(b, 12, 2)
    buffer.writei8(b, 11, 1)

    return buffer.readi8(b, 11) + buffer.readi8(b, 12) + buffer.readi8(b, 14) + buffer.readi8(b, 13)
end
)"),
        R"(
; function test(b) line 2
bb_0:
  CHECK_TAG R0, tbuffer, exit(entry)
  JUMP bb_4
bb_4:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %18 = LOAD_POINTER R0
  CHECK_BUFFER_LEN %18, 10i, 0i, 5i, undef, bb_exit_17
   ; exit sync: R4, R3, {}
  CHECK_BUFFER_MUTABLE %18, bb_exit_18
   ; exit sync: R4, R3, {}
  %23 = LOAD_BUFFER_DATA %18
  BUFFER_WRITEI8 %23, 10i, 32i, tbuffer
  JUMP bb_bytecode_3
bb_bytecode_3:
  JUMP bb_8
bb_8:
  BUFFER_WRITEI8 %23, 14i, 4i, tbuffer
  BUFFER_WRITEI8 %23, 13i, 3i, tbuffer
  BUFFER_WRITEI8 %23, 12i, 2i, tbuffer
  BUFFER_WRITEI8 %23, 11i, 1i, tbuffer
  STORE_DOUBLE R1, 10
  STORE_TAG R1, tnumber
  INTERRUPT 86u
  RETURN R1, 1i
)"
    );
}

// When dealing with constants and buffer loads/store of the same size, all assertions disappear as conditions are true
TEST_CASE_FIXTURE(LoweringFixture, "BufferLoadStoreProp3")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function storeloadpreserve(b: buffer)
    buffer.writeu32(b, 0, 0xffffffff)
    assert(buffer.readi32(b, 0) == -1)
    assert(buffer.readu32(b, 0) == 4294967295)

    buffer.writei32(b, 0, -1)
    assert(buffer.readi32(b, 0) == -1)
    assert(buffer.readu32(b, 0) == 4294967295)

    buffer.writei16(b, 0, 65535)
    assert(buffer.readi16(b, 0) == -1)
    assert(buffer.readu16(b, 0) == 65535)

    buffer.writeu16(b, 0, 65535)
    assert(buffer.readi16(b, 0) == -1)
    assert(buffer.readu16(b, 0) == 65535)

    buffer.writeu8(b, 0, 0xffffffff)
    assert(buffer.readi8(b, 0) == -1)
    assert(buffer.readu8(b, 0) == 255)

    buffer.writeu16(b, 0, 0xffffffff)
    assert(buffer.readi16(b, 0) == -1)
    assert(buffer.readu16(b, 0) == 65535)
end
)"),
        R"(
; function storeloadpreserve(b) line 2
bb_0:
  CHECK_TAG R0, tbuffer, exit(entry)
  JUMP bb_26
bb_26:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %18 = LOAD_POINTER R0
  CHECK_BUFFER_LEN %18, 0i, 0i, 4i, undef, bb_exit_69
   ; exit sync: R4, R3, {}
  CHECK_BUFFER_MUTABLE %18, bb_exit_70
   ; exit sync: R4, R3, {}
  %23 = LOAD_BUFFER_DATA %18
  BUFFER_WRITEI32 %23, 0i, -1i, tbuffer
  JUMP bb_bytecode_3
bb_bytecode_3:
  JUMP bb_30
bb_30:
  JUMP bb_bytecode_5
bb_bytecode_5:
  JUMP bb_33
bb_33:
  BUFFER_WRITEI32 %23, 0i, -1i, tbuffer
  JUMP bb_bytecode_7
bb_bytecode_7:
  JUMP bb_37
bb_37:
  JUMP bb_bytecode_9
bb_bytecode_9:
  JUMP bb_40
bb_40:
  BUFFER_WRITEI16 %23, 0i, 65535i, tbuffer
  JUMP bb_bytecode_11
bb_bytecode_11:
  JUMP bb_44
bb_44:
  JUMP bb_bytecode_13
bb_bytecode_13:
  JUMP bb_47
bb_47:
  BUFFER_WRITEI16 %23, 0i, 65535i, tbuffer
  JUMP bb_bytecode_15
bb_bytecode_15:
  JUMP bb_51
bb_51:
  JUMP bb_bytecode_17
bb_bytecode_17:
  JUMP bb_54
bb_54:
  BUFFER_WRITEI8 %23, 0i, -1i, tbuffer
  JUMP bb_bytecode_19
bb_bytecode_19:
  JUMP bb_58
bb_58:
  JUMP bb_bytecode_21
bb_bytecode_21:
  JUMP bb_61
bb_61:
  BUFFER_WRITEI16 %23, 0i, -1i, tbuffer
  JUMP bb_bytecode_23
bb_bytecode_23:
  JUMP bb_65
bb_65:
  JUMP bb_bytecode_25
bb_bytecode_25:
  JUMP bb_68
bb_68:
  INTERRUPT 228u
  RETURN R0, 0i
)"
    );
}

// When dealing with unknown numbers, stores can be propagated to loads with proper zero/signed extension
TEST_CASE_FIXTURE(LoweringFixture, "BufferLoadStoreProp4")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(R"(
local function test(b: buffer, n: number, f: number)
    buffer.writei8(b, 0, n)
    buffer.writef64(b, 100, buffer.readi8(b, 0))
    buffer.writei8(b, 108, buffer.readi8(b, 0))
    buffer.writeu8(b, 109, buffer.readi8(b, 0))

    buffer.writeu8(b, 2, n)
    buffer.writef64(b, 116, buffer.readu8(b, 2))
    buffer.writeu8(b, 124, buffer.readu8(b, 2))
    buffer.writei8(b, 125, buffer.readu8(b, 2))

    buffer.writei16(b, 4, n)
    buffer.writef64(b, 132, buffer.readi16(b, 4))
    buffer.writei16(b, 140, buffer.readi16(b, 4))
    buffer.writeu16(b, 142, buffer.readi16(b, 4))

    buffer.writeu16(b, 8, n)
    buffer.writef64(b, 148, buffer.readu16(b, 8))
    buffer.writeu16(b, 156, buffer.readu16(b, 8))
    buffer.writei16(b, 158, buffer.readu16(b, 8))

    buffer.writei32(b, 12, n)
    buffer.writef64(b, 164, buffer.readi32(b, 12))
    buffer.writei32(b, 172, buffer.readi32(b, 12))
    buffer.writeu32(b, 176, buffer.readi32(b, 12))

    buffer.writeu32(b, 20, n)
    buffer.writef64(b, 180, buffer.readu32(b, 20))
    buffer.writeu32(b, 188, buffer.readu32(b, 20))
    buffer.writei32(b, 192, buffer.readu32(b, 20))

    buffer.writef32(b, 28, f)
    buffer.writef64(b, 196, buffer.readf32(b, 28))
    buffer.writef32(b, 196, buffer.readf32(b, 28))

    buffer.writef64(b, 32, f)
    buffer.writef64(b, 204, buffer.readf64(b, 32))
    buffer.writef32(b, 204, buffer.readf64(b, 32))
end
)"),
        R"(
; function test(b, n, f) line 2
bb_0:
  CHECK_TAG R0, tbuffer, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  CHECK_TAG R2, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %20 = LOAD_POINTER R0
  CHECK_BUFFER_LEN %20, 0i, 0i, 212i, undef, bb_exit_55
   ; exit sync: R5, {}
  CHECK_BUFFER_MUTABLE %20, bb_exit_56
   ; exit sync: R5, {}
  %25 = LOAD_BUFFER_DATA %20
  %26 = LOAD_DOUBLE R1
  %27 = NUM_TO_UINT %26
  BUFFER_WRITEI8 %25, 0i, %27, tbuffer
  %40 = SEXTI8_INT %27
  %41 = INT_TO_NUM %40
  BUFFER_WRITEF64 %25, 100i, %41, tbuffer
  BUFFER_WRITEI8 %25, 108i, %27, tbuffer
  BUFFER_WRITEI8 %25, 109i, %27, tbuffer
  BUFFER_WRITEI8 %25, 2i, %27, tbuffer
  %166 = BITAND_UINT %27, 255i
  %167 = INT_TO_NUM %166
  BUFFER_WRITEF64 %25, 116i, %167, tbuffer
  BUFFER_WRITEI8 %25, 124i, %27, tbuffer
  BUFFER_WRITEI8 %25, 125i, %27, tbuffer
  BUFFER_WRITEI16 %25, 4i, %27, tbuffer
  %292 = SEXTI16_INT %27
  %293 = INT_TO_NUM %292
  BUFFER_WRITEF64 %25, 132i, %293, tbuffer
  BUFFER_WRITEI16 %25, 140i, %27, tbuffer
  BUFFER_WRITEI16 %25, 142i, %27, tbuffer
  BUFFER_WRITEI16 %25, 8i, %27, tbuffer
  %418 = BITAND_UINT %27, 65535i
  %419 = INT_TO_NUM %418
  BUFFER_WRITEF64 %25, 148i, %419, tbuffer
  BUFFER_WRITEI16 %25, 156i, %27, tbuffer
  BUFFER_WRITEI16 %25, 158i, %27, tbuffer
  BUFFER_WRITEI32 %25, 12i, %27, tbuffer
  %544 = TRUNCATE_UINT %27
  %545 = INT_TO_NUM %544
  BUFFER_WRITEF64 %25, 164i, %545, tbuffer
  BUFFER_WRITEI32 %25, 172i, %27, tbuffer
  BUFFER_WRITEI32 %25, 176i, %27, tbuffer
  BUFFER_WRITEI32 %25, 20i, %27, tbuffer
  %671 = UINT_TO_NUM %27
  BUFFER_WRITEF64 %25, 180i, %671, tbuffer
  BUFFER_WRITEI32 %25, 188i, %27, tbuffer
  BUFFER_WRITEI32 %25, 192i, %27, tbuffer
  %782 = LOAD_DOUBLE R2
  %783 = NUM_TO_FLOAT %782
  BUFFER_WRITEF32 %25, 28i, %783, tbuffer
  %797 = FLOAT_TO_NUM %783
  BUFFER_WRITEF64 %25, 196i, %797, tbuffer
  BUFFER_WRITEF32 %25, 196i, %783, tbuffer
  BUFFER_WRITEF64 %25, 32i, %782, tbuffer
  BUFFER_WRITEF64 %25, 204i, %782, tbuffer
  BUFFER_WRITEF32 %25, 204i, %783, tbuffer
  INTERRUPT 372u
  RETURN R0, 0i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "LoopStepDetection1")
{

    assemblyOptions.includeRegFlowInfo = Luau::CodeGen::IncludeRegFlowInfo::Yes;

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(n: number)
    local s = 0
    for i = 1,n do
        s += i
    end
    return s
end
)"
               ),
        R"(
; function foo(n) line 2
bb_0:
; in regs: R0
; out regs: R0
  CHECK_TAG R0, tnumber, exit(entry)
  JUMP bb_4
bb_4:
; in regs: R0
; out regs: R0
  JUMP bb_bytecode_1
bb_bytecode_1:
; in regs: R0
; out regs: R1, R2, R3, R4
  STORE_DOUBLE R1, 0
  STORE_TAG R1, tnumber
  STORE_DOUBLE R4, 1
  STORE_TAG R4, tnumber
  %8 = LOAD_TVALUE R0, 0i, tnumber
  STORE_TVALUE R2, %8
  STORE_DOUBLE R3, 1
  STORE_TAG R3, tnumber
  %16 = LOAD_DOUBLE R0
  JUMP_CMP_NUM 1, %16, not_le, bb_bytecode_3, bb_bytecode_2
bb_bytecode_2:
; in regs: R1, R2, R3, R4
; out regs: R1, R2, R3, R4
  INTERRUPT 5u
  CHECK_TAG R1, tnumber, exit(5)
  CHECK_TAG R4, tnumber, exit(5)
  %24 = LOAD_DOUBLE R1
  %25 = LOAD_DOUBLE R4
  %26 = ADD_NUM %24, %25
  STORE_DOUBLE R1, %26
  CHECK_GC
  %29 = LOAD_DOUBLE R2
  %31 = ADD_NUM %25, 1
  STORE_DOUBLE R4, %31
  JUMP_CMP_NUM %31, %29, le, bb_bytecode_2, bb_bytecode_3
bb_bytecode_3:
; in regs: R1
  INTERRUPT 7u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "LoopStepDetection2")
{

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(n: number, t: {number})
    local s = 0
    for i = 1,#t do
        s += t[i]
    end
    return s
end
)"
               ),
        R"(
; function foo(n, t) line 2
bb_0:
  CHECK_TAG R0, tnumber, exit(entry)
  CHECK_TAG R1, ttable, exit(entry)
  JUMP bb_4
bb_4:
  JUMP bb_bytecode_1
bb_bytecode_1:
  STORE_DOUBLE R2, 0
  STORE_TAG R2, tnumber
  STORE_DOUBLE R5, 1
  STORE_TAG R5, tnumber
  %12 = LOAD_POINTER R1
  CHECK_NO_METATABLE %12, bb_fallback_5
  %14 = TABLE_LEN %12
  %15 = INT_TO_NUM %14
  STORE_DOUBLE R3, %15
  STORE_TAG R3, tnumber
  JUMP bb_6
bb_6:
  STORE_DOUBLE R4, 1
  STORE_TAG R4, tnumber
  %28 = LOAD_DOUBLE R3
  JUMP_CMP_NUM R5, %28, not_le, bb_bytecode_3, bb_bytecode_2
bb_bytecode_2:
  INTERRUPT 5u
  CHECK_TAG R5, tnumber, exit(5)
  %36 = LOAD_POINTER R1
  %37 = LOAD_DOUBLE R5
  %38 = TRY_NUM_TO_INDEX %37, bb_fallback_7
  %39 = SUB_INT %38, 1i
  CHECK_ARRAY_SIZE %36, %39, bb_fallback_7
  CHECK_NO_METATABLE %36, bb_fallback_7
  %42 = GET_ARR_ADDR %36, %39
  %43 = LOAD_TVALUE %42
  STORE_TVALUE R6, %43
  JUMP bb_8
bb_8:
  CHECK_TAG R2, tnumber, exit(6)
  CHECK_TAG R6, tnumber, bb_fallback_9
  %53 = LOAD_DOUBLE R2
  %55 = ADD_NUM %53, R6
  STORE_DOUBLE R2, %55
  JUMP bb_10
bb_10:
  CHECK_GC
  %62 = LOAD_DOUBLE R3
  %63 = LOAD_DOUBLE R5
  %64 = ADD_NUM %63, 1
  STORE_DOUBLE R5, %64
  JUMP_CMP_NUM %64, %62, le, bb_bytecode_2, bb_bytecode_3
bb_bytecode_3:
  INTERRUPT 8u
  RETURN R2, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "UintSourceSanity")
{
    // TODO: opportunity - many conversions and stores remain because of VM exits
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(b: buffer, a: number, s: string)
    local r1 = buffer.readi32(b, bit32.bor(a, 0))
    local r2 = buffer.readu32(b, r1)
    local r3 = buffer.readi32(b, r2)
    local r4 = buffer.readu32(b, string.len(s))
    return r1, r2, r3, r4
end
)"
               ),
        R"(
; function foo(b, a, s) line 2
bb_0:
  CHECK_TAG R0, tbuffer, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  CHECK_TAG R2, tstring, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %12 = LOAD_DOUBLE R1
  %13 = NUM_TO_UINT %12
  %27 = LOAD_POINTER R0
  %29 = TRUNCATE_UINT %13
  CHECK_BUFFER_LEN %27, %29, 0i, 4i, undef, bb_exit_9
   ; exit sync: R5, {%13}
  %31 = LOAD_BUFFER_DATA %27
  %32 = BUFFER_READI32 %31, %29, tbuffer
  %33 = INT_TO_NUM %32
  STORE_DOUBLE R3, %33
  STORE_TAG R3, tnumber
  CHECK_BUFFER_LEN %27, %32, 0i, 4i, undef, exit(15)
  %49 = BUFFER_READI32 %31, %32, tbuffer
  %50 = UINT_TO_NUM %49
  STORE_DOUBLE R4, %50
  STORE_TAG R4, tnumber
  CHECK_BUFFER_LEN %27, %49, 0i, 4i, undef, exit(22)
  %66 = BUFFER_READI32 %31, %49, tbuffer
  %67 = INT_TO_NUM %66
  STORE_SPLIT_TVALUE R5, tnumber, %67
  %75 = LOAD_POINTER R2
  %76 = STRING_LEN %75
  CHECK_BUFFER_LEN %27, %76, 0i, 4i, undef, bb_exit_10
   ; exit sync: R8, {%76}
  %93 = BUFFER_READI32 %31, %76, tbuffer
  %94 = UINT_TO_NUM %93
  STORE_DOUBLE R6, %94
  STORE_TAG R6, tnumber
  INTERRUPT 38u
  RETURN R3, 4i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "LibmIsPure")
{
    ensureVectorFloat();
    ensureVectorSize3();

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(p: vector, v: vector): vector
    return vector.create(
        math.cos(0.6 * p.x + 0.4 * math.sin(v.y) + 0),
        math.cos(0.6 * p.x + 0.4 * math.sin(v.y) + 1),
        math.cos(0.6 * p.x + 0.4 * math.sin(v.y) + 2)
    )
end
)"
               ),
        R"(
; function foo(p, v) line 2
bb_0:
  CHECK_TAG R0, tvector, exit(entry)
  CHECK_TAG R1, tvector, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %8 = LOAD_FLOAT R0, 0i
  %9 = FLOAT_TO_NUM %8
  %15 = MUL_NUM %9, 0.59999999999999998
  %20 = LOAD_FLOAT R1, 4i
  %21 = FLOAT_TO_NUM %20
  %29 = INVOKE_LIBM 24u, %21
  %36 = MUL_NUM %29, 0.40000000000000002
  %45 = ADD_NUM %15, %36
  %51 = ADD_NUM %45, 0
  %59 = INVOKE_LIBM 9u, %51
  %108 = ADD_NUM %45, 1
  %116 = INVOKE_LIBM 9u, %108
  %165 = ADD_NUM %45, 2
  %173 = INVOKE_LIBM 9u, %165
  %188 = NUM_TO_FLOAT %59
  %189 = NUM_TO_FLOAT %116
  %190 = NUM_TO_FLOAT %173
  STORE_VECTOR R2, %188, %189, %190
  STORE_TAG R2, tvector
  INTERRUPT 52u
  RETURN R2, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "VecOpReuse")
{
    ensureVectorFloat();
    ensureVectorSize3();

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(c: vector): vector
    return vector.create(
        math.sin(3.0 * vector.magnitude(c) + 6.0),
        math.sin(3.0 * vector.magnitude(c) + 1.0),
        math.sin(3.0 * vector.magnitude(c) + 2.0)
    )
end
)"
               ),
        R"(
; function foo(c) line 2
bb_0:
  CHECK_TAG R0, tvector, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %8 = LOAD_TVALUE R0, 0i, tvector
  %9 = DOT_VEC %8, %8
  %10 = SQRT_FLOAT %9
  %11 = FLOAT_TO_NUM %10
  %18 = MUL_NUM %11, 3
  %24 = ADD_NUM %18, 6
  %32 = INVOKE_LIBM 24u, %24
  %56 = ADD_NUM %18, 1
  %64 = INVOKE_LIBM 24u, %56
  %88 = ADD_NUM %18, 2
  %96 = INVOKE_LIBM 24u, %88
  %111 = NUM_TO_FLOAT %32
  %112 = NUM_TO_FLOAT %64
  %113 = NUM_TO_FLOAT %96
  STORE_VECTOR R1, %111, %112, %113
  STORE_TAG R1, tvector
  INTERRUPT 37u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "VecOpReuse2")
{
    ensureVectorFloat();

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(c: vector, d: vector): vector
    return {2 * c + d, 2 * c + d}
end
)"
               ),
        R"(
; function foo(c, d) line 2
bb_0:
  CHECK_TAG R0, tvector, exit(entry)
  CHECK_TAG R1, tvector, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  SET_SAVEDPC 1u
  %7 = NEW_TABLE 2u, 0u
  STORE_POINTER R2, %7
  STORE_TAG R2, ttable
  CHECK_GC
  %13 = LOAD_TVALUE R0, 0i, tvector
  %15 = FLOAT_TO_VEC 2
  %16 = MUL_VEC %13, %15
  %24 = LOAD_TVALUE R1, 0i, tvector
  %25 = ADD_VEC %16, %24
  %26 = TAG_VECTOR %25
  STORE_TVALUE R3, %26
  STORE_TVALUE R4, %26
  SETLIST 6u, R2, R3, 2i, 1u, 2u
  INTERRUPT 8u
  RETURN R2, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "TableOperationTagSuggestion1")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function test(t: { x: number, y: number }, a: string)
    t.x = 2
    t[a] = 4
    return t.x * 2
end
)",
                   true,
                   1,
                   2,
                   true
               ),
        R"(
; function test(t, a) line 2
; R0: table [argument 't']
; R1: string [argument 'a']
bb_0:
  CHECK_TAG R0, ttable, exit(entry)
  CHECK_TAG R1, tstring, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  STORE_DOUBLE R2, 2
  STORE_TAG R2, tnumber
  %10 = LOAD_POINTER R0
  %11 = GET_SLOT_NODE_ADDR %10, 1u, K0 ('x')
  CHECK_SLOT_MATCH %11, K0 ('x'), bb_fallback_3
  CHECK_READONLY %10, bb_fallback_3
  STORE_SPLIT_TVALUE %11, tnumber, 2, 0i
  JUMP bb_linear_9
bb_linear_9:
  STORE_DOUBLE R2, 4
  SET_SAVEDPC 5u
  SET_TABLE R2, R0, R1
  %50 = LOAD_POINTER R0
  %51 = GET_SLOT_NODE_ADDR %50, 5u, K0 ('x')
  CHECK_SLOT_MATCH %51, K0 ('x'), bb_fallback_5
  %53 = LOAD_TVALUE %51, 0i
  STORE_TVALUE R3, %53
  CHECK_TAG R3, tnumber, bb_fallback_7
  %58 = LOAD_DOUBLE R3
  %59 = ADD_NUM %58, %58
  STORE_DOUBLE R2, %59
  INTERRUPT 8u
  RETURN R2, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "TableOperationTagSuggestion2")
{
    numberBlocksWithoutClasses();

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function test(self, t: { id: string }, a: number)
    self.map[t.id] = self.map[t.id] + a
    self.foo(self.map[t.id])
end
)",
                   true,
                   1,
                   2,
                   true
               ),
        R"(
; function test(self, t, a) line 2
; R1: table [argument 't']
; R2: number [argument 'a']
; R4: string from 10 to 11
; R6: string from 17 to 18
; R8: string from 8 to 9
bb_0:
  CHECK_TAG R1, ttable, exit(entry)
  CHECK_TAG R2, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  CHECK_TAG R0, ttable, bb_fallback_3
  %8 = LOAD_POINTER R0
  %9 = GET_SLOT_NODE_ADDR %8, 0u, K0 ('map')
  CHECK_SLOT_MATCH %9, K0 ('map'), bb_fallback_3
  %11 = LOAD_TVALUE %9, 0i
  STORE_TVALUE R3, %11
  JUMP bb_linear_19
bb_linear_19:
  %100 = LOAD_POINTER R1
  %101 = GET_SLOT_NODE_ADDR %100, 2u, K1 ('id')
  CHECK_SLOT_MATCH %101, K1 ('id'), bb_fallback_5
  %103 = LOAD_TVALUE %101, 0i
  STORE_TVALUE R4, %103
  STORE_TVALUE R7, %11
  STORE_TVALUE R8, %103
  SET_SAVEDPC 9u
  GET_TABLE R6, R7, R8
  CHECK_TAG R6, tnumber, bb_fallback_11
  %124 = LOAD_DOUBLE R6
  %126 = ADD_NUM %124, R2
  STORE_DOUBLE R5, %126
  STORE_TAG R5, tnumber
  SET_SAVEDPC 11u
  SET_TABLE R5, R3, R4
  %134 = LOAD_POINTER R0
  %135 = GET_SLOT_NODE_ADDR %134, 11u, K2 ('foo')
  CHECK_SLOT_MATCH %135, K2 ('foo'), bb_fallback_13
  %137 = LOAD_TVALUE %135, 0i
  STORE_TVALUE R3, %137
  %143 = GET_SLOT_NODE_ADDR %134, 13u, K0 ('map')
  CHECK_SLOT_MATCH %143, K0 ('map'), bb_fallback_15
  %145 = LOAD_TVALUE %143, 0i
  STORE_TVALUE R5, %145
  %148 = LOAD_POINTER R1
  %149 = GET_SLOT_NODE_ADDR %148, 15u, K1 ('id')
  CHECK_SLOT_MATCH %149, K1 ('id'), bb_fallback_17
  %151 = LOAD_TVALUE %149, 0i
  STORE_TVALUE R6, %151
  JUMP bb_18
bb_4:
  %18 = LOAD_POINTER R1
  %19 = GET_SLOT_NODE_ADDR %18, 2u, K1 ('id')
  CHECK_SLOT_MATCH %19, K1 ('id'), bb_fallback_5
  %21 = LOAD_TVALUE %19, 0i
  STORE_TVALUE R4, %21
  JUMP bb_6
bb_6:
  CHECK_TAG R0, ttable, bb_fallback_7
  %28 = LOAD_POINTER R0
  %29 = GET_SLOT_NODE_ADDR %28, 4u, K0 ('map')
  CHECK_SLOT_MATCH %29, K0 ('map'), bb_fallback_7
  %31 = LOAD_TVALUE %29, 0i
  STORE_TVALUE R7, %31
  JUMP bb_8
bb_8:
  %38 = LOAD_POINTER R1
  %39 = GET_SLOT_NODE_ADDR %38, 6u, K1 ('id')
  CHECK_SLOT_MATCH %39, K1 ('id'), bb_fallback_9
  %41 = LOAD_TVALUE %39, 0i
  STORE_TVALUE R8, %41
  JUMP bb_10
bb_10:
  SET_SAVEDPC 9u
  GET_TABLE R6, R7, R8
  CHECK_TAG R6, tnumber, bb_fallback_11
  %52 = LOAD_DOUBLE R6
  %54 = ADD_NUM %52, R2
  STORE_DOUBLE R5, %54
  STORE_TAG R5, tnumber
  JUMP bb_12
bb_12:
  SET_SAVEDPC 11u
  SET_TABLE R5, R3, R4
  CHECK_TAG R0, ttable, bb_fallback_13
  %65 = LOAD_POINTER R0
  %66 = GET_SLOT_NODE_ADDR %65, 11u, K2 ('foo')
  CHECK_SLOT_MATCH %66, K2 ('foo'), bb_fallback_13
  %68 = LOAD_TVALUE %66, 0i
  STORE_TVALUE R3, %68
  JUMP bb_14
bb_14:
  CHECK_TAG R0, ttable, bb_fallback_15
  %75 = LOAD_POINTER R0
  %76 = GET_SLOT_NODE_ADDR %75, 13u, K0 ('map')
  CHECK_SLOT_MATCH %76, K0 ('map'), bb_fallback_15
  %78 = LOAD_TVALUE %76, 0i
  STORE_TVALUE R5, %78
  JUMP bb_16
bb_16:
  %85 = LOAD_POINTER R1
  %86 = GET_SLOT_NODE_ADDR %85, 15u, K1 ('id')
  CHECK_SLOT_MATCH %86, K1 ('id'), bb_fallback_17
  %88 = LOAD_TVALUE %86, 0i
  STORE_TVALUE R6, %88
  JUMP bb_18
bb_18:
  SET_SAVEDPC 18u
  GET_TABLE R4, R5, R6
  INTERRUPT 18u
  SET_SAVEDPC 20u
  CALL R3, 1i, 0i
  INTERRUPT 20u
  RETURN R0, 0i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "Collatz")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function collatz(x : number)
    return if ((x % 2) == 1) then 3 * x + 1 else x // 2
end
)",
                   true,
                   1,
                   2
               ),
        R"(
; function collatz(x) line 2
; R0: number [argument 'x']
bb_0:
  CHECK_TAG R0, tnumber, exit(entry)
  JUMP bb_3
bb_3:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %6 = LOAD_DOUBLE R0
  %7 = MOD_NUM %6, 2
  JUMP bb_5
bb_5:
  JUMP_CMP_NUM %7, 1, not_eq, bb_bytecode_2, bb_4
bb_4:
  %16 = LOAD_DOUBLE R0
  %17 = MUL_NUM %16, 3
  %23 = ADD_NUM %17, 1
  STORE_DOUBLE R1, %23
  STORE_TAG R1, tnumber
  INTERRUPT 5u
  RETURN R1, 1i
bb_bytecode_2:
  %30 = LOAD_DOUBLE R0
  %31 = IDIV_NUM %30, 2
  STORE_DOUBLE R1, %31
  STORE_TAG R1, tnumber
  INTERRUPT 7u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "TypeAliasResolution")
{
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
type foo = number
type bar = foo

local function meow(foo: foo, bar: bar)
  return foo + bar
end
)",
                   true,
                   1,
                   2
               ),
        R"(
; function meow(foo, bar) line 5
; R0: number [argument 'foo']
; R1: number [argument 'bar']
bb_0:
  CHECK_TAG R0, tnumber, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %10 = LOAD_DOUBLE R0
  %12 = ADD_NUM %10, R1
  STORE_DOUBLE R2, %12
  STORE_TAG R2, tnumber
  INTERRUPT 1u
  RETURN R2, 1i
)"
    );

    // ensure mutually recursive types do not break
    // this function looks smaller than the above, because it avoids the useless bb_2 block
    // however, by requiring bb_fallback_1, the generated assembly is larger
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
type foo = bar
type bar = foo

local function meow(foo: foo, bar: bar)
  return foo + bar
end
)",
                   true,
                   1,
                   2
               ),
        R"(
; function meow(foo, bar) line 5
bb_bytecode_0:
  CHECK_TAG R0, tnumber, bb_fallback_1
  CHECK_TAG R1, tnumber, bb_fallback_1
  %4 = LOAD_DOUBLE R0
  %6 = ADD_NUM %4, R1
  STORE_DOUBLE R2, %6
  STORE_TAG R2, tnumber
  JUMP bb_2
bb_2:
  INTERRUPT 1u
  RETURN R2, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "IntegerFastcallWrongConst")
{
    ScopedFastFlag debugLuwuIntegers{FFlag::DebugLuwuIntegers, true};

    // Check that this compiles with no assertions
    CHECK(
        getCodegenAssembly(R"(
local function f(...)
    integer.add(..., 0.5)
    integer.sub(..., 0.5)
    integer.mul(..., 0.5)
    integer.div(..., 0.5)
    integer.idiv(..., 0.5)
    integer.udiv(..., 0.5)
    integer.rem(..., 0.5)
    integer.urem(..., 0.5)
    integer.mod(..., 0.5)

    integer.min(..., 0.5)
    integer.max(..., 0.5)

    integer.band(..., 0.5)
    integer.bor(..., 0.5)
    integer.bxor(..., 0.5)
    integer.btest(..., 0.5)

    integer.extract(..., 0.5)

    integer.lrotate(..., 0.5)
    integer.rrotate(..., 0.5)
    integer.lshift(..., 0.5)
    integer.rshift(..., 0.5)
    integer.arshift(..., 0.5)

    integer.lt(..., 0.5)
    integer.le(..., 0.5)
    integer.gt(..., 0.5)
    integer.ge(..., 0.5)
    integer.ult(..., 0.5)
    integer.ule(..., 0.5)
    integer.ugt(..., 0.5)
    integer.uge(..., 0.5)
end
)")
            .size() > 0
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "NumberFastcallWrongConst")
{
    ScopedFastFlag debugLuwuIntegers{FFlag::DebugLuwuIntegers, true};
    ScopedFastFlag luauIntegerType{FFlag::LuauIntegerType2, true};

    // Check that this compiles with no assertions
    CHECK(
        getCodegenAssembly(R"(
local function f(...)
    -- 2-arg math
    math.pow(..., 5i64)
    math.fmod(..., 5i64)
    math.atan2(..., 5i64)
    math.ldexp(..., 5i64)
    math.min(..., 5i64)
    math.max(..., 5i64)

    -- bit32 multiarg
    bit32.band(..., 5i64)
    bit32.bor(..., 5i64)
    bit32.bxor(..., 5i64)
    bit32.btest(..., 5i64)

    -- bit32 shift/rotate
    bit32.lshift(..., 5i64)
    bit32.rshift(..., 5i64)
    bit32.arshift(..., 5i64)
    bit32.lrotate(..., 5i64)
    bit32.rrotate(..., 5i64)

    -- bit32 extract (2-arg)
    bit32.extract(..., 5i64)

    -- vector constructor (2-arg)
    vector.create(..., 5i64)

    -- buffer reads (offset is checked as double)
    buffer.readi8(..., 5i64)
    buffer.readu8(..., 5i64)
    buffer.readi16(..., 5i64)
    buffer.readu16(..., 5i64)
    buffer.readi32(..., 5i64)
    buffer.readu32(..., 5i64)
    buffer.readf32(..., 5i64)
    buffer.readf64(..., 5i64)
end
)")
            .size() > 0
    );
}

// Luwu Try Expressions: a guard for host userdata would send every call of these functions back to the interpreter
TEST_CASE_FIXTURE(LoweringFixture, "option_and_result_annotations_add_no_userdata_guard")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuNonePrimitive, true}, {FFlag::DebugLuwuTryExpressions, true}};

    std::string code = getCodegenAssembly(R"(
local function same(a: Option<number>, b: Some<number>, c: Result<number, string>, d: Ok<number>, e: Err<string>, f: Error)
    return a, b, c, d, e, f
end
local function empty(x: None)
    return x
end
)");
    CHECK(code.find("tuserdata") == std::string::npos);
    CHECK(code.find("CHECK_TAG R0, tsymnone, exit(entry)") != std::string::npos);
}

TEST_CASE_FIXTURE(LoweringFixture, "ClassProvenSelfMemberAccess")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // `self.field` inside a method compiles to GETOBJECTMEMBER/SETOBJECTMEMBER, which lower to a
    // constant-offset address with no slot cache, no class-side bounds check, no name compare and no
    // authorization -- the prologue's CHECKSELFCLASS already proved the class. Note this test has to
    // live here: tests/conformance/classes.luwu has `@native` functions, so only those are natively
    // compiled and it could not catch a lowering bug in the rest.
    //
    // The repeated `self.x` is also the CSE case: the address is computed once and the second read
    // reuses the first load's value.
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
class C
    public x: number = 1
    public y: number = 2

    public function bump(self)
        self.y = self.x + self.x
        return self.y
    end
end
)",
                   /* includeIrTypes= */ false,
                   /* debugLevel= */ 1,
                   /* optimizationLevel= */ 2,
                   /* clipToFirstReturn= */ true
               ),
        R"(
; function bump(self) line 6
bb_0:
  CHECK_TAG R0, tobject, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %6 = LOAD_POINTER R0
  %7 = LOAD_OWNER_CLASS
  CHECK_OBJECT_CLASS %6, %7, exit(0)
  %10 = OBJECT_MEMBER_ADDR %6, 0u
  %11 = LOAD_TVALUE %10
  STORE_TVALUE R2, %11
  STORE_TVALUE R3, %11
  CHECK_TAG R2, tnumber, bb_fallback_3
  %21 = LOAD_DOUBLE R2
  %23 = ADD_NUM %21, %21
  STORE_DOUBLE R1, %23
  STORE_TAG R1, tnumber
  JUMP bb_4
bb_4:
  %30 = LOAD_POINTER R0
  %31 = OBJECT_MEMBER_ADDR %30, 1u
  %32 = LOAD_TVALUE R1
  STORE_TVALUE %31, %32
  BARRIER_OBJ %30, R1, undef
  INTERRUPT 11u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "ClassesRuntimeKeepsUntypedTableFieldAccessLinear")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // With the classes runtime on, field access on a plain table must compile to the same IR as without it.
    // The object path for untyped receivers must not add a branch in front of the table path (see
    // translateInstGetTableKS for why).
    //
    // Expected: one tag check, which jumps to the object path in `bb_fallback_2` on a miss. One pointer load.
    // The first slot address is reused for the write, and the stores are unboxed with no barrier.
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function deposit(self, amount)
    self.balance += amount
    self.count += 1
end
)",
                   /* includeIrTypes= */ false,
                   /* debugLevel= */ 1,
                   /* optimizationLevel= */ 2,
                   /* clipToFirstReturn= */ true
               ),
        R"(
; function deposit(self, amount) line 2
bb_bytecode_0:
  CHECK_TAG R0, ttable, bb_fallback_2
  %2 = LOAD_POINTER R0
  %3 = GET_SLOT_NODE_ADDR %2, 0u, K0 ('balance')
  CHECK_SLOT_MATCH %3, K0 ('balance'), bb_fallback_1
  %5 = LOAD_TVALUE %3, 0i
  STORE_TVALUE R2, %5
  JUMP bb_linear_17
bb_linear_17:
  CHECK_TAG R2, tnumber, bb_fallback_4
  CHECK_TAG R1, tnumber, bb_fallback_4
  %101 = LOAD_DOUBLE R2
  %103 = ADD_NUM %101, R1
  STORE_DOUBLE R2, %103
  CHECK_READONLY %2, bb_fallback_6
  STORE_SPLIT_TVALUE %3, tnumber, %103, 0i
  %119 = GET_SLOT_NODE_ADDR %2, 5u, K1 ('count')
  CHECK_SLOT_MATCH %119, K1 ('count'), bb_fallback_9
  %121 = LOAD_TVALUE %119, 0i
  STORE_TVALUE R2, %121
  CHECK_TAG R2, tnumber, bb_fallback_12
  %126 = LOAD_DOUBLE R2
  %127 = ADD_NUM %126, 1
  STORE_SPLIT_TVALUE %119, tnumber, %127, 0i
  INTERRUPT 10u
  RETURN R0, 0i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "CollectionsMethodsRunInlineWithoutACall")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // Luwu collections: a `Vec` or `VecDeque` method on an untyped receiver runs inline in the object path
    // (translateStorageMethod). The table path stays as it is, and every slow path joins the one CALL.
    //
    // Expected: no CALL or FALLBACK_NAMECALL between CHECK_STORAGE and the JUMP past the call. `push` checks the element
    // type and the room left, then stores with a barrier. The argument's parts are read from R1, which the MOVE into R4
    // copied, and the TValue itself from R4.
    assemblyOptions.includeOutlinedCode = true;

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function push(v, x)
    v:push(x)
end
)",
                   /* includeIrTypes= */ false,
                   /* debugLevel= */ 1,
                   /* optimizationLevel= */ 2
               ),
        R"(
; function push(v, x) line 2
bb_bytecode_0:
  %0 = LOAD_TVALUE R1
  STORE_TVALUE R4, %0
  CHECK_TAG R0, ttable, bb_fallback_3
  %4 = LOAD_POINTER R0
  %5 = GET_HASH_NODE_ADDR %4, 8031801u
  JUMP_SLOT_MATCH %5, K0 ('push'), bb_5, bb_6
bb_5:
  STORE_POINTER R3, %4
  STORE_TAG R3, ttable
  %9 = LOAD_TVALUE %5, 0i
  STORE_TVALUE R2, %9
  JUMP bb_1
bb_6:
  CHECK_NODE_NO_NEXT %5, bb_fallback_2
  %13 = TRY_CALL_FASTGETTM %4, 0i, bb_fallback_2
  %14 = LOAD_TAG %13
  CHECK_TAG %14, ttable, bb_fallback_2
  %16 = LOAD_POINTER %13
  %17 = GET_SLOT_NODE_ADDR %16, 1u, K0 ('push')
  CHECK_SLOT_MATCH %17, K0 ('push'), bb_fallback_2
  %19 = LOAD_POINTER R0
  STORE_POINTER R3, %19
  STORE_TAG R3, ttable
  %22 = LOAD_TVALUE %17, 0i
  STORE_TVALUE R2, %22
  JUMP bb_1
bb_1:
  INTERRUPT 3u
  SET_SAVEDPC 5u
  CALL R2, 2i, 0i
  JUMP bb_4
bb_4:
  INTERRUPT 5u
  RETURN R0, 0i
bb_fallback_3:
  CHECK_TAG R0, tobject, bb_fallback_2
  %27 = LOAD_POINTER R0
  CHECK_STORAGE %27, 1i, bb_fallback_8
  %30 = LOAD_STORAGE %27
  %31 = LOAD_STORAGE_INT %30, 12i
  %32 = BITAND_UINT %31, 255i
  JUMP_CMP_INT %32, 4i, eq, bb_fallback_12, bb_fallback_9
bb_fallback_9:
  %34 = LOAD_POINTER R0
  %35 = LOAD_STORAGE %34
  %36 = LOAD_STORAGE_INT %35, 12i
  %37 = BITRSHIFT_UINT %36, 8i
  %38 = BITAND_UINT %37, 255i
  JUMP_CMP_INT %38, 254i, eq, bb_fallback_10, bb_fallback_11
bb_fallback_10:
  %40 = LOAD_POINTER R0
  %41 = LOAD_STORAGE %40
  CHECK_TAG R1, tinteger, bb_fallback_2
  %44 = LOAD_EXTRA R1
  %45 = LOAD_STORAGE_INT %41, 12i
  %46 = BITRSHIFT_UINT %45, 16i
  CHECK_CMP_INT %44, %46, eq, bb_fallback_2
  %48 = LOAD_STORAGE_INT %41, 16i
  CHECK_CMP_INT %48, 0i, eq, bb_fallback_2
  %50 = LOAD_STORAGE_INT %41, 0i
  %51 = LOAD_STORAGE_INT %41, 4i
  CHECK_CMP_INT %50, %51, u_lt, bb_fallback_2
  %53 = LOAD_INT64 R1
  STORE_STORAGE_INTEGER %41, %50, %53
  %55 = ADD_INT %50, 1i
  STORE_STORAGE_INT %41, 0i, %55
  JUMP bb_fallback_13
bb_fallback_11:
  %58 = LOAD_POINTER R0
  %59 = LOAD_STORAGE %58
  %60 = LOAD_TAG R1
  %61 = LOAD_POINTER R1
  CHECK_STORAGE_ELEMENT %59, %60, %61, bb_fallback_2
  %63 = LOAD_STORAGE_INT %59, 16i
  CHECK_CMP_INT %63, 0i, eq, bb_fallback_2
  %65 = LOAD_STORAGE_INT %59, 0i
  %66 = LOAD_STORAGE_INT %59, 4i
  CHECK_CMP_INT %65, %66, u_lt, bb_fallback_2
  %68 = LOAD_TVALUE R4
  STORE_STORAGE_PAYLOAD %59, %65, %68
  %70 = ADD_INT %65, 1i
  STORE_STORAGE_INT %59, 0i, %70
  JUMP bb_fallback_13
bb_fallback_12:
  %73 = LOAD_POINTER R0
  %74 = LOAD_STORAGE %73
  %75 = LOAD_TAG R1
  %76 = LOAD_POINTER R1
  CHECK_STORAGE_ELEMENT %74, %75, %76, bb_fallback_2
  %78 = LOAD_STORAGE_INT %74, 0i
  %79 = LOAD_STORAGE_INT %74, 4i
  CHECK_CMP_INT %78, %79, u_lt, bb_fallback_2
  %81 = GET_STORAGE_ENTRY_ADDR %74, %78
  %82 = LOAD_TVALUE R4
  STORE_TVALUE %81, %82
  %84 = ADD_INT %78, 1i
  STORE_STORAGE_INT %74, 0i, %84
  JUMP bb_fallback_13
bb_fallback_13:
  %87 = LOAD_POINTER R0
  BARRIER_OBJ %87, R1, undef
  JUMP bb_4
bb_fallback_8:
  %90 = LOAD_POINTER R0
  CHECK_STORAGE %90, 32i, bb_fallback_14
  TEXT_PUSH %90, R4, 1i, bb_fallback_14
  JUMP bb_4
bb_fallback_14:
  %94 = LOAD_POINTER R0
  %95 = INVOKE_FAST_METHOD %94, 1u, R2, 1i, 0i
  CHECK_CMP_INT %95, 0i, ge, bb_fallback_7
  JUMP bb_4
bb_fallback_7:
  %98 = LOAD_POINTER R0
  %99 = TRY_OBJECT_NAMECALL_ADDR %98, 1u, K0 ('push'), bb_fallback_2
  STORE_POINTER R3, %98
  STORE_TAG R3, tobject
  %102 = LOAD_TVALUE %99
  STORE_TVALUE R2, %102
  JUMP bb_1
bb_fallback_2:
  FALLBACK_NAMECALL 1u, R2, R0, K0 ('push')
  JUMP bb_1
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "CollectionLoopStepsInline")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag collections{FFlag::DebugLuwuBuiltinClasses, true};

    // Luwu collections: a generic `for` over a `Vec` or `VecDeque` steps in the IR, a plain loop one entry at a time and
    // `v:groups(2)` two at a time when the loop has a variable for each. A table steps with FORGLOOP, and anything else
    // in the fallback.
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function pairsum(v)
    local total = 0
    for _, a, b in v do
        total += a
    end
    return total
end
)",
                   /* includeIrTypes= */ false,
                   /* debugLevel= */ 1,
                   /* optimizationLevel= */ 2
               ),
        R"(
; function pairsum(v) line 2
bb_bytecode_0:
  STORE_DOUBLE R1, 0
  STORE_TAG R1, tnumber
  %2 = LOAD_TVALUE R0
  STORE_TVALUE R2, %2
  STORE_TAG R3, tnil
  STORE_TAG R4, tnil
  CHECK_TAG R0, ttable, bb_fallback_3
  %8 = LOAD_POINTER R0
  CHECK_NO_METATABLE %8, bb_fallback_3
  STORE_POINTER R3, %8
  STORE_TAG R3, ttable
  STORE_POINTER R4, 0i
  STORE_EXTRA R4, 144i
  STORE_TAG R4, tlightuserdata
  STORE_TAG R2, tnil
  JUMP bb_bytecode_2
bb_bytecode_1:
  CHECK_TAG R1, tnumber, exit(5)
  CHECK_TAG R6, tnumber, bb_fallback_4
  %22 = LOAD_DOUBLE R1
  %24 = ADD_NUM %22, R6
  STORE_DOUBLE R1, %24
  JUMP bb_bytecode_2
bb_bytecode_2:
  INTERRUPT 6u
  CHECK_GC
  %32 = LOAD_TAG R2
  JUMP_EQ_TAG %32, tnil, bb_7, bb_8
bb_8:
  CHECK_TAG %32, tboolean, bb_fallback_6
  %35 = LOAD_INT R2
  JUMP_CMP_INT %35, 0i, eq, bb_fallback_6, bb_9
bb_9:
  %37 = LOAD_EXTRA R2
  JUMP_CMP_INT %37, 1i, eq, bb_10, bb_11
bb_11:
  JUMP_CMP_INT %37, 2i, eq, bb_12, bb_fallback_6
bb_12:
  %40 = LOAD_POINTER R3
  CHECK_STORAGE %40, 3i, bb_fallback_6
  %42 = LOAD_STORAGE %40
  %43 = LOAD_INT R4
  %44 = LOAD_STORAGE_INT %42, 0i
  %45 = SUB_INT %44, %43
  JUMP_CMP_INT %45, 0i, le, bb_5, bb_13
bb_13:
  JUMP_CMP_INT %45, 2i, lt, bb_fallback_6, bb_14
bb_14:
  %48 = ADD_INT %43, 1i
  %49 = ADD_INT %43, 2i
  STORE_INT R4, %49
  %51 = INT_TO_NUM %48
  STORE_DOUBLE R5, %51
  STORE_TAG R5, tnumber
  COPY_STORAGE_ENTRY R6, %42, %43
  COPY_STORAGE_ENTRY R7, %42, %48
  JUMP bb_bytecode_1
bb_10:
  %58 = LOAD_POINTER R3
  CHECK_STORAGE %58, 3i, bb_fallback_6
  %60 = LOAD_STORAGE %58
  %61 = LOAD_INT R4
  %62 = LOAD_STORAGE_INT %60, 0i
  %63 = SUB_INT %62, %61
  JUMP_CMP_INT %63, 0i, le, bb_5, bb_15
bb_15:
  %65 = ADD_INT %61, 1i
  STORE_INT R4, %65
  %68 = INT_TO_NUM %65
  STORE_DOUBLE R5, %68
  STORE_TAG R5, tnumber
  COPY_STORAGE_ENTRY R6, %60, %61
  STORE_TAG R7, tnil
  JUMP bb_bytecode_1
bb_7:
  FORGLOOP R2, 3i, bb_bytecode_1, bb_5
bb_5:
  INTERRUPT 8u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "CollectionMethodBuiltinsRunInline")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag collections{FFlag::DebugLuwuBuiltinClasses, true};

    // Luwu collections: `v:at(i)` is the builtin's FASTCALL2 on an untyped receiver. The builtin reads the entry inline
    // from the storage block after checking for a `Vec` or `VecDeque`. An `OrderedMap` runs the builtin's C function in
    // bb_fallback_2, and anything else falls back to the NAMECALL.
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function at(v, i)
    return v:at(i)
end
)",
                   /* includeIrTypes= */ false,
                   /* debugLevel= */ 1,
                   /* optimizationLevel= */ 2
               ),
        R"(
; function at(v, i) line 2
bb_bytecode_0:
  implicit CHECK_SAFE_ENV exit(0)
  CHECK_TAG R0, tobject, bb_fallback_1
  %5 = LOAD_POINTER R0
  CHECK_STORAGE %5, 3i, bb_fallback_2
  %8 = LOAD_STORAGE %5
  CHECK_TAG R1, tnumber, bb_fallback_1
  %11 = LOAD_DOUBLE R1
  %12 = TRY_NUM_TO_INDEX %11, bb_fallback_1
  %13 = SUB_INT %12, 1i
  %14 = LOAD_STORAGE_INT %8, 0i
  CHECK_CMP_INT %13, %14, u_lt, bb_fallback_1
  COPY_STORAGE_ENTRY R2, %8, %13
  ADJUST_STACK_TO_REG R2, 1i
  JUMP bb_3
bb_3:
  JUMP bb_4
bb_4:
  INTERRUPT 6u
  RETURN R2, -1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "OrderedMapMethodBuiltinsRunWithoutACall")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag collections{FFlag::DebugLuwuBuiltinClasses, true};
    assemblyOptions.includeOutlinedCode = true;

    // Luwu collections: 64 is LUAR_STORAGE_MAP. An `OrderedMap` runs `get` with INVOKE_FASTCALL and goes on to the return.
    // Only other receivers reach the NAMECALL and the CALL in bb_fallback_1.
    std::string code = getCodegenAssembly(
        R"(
local function get(m, k)
    return m:get(k)
end
)",
        /* includeIrTypes= */ false,
        /* debugLevel= */ 1,
        /* optimizationLevel= */ 2
    );
    CHECK(code.find(R"(
bb_fallback_2:
  %19 = LOAD_POINTER R0
  CHECK_STORAGE %19, 64i, bb_fallback_1
  SET_SAVEDPC 2u
  %22 = INVOKE_FASTCALL 148u, R2, R0, R1, undef, 2i, -1i
  CHECK_FASTCALL_RES %22, bb_fallback_1
  ADJUST_STACK_TO_REG R2, %22
  JUMP bb_3
)") != std::string::npos);
}

TEST_CASE_FIXTURE(LoweringFixture, "CollectionsFastMethodsRunWithoutACall")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    // `return m:get(k)` lowers to a TAILCALL with proper tail calls on
    ScopedFastFlag noTailCalls{FFlag::DebugLuwuProperTailCalls, false};

    // Luwu collections: a method with an interpreter fast method, like `OrderedMap:get`, runs it through INVOKE_FAST_METHOD
    // in the untyped receiver's object path. When there's none for the receiver, or it bails, the generic object path and
    // the CALL follow. `get` is a `Vec` and `VecDeque` method too, so the inline storage read comes first.
    assemblyOptions.includeOutlinedCode = true;

    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function get(m, k)
    return m:get(k)
end
)",
                   /* includeIrTypes= */ false,
                   /* debugLevel= */ 1,
                   /* optimizationLevel= */ 2
               ),
        R"(
; function get(m, k) line 2
bb_bytecode_0:
  %0 = LOAD_TVALUE R1
  STORE_TVALUE R4, %0
  CHECK_TAG R0, ttable, bb_fallback_3
  %4 = LOAD_POINTER R0
  %5 = GET_HASH_NODE_ADDR %4, 223071u
  JUMP_SLOT_MATCH %5, K0 ('get'), bb_5, bb_6
bb_5:
  STORE_POINTER R3, %4
  STORE_TAG R3, ttable
  %9 = LOAD_TVALUE %5, 0i
  STORE_TVALUE R2, %9
  JUMP bb_1
bb_6:
  CHECK_NODE_NO_NEXT %5, bb_fallback_2
  %13 = TRY_CALL_FASTGETTM %4, 0i, bb_fallback_2
  %14 = LOAD_TAG %13
  CHECK_TAG %14, ttable, bb_fallback_2
  %16 = LOAD_POINTER %13
  %17 = GET_SLOT_NODE_ADDR %16, 1u, K0 ('get')
  CHECK_SLOT_MATCH %17, K0 ('get'), bb_fallback_2
  %19 = LOAD_POINTER R0
  STORE_POINTER R3, %19
  STORE_TAG R3, ttable
  %22 = LOAD_TVALUE %17, 0i
  STORE_TVALUE R2, %22
  JUMP bb_1
bb_1:
  INTERRUPT 3u
  SET_SAVEDPC 4u
  CALL R2, 2i, -1i
  JUMP bb_4
bb_4:
  INTERRUPT 4u
  RETURN R2, -1i
bb_fallback_3:
  CHECK_TAG R0, tobject, bb_fallback_2
  %27 = LOAD_POINTER R0
  CHECK_STORAGE %27, 3i, bb_fallback_8
  %30 = LOAD_STORAGE %27
  CHECK_TAG R1, tnumber, bb_fallback_2
  %33 = LOAD_DOUBLE R1
  %34 = TRY_NUM_TO_INDEX %33, bb_fallback_2
  %35 = SUB_INT %34, 1i
  %36 = LOAD_STORAGE_INT %30, 0i
  CHECK_CMP_INT %35, %36, u_lt, bb_fallback_2
  COPY_STORAGE_ENTRY R2, %30, %35
  ADJUST_STACK_TO_REG R2, 1i
  JUMP bb_4
bb_fallback_8:
  %41 = LOAD_POINTER R0
  %42 = INVOKE_FAST_METHOD %41, 1u, R2, 1i, -1i
  CHECK_CMP_INT %42, 0i, ge, bb_fallback_7
  ADJUST_STACK_TO_REG R2, %42
  JUMP bb_4
bb_fallback_7:
  %46 = LOAD_POINTER R0
  %47 = TRY_OBJECT_NAMECALL_ADDR %46, 1u, K0 ('get'), bb_fallback_2
  STORE_POINTER R3, %46
  STORE_TAG R3, tobject
  %50 = LOAD_TVALUE %47
  STORE_TVALUE R2, %50
  JUMP bb_1
bb_fallback_2:
  FALLBACK_NAMECALL 1u, R2, R0, K0 ('get')
  JUMP bb_1
)"
    );
}

// Luwu Tags (rfcs/tags.md): native code tests a value for a class without leaving for the interpreter, tags included
TEST_CASE_FIXTURE(LoweringFixture, "ClassIsinstanceOfTagStaysNative")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::DebugLuwuTags, true},
    };

    const std::string branch = getCodegenAssembly(R"(
class Point
    public x: number = 1
end
local function f(value: any)
    if class.isinstance(value, Point) then
        return 1
    end
    return 2
end
)");
    CHECK(branch.find("CLASS_ISINSTANCE") != std::string::npos);
    CHECK(branch.find("JUMP exit") == std::string::npos);

    const std::string stored = getCodegenAssembly(R"(
class Point
    public x: number = 1
end
local function f(value: any)
    return class.isinstance(value, Point)
end
)");
    CHECK(stored.find("CLASS_ISINSTANCE") != std::string::npos);
    CHECK(stored.find("JUMP exit") == std::string::npos);
}

TEST_CASE_FIXTURE(LoweringFixture, "ClassIsinstanceKnownTag")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // Inside a method the prologue's CHECKSELFCLASS already establishes that `self` is an object, so
    // constant propagation folds the tag operand of CLASS_ISINSTANCE into a constant; lowering must
    // accept that instead of assuming the operand is always another instruction's result.
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
class C
    public x: number = 1

    public function get_x(self)
        return class.isinstance(self, C)
    end
end
)",
                   /* includeIrTypes= */ false,
                   /* debugLevel= */ 1,
                   /* optimizationLevel= */ 2,
                   /* clipToFirstReturn= */ true
               ),
        R"(
; function get_x(self) line 5
bb_0:
  CHECK_TAG R0, tobject, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  implicit CHECK_SAFE_ENV exit(0)
  %6 = LOAD_POINTER R0
  %7 = LOAD_OWNER_CLASS
  CHECK_OBJECT_CLASS %6, %7, exit(0)
  %9 = GET_UPVALUE U0
  STORE_TVALUE R3, %9
  CHECK_TAG R3, tclass, exit(5)
  %18 = LOAD_POINTER R3
  %19 = CLASS_ISINSTANCE tobject, %6, %18
  STORE_INT R1, %19
  STORE_TAG R1, tboolean
  INTERRUPT 9u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "ClassObjectMemberReadResetsRegisterType")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // GETOBJECTMEMBER R2 (self.nxt) reuses the register that MULK just wrote a number into. The read's
    // result type is unknown, so `.x` on it uses the untyped layout. The table guard misses to the object
    // path (bb_fallback_8), which is a different block from the slot check's generic fallback
    // (bb_fallback_7). If the register kept MULK's stale `number` type, both the table guard and the slot
    // check would miss to the generic fallback, and an object would never take a native path.
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
class Node
    public nxt: any
    public v: number = 1

    public function f(self)
        local a = self.v * 2 + 1
        return self.nxt.x
    end
end
)",
                   /* includeIrTypes= */ false,
                   /* debugLevel= */ 1,
                   /* optimizationLevel= */ 2,
                   /* clipToFirstReturn= */ true
               ),
        R"(
; function f(self) line 6
bb_0:
  CHECK_TAG R0, tobject, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %6 = LOAD_POINTER R0
  %7 = LOAD_OWNER_CLASS
  CHECK_OBJECT_CLASS %6, %7, exit(0)
  %10 = OBJECT_MEMBER_ADDR %6, 1u
  %11 = LOAD_TVALUE %10
  STORE_TVALUE R3, %11
  CHECK_TAG R3, tnumber, bb_fallback_3
  JUMP bb_linear_10
bb_linear_10:
  %64 = OBJECT_MEMBER_ADDR %6, 0u
  %65 = LOAD_TVALUE %64
  STORE_TVALUE R2, %65
  CHECK_TAG R2, ttable, bb_fallback_8
  %69 = LOAD_POINTER R2
  %70 = GET_SLOT_NODE_ADDR %69, 8u, K5 ('x')
  CHECK_SLOT_MATCH %70, K5 ('x'), bb_fallback_7
  %72 = LOAD_TVALUE %70, 0i
  STORE_TVALUE R2, %72
  INTERRUPT 10u
  RETURN R2, 1i
)"
    );
}

// Luwu Traits (rfcs/classes/traits.md): a class that implements traits is constructed with NEWOBJECT's ALLOC form, which
// is lowered natively (a guard and an allocation that copies the constant defaults) rather than run as a fallback.
TEST_CASE_FIXTURE(LoweringFixture, "ClassWithTraitsAllocatesNatively")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag luwuTraits{FFlag::LuwuTraits, true};

    std::string ir = getCodegenAssembly(
        R"(
trait Greets
    function greet(self)
        return "hi"
    end
end

class P(x: number) implements Greets
end

local function make(a)
    local p = P(a)
    return p.x
end
)",
        /* includeIrTypes= */ false,
        /* debugLevel= */ 1,
        /* optimizationLevel= */ 2,
        /* clipToFirstReturn= */ false
    );

    INFO(ir);
    CHECK(ir.find("CHECK_CLASS_ALLOCATABLE") != std::string::npos);
    CHECK(ir.find("NEW_OBJECT_DEFAULTS") != std::string::npos);
}

TEST_CASE_FIXTURE(LoweringFixture, "ClassConstructionTypesItsRegister")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // NEWOBJECT leaves an object in its target register, so `p.x` goes straight to the object path instead
    // of missing the table guard first.
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
class P
    public x: number
    public y: number
end

local function make(a, b)
    local p = P { x = a, y = b }
    return p.x
end
)",
                   /* includeIrTypes= */ false,
                   /* debugLevel= */ 1,
                   /* optimizationLevel= */ 2,
                   /* clipToFirstReturn= */ true
               ),
        R"(
; function make(a, b) line 7
bb_bytecode_0:
  %0 = LOAD_TVALUE R0
  STORE_TVALUE R4, %0
  %2 = LOAD_TVALUE R1
  STORE_TVALUE R5, %2
  %4 = GET_UPVALUE U0
  STORE_TVALUE R6, %4
  %6 = LOAD_POINTER R6
  CHECK_CLASS_FIELDS_CONSTRUCTIBLE %6, bb_fallback_1
  SET_SAVEDPC 5u
  %9 = NEW_OBJECT %6
  %10 = OBJECT_MEMBER_ADDR %9, 0u
  STORE_TVALUE %10, %0
  %13 = OBJECT_MEMBER_ADDR %9, 1u
  STORE_TVALUE %13, %2
  STORE_POINTER R3, %9
  STORE_TAG R3, tobject
  CHECK_GC
  JUMP bb_2
bb_2:
  %22 = LOAD_TVALUE R3
  STORE_TVALUE R2, %22
  CHECK_TAG R3, tobject, exit(6)
  %26 = LOAD_POINTER R3
  %27 = TRY_OBJECT_MEMBER_ADDR %26, 6u, K0 ('x'), bb_fallback_4
  %28 = LOAD_TVALUE %27
  STORE_TVALUE R3, %28
  JUMP bb_3
bb_3:
  INTERRUPT 8u
  RETURN R3, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "ClassInlineSiteSelfCheckKeepsBlockLinear")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag trustAnnotations{FFlag::DebugLuwuCompilerTrustsTypeAnnotations, true};

    // CHECKSELFCLASS's C operand records `:` syntax for the error message; it is not a skip count, so the
    // `:` inline site's check falls through into the inlined body with no block split after it.
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(--!trust
class Cat
    public n: number = 1

    public function meow(self)
        return self.n + 1
    end
end

local function g(c: Cat, k: number)
    local z = k * 2
    local r = c:meow()
    return r + z
end
)",
                   /* includeIrTypes= */ false,
                   /* debugLevel= */ 1,
                   /* optimizationLevel= */ 2,
                   /* clipToFirstReturn= */ false
               ),
        R"(
; function meow(self) line 5
bb_0:
  CHECK_TAG R0, tobject, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %6 = LOAD_POINTER R0
  %7 = LOAD_OWNER_CLASS
  CHECK_OBJECT_CLASS %6, %7, exit(0)
  %10 = OBJECT_MEMBER_ADDR %6, 0u
  %11 = LOAD_TVALUE %10
  STORE_TVALUE R2, %11
  CHECK_TAG R2, tnumber, bb_fallback_3
  %15 = LOAD_DOUBLE R2
  %16 = ADD_NUM %15, 1
  STORE_DOUBLE R1, %16
  STORE_TAG R1, tnumber
  JUMP bb_4
bb_4:
  INTERRUPT 5u
  RETURN R1, 1i
; function g(c, k) line 10
bb_0:
  CHECK_TAG R0, tobject, exit(entry)
  CHECK_TAG R1, tnumber, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %8 = LOAD_DOUBLE R1
  %9 = ADD_NUM %8, %8
  STORE_DOUBLE R2, %9
  STORE_TAG R2, tnumber
  %12 = GET_UPVALUE U0
  STORE_TVALUE R4, %12
  %16 = LOAD_POINTER R0
  %17 = LOAD_POINTER R4
  CHECK_OBJECT_CLASS %16, %17, exit(2)
  %20 = OBJECT_MEMBER_ADDR %16, 0u
  %21 = LOAD_TVALUE %20
  STORE_TVALUE R4, %21
  CHECK_TAG R4, tnumber, bb_fallback_3
  %25 = LOAD_DOUBLE R4
  %26 = ADD_NUM %25, 1
  STORE_DOUBLE R3, %26
  STORE_TAG R3, tnumber
  JUMP bb_4
bb_4:
  CHECK_TAG R3, tnumber, bb_fallback_5
  %37 = LOAD_DOUBLE R3
  %39 = ADD_NUM %37, R2
  STORE_DOUBLE R4, %39
  STORE_TAG R4, tnumber
  JUMP bb_6
bb_6:
  INTERRUPT 8u
  RETURN R4, 1i
; function Cat(fields) line 2
bb_bytecode_0:
  %0 = LOAD_TVALUE R0
  STORE_TVALUE R3, %0
  %2 = GET_UPVALUE U0
  STORE_TVALUE R4, %2
  FALLBACK_NEWOBJECT 2u, R2, R4, 0i, 1i
  %5 = LOAD_TVALUE R2
  STORE_TVALUE R1, %5
  INTERRUPT 5u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "ClassIsinstanceOfKnownNonObjectFolds")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // `x` is a number here, which is never an instance, so the fused test folds to a plain jump.
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
class C
    public v: number = 1
end

local function f(a: number)
    local x = a + 1
    if class.isinstance(x, C) then
        return 1
    end
    return 2
end
)",
                   /* includeIrTypes= */ false,
                   /* debugLevel= */ 1,
                   /* optimizationLevel= */ 2,
                   /* clipToFirstReturn= */ false
               ),
        R"(
; function f(a) line 6
bb_0:
  CHECK_TAG R0, tnumber, exit(entry)
  JUMP bb_3
bb_3:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %10 = GET_UPVALUE U0
  STORE_TVALUE R2, %10
  JUMP bb_bytecode_2
bb_bytecode_2:
  STORE_DOUBLE R2, 2
  STORE_TAG R2, tnumber
  INTERRUPT 7u
  RETURN R2, 1i
; function C(fields) line 2
bb_bytecode_0:
  %0 = LOAD_TVALUE R0
  STORE_TVALUE R3, %0
  %2 = GET_UPVALUE U0
  STORE_TVALUE R4, %2
  FALLBACK_NEWOBJECT 2u, R2, R4, 0i, 1i
  %5 = LOAD_TVALUE R2
  STORE_TVALUE R1, %5
  INTERRUPT 5u
  RETURN R1, 1i
)"
    );
}

// Luwu Classes (rfcs/classes): the construction and class-member fallbacks call into C, which clobbers
// every caller-saved register, so a value live across one has to be spilled first. x64 gets that from
// IrCallWrapperX64; a64's emitFallback is a bare call, so the lowering spills explicitly.
static std::string lowerClassFallbackWithLiveValueA64(Luau::CodeGen::IrCmd fallback)
{
    using namespace Luau::CodeGen;

    HostIrHooks hooks;
    IrBuilder build(hooks);

    IrOp entry = build.block(IrBlockKind::Internal);
    build.beginBlock(entry);

    IrOp d = build.inst(IrCmd::LOAD_DOUBLE, build.vmReg(1));
    IrOp sum = build.inst(IrCmd::ADD_NUM, d, d);

    if (fallback == IrCmd::FALLBACK_NEWOBJECT)
        build.inst(IrCmd::FALLBACK_NEWOBJECT, build.constUint(0), build.vmReg(2), build.vmReg(3), build.constInt(0), build.constInt(0));
    else
        build.inst(IrCmd::FALLBACK_NEWCLASSMEMBER, build.constUint(0), build.vmReg(2), build.vmReg(3), build.constInt(1));

    build.inst(IrCmd::STORE_DOUBLE, build.vmReg(0), sum);
    build.inst(IrCmd::RETURN, build.vmReg(0), build.constInt(1));
    updateUseCounts(build.function);

    AssemblyOptions options;
    options.target = AssemblyOptions::A64;
    options.outputBinary = false;
    options.includeAssembly = true;
    options.includeIr = true;
    options.includeOutlinedCode = false;
    options.includeIrPrefix = IncludeIrPrefix::No;
    options.includeUseInfo = IncludeUseInfo::No;
    options.includeCfgInfo = IncludeCfgInfo::No;
    options.includeRegFlowInfo = IncludeRegFlowInfo::No;

    return getAssemblyFromIr(build, options);
}

TEST_CASE("ClassFallbacksSpillLiveValuesA64")
{
    using namespace Luau::CodeGen;

    if (!Luau::CodeGen::isSupported())
        return;

    for (IrCmd fallback : {IrCmd::FALLBACK_NEWOBJECT, IrCmd::FALLBACK_NEWCLASSMEMBER})
    {
        CAPTURE(int(fallback));
        std::string text = lowerClassFallbackWithLiveValueA64(fallback);
        INFO(text);

        // %1 is still needed by STORE_DOUBLE after the call, so it is stored to the stack before the `blr`
        // and loaded back after it
        size_t call = text.find("blr");
        REQUIRE(call != std::string::npos);
        const std::regex stackStore(R"(\n\s+str\s+d\d+,\[sp,#\d+\])");
        const std::regex stackLoad(R"(\n\s+ldr\s+d\d+,\[sp,#\d+\])");
        CHECK(std::regex_search(text.substr(0, call), stackStore));
        CHECK(std::regex_search(text.substr(call), stackLoad));
    }
}

// Luwu Classes (rfcs/classes): some class lowerings contain a check that branches forward to a label inside
// their own code and rejoins the main line there. Such a lowering must reserve all of its scratch registers
// before that branch.
//
// The reason: if a register is evicted after the branch, it is stored to its spill slot only on the path that
// did not jump. The code after the label reloads it from that slot on both paths, so the path that jumped
// reads a slot nothing wrote.
//
// This test keeps twenty integers live, which exhausts the allocator. Any reservation made after the branch
// then shows up as a store to a stack slot between the branch and its label.
static std::string lowerClassInstUnderPressure(Luau::CodeGen::AssemblyOptions::Target target, Luau::CodeGen::IrCmd cmd)
{
    using namespace Luau::CodeGen;

    constexpr int kLiveValues = 20;

    HostIrHooks hooks;
    IrBuilder build(hooks);

    IrOp entry = build.block(IrBlockKind::Internal);
    IrOp fallback = build.fallbackBlock(0);
    IrOp done = build.block(IrBlockKind::Internal);

    build.beginBlock(entry);

    IrOp ptr = build.inst(IrCmd::LOAD_POINTER, build.vmReg(0));
    IrOp base = build.inst(IrCmd::LOAD_INT, build.vmReg(1));

    std::vector<IrOp> live;
    for (int i = 0; i < kLiveValues; i++)
        live.push_back(build.inst(IrCmd::ADD_INT, base, build.constInt(i + 1)));

    if (cmd == IrCmd::TRY_OBJECT_MEMBER_ADDR)
    {
        // write mode, so the authorization takes its const path
        IrOp addr = build.inst(IrCmd::TRY_OBJECT_MEMBER_ADDR, ptr, build.constUint(0), build.vmConst(0), fallback, build.constUint(1));
        build.inst(IrCmd::STORE_TVALUE, addr, build.inst(IrCmd::LOAD_TVALUE, build.vmReg(2)));
    }
    else if (cmd == IrCmd::CLASS_ISINSTANCE)
    {
        IrOp tag = build.inst(IrCmd::LOAD_TAG, build.vmReg(0));
        IrOp cls = build.inst(IrCmd::LOAD_POINTER, build.vmReg(2));
        build.inst(IrCmd::STORE_INT, build.vmReg(3), build.inst(IrCmd::CLASS_ISINSTANCE, tag, ptr, cls));
    }
    else
    {
        build.inst(IrCmd::CHECK_CLASS_FIELDS_CONSTRUCTIBLE, ptr, fallback);
    }

    for (int i = 0; i < kLiveValues; i++)
        build.inst(IrCmd::STORE_INT, build.vmReg(uint8_t(10 + i)), live[i]);

    build.inst(IrCmd::JUMP, done);

    build.beginBlock(fallback);
    build.inst(IrCmd::JUMP, done);

    build.beginBlock(done);
    build.inst(IrCmd::RETURN, build.vmReg(0), build.constInt(0));

    updateUseCounts(build.function);

    AssemblyOptions options;
    options.target = target;
    options.outputBinary = false;
    options.includeAssembly = true;
    options.includeIr = true;
    options.includeOutlinedCode = true;
    options.includeIrPrefix = IncludeIrPrefix::No;
    options.includeUseInfo = IncludeUseInfo::No;
    options.includeCfgInfo = IncludeCfgInfo::No;
    options.includeRegFlowInfo = IncludeRegFlowInfo::No;

    return getAssemblyFromIr(build, options);
}

TEST_CASE("ClassLoweringsReserveScratchRegistersBeforeRejoiningBranches")
{
    using namespace Luau::CodeGen;

    if (!Luau::CodeGen::isSupported())
        return;

    const std::regex labelDef(R"(^(\.L\d+):)");
    // a64 `str w4,[sp,#144]`, x64 `mov dword ptr [rsp+048h],r11d`
    const std::regex spillStore(R"(^\s+(str\s+[wxdq]\d+,\[sp,|\w+\s+\w+ ptr \[rsp\+\w+\],))");
    const std::regex branchTarget(R"(^\s+(b|b\.\w+|cbz|cbnz|tbz|tbnz|j\w+)\s.*(\.L\d+)\s*$)");

    for (AssemblyOptions::Target target : {AssemblyOptions::A64, AssemblyOptions::X64_SystemV})
    {
        for (IrCmd cmd : {IrCmd::TRY_OBJECT_MEMBER_ADDR, IrCmd::CLASS_ISINSTANCE, IrCmd::CHECK_CLASS_FIELDS_CONSTRUCTIBLE})
        {
            CAPTURE(int(target));
            CAPTURE(int(cmd));

            std::string text = lowerClassInstUnderPressure(target, cmd);
            INFO(text);

            // the lines lowered for `cmd`: from its IR line up to the first STORE_INT after it
            std::string name = getCmdName(cmd);
            size_t start = text.find(name);
            REQUIRE(start != std::string::npos);
            size_t end = text.find("STORE_INT", start);
            REQUIRE(end != std::string::npos);

            std::vector<std::string> lines;
            std::istringstream segment(text.substr(start, end - start));
            for (std::string line; std::getline(segment, line);)
                lines.push_back(line);

            int spillsSeen = 0;

            for (size_t i = 0; i < lines.size(); i++)
            {
                if (std::regex_search(lines[i], spillStore))
                    spillsSeen++;

                std::smatch branch;
                if (!std::regex_match(lines[i], branch, branchTarget))
                    continue;

                // only a forward branch to a label inside this instruction's code rejoins it; the others leave
                // for another block
                std::string target = branch[2].str();
                size_t labelLine = lines.size();

                for (size_t j = i + 1; j < lines.size() && labelLine == lines.size(); j++)
                {
                    std::smatch label;
                    if (std::regex_search(lines[j], label, labelDef) && label[1].str() == target)
                        labelLine = j;
                }

                for (size_t j = i + 1; j < labelLine && labelLine != lines.size(); j++)
                    CHECK_MESSAGE(!std::regex_search(lines[j], spillStore), "spill between a branch to " << target << " and its label: " << lines[j]);
            }

            // the allocator really was exhausted while lowering `cmd`
            CHECK(spillsSeen > 0);
        }
    }
}

// Luwu: a lowering that branches makes every register move before its first branch: an eviction to a spill slot and a
// restore of a spilled operand. A move after the branch happens on one path alone, while the allocator counts it on
// both, so later code reads a register or a spill slot that path never wrote.
static Luau::CodeGen::AssemblyOptions branchScanOptions(Luau::CodeGen::AssemblyOptions::Target target)
{
    using namespace Luau::CodeGen;

    AssemblyOptions options;
    options.target = target;
    options.outputBinary = false;
    options.includeAssembly = true;
    options.includeIr = true;
    options.includeRegSpills = true;
    options.includeIrPrefix = IncludeIrPrefix::No;
    options.includeUseInfo = IncludeUseInfo::No;
    options.includeCfgInfo = IncludeCfgInfo::No;
    options.includeRegFlowInfo = IncludeRegFlowInfo::No;
    return options;
}

/// How the lines lowered for one instruction move registers around its first branch.
struct FirstBranchScan
{
    bool branched = false;
    int movesBefore = 0;
};

// Scans the lines lowered for the first `cmd` in `text`, up to the next `endMarker`, and fails on any register move
// after its first branch.
static FirstBranchScan scanMovesAroundFirstBranch(const std::string& text, Luau::CodeGen::IrCmd cmd, const char* endMarker)
{
    const std::regex branch(R"(^\s+(b|b\.\w+|cbz|cbnz|tbz|tbnz|j\w+)\s.*(\.L\d+)\s*$)");
    // a64 `str w4,[sp,#144]`, x64 `mov dword ptr [rsp+048h],r11d`
    const std::regex spill(R"(^\s+(str\s+[wxdq]\d+,\[sp,|\w+\s+\w+ ptr \[rsp\+\w+\],))");
    // a reload from the VM registers or a spill slot: a64 `ldr x15,[x25]` or `ldr w13,[sp,#80]`, x64
    // `mov rcx,qword ptr [r14+010h]` or `mov eax,dword ptr [rsp+050h]`
    const std::regex restore(R"(^\s+(ldr\s+[wx]\d+,\[(x25|sp)\b|mov\s+\w+,\w+ ptr \[(r14|rsp)\b))");

    FirstBranchScan scan;

    size_t start = text.find(Luau::CodeGen::getCmdName(cmd));
    REQUIRE(start != std::string::npos);
    size_t end = text.find(endMarker, start);
    REQUIRE(end != std::string::npos);

    std::istringstream segment(text.substr(start, end - start));
    for (std::string line; std::getline(segment, line);)
    {
        bool moves = std::regex_search(line, spill) || std::regex_search(line, restore);

        if (std::regex_match(line, branch))
            scan.branched = true;
        else if (moves && !scan.branched)
            scan.movesBefore++;
        else if (moves)
            FAIL_CHECK("register move after the first branch: " << line);
    }

    return scan;
}

// Luwu Classes (rfcs/classes): CLASS_ISINSTANCE branches past its class comparison when the value isn't an object, so
// an operand evicted by an earlier call has to be restored before that branch. Here the class pointer is used again
// after the check.
TEST_CASE("ClassIsinstanceRestoresOperandsBeforeItsTagBranch")
{
    using namespace Luau::CodeGen;

    if (!Luau::CodeGen::isSupported())
        return;

    for (AssemblyOptions::Target target : {AssemblyOptions::A64, AssemblyOptions::X64_SystemV})
    {
        CAPTURE(int(target));

        HostIrHooks hooks;
        IrBuilder build(hooks);

        IrOp entry = build.block(IrBlockKind::Internal);
        build.beginBlock(entry);

        IrOp tag = build.inst(IrCmd::LOAD_TAG, build.vmReg(0));
        IrOp ptr = build.inst(IrCmd::LOAD_POINTER, build.vmReg(0));
        IrOp cls = build.inst(IrCmd::LOAD_POINTER, build.vmReg(1));
        // the call evicts every live register, the operands of CLASS_ISINSTANCE included
        IrOp table = build.inst(IrCmd::NEW_TABLE, build.constUint(0), build.constUint(0));
        build.inst(IrCmd::STORE_POINTER, build.vmReg(2), table);
        build.inst(IrCmd::STORE_TAG, build.vmReg(2), build.constTag(LUA_TTABLE));
        build.inst(IrCmd::STORE_INT, build.vmReg(3), build.inst(IrCmd::CLASS_ISINSTANCE, tag, ptr, cls));
        build.inst(IrCmd::STORE_POINTER, build.vmReg(4), cls);
        build.inst(IrCmd::RETURN, build.vmReg(2), build.constInt(3));

        updateUseCounts(build.function);

        std::string text = getAssemblyFromIr(build, branchScanOptions(target));
        INFO(text);

        FirstBranchScan scan = scanMovesAroundFirstBranch(text, IrCmd::CLASS_ISINSTANCE, "STORE_POINTER");
        CHECK(scan.branched);
        // the value and the class pointer
        CHECK(scan.movesBefore >= 2);
    }
}

// Luwu: NOT_ANY and CHECK_TRUTHY test the tag before they read the boolean value. A call before them evicts the value,
// and it has to be restored before the first tag branch.
TEST_CASE("TruthinessChecksRestoreTheValueBeforeTheirTagBranch")
{
    using namespace Luau::CodeGen;

    if (!Luau::CodeGen::isSupported())
        return;

    for (AssemblyOptions::Target target : {AssemblyOptions::A64, AssemblyOptions::X64_SystemV})
    {
        for (IrCmd cmd : {IrCmd::NOT_ANY, IrCmd::CHECK_TRUTHY})
        {
            CAPTURE(int(target));
            CAPTURE(int(cmd));

            HostIrHooks hooks;
            IrBuilder build(hooks);

            IrOp entry = build.block(IrBlockKind::Internal);
            IrOp fallback = build.fallbackBlock(0);
            IrOp done = build.block(IrBlockKind::Internal);
            build.beginBlock(entry);

            IrOp tag = build.inst(IrCmd::LOAD_TAG, build.vmReg(0));
            IrOp value = build.inst(IrCmd::LOAD_INT, build.vmReg(0));
            // the call evicts every live register, the value included
            IrOp table = build.inst(IrCmd::NEW_TABLE, build.constUint(0), build.constUint(0));
            build.inst(IrCmd::STORE_POINTER, build.vmReg(2), table);
            build.inst(IrCmd::STORE_TAG, build.vmReg(2), build.constTag(LUA_TTABLE));

            if (cmd == IrCmd::NOT_ANY)
                build.inst(IrCmd::STORE_INT, build.vmReg(3), build.inst(IrCmd::NOT_ANY, tag, value));
            else
                build.inst(IrCmd::CHECK_TRUTHY, tag, value, fallback);

            build.inst(IrCmd::STORE_INT, build.vmReg(4), value);
            build.inst(IrCmd::JUMP, done);

            build.beginBlock(fallback);
            build.inst(IrCmd::JUMP, done);

            build.beginBlock(done);
            build.inst(IrCmd::RETURN, build.vmReg(2), build.constInt(3));

            updateUseCounts(build.function);

            std::string text = getAssemblyFromIr(build, branchScanOptions(target));
            INFO(text);

            FirstBranchScan scan = scanMovesAroundFirstBranch(text, cmd, "STORE_INT");
            CHECK(scan.branched);
            CHECK(scan.movesBefore >= 1);
        }
    }
}

// Luwu: NOT_ANY, CHECK_DIV_INT64 and MUL_INT64_CHECKED take a scratch register. With every register holding a live
// value, taking it evicts one, and that eviction has to happen before the first branch.
TEST_CASE("BranchingLoweringsTakeScratchRegistersBeforeTheirFirstBranch")
{
    using namespace Luau::CodeGen;

    if (!Luau::CodeGen::isSupported())
        return;

    constexpr int kLiveValues = 20;

    for (AssemblyOptions::Target target : {AssemblyOptions::A64, AssemblyOptions::X64_SystemV})
    {
        for (IrCmd cmd : {IrCmd::NOT_ANY, IrCmd::CHECK_DIV_INT64, IrCmd::MUL_INT64_CHECKED})
        {
            CAPTURE(int(target));
            CAPTURE(int(cmd));

            HostIrHooks hooks;
            IrBuilder build(hooks);

            IrOp entry = build.block(IrBlockKind::Internal);
            IrOp fallback = build.fallbackBlock(0);
            IrOp done = build.block(IrBlockKind::Internal);
            build.beginBlock(entry);

            IrOp base = build.inst(IrCmd::LOAD_INT, build.vmReg(1));

            std::vector<IrOp> live;
            for (int i = 0; i < kLiveValues; i++)
                live.push_back(build.inst(IrCmd::ADD_INT, base, build.constInt(i + 1)));

            if (cmd == IrCmd::NOT_ANY)
            {
                IrOp tag = build.inst(IrCmd::LOAD_TAG, build.vmReg(0));
                IrOp value = build.inst(IrCmd::LOAD_INT, build.vmReg(0));
                build.inst(IrCmd::STORE_INT, build.vmReg(3), build.inst(IrCmd::NOT_ANY, tag, value));
            }
            else if (cmd == IrCmd::CHECK_DIV_INT64)
            {
                IrOp dividend = build.inst(IrCmd::LOAD_INT64, build.vmReg(0));
                IrOp divisor = build.inst(IrCmd::LOAD_INT64, build.vmReg(2));
                build.inst(IrCmd::CHECK_DIV_INT64, dividend, divisor, fallback);
            }
            else
            {
                IrOp lhs = build.inst(IrCmd::LOAD_INT64, build.vmReg(0));
                IrOp rhs = build.inst(IrCmd::LOAD_INT64, build.vmReg(2));
                build.inst(IrCmd::STORE_INT64, build.vmReg(3), build.inst(IrCmd::MUL_INT64_CHECKED, lhs, rhs, fallback));
            }

            for (int i = 0; i < kLiveValues; i++)
                build.inst(IrCmd::STORE_INT, build.vmReg(uint8_t(10 + i)), live[i]);

            build.inst(IrCmd::JUMP, done);

            build.beginBlock(fallback);
            build.inst(IrCmd::JUMP, done);

            build.beginBlock(done);
            build.inst(IrCmd::RETURN, build.vmReg(0), build.constInt(0));

            updateUseCounts(build.function);

            std::string text = getAssemblyFromIr(build, branchScanOptions(target));
            INFO(text);

            FirstBranchScan scan = scanMovesAroundFirstBranch(text, cmd, "STORE_INT");
            CHECK(scan.branched);

            // x64's NOT_ANY and MUL_INT64_CHECKED take no scratch register, so nothing is evicted
            bool takesScratch = target == AssemblyOptions::A64 || cmd == IrCmd::CHECK_DIV_INT64;
            if (takesScratch)
                CHECK(scan.movesBefore >= 1);
        }
    }
}

TEST_CASE_FIXTURE(LoweringFixture, "ReassignedLocalOfOtherTypeIsNotRefined")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // `t` first holds `self` (an object), then whatever `self.nxt` is. Typing it from its first write would
    // guard `t.x` as an object with an exit to the VM, taken on every call where `nxt` is a table.
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
class Node
    public nxt: any
    public v: number = 1

    public function f(self)
        local t = self
        t = self.nxt
        return t.x
    end
end
)",
                   /* includeIrTypes= */ true,
                   /* debugLevel= */ 1,
                   /* optimizationLevel= */ 1,
                   /* clipToFirstReturn= */ true
               ),
        R"(
; function f(self) line 6
; R0: object [argument 'self']
; R1: any from 2 to 8 [local 't']
bb_0:
  CHECK_TAG R0, tobject, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  %6 = LOAD_POINTER R0
  %7 = LOAD_OWNER_CLASS
  CHECK_OBJECT_CLASS %6, %7, exit(0)
  %12 = OBJECT_MEMBER_ADDR %6, 0u
  %13 = LOAD_TVALUE %12
  STORE_TVALUE R1, %13
  CHECK_TAG R1, ttable, bb_fallback_4
  %17 = LOAD_POINTER R1
  %18 = GET_SLOT_NODE_ADDR %17, 5u, K2 ('x')
  CHECK_SLOT_MATCH %18, K2 ('x'), bb_fallback_3
  %20 = LOAD_TVALUE %18, 0i
  STORE_TVALUE R2, %20
  JUMP bb_5
bb_5:
  INTERRUPT 7u
  RETURN R2, 1i
)"
    );

    // the same for a table (typed here by the setmetatable fastcall's result)
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function f(o, mt)
    local t = setmetatable({}, mt)
    t = o.nxt
    return t.x
end
)",
                   /* includeIrTypes= */ true,
                   /* debugLevel= */ 1,
                   /* optimizationLevel= */ 1,
                   /* clipToFirstReturn= */ true
               ),
        R"(
; function f(o, mt) line 2
; R2: any from 0 to 13 [local 't']
bb_bytecode_0:
  implicit CHECK_SAFE_ENV exit(0)
  SET_SAVEDPC 1u
  %1 = NEW_TABLE 0u, 0u
  STORE_POINTER R3, %1
  STORE_TAG R3, ttable
  CHECK_GC
  SET_SAVEDPC 4u
  %9 = INVOKE_FASTCALL 61u, R2, R3, R1, undef, 2i, 1i
  CHECK_FASTCALL_RES %9, bb_fallback_1
  JUMP bb_linear_9
bb_linear_9:
  CHECK_TAG R0, ttable, bb_fallback_4
  %58 = LOAD_POINTER R0
  %59 = GET_SLOT_NODE_ADDR %58, 8u, K2 ('nxt')
  CHECK_SLOT_MATCH %59, K2 ('nxt'), bb_fallback_3
  %61 = LOAD_TVALUE %59, 0i
  STORE_TVALUE R2, %61
  CHECK_TAG R2, ttable, bb_fallback_7
  %66 = LOAD_POINTER R2
  %67 = GET_SLOT_NODE_ADDR %66, 10u, K3 ('x')
  CHECK_SLOT_MATCH %67, K3 ('x'), bb_fallback_6
  %69 = LOAD_TVALUE %67, 0i
  STORE_TVALUE R3, %69
  INTERRUPT 12u
  RETURN R3, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "ReassignedLocalOfOneTypeKeepsIt")
{
    // Every write to `t` is a table and every write to `n` a number, including `n + 1` (a number only if `n`
    // is), so both keep their types across blocks.
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function f(c: boolean)
    local t = {}
    local n = 0
    if c then
        t = { x = 1 }
        n = n + 1
    end
    return t.x, n * 2
end
)",
                   /* includeIrTypes= */ true,
                   /* debugLevel= */ 1,
                   /* optimizationLevel= */ 1,
                   /* clipToFirstReturn= */ true
               ),
        R"(
; function f(c) line 2
; R0: boolean [argument 'c']
; R1: table from 0 to 11 [local 't']
; R2: number from 2 to 11 [local 'n']
bb_0:
  CHECK_TAG R0, tboolean, exit(entry)
  JUMP bb_3
bb_3:
  JUMP bb_bytecode_1
bb_bytecode_1:
  SET_SAVEDPC 1u
  %5 = NEW_TABLE 0u, 0u
  STORE_POINTER R1, %5
  STORE_TAG R1, ttable
  CHECK_GC
  STORE_DOUBLE R2, 0
  STORE_TAG R2, tnumber
  JUMP_IF_FALSY R0, bb_bytecode_2, bb_4
bb_4:
  SET_SAVEDPC 5u
  %13 = LOAD_POINTER K2 ()
  %14 = DUP_TABLE %13
  STORE_POINTER R3, %14
  STORE_TAG R3, ttable
  CHECK_GC
  STORE_SPLIT_TVALUE R1, ttable, %14
  %22 = LOAD_DOUBLE R2
  %23 = ADD_NUM %22, 1
  STORE_DOUBLE R2, %23
  JUMP bb_bytecode_2
bb_bytecode_2:
  CHECK_TAG R1, ttable, exit(7)
  %28 = LOAD_POINTER R1
  %29 = GET_SLOT_NODE_ADDR %28, 7u, K0 ('x')
  CHECK_SLOT_MATCH %29, K0 ('x'), bb_fallback_5
  %31 = LOAD_TVALUE %29, 0i
  STORE_TVALUE R3, %31
  JUMP bb_6
bb_6:
  CHECK_TAG R2, tnumber, exit(9)
  %38 = LOAD_DOUBLE R2
  %39 = ADD_NUM %38, %38
  STORE_DOUBLE R4, %39
  STORE_TAG R4, tnumber
  INTERRUPT 10u
  RETURN R3, 2i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "OptionalUserdataTypeRemapping")
{
    // This test requires runtime component to be present
    if (!Luau::CodeGen::isSupported())
        return;


    // Argument types
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo(b: vec2?)
    return b
end
)",
                   /* includeIrTypes */ true
               ),
        R"(
; function foo(b) line 2
; R0: vec2? [argument 'b']
bb_0:
  %0 = LOAD_TAG R0
  JUMP_EQ_TAG %0, tnil, bb_2, bb_3
bb_3:
  CHECK_TAG %0, tuserdata, exit(entry)
  JUMP bb_2
bb_2:
  JUMP bb_bytecode_1
bb_bytecode_1:
  INTERRUPT 0u
  RETURN R0, 1i
)"
    );

    // Upvalue types
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local up: vec2? = nil
local function foo()
    return up
end
return foo
)",
                   /* includeIrTypes */ true,
                   /* debugLevel */ 2
               ),
        R"(
; function foo() line 3
; U0: vec2? ['up']
bb_bytecode_0:
  STORE_TAG R0, tnil
  INTERRUPT 1u
  RETURN R0, 1i
)"
    );

    // Local types
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function foo()
    local v: vec2? = nil
    return v
end
return foo
)",
                   /* includeIrTypes */ true,
                   /* debugLevel */ 2
               ),
        R"(
; function foo() line 2
; R0: vec2? from 0 to 2 [local 'v']
bb_bytecode_0:
  STORE_TAG R0, tnil
  INTERRUPT 1u
  RETURN R0, 1i
)"
    );
}

TEST_SUITE_END();

TEST_CASE_FIXTURE(LoweringFixture, "GenericForOverPlainTableSetsUpIterationInline")
{
    numberBlocksWithoutClasses();

    // Luwu: `for k, v in t` over a table without a metatable sets up builtin iteration with stores. Only a value that
    // isn't such a table reaches FALLBACK_FORGPREP, from the fallback block.
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function sum(t)
    local total = 0
    for _, v in t do
        total += v
    end
    return total
end
)",
                   /* includeIrTypes= */ false,
                   /* debugLevel= */ 1,
                   /* optimizationLevel= */ 2,
                   /* clipToFirstReturn= */ true
               ),
        R"(
; function sum(t) line 2
bb_bytecode_0:
  STORE_DOUBLE R1, 0
  STORE_TAG R1, tnumber
  %2 = LOAD_TVALUE R0
  STORE_TVALUE R2, %2
  STORE_TAG R3, tnil
  STORE_TAG R4, tnil
  CHECK_TAG R0, ttable, bb_fallback_3
  %8 = LOAD_POINTER R0
  CHECK_NO_METATABLE %8, bb_fallback_3
  STORE_POINTER R3, %8
  STORE_TAG R3, ttable
  STORE_POINTER R4, 0i
  STORE_EXTRA R4, 144i
  STORE_TAG R4, tlightuserdata
  STORE_TAG R2, tnil
  JUMP bb_bytecode_2
bb_bytecode_1:
  CHECK_TAG R1, tnumber, exit(5)
  CHECK_TAG R6, tnumber, bb_fallback_4
  %22 = LOAD_DOUBLE R1
  %24 = ADD_NUM %22, R6
  STORE_DOUBLE R1, %24
  JUMP bb_bytecode_2
bb_bytecode_2:
  INTERRUPT 6u
  CHECK_GC
  CHECK_TAG R2, tnil, bb_fallback_6
  FORGLOOP R2, 2i, bb_bytecode_1, bb_5
bb_5:
  INTERRUPT 8u
  RETURN R1, 1i
)"
    );
}

TEST_CASE_FIXTURE(LoweringFixture, "TryRangeHandlerIsABlockOnlyTheVmEnters")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    // The handler (bb_bytecode_1) has no uses but stays. Inside the range, savedpc names the call before it runs.
    // Leaving the range names the instruction after it, and the ok path defines the registers the VM writes on an error.
    CHECK_EQ(
        "\n" + getCodegenAssembly(
                   R"(
local function f(g, t)
    local r = try g(t)
    return r:ok()
end
)",
                   /* includeIrTypes= */ false,
                   /* debugLevel= */ 1,
                   /* optimizationLevel= */ 2,
                   /* clipToFirstReturn= */ true
               ),
        R"(
; function f(g, t) line 2
bb_bytecode_0:
  %0 = LOAD_TVALUE R0
  STORE_TVALUE R2, %0
  %2 = LOAD_TVALUE R1
  STORE_TVALUE R3, %2
  INTERRUPT 2u
  SET_SAVEDPC 4u
  CALL R2, 1i, 1i
  SET_SAVEDPC 5u
  STORE_TAG R3, tnil
  STORE_INT R4, 1i
  STORE_TAG R4, tboolean
  JUMP bb_bytecode_2
bb_bytecode_1:
  STORE_INT R4, 0i
  STORE_TAG R4, tboolean
  JUMP bb_bytecode_2
bb_bytecode_2:
  JUMP_IF_TRUTHY R4, bb_3, bb_4
bb_3:
  %17 = LOAD_TVALUE R2
  STORE_TVALUE R5, %17
  JUMP bb_5
bb_4:
  STORE_TAG R5, tsymnone
  JUMP bb_5
bb_5:
  INTERRUPT 7u
  RETURN R5, 1i
)"
    );
}
