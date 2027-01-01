// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/Compiler.h"
#include "Luau/BytecodeBuilder.h"
#include "Luau/Parser.h"
#include "Luau/StringUtils.h"
#include "luacode.h"

#include "ScopedFlags.h"

#include "doctest.h"

#include <sstream>
#include <string>
#include <string_view>
#include <utility>

namespace Luau
{
std::string rep(const std::string& s, size_t n);
}

LUAU_FASTINT(LuauCompileInlineDepth)
LUAU_FASTINT(LuauCompileInlineThreshold)
LUAU_FASTINT(LuauCompileInlineThresholdMaxBoost)
LUAU_FASTINT(LuauCompileLoopUnrollThreshold)
LUAU_FASTINT(LuauCompileLoopUnrollThresholdMaxBoost)
LUAU_FASTINT(LuwuCompileInlineBudget)
LUAU_FASTINT(LuwuCompileInlineCallCost)
LUAU_FASTINT(LuwuCompileInlineFewCallSites)
LUAU_FASTINT(LuauRecursionLimit)
LUAU_FASTFLAG(LuwuIfLocal)
LUAU_FASTFLAG(DebugLuwuMatchExpressions)
LUAU_FASTFLAG(LuwuDoExpr)
LUAU_FASTFLAG(LuwuTableComprehensions)
LUAU_FASTFLAG(DebugLuwuPoperators)
LUAU_FASTFLAG(DebugLuwuNegationTypes)
LUAU_FASTFLAG(DebugLuwuIntegers)
LUAU_FASTFLAG(LuauIntegerBufferFastcalls)
LUAU_FASTFLAG(LuauCompileStringInterpTargetTop)
LUAU_FASTFLAG(LuwuDeclareStatements)
LUAU_FASTFLAG(DebugLuwuNestedDeclarations)
LUAU_FASTFLAG(LuwuStringFormatFastcall)
LUAU_FASTFLAG(LuauExportValueSyntax)
LUAU_FASTFLAG(LuwuExportedClassIsNilWorkaround)
LUAU_FASTFLAG(LuwuAttributesEverywhere)
LUAU_FASTFLAG(LuwuNoinlineAttribute)
LUAU_FASTFLAG(DebugLuwuFinalBindings)
LUAU_FASTFLAG(DebugLuwuEncourageInline)
LUAU_FASTFLAG(DebugLuwuBuiltinClasses)
LUAU_FASTFLAG(DebugLuwuBundles)
LUAU_FASTFLAG(LuwuDefaultArguments)
LUAU_FASTFLAG(DebugLuwuTags)
LUAU_FASTFLAG(DebugLuwuClassesInFunctions)
LUAU_FASTFLAG(DebugLuwuTryExpressions)
LUAU_FASTFLAG(LuwuClasses)
LUAU_FASTFLAG(DebugLuwuMatchExpressions)
LUAU_FASTFLAG(LuwuTraits)
LUAU_FASTFLAG(LuwuGenericNominals)
LUAU_FASTFLAG(DebugLuwuCompilerTrustsTypeAnnotations)
LUAU_FASTFLAG(LuwuDestructuring)
LUAU_FASTFLAG(LuwuStringExtensions)
LUAU_FASTFLAG(LuwuNoFenv)
LUAU_FASTFLAG(DebugLuwuProperTailCalls)
LUAU_FASTFLAG(LuwuMathExtensions)

using namespace Luau;

static void luauLibraryConstantLookup(const char* library, const char* member, Luau::CompileConstant* constant)
{
    // While 'vector' is built-in, because of LUA_VECTOR_SIZE VM configuration, compiler cannot provide the right default by itself
    if (strcmp(library, "vector") == 0)
    {
        if (strcmp(member, "zero") == 0)
            return Luau::setCompileConstantVector(constant, 0.0f, 0.0f, 0.0f, 0.0f);

        if (strcmp(member, "one") == 0)
            return Luau::setCompileConstantVector(constant, 1.0f, 1.0f, 1.0f, 0.0f);
    }

    if (strcmp(library, "Vector3") == 0)
    {
        if (strcmp(member, "one") == 0)
            return Luau::setCompileConstantVector(constant, 1.0f, 1.0f, 1.0f, 0.0f);

        if (strcmp(member, "xAxis") == 0)
            return Luau::setCompileConstantVector(constant, 1.0f, 0.0f, 0.0f, 0.0f);
    }

    if (strcmp(library, "test") == 0)
    {
        if (strcmp(member, "some_nil") == 0)
            return Luau::setCompileConstantNil(constant);

        if (strcmp(member, "some_boolean") == 0)
            return Luau::setCompileConstantBoolean(constant, true);

        if (strcmp(member, "some_number") == 0)
            return Luau::setCompileConstantNumber(constant, 4.75);

        if (strcmp(member, "some_string") == 0)
            return Luau::setCompileConstantString(constant, "test", 4);
    }
}

static std::string compileFunction(const char* source, uint32_t id, int optimizationLevel = 1, int typeInfoLevel = 0)
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);

    Luau::CompileOptions options;
    options.optimizationLevel = optimizationLevel;
    options.typeInfoLevel = typeInfoLevel;
    options.vectorLib = "Vector3";
    options.vectorCtor = "new";

    static const char* kLibrariesWithConstants[] = {"vector", "Vector3", "test", nullptr};
    options.librariesWithKnownMembers = kLibrariesWithConstants;

    options.libraryMemberConstantCb = luauLibraryConstantLookup;

    Luau::compileOrThrow(bcb, source, options);

    return bcb.dumpFunction(id);
}

static std::string compileFunction0(const char* source)
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
    Luau::compileOrThrow(bcb, source);

    return bcb.dumpFunction(0);
}

static std::string compileFunction0Constants(const char* source)
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Constants);

    Luau::compileOrThrow(bcb, source);

    return bcb.dumpFunction(0);
}

static std::string compileFunction0Coverage(const char* source, int level)
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Lines);

    Luau::CompileOptions opts;
    opts.coverageLevel = level;
    Luau::compileOrThrow(bcb, source, opts);

    return bcb.dumpFunction(0);
}

static std::string compileTypeTable(const char* source)
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);

    Luau::CompileOptions opts;
    opts.vectorType = "Vector3";
    opts.typeInfoLevel = 1;
    Luau::compileOrThrow(bcb, source, opts);

    return bcb.dumpTypeInfo();
}

static std::string compileWithRemarks(const char* source)
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Source | Luau::BytecodeBuilder::Dump_Remarks);
    bcb.setDumpSource(source);

    Luau::CompileOptions options;
    options.optimizationLevel = 2;

    Luau::compileOrThrow(bcb, source, options);

    return bcb.dumpSourceRemarks();
}

// Luwu Classes (rfcs/classes): what a bundler writes for two modules that both declare `Cat`
TEST_CASE("ClassesInBlocksInlineThroughOuterLocals")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::DebugLuwuClassesInFunctions, true}};

    std::string remarks = compileWithRemarks(R"(
local Cat1
local Cat2
do
    class Cat
        function meow(self) return "meow1" end
    end
    Cat1 = Cat
end
do
    class Cat
        function meow(self) return "meow2" end
    end
    Cat2 = Cat
end
const one = Cat1()
local a = one:meow()
const two = Cat2()
local b = two:meow()
)");

    size_t first = remarks.find("inlining succeeded: Cat:meow");
    REQUIRE(first != std::string::npos);
    CHECK(remarks.find("inlining succeeded: Cat:meow", first + 1) != std::string::npos);
}

// The assignment above the class is reported once the class's local is known
TEST_CASE("AssigningToAClassAboveItInItsBlock")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::DebugLuwuClassesInFunctions, true}};

    for (const char* source : {
             "do\n    Dog = 1\n    class Dog end\nend",
             "local Dog = 2\ndo\n    Dog = 1\n    class Dog end\nend",
         })
    {
        CAPTURE(source);
        BytecodeBuilder bcb;
        CHECK_THROWS_AS(compileOrThrow(bcb, source), ParseErrors);
    }
}

/// A tag's local starts at the tag's statement unless code above the statement reads the tag. Only then is it set to nil first.
/// Calls below the statement inline either way, and calls above it stay calls.
TEST_CASE("TagsHoistOnlyWhenReadAbove")
{
    // Final bindings make some of these lines errors
    ScopedFastFlag noFinalBindings{FFlag::DebugLuwuFinalBindings, false};
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuTags, true},
        {FFlag::DebugLuwuClassesInFunctions, true},
    };

    CHECK_EQ("\n" + compileFunction("local x = 1\nlocal function f()\ntag Stop\nreturn Stop\nend", 0, 2), R"(
DECLARETAG R0 K0 [tag Stop]
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction("local function f()\nlocal seen = Stop\ntag Stop\nreturn Stop, seen\nend", 0, 2), R"(
LOADNIL R0
MOVE R1 R0
DECLARETAG R0 K0 [tag Stop]
RETURN R0 2
)");

    const char* source = R"(
trait One
    function id(self) return 1 end
end
local function f()
    local function above() return Stop:id() end
    tag Stop implements One
    return Stop:id(), above
end
)";
    BytecodeBuilder bcb;
    bcb.setDumpFlags(BytecodeBuilder::Dump_Code);
    CompileOptions options;
    options.optimizationLevel = 2;
    compileOrThrow(bcb, source, options);

    REQUIRE(bcb.getFunctionCount() >= 3);
    CHECK(bcb.dumpFunction(1).find("NAMECALL") != std::string::npos);
    CHECK(bcb.dumpFunction(2).find("NAMECALL") == std::string::npos);
}

/// The name of a class or tag is final in its whole block
TEST_CASE("AssigningAboveABlocksDeclarationIsAnError")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::DebugLuwuTags, true}, {FFlag::DebugLuwuClassesInFunctions, true}};

    for (const char* assignment : {"Foo = 1", "Foo += 1", "function Foo() end", "local function f() Foo = 1 end", "local function f() function Foo() end end"})
    {
        for (const char* declaration : {"tag Foo", "tag Foo(value: number)", "class Foo end"})
        {
            CAPTURE(assignment);
            CAPTURE(declaration);
            try
            {
                compileFunction((std::string("do\n") + assignment + "\n" + declaration + "\nend").c_str(), 0, 1);
                FAIL("Expected compile error");
            }
            catch (const Luau::ParseErrors& e)
            {
                REQUIRE_EQ(e.getErrors().size(), 1);
                CHECK_EQ(e.getErrors()[0].getLocation().begin.line, 1);
                CHECK_EQ(std::string(e.what()), "'Foo' is final and can't be reassigned (declared on line 3)");
            }
        }
    }
}

// Each call is inlined with the body of the declaration it names, found by a string only that body has
TEST_CASE("SameNamedDeclarationsInlineTheirOwnBodies")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuTags, true},
        {FFlag::DebugLuwuClassesInFunctions, true},
    };

    const char* source = R"(
const function first()
    class Cat
        function meow(self) return "class one" end
        static function kind() return "static one" end
    end
    tag Pip with
        function hi(self) return "tag one" end
    end
    const cat = Cat()
    return cat:meow(), Cat.kind(), Pip:hi()
end
const function second()
    class Cat
        function meow(self) return "class two" end
        static function kind() return "static two" end
    end
    tag Pip with
        function hi(self) return "tag two" end
    end
    const cat = Cat()
    return cat:meow(), Cat.kind(), Pip:hi()
end
return first, second
)";

    BytecodeBuilder bcb;
    bcb.setDumpFlags(BytecodeBuilder::Dump_Code);
    CompileOptions options;
    options.optimizationLevel = 2;
    compileOrThrow(bcb, source, options);

    size_t checked = 0;
    for (uint32_t id = 0; id < bcb.getFunctionCount(); ++id)
    {
        std::string code = bcb.dumpFunction(id);
        for (auto [name, other] : {std::pair("one", "two"), std::pair("two", "one")})
        {
            if (code.find(std::string("'class ") + name + "'") == std::string::npos || code.find("NEWCLASSMEMBER") == std::string::npos)
                continue;

            CAPTURE(code);
            ++checked;
            for (const char* kind : {"class", "static", "tag"})
            {
                CHECK(code.find(format("'%s %s'", kind, name)) != std::string::npos);
                CHECK(code.find(format("'%s %s'", kind, other)) == std::string::npos);
            }
            CHECK(code.find("NAMECALL") == std::string::npos);
        }
    }
    CHECK_EQ(checked, 2);
}

// Luwu Nested Declarations (rfcs/nested-declarations.md)
TEST_CASE("NestedClassesInlineThroughTheirPath")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::DebugLuwuNestedDeclarations, true}};

    std::string remarks = compileWithRemarks(R"(
class List
    class Node(value: number)
        function get(self) return self.value end
        static function make(n: number) return Node(n) end
    end
end
const node = List.Node(3)
local a = node:get()
local b = List.Node.make(5)
)");

    CHECK(remarks.find("inlining succeeded: List.Node:get") != std::string::npos);
    CHECK(remarks.find("inlining succeeded: List.Node.make") != std::string::npos);
}

struct RecursionLimitFixture
{
    void checkLimit(const std::string& code, const std::string& message)
    {
        if (findLimit)
        {
            for (int limit = 100; limit < reps; limit += 10)
            {
                ScopedFastInt flag{FInt::LuauRecursionLimit, limit};

                try
                {
                    Luau::compileOrThrow(bcb, code);
                }
                catch (std::exception& e)
                {
                    if (e.what() != message)
                    {
                        MESSAGE("Exception with wrong message at depth of ", limit);
                        break;
                    }
                }
                catch (...)
                {
                    MESSAGE("Limit at depth of ", limit);
                    break;
                }
            }
        }
        else
        {
            CHECK_THROWS_AS_MESSAGE(Luau::compileOrThrow(bcb, code), std::exception, message);
        }
    }

    // The test forcibly pushes the stack limit during compilation; in NoOpt, the stack consumption is much larger so we need to reduce the limit to
    // not overflow the C stack. When ASAN is enabled, stack consumption increases even more.
#if defined(LUAU_ENABLE_ASAN)
    ScopedFastInt flag{FInt::LuauRecursionLimit, 200};
#elif defined(_NOOPT) || defined(_DEBUG)
    ScopedFastInt flag{FInt::LuauRecursionLimit, 300};
#endif

    Luau::BytecodeBuilder bcb;
    int reps = 1500;

    // Use in a test to find what the current limit is (increase reps if it's higher than the default value)
    bool findLimit = false;
};

TEST_SUITE_BEGIN("Compiler");

TEST_CASE("BytecodeIsStable")
{
    // As noted in Bytecode.h, all enums used for bytecode storage and serialization are order-sensitive
    // Adding entries in the middle will typically pass the tests but break compatibility
    // This test codifies this by validating that in each enum, the last (or close-to-last) entry has a fixed encoding

    // This test will need to get occasionally revised to "move" the checked enum entries forward as we ship newer versions
    // When doing so, please add *new* checks for more recent bytecode versions and keep existing checks in place.

    // Bytecode ops (serialized & in-memory)
    CHECK(LOP_FASTCALL2K == 75); // bytecode v1
    CHECK(LOP_JUMPXEQKS == 80);  // bytecode v3

    // Bytecode fastcall ids (serialized & in-memory)
    // Note: these aren't strictly bound to specific bytecode versions, but must monotonically increase to keep backwards compat
    CHECK(LBF_VECTOR == 54);
    CHECK(LBF_TOSTRING == 63);
    CHECK(LBF_BUFFER_WRITEF64 == 77);
    CHECK(LBF_VECTOR_MAX == 88);

    // Bytecode capture type (serialized & in-memory)
    CHECK(LCT_UPVAL == 2); // bytecode v1

    // Bytecode constants (serialized)
    CHECK(LBC_CONSTANT_CLOSURE == 6); // bytecode v1

    // Bytecode type encoding (serialized & in-memory)
    // Note: these *can* change retroactively *if* type version is bumped, but probably shouldn't
    LUAU_ASSERT(LBC_TYPE_BUFFER == 9); // type version 1

    // Luwu bytecode versioning: the mluau-vendored Luau that preceded Luwu emitted these under legacy version numbers, so legacy
    // bytecode that is loaded today can contain them (see "Luwu bytecode version history" in Bytecode.h)
    CHECK(LBF_BUFFER_ISFROZEN == 133);
    CHECK(LBC_TYPE_SYMNONE == 11);

    // Luwu bytecode versioning: the header of Luwu bytecode
    CHECK(LWBC_MAGIC == 0xff);
    CHECK(LWBC_VERSION_WIP == 200);
}

TEST_CASE("CompileToBytecode")
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
    Luau::compileOrThrow(bcb, "return 5, 6.5");

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
LOADN R0 5
LOADK R1 K0 [6.5]
RETURN R0 2
)");

    CHECK_EQ("\n" + bcb.dumpEverything(), R"(
Function 0 (??):
LOADN R0 5
LOADK R1 K0 [6.5]
RETURN R0 2

)");
}

TEST_CASE("CompileError")
{
    std::string source = "local " + rep("a,", 300) + "a = ...";

    // fails to parse
    std::string bc1 = Luau::compile(source + " !#*$!#$^&!*#&$^*");

    // parses, but fails to compile (too many locals)
    std::string bc2 = Luau::compile(source);

    // 0 acts as a special marker for error bytecode
    CHECK_EQ(bc1[0], 0);
    CHECK_EQ(bc2[0], 0);
}

TEST_CASE("LocalsDirectReference")
{
    CHECK_EQ("\n" + compileFunction0("local a return a"), R"(
LOADNIL R0
RETURN R0 1
)");
}

TEST_CASE("BasicFunction")
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
    Luau::compileOrThrow(bcb, "local function foo(a, b) return b end");

    CHECK_EQ("\n" + bcb.dumpFunction(1), R"(
DUPCLOSURE R0 K0 ['foo']
RETURN R0 0
)");

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
RETURN R1 1
)");
}

TEST_CASE("BasicFunctionCall")
{

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
    Luau::compileOrThrow(bcb, "local function foo(a, b) return b end function test() return foo(2) end");

    CHECK_EQ("\n" + bcb.dumpFunction(1), R"(
GETUPVAL R0 0
LOADN R1 2
CALL R0 1 -1
RETURN R0 -1
)");
}

TEST_CASE("FunctionCallOptimization")
{
    // direct call into local
    CHECK_EQ("\n" + compileFunction0("local foo = math.foo()"), R"(
GETIMPORT R0 2 [math.foo]
CALL R0 0 1
RETURN R0 0
)");

    // direct call into temp
    CHECK_EQ("\n" + compileFunction0("local foo = math.foo(math.bar())"), R"(
GETIMPORT R0 2 [math.foo]
GETIMPORT R1 4 [math.bar]
CALL R1 0 -1
CALL R0 -1 1
RETURN R0 0
)");

    // can't directly call into local since foo might be used as arguments of caller
    CHECK_EQ("\n" + compileFunction0("local foo foo = math.foo(foo)"), R"(
LOADNIL R0
GETIMPORT R1 2 [math.foo]
MOVE R2 R0
CALL R1 1 1
MOVE R0 R1
RETURN R0 0
)");
}

TEST_CASE("ReflectionBytecode")
{
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local part = Instance.new('Part', workspace)
part.Size = Vector3.new(1, 2, 3)
return part.Size.Z * part:GetMass()
)"),
        R"(
GETIMPORT R0 2 [Instance.new]
LOADK R1 K3 ['Part']
GETIMPORT R2 5 [workspace]
CALL R0 2 1
GETIMPORT R1 7 [Vector3.new]
LOADN R2 1
LOADN R3 2
LOADN R4 3
CALL R1 3 1
SETTABLEKS R1 R0 K8 ['Size']
GETTABLEKS R2 R0 K8 ['Size']
GETTABLEKS R2 R2 K9 ['Z']
NAMECALL R3 R0 K10 ['GetMass']
CALL R3 1 1
MUL R1 R2 R3
RETURN R1 1
)"
    );
}

TEST_CASE("ImportCall")
{
    CHECK_EQ("\n" + compileFunction0("return math.max(1, 2)"), R"(
LOADN R1 1
FASTCALL2K 18 R1 K0 L0 [2]
LOADK R2 K0 [2]
GETIMPORT R0 3 [math.max]
CALL R0 2 -1
L0: RETURN R0 -1
)");
}

TEST_CASE("ImportCallRedirectLocal")
{
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local math = math
return math.max(1, 2)
)"),
        R"(
GETIMPORT R0 1 [math]
LOADN R2 1
FASTCALL2K 18 R2 K2 L0 [2]
LOADK R3 K2 [2]
GETTABLEKS R1 R0 K3 ['max']
CALL R1 2 -1
L0: RETURN R1 -1
)"
    );
}

TEST_CASE("ImportCallRedirectLocalPolyfill")
{
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local math = math or require("math-polyfill")
return math.max(1, 2)
)"),
        R"(
GETIMPORT R0 1 [math]
JUMPIF R0 L0
GETIMPORT R0 3 [require]
LOADK R1 K4 ['math-polyfill']
CALL R0 1 1
L0: LOADN R2 1
FASTCALL2K 18 R2 K5 L1 [2]
LOADK R3 K5 [2]
GETTABLEKS R1 R0 K6 ['max']
CALL R1 2 -1
L1: RETURN R1 -1
)"
    );
}

TEST_CASE("FakeImportCall")
{

    const char* source = "math = {} function math.max() return 0 end function test() return math.max(1, 2) end";

    CHECK_EQ("\n" + compileFunction(source, 1), R"(
GETGLOBAL R0 K0 ['math']
GETTABLEKS R0 R0 K1 ['max']
LOADN R1 1
LOADN R2 2
CALL R0 2 -1
RETURN R0 -1
)");
}

TEST_CASE("AssignmentLocal")
{
    CHECK_EQ("\n" + compileFunction0("local a a = 2"), R"(
LOADNIL R0
LOADN R0 2
RETURN R0 0
)");
}

TEST_CASE("AssignmentGlobal")
{
    CHECK_EQ("\n" + compileFunction0("a = 2"), R"(
LOADN R0 2
SETGLOBAL R0 K0 ['a']
RETURN R0 0
)");
}

TEST_CASE("AssignmentTable")
{
    const char* source = "local c = ... local a = {} a.b = 2 a.b = c";

    CHECK_EQ("\n" + compileFunction0(source), R"(
GETVARARGS R0 1
NEWTABLE R1 1 0
LOADN R2 2
SETTABLEKS R2 R1 K0 ['b']
SETTABLEKS R0 R1 K0 ['b']
RETURN R0 0
)");
}

TEST_CASE("ConcatChainOptimization")
{
    CHECK_EQ("\n" + compileFunction0("local a, b = ...; return a .. b"), R"(
GETVARARGS R0 2
MOVE R3 R0
MOVE R4 R1
CONCAT R2 R3 R4
RETURN R2 1
)");

    CHECK_EQ("\n" + compileFunction0("local a, b, c = ...; return a .. b .. c"), R"(
GETVARARGS R0 3
MOVE R4 R0
MOVE R5 R1
MOVE R6 R2
CONCAT R3 R4 R6
RETURN R3 1
)");

    CHECK_EQ("\n" + compileFunction0("local a, b, c = ...; return (a .. b) .. c"), R"(
GETVARARGS R0 3
MOVE R5 R0
MOVE R6 R1
CONCAT R4 R5 R6
MOVE R5 R2
CONCAT R3 R4 R5
RETURN R3 1
)");
}

TEST_CASE("ConcatTopRegisterUse")
{
    // a call that is an operand runs in the operand's register without extra moves
    CHECK_EQ("\n" + compileFunction0("local a, b = ...; return '{a=' .. tostring(a) .. ' b=' .. tostring(b) .. '}'"), R"(
GETVARARGS R0 2
LOADK R3 K0 ['{a=']
FASTCALL1 63 R0 L0
MOVE R5 R0
GETIMPORT R4 2 [tostring]
CALL R4 1 1
L0: LOADK R5 K3 [' b=']
FASTCALL1 63 R1 L1
MOVE R7 R1
GETIMPORT R6 2 [tostring]
CALL R6 1 1
L1: LOADK R7 K4 ['}']
CONCAT R2 R3 R7
RETURN R2 1
)");
}

TEST_CASE("RepeatLocals")
{
    CHECK_EQ("\n" + compileFunction0("repeat local a a = 5 until a - 4 < 0 or a - 4 >= 0"), R"(
L0: LOADNIL R0
LOADN R0 5
SUBK R1 R0 K0 [4]
LOADN R2 0
JUMPIFLT R1 R2 L1
SUBK R1 R0 K0 [4]
LOADN R2 0
JUMPIFLE R2 R1 L1
JUMPBACK L0
L1: RETURN R0 0
)");
}

TEST_CASE("ForBytecode")
{
    // basic for loop: variable directly refers to internal iteration index (R2)
    CHECK_EQ("\n" + compileFunction0("for i=1,5 do print(i) end"), R"(
LOADN R2 1
LOADN R0 5
LOADN R1 1
FORNPREP R0 L1
L0: GETIMPORT R3 1 [print]
MOVE R4 R2
CALL R3 1 0
FORNLOOP R0 L0
L1: RETURN R0 0
)");

    // when you assign the variable internally, we freak out and copy the variable so that you aren't changing the loop behavior
    CHECK_EQ("\n" + compileFunction0("for i=1,5 do i = 7 print(i) end"), R"(
LOADN R2 1
LOADN R0 5
LOADN R1 1
FORNPREP R0 L1
L0: MOVE R3 R2
LOADN R3 7
GETIMPORT R4 1 [print]
MOVE R5 R3
CALL R4 1 0
FORNLOOP R0 L0
L1: RETURN R0 0
)");

    // basic for-in loop, generic version
    CHECK_EQ("\n" + compileFunction0("for word in string.gmatch(\"Hello Lua user\", \"%a+\") do print(word) end"), R"(
GETIMPORT R0 2 [string.gmatch]
LOADK R1 K3 ['Hello Lua user']
LOADK R2 K4 ['%a+']
CALL R0 2 3
FORGPREP R0 L1
L0: GETIMPORT R5 6 [print]
MOVE R6 R3
CALL R5 1 0
L1: FORGLOOP R0 L0 1
RETURN R0 0
)");

    // basic for-in loop, using inext specialization
    CHECK_EQ("\n" + compileFunction0("for k,v in ipairs({}) do print(k,v) end"), R"(
GETIMPORT R0 1 [ipairs]
NEWTABLE R1 0 0
CALL R0 1 3
FORGPREP_INEXT R0 L1
L0: GETIMPORT R5 3 [print]
MOVE R6 R3
MOVE R7 R4
CALL R5 2 0
L1: FORGLOOP R0 L0 2 [inext]
RETURN R0 0
)");

    // basic for-in loop, using next specialization
    CHECK_EQ("\n" + compileFunction0("for k,v in pairs({}) do print(k,v) end"), R"(
GETIMPORT R0 1 [pairs]
NEWTABLE R1 0 0
CALL R0 1 3
FORGPREP_NEXT R0 L1
L0: GETIMPORT R5 3 [print]
MOVE R6 R3
MOVE R7 R4
CALL R5 2 0
L1: FORGLOOP R0 L0 2
RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("for k,v in next,{} do print(k,v) end"), R"(
GETIMPORT R0 1 [next]
NEWTABLE R1 0 0
LOADNIL R2
FORGPREP_NEXT R0 L1
L0: GETIMPORT R5 3 [print]
MOVE R6 R3
MOVE R7 R4
CALL R5 2 0
L1: FORGLOOP R0 L0 2
RETURN R0 0
)");
}

TEST_CASE("ForBytecodeBuiltin")
{

    // we generally recognize builtins like pairs/ipairs and emit special opcodes
    CHECK_EQ("\n" + compileFunction0("for k,v in ipairs({}) do end"), R"(
GETIMPORT R0 1 [ipairs]
NEWTABLE R1 0 0
CALL R0 1 3
FORGPREP_INEXT R0 L0
L0: FORGLOOP R0 L0 2 [inext]
RETURN R0 0
)");

    // ... even if they are using a local variable
    CHECK_EQ("\n" + compileFunction0("local ip = ipairs for k,v in ip({}) do end"), R"(
GETIMPORT R0 1 [ipairs]
MOVE R1 R0
NEWTABLE R2 0 0
CALL R1 1 3
FORGPREP_INEXT R1 L0
L0: FORGLOOP R1 L0 2 [inext]
RETURN R0 0
)");

    // ... even when it's an upvalue
    CHECK_EQ("\n" + compileFunction0("local ip = ipairs function foo() for k,v in ip({}) do end end"), R"(
GETUPVAL R0 0
NEWTABLE R1 0 0
CALL R0 1 3
FORGPREP_INEXT R0 L0
L0: FORGLOOP R0 L0 2 [inext]
RETURN R0 0
)");

    // but if it's reassigned then all bets are off
    CHECK_EQ("\n" + compileFunction0("local ip = ipairs ip = pairs for k,v in ip({}) do end"), R"(
GETIMPORT R0 1 [ipairs]
GETIMPORT R0 3 [pairs]
MOVE R1 R0
NEWTABLE R2 0 0
CALL R1 1 3
FORGPREP R1 L0
L0: FORGLOOP R1 L0 2
RETURN R0 0
)");

    // or if the global is hijacked
    CHECK_EQ("\n" + compileFunction0("ipairs = pairs for k,v in ipairs({}) do end"), R"(
GETIMPORT R0 1 [pairs]
SETGLOBAL R0 K2 ['ipairs']
GETGLOBAL R0 K2 ['ipairs']
NEWTABLE R1 0 0
CALL R0 1 3
FORGPREP R0 L0
L0: FORGLOOP R0 L0 2
RETURN R0 0
)");

    // or if we don't even know the global to begin with
    CHECK_EQ("\n" + compileFunction0("for k,v in unknown({}) do end"), R"(
GETIMPORT R0 1 [unknown]
NEWTABLE R1 0 0
CALL R0 1 3
FORGPREP R0 L0
L0: FORGLOOP R0 L0 2
RETURN R0 0
)");
}

TEST_CASE("TableLiterals")
{
    // empty table, note it's computed directly to target
    CHECK_EQ("\n" + compileFunction0("return {}"), R"(
NEWTABLE R0 0 0
RETURN R0 1
)");

    // we can't compute directly to target since that'd overwrite the local
    CHECK_EQ("\n" + compileFunction0("local a a = {a} return a"), R"(
LOADNIL R0
NEWTABLE R1 0 1
MOVE R2 R0
SETLIST R1 R2 1 [1]
MOVE R0 R1
RETURN R0 1
)");

    // short list
    CHECK_EQ("\n" + compileFunction0("return {1,2,3}"), R"(
NEWTABLE R0 0 3
LOADN R1 1
LOADN R2 2
LOADN R3 3
SETLIST R0 R1 3 [1]
RETURN R0 1
)");

    // long list, split into two chunks
    CHECK_EQ("\n" + compileFunction0("return {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17}"), R"(
NEWTABLE R0 0 17
LOADN R1 1
LOADN R2 2
LOADN R3 3
LOADN R4 4
LOADN R5 5
LOADN R6 6
LOADN R7 7
LOADN R8 8
LOADN R9 9
LOADN R10 10
LOADN R11 11
LOADN R12 12
LOADN R13 13
LOADN R14 14
LOADN R15 15
LOADN R16 16
SETLIST R0 R1 16 [1]
LOADN R1 17
SETLIST R0 R1 1 [17]
RETURN R0 1
)");

    // varargs; -1 indicates multret treatment; note that we don't allocate space for the ...
    CHECK_EQ("\n" + compileFunction0("return {...}"), R"(
NEWTABLE R0 0 0
GETVARARGS R1 -1
SETLIST R0 R1 -1 [1]
RETURN R0 1
)");

    // varargs with other elements; -1 indicates multret treatment; note that we don't allocate space for the ...
    CHECK_EQ("\n" + compileFunction0("return {1,2,3,...}"), R"(
NEWTABLE R0 0 3
LOADN R1 1
LOADN R2 2
LOADN R3 3
GETVARARGS R4 -1
SETLIST R0 R1 -1 [1]
RETURN R0 1
)");

    // basic literals; note that we use DUPTABLE instead of NEWTABLE
    CHECK_EQ("\n" + compileFunction0("return {a=1,b=2,c=3}"), R"(
DUPTABLE R0 6
RETURN R0 1
)");

    // literals+array
    CHECK_EQ("\n" + compileFunction0("return {a=1,b=2,3,4}"), R"(
NEWTABLE R0 2 2
LOADN R3 1
SETTABLEKS R3 R0 K0 ['a']
LOADN R3 2
SETTABLEKS R3 R0 K1 ['b']
LOADN R1 3
LOADN R2 4
SETLIST R0 R1 2 [1]
RETURN R0 1
)");

    // expression assignment
    CHECK_EQ("\n" + compileFunction0("a = 7 return {[a]=42}"), R"(
LOADN R0 7
SETGLOBAL R0 K0 ['a']
NEWTABLE R0 1 0
GETGLOBAL R1 K0 ['a']
LOADN R2 42
SETTABLE R2 R0 R1
RETURN R0 1
)");

    // table template caching; two DUPTABLES out of three use the same slot. Note that caching is order dependent
    CHECK_EQ("\n" + compileFunction0("return {a=1,b=2},{b=3,a=4},{a=5,b=6}"), R"(
DUPTABLE R0 4
DUPTABLE R1 7
DUPTABLE R2 10
RETURN R0 3
)");
}

TEST_CASE("TableLiteralsConstantPackFlag")
{
    // basic literals becomes a single duptable
    CHECK_EQ("\n" + compileFunction0("return {a=1,b=2,c=3}"), R"(
DUPTABLE R0 6
RETURN R0 1
)");

    // table template caching: now we have three unique duptables with constant values
    CHECK_EQ("\n" + compileFunction0("return {a=1,b=2},{b=3,a=4},{a=5,b=6}"), R"(
DUPTABLE R0 4
DUPTABLE R1 7
DUPTABLE R2 10
RETURN R0 3
)");
}

TEST_CASE("TableLiteralsNumberIndex")
{
    // tables with [x] compile to SETTABLEN if the index is short
    CHECK_EQ("\n" + compileFunction0("return {[2] = 2, [256] = 256, [0] = 0, [257] = 257}"), R"(
NEWTABLE R0 4 0
LOADN R1 2
SETTABLEN R1 R0 2
LOADN R1 256
SETTABLEN R1 R0 256
LOADN R1 0
LOADN R2 0
SETTABLE R2 R0 R1
LOADN R1 257
LOADN R2 257
SETTABLE R2 R0 R1
RETURN R0 1
)");

    // tables with [x] where x is sequential compile to correctly sized array + SETTABLEN
    CHECK_EQ("\n" + compileFunction0("return {[1] = 1, [2] = 2}"), R"(
NEWTABLE R0 0 2
LOADN R1 1
SETTABLEN R1 R0 1
LOADN R1 2
SETTABLEN R1 R0 2
RETURN R0 1
)");

    // when index chain starts with 0, or isn't sequential, we disable the optimization
    CHECK_EQ("\n" + compileFunction0("return {[0] = 0, [1] = 1, [2] = 2, [42] = 42}"), R"(
NEWTABLE R0 4 0
LOADN R1 0
LOADN R2 0
SETTABLE R2 R0 R1
LOADN R1 1
SETTABLEN R1 R0 1
LOADN R1 2
SETTABLEN R1 R0 2
LOADN R1 42
SETTABLEN R1 R0 42
RETURN R0 1
)");

    // we disable this optimization when the table has list elements for simplicity
    CHECK_EQ("\n" + compileFunction0("return {[1] = 1, [2] = 2, 3}"), R"(
NEWTABLE R0 2 1
LOADN R2 1
SETTABLEN R2 R0 1
LOADN R2 2
SETTABLEN R2 R0 2
LOADN R1 3
SETLIST R0 R1 1 [1]
RETURN R0 1
)");

    // we can also correctly predict the array length for mixed tables
    CHECK_EQ("\n" + compileFunction0("return {key = 1, value = 2, [1] = 42}"), R"(
NEWTABLE R0 2 1
LOADN R1 1
SETTABLEKS R1 R0 K0 ['key']
LOADN R1 2
SETTABLEKS R1 R0 K1 ['value']
LOADN R1 42
SETTABLEN R1 R0 1
RETURN R0 1
)");
}

TEST_CASE("DumpConstantsTables")
{
    CHECK_EQ(
        "\n" + compileFunction0Constants(R"(
return {a=1,b=2,c=3}, {only=42}, {first=10, second=20, third=30}
)"),
        R"(
K0: 'a'
K1: 1
K2: 'b'
K3: 2
K4: 'c'
K5: 3
K6: {['a'] = 1 #0, ['b'] = 2 #3, ['c'] = 3 #2} sizenode=4
K7: 'only'
K8: 42
K9: {['only'] = 42 #0} sizenode=1
K10: 'first'
K11: 10
K12: 'second'
K13: 20
K14: 'third'
K15: 30
K16: {['first'] = 10 #1, ['second'] = 20 #3, ['third'] = 30 #3 (conflict)} sizenode=4
DUPTABLE R0 6
DUPTABLE R1 9
DUPTABLE R2 16
RETURN R0 3
)"
    );
}

TEST_CASE("TableLiteralsIndexConstant")
{
    // validate that we use SETTTABLEKS for constant variable keys
    CHECK_EQ(
        "\n" + compileFunction0(R"(
        local a, b = "key", "value"
        return {[a] = 42, [b] = 0}
)"),
        R"(
NEWTABLE R0 2 0
LOADN R1 42
SETTABLEKS R1 R0 K0 ['key']
LOADN R1 0
SETTABLEKS R1 R0 K1 ['value']
RETURN R0 1
)"
    );

    // validate that we use SETTABLEN for constant variable keys *and* that we predict array size
    CHECK_EQ(
        "\n" + compileFunction0(R"(
        local a, b = 1, 2
        return {[a] = 42, [b] = 0}
)"),
        R"(
NEWTABLE R0 0 2
LOADN R1 42
SETTABLEN R1 R0 1
LOADN R1 0
SETTABLEN R1 R0 2
RETURN R0 1
)"
    );
}

TEST_CASE("TableSizePredictionBasic")
{
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local t = {}
t.a = 1
t.b = 1
t.c = 1
t.d = 1
t.e = 1
t.f = 1
t.g = 1
t.h = 1
t.i = 1
)"),
        R"(
NEWTABLE R0 16 0
LOADN R1 1
SETTABLEKS R1 R0 K0 ['a']
LOADN R1 1
SETTABLEKS R1 R0 K1 ['b']
LOADN R1 1
SETTABLEKS R1 R0 K2 ['c']
LOADN R1 1
SETTABLEKS R1 R0 K3 ['d']
LOADN R1 1
SETTABLEKS R1 R0 K4 ['e']
LOADN R1 1
SETTABLEKS R1 R0 K5 ['f']
LOADN R1 1
SETTABLEKS R1 R0 K6 ['g']
LOADN R1 1
SETTABLEKS R1 R0 K7 ['h']
LOADN R1 1
SETTABLEKS R1 R0 K8 ['i']
RETURN R0 0
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(
local t = {}
t.x = 1
t.x = 2
t.x = 3
t.x = 4
t.x = 5
t.x = 6
t.x = 7
t.x = 8
t.x = 9
)"),
        R"(
NEWTABLE R0 1 0
LOADN R1 1
SETTABLEKS R1 R0 K0 ['x']
LOADN R1 2
SETTABLEKS R1 R0 K0 ['x']
LOADN R1 3
SETTABLEKS R1 R0 K0 ['x']
LOADN R1 4
SETTABLEKS R1 R0 K0 ['x']
LOADN R1 5
SETTABLEKS R1 R0 K0 ['x']
LOADN R1 6
SETTABLEKS R1 R0 K0 ['x']
LOADN R1 7
SETTABLEKS R1 R0 K0 ['x']
LOADN R1 8
SETTABLEKS R1 R0 K0 ['x']
LOADN R1 9
SETTABLEKS R1 R0 K0 ['x']
RETURN R0 0
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(
local t = {}
t[1] = 1
t[2] = 1
t[3] = 1
t[4] = 1
t[5] = 1
t[6] = 1
t[7] = 1
t[8] = 1
t[9] = 1
t[10] = 1
)"),
        R"(
NEWTABLE R0 0 10
LOADN R1 1
SETTABLEN R1 R0 1
LOADN R1 1
SETTABLEN R1 R0 2
LOADN R1 1
SETTABLEN R1 R0 3
LOADN R1 1
SETTABLEN R1 R0 4
LOADN R1 1
SETTABLEN R1 R0 5
LOADN R1 1
SETTABLEN R1 R0 6
LOADN R1 1
SETTABLEN R1 R0 7
LOADN R1 1
SETTABLEN R1 R0 8
LOADN R1 1
SETTABLEN R1 R0 9
LOADN R1 1
SETTABLEN R1 R0 10
RETURN R0 0
)"
    );
}

TEST_CASE("TableSizePredictionObject")
{
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {}
t.field = 1
function t:getfield()
    return self.field
end
return t
)",
                   1
               ),
        R"(
NEWTABLE R0 2 0
LOADN R1 1
SETTABLEKS R1 R0 K0 ['field']
DUPCLOSURE R1 K1 ['getfield']
SETTABLEKS R1 R0 K2 ['getfield']
RETURN R0 1
)"
    );
}

TEST_CASE("TableSizePredictionSetMetatable")
{
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local t = setmetatable({}, nil)
t.field1 = 1
t.field2 = 2
return t
)"),
        R"(
NEWTABLE R1 2 0
FASTCALL2K 61 R1 K0 L0 [nil]
LOADK R2 K0 [nil]
GETIMPORT R0 2 [setmetatable]
CALL R0 2 1
L0: LOADN R1 1
SETTABLEKS R1 R0 K3 ['field1']
LOADN R1 2
SETTABLEKS R1 R0 K4 ['field2']
RETURN R0 1
)"
    );
}

TEST_CASE("TableSizePredictionLoop")
{
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local t = {}
for i=1,4 do
    t[i] = 0
end
return t
)"),
        R"(
NEWTABLE R0 0 4
LOADN R3 1
LOADN R1 4
LOADN R2 1
FORNPREP R1 L1
L0: LOADN R4 0
SETTABLE R4 R0 R3
FORNLOOP R1 L0
L1: RETURN R0 1
)"
    );
}

TEST_CASE("ReflectionEnums")
{
    CHECK_EQ("\n" + compileFunction0("return Enum.EasingStyle.Linear"), R"(
GETIMPORT R0 3 [Enum.EasingStyle.Linear]
RETURN R0 1
)");
}

TEST_CASE("CaptureSelf")
{

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
    Luau::compileOrThrow(bcb, R"(
local MaterialsListClass = {}

function MaterialsListClass:_MakeToolTip(guiElement, text)
    local function updateTooltipPosition()
        self._tweakingTooltipFrame = 5
    end

    updateTooltipPosition()
end

return MaterialsListClass
)");

    CHECK_EQ("\n" + bcb.dumpFunction(1), R"(
NEWCLOSURE R3 P0
CAPTURE VAL R0
MOVE R4 R3
CALL R4 0 0
RETURN R0 0
)");

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
GETUPVAL R0 0
LOADN R1 5
SETTABLEKS R1 R0 K0 ['_tweakingTooltipFrame']
RETURN R0 0
)");
}

TEST_CASE("ConditionalBasic")
{
    CHECK_EQ("\n" + compileFunction0("local a = ... if a then return 5 end"), R"(
GETVARARGS R0 1
JUMPIFNOT R0 L0
LOADN R1 5
RETURN R1 1
L0: RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a = ... if not a then return 5 end"), R"(
GETVARARGS R0 1
JUMPIF R0 L0
LOADN R1 5
RETURN R1 1
L0: RETURN R0 0
)");
}

LUAU_FASTFLAG(LuwuComparisonChaining)

TEST_CASE("ComparisonChaining")
{
    ScopedFastFlag sff{FFlag::LuwuComparisonChaining, true};

    // As a condition, every comparison jumps past the body when it's false
    CHECK_EQ("\n" + compileFunction0("local a, v, b = ... if a <= v <= b then return 5 end"), R"(
GETVARARGS R0 3
JUMPIFNOTLE R0 R1 L0
JUMPIFNOTLE R1 R2 L0
LOADN R3 5
RETURN R3 1
L0: RETURN R0 0
)");

    // `>` and `>=` swap their operands, as they do outside a chain
    CHECK_EQ("\n" + compileFunction0("local a, v, b = ... if a > v >= b then return 5 end"), R"(
GETVARARGS R0 3
JUMPIFNOTLT R1 R0 L0
JUMPIFNOTLE R2 R1 L0
LOADN R3 5
RETURN R3 1
L0: RETURN R0 0
)");

    // As a value
    CHECK_EQ("\n" + compileFunction0("local a, v, b = ... return a < v < b"), R"(
GETVARARGS R0 3
JUMPIFNOTLT R0 R1 L0
JUMPIFNOTLT R1 R2 L0
LOADB R3 1 +1
L0: LOADB R3 0
L1: RETURN R3 1
)");

    // A local in the middle is copied when the operand after it could change it
    CHECK_EQ("\n" + compileFunction0("local a, v, t = ... return a < v < t.y"), R"(
GETVARARGS R0 3
MOVE R4 R1
JUMPIFNOTLT R0 R4 L0
GETTABLEKS R5 R2 K0 ['y']
JUMPIFNOTLT R4 R5 L0
LOADB R3 1 +1
L0: LOADB R3 0
L1: RETURN R3 1
)");

    // Constant chains fold
    CHECK_EQ("\n" + compileFunction0("return 1 < 2 <= 3, 3 > 2 > 2"), R"(
LOADB R0 1
LOADB R1 0
RETURN R0 2
)");
}

TEST_CASE("ConditionalCompare")
{
    CHECK_EQ("\n" + compileFunction0("local a, b = ... if a < b then return 5 end"), R"(
GETVARARGS R0 2
JUMPIFNOTLT R0 R1 L0
LOADN R2 5
RETURN R2 1
L0: RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a, b = ... if a <= b then return 5 end"), R"(
GETVARARGS R0 2
JUMPIFNOTLE R0 R1 L0
LOADN R2 5
RETURN R2 1
L0: RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a, b = ... if a > b then return 5 end"), R"(
GETVARARGS R0 2
JUMPIFNOTLT R1 R0 L0
LOADN R2 5
RETURN R2 1
L0: RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a, b = ... if a >= b then return 5 end"), R"(
GETVARARGS R0 2
JUMPIFNOTLE R1 R0 L0
LOADN R2 5
RETURN R2 1
L0: RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a, b = ... if a == b then return 5 end"), R"(
GETVARARGS R0 2
JUMPIFNOTEQ R0 R1 L0
LOADN R2 5
RETURN R2 1
L0: RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a, b = ... if a ~= b then return 5 end"), R"(
GETVARARGS R0 2
JUMPIFEQ R0 R1 L0
LOADN R2 5
RETURN R2 1
L0: RETURN R0 0
)");
}

TEST_CASE("ConditionalNot")
{
    CHECK_EQ("\n" + compileFunction0("local a, b = ... if not (not (a < b)) then return 5 end"), R"(
GETVARARGS R0 2
JUMPIFNOTLT R0 R1 L0
LOADN R2 5
RETURN R2 1
L0: RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a, b = ... if not (not (not (a < b))) then return 5 end"), R"(
GETVARARGS R0 2
JUMPIFLT R0 R1 L0
LOADN R2 5
RETURN R2 1
L0: RETURN R0 0
)");
}

TEST_CASE("ConditionalAndOr")
{
    CHECK_EQ("\n" + compileFunction0("local a, b, c = ... if a < b and b < c then return 5 end"), R"(
GETVARARGS R0 3
JUMPIFNOTLT R0 R1 L0
JUMPIFNOTLT R1 R2 L0
LOADN R3 5
RETURN R3 1
L0: RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a, b, c = ... if a < b or b < c then return 5 end"), R"(
GETVARARGS R0 3
JUMPIFLT R0 R1 L0
JUMPIFNOTLT R1 R2 L1
L0: LOADN R3 5
RETURN R3 1
L1: RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a,b,c,d = ... if (a or b) and not (c and d) then return 5 end"), R"(
GETVARARGS R0 4
JUMPIF R0 L0
JUMPIFNOT R1 L2
L0: JUMPIFNOT R2 L1
JUMPIF R3 L2
L1: LOADN R4 5
RETURN R4 1
L2: RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a,b,c = ... if a or not b or c then return 5 end"), R"(
GETVARARGS R0 3
JUMPIF R0 L0
JUMPIFNOT R1 L0
JUMPIFNOT R2 L1
L0: LOADN R3 5
RETURN R3 1
L1: RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a,b,c = ... if a and not b and c then return 5 end"), R"(
GETVARARGS R0 3
JUMPIFNOT R0 L0
JUMPIF R1 L0
JUMPIFNOT R2 L0
LOADN R3 5
RETURN R3 1
L0: RETURN R0 0
)");
}

TEST_CASE("AndOr")
{
    // codegen for constant, local, global for and
    CHECK_EQ("\n" + compileFunction0("local a = 1 a = a and 2 return a"), R"(
LOADN R0 1
ANDK R0 R0 K0 [2]
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("local a = 1 local b = ... a = a and b return a"), R"(
LOADN R0 1
GETVARARGS R1 1
AND R0 R0 R1
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("local a = 1 b = 2 a = a and b return a"), R"(
LOADN R0 1
LOADN R1 2
SETGLOBAL R1 K0 ['b']
MOVE R1 R0
JUMPIFNOT R1 L0
GETGLOBAL R1 K0 ['b']
L0: MOVE R0 R1
RETURN R0 1
)");

    // codegen for constant, local, global for or
    CHECK_EQ("\n" + compileFunction0("local a = 1 a = a or 2 return a"), R"(
LOADN R0 1
ORK R0 R0 K0 [2]
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("local a = 1 local b = ... a = a or b return a"), R"(
LOADN R0 1
GETVARARGS R1 1
OR R0 R0 R1
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("local a = 1 b = 2 a = a or b return a"), R"(
LOADN R0 1
LOADN R1 2
SETGLOBAL R1 K0 ['b']
MOVE R1 R0
JUMPIF R1 L0
GETGLOBAL R1 K0 ['b']
L0: MOVE R0 R1
RETURN R0 1
)");

    // codegen without a temp variable for and/or when we know we can assign directly into the target register
    // note: `a = a` assignment is to disable constant folding for testing purposes
    CHECK_EQ("\n" + compileFunction0("local a = 1 a = a b = 2 local c = a and b return c"), R"(
LOADN R0 1
LOADN R1 2
SETGLOBAL R1 K0 ['b']
MOVE R1 R0
JUMPIFNOT R1 L0
GETGLOBAL R1 K0 ['b']
L0: RETURN R1 1
)");

    CHECK_EQ("\n" + compileFunction0("local a = 1 a = a b = 2 local c = a or b return c"), R"(
LOADN R0 1
LOADN R1 2
SETGLOBAL R1 K0 ['b']
MOVE R1 R0
JUMPIF R1 L0
GETGLOBAL R1 K0 ['b']
L0: RETURN R1 1
)");
}

TEST_CASE("AndOrFoldLeft")
{
    // constant folding and/or expression is possible even if just the left hand is constant
    CHECK_EQ("\n" + compileFunction0("local a = false return a and b"), R"(
LOADB R0 0
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("local a = true return a or b"), R"(
LOADB R0 1
RETURN R0 1
)");

    // if right hand side is constant we can't constant fold the entire expression
    CHECK_EQ("\n" + compileFunction0("local a = false return b and a"), R"(
GETIMPORT R1 2 [b]
ANDK R0 R1 K0 [false]
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("local a = true return b or a"), R"(
GETIMPORT R1 2 [b]
ORK R0 R1 K0 [true]
RETURN R0 1
)");
}

TEST_CASE("AndOrChainCodegen")
{
    const char* source = R"(
    return
        (1 - verticalGradientTurbulence < waterLevel + 0.015 and Enum.Material.Sand)
        or (sandbank>0 and sandbank<1 and Enum.Material.Sand)--this for canyonbase sandbanks
        or Enum.Material.Sandstone
    )";

    CHECK_EQ("\n" + compileFunction0(source), R"(
GETIMPORT R2 2 [verticalGradientTurbulence]
SUBRK R1 K0 [1] R2
GETIMPORT R3 5 [waterLevel]
ADDK R2 R3 K3 [0.014999999999999999]
JUMPIFNOTLT R1 R2 L0
GETIMPORT R0 9 [Enum.Material.Sand]
JUMPIF R0 L2
L0: GETIMPORT R1 11 [sandbank]
LOADN R2 0
JUMPIFNOTLT R2 R1 L1
GETIMPORT R1 11 [sandbank]
LOADN R2 1
JUMPIFNOTLT R1 R2 L1
GETIMPORT R0 9 [Enum.Material.Sand]
JUMPIF R0 L2
L1: GETIMPORT R0 13 [Enum.Material.Sandstone]
L2: RETURN R0 1
)");
}

TEST_CASE("LoopWhenChains")
{
    ScopedFastFlag luwuIfLocal{FFlag::LuwuIfLocal, true};

    // `while local` compiles exactly like the `while true` loop it replaces
    std::string whileLocal = compileFunction0(R"(
while local x = r() when x > 1 do
    print(x)
end
)");
    std::string handWritten = compileFunction0(R"(
while true do
    local x = r()
    if not x then break end
    if not (x > 1) then break end
    print(x)
end
)");
    CHECK_EQ(whileLocal, handWritten);
    CHECK_EQ("\n" + whileLocal, R"(
L0: GETIMPORT R0 1 [r]
CALL R0 0 1
JUMPIFNOT R0 L1
LOADN R1 1
JUMPIFNOTLT R1 R0 L1
GETIMPORT R1 3 [print]
MOVE R2 R0
CALL R1 1 0
JUMPBACK L0
L1: RETURN R0 0
)");

    // a written binding captured by a later clause is closed on the way out of the loop, and at the end of every pass
    CHECK_EQ("\n" + compileFunction(R"(
while local x = r() when g(function() x = nil end) do
end
)", 1), R"(
L0: GETIMPORT R0 1 [r]
CALL R0 0 1
JUMPIFNOT R0 L1
GETIMPORT R1 3 [g]
NEWCLOSURE R2 P0
CAPTURE REF R0
CALL R1 1 1
JUMPIFNOT R1 L1
CLOSEUPVALS R0
JUMPBACK L0
L1: CLOSEUPVALS R0
RETURN R0 0
)");

    // `for ... when` is the loop with an `if` around its body
    CHECK_EQ(compileFunction0("for _, v in xs when v > 1 do print(v) end"), compileFunction0("for _, v in xs do if v > 1 then print(v) end end"));
}

TEST_CASE("OrLeaveStatement")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    // `x or return v` compiles as the `if not x then return v end` it replaces, shortcuts included
    CHECK_EQ(compileFunction0("local x = ... x or return 1 return x"), compileFunction0("local x = ... if not x then return 1 end return x"));
    CHECK_EQ(
        compileFunction0("for _, v in t do v ~= 0 or break print(v) end"),
        compileFunction0("for _, v in t do if not (v ~= 0) then break end print(v) end")
    );
    CHECK_EQ(
        compileFunction0("for _, v in t do v or continue print(v) end"),
        compileFunction0("for _, v in t do if not v then continue end print(v) end")
    );

    // `x and break` is `if x then break end`, and a leave statement on the right becomes the `if` body
    CHECK_EQ(
        compileFunction0("for _, v in t do v.done and break print(v) end"),
        compileFunction0("for _, v in t do if v.done then break end print(v) end")
    );
    CHECK_EQ(
        compileFunction0("for _, v in t do v.a or v.b and continue print(v) end"),
        compileFunction0("for _, v in t do if not v.a then if v.b then continue end end print(v) end")
    );
}

TEST_CASE("LeaveGuards")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    // `return 1 if not x` compiles as the `if not x then return 1 end` it means, shortcuts included
    CHECK_EQ(compileFunction0("local x = ... return 1 if not x return x"), compileFunction0("local x = ... if not x then return 1 end return x"));
    CHECK_EQ(compileFunction0("local x = ... return if not x return x"), compileFunction0("local x = ... if not x then return end return x"));
    CHECK_EQ(
        compileFunction0("for _, v in t do break if v == 0 print(v) end"),
        compileFunction0("for _, v in t do if v == 0 then break end print(v) end")
    );
    CHECK_EQ(
        compileFunction0("for _, v in t do continue if not v print(v) end"),
        compileFunction0("for _, v in t do if not v then continue end print(v) end")
    );
    CHECK_EQ(
        compileFunction0("local x = ... local y = do give 1 if x; give 2; return y"),
        compileFunction0("local x = ... local y = do if x then give 1 end give 2; return y")
    );

    // `return if c then a else b` still returns an if-else expression
    CHECK_EQ(compileFunction0("local x = ... return if x then 1 else 2"), compileFunction0("local x = ... return (if x then 1 else 2)"));
}

TEST_CASE("IfLocal")
{
    ScopedFastFlag luwuIfLocal{FFlag::LuwuIfLocal, true};

    // one register and one JUMPIFNOT per binding; a plain clause is an ordinary condition
    CHECK_EQ("\n" + compileFunction0(R"(
if local a = f() when a > 1 when local b = g(a) then
    h(a, b)
end
)"), R"(
GETIMPORT R0 1 [f]
CALL R0 0 1
JUMPIFNOT R0 L0
LOADN R1 1
JUMPIFNOTLT R1 R0 L0
GETIMPORT R1 3 [g]
MOVE R2 R0
CALL R1 1 1
JUMPIFNOT R1 L0
GETIMPORT R2 5 [h]
MOVE R3 R0
MOVE R4 R1
CALL R2 2 0
L0: RETURN R0 0
)");

    // the expression form
    CHECK_EQ("\n" + compileFunction0("return if local a = f() then a else 0"), R"(
GETIMPORT R1 1 [f]
CALL R1 0 1
JUMPIFNOT R1 L0
MOVE R0 R1
RETURN R0 1
L0: LOADN R0 0
RETURN R0 1
)");

    // a constant first clause doesn't decide the chain
    CHECK_EQ("\n" + compileFunction0("return if local a = 1 when f() then a else 0"), R"(
LOADN R1 1
JUMPIFNOT R1 L0
GETIMPORT R2 1 [f]
CALL R2 0 1
JUMPIFNOT R2 L0
LOADN R0 1
RETURN R0 1
L0: LOADN R0 0
RETURN R0 1
)");

    // a later clause captured an earlier binding that is written: the else path closes it too
    CHECK_EQ("\n" + compileFunction(R"(
if local a = f() when g(function() a = nil end) then
    h(a)
else
    h()
end
)", 1), R"(
GETIMPORT R0 1 [f]
CALL R0 0 1
JUMPIFNOT R0 L0
GETIMPORT R1 3 [g]
NEWCLOSURE R2 P0
CAPTURE REF R0
CALL R1 1 1
JUMPIFNOT R1 L0
GETIMPORT R1 5 [h]
MOVE R2 R0
CALL R1 1 0
CLOSEUPVALS R0
RETURN R0 0
L0: CLOSEUPVALS R0
GETIMPORT R0 5 [h]
CALL R0 0 0
RETURN R0 0
)");

    // with no else branch, the branch falls into the else path's CLOSEUPVALS instead of closing on its own
    CHECK_EQ("\n" + compileFunction(R"(
if local a = f() when g(function() a = nil end) then
    h(a)
end
)", 1), R"(
GETIMPORT R0 1 [f]
CALL R0 0 1
JUMPIFNOT R0 L0
GETIMPORT R1 3 [g]
NEWCLOSURE R2 P0
CAPTURE REF R0
CALL R1 1 1
JUMPIFNOT R1 L0
GETIMPORT R1 5 [h]
MOVE R2 R0
CALL R1 1 0
L0: CLOSEUPVALS R0
RETURN R0 0
)");
}

// Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md)
TEST_CASE("PushPop")
{
    ScopedFastFlag poperators{FFlag::DebugLuwuPoperators, true};

    // values go to consecutive registers after the container; a call or `...` last pushes everything up to the top
    CHECK_EQ("\n" + compileFunction0(R"(
local t = {}
t <+ 1, nil
t <+ f()
t <+ 1, ...
local x = <-t
local y = <-t.items
g(x, y)
)"), R"(
NEWTABLE R0 0 0
LOADN R1 1
LOADNIL R2
PUSH R0 R1 2
GETIMPORT R1 1 [f]
CALL R1 0 -1
PUSH R0 R1 -1
LOADN R1 1
GETVARARGS R2 -1
PUSH R0 R1 -1
POP R1 R0
GETTABLEKS R3 R0 K2 ['items']
POP R2 R3
GETIMPORT R3 4 [g]
MOVE R4 R1
MOVE R5 R2
CALL R3 2 0
RETURN R0 0
)");

    // one value is pushed from the register it's already in
    CHECK_EQ("\n" + compileFunction0(R"(
local t = {}
local x = 1
t <+ x
)"), R"(
NEWTABLE R0 0 0
LOADN R1 1
PUSH R0 R1 1
RETURN R0 0
)");
}

TEST_CASE("TableComprehension")
{
    ScopedFastFlag comprehensions{FFlag::LuwuTableComprehensions, true};

    // sized from the source before the loop, appended through a count register, trimmed after
    CHECK_EQ("\n" + compileFunction0(R"(
local t = { for _, v in src give v * 2 }
g(t)
)"), R"(
NEWTABLE R0 0 0
LOADN R1 0
GETIMPORT R2 1 [src]
LOADNIL R3
LOADNIL R4
PRESIZETABLE R0 R2 ITER_ARRAY
FORGPREP R2 L1
L0: MULK R7 R6 K2 [2]
APPENDTABLE R0 R7 R1
L1: FORGLOOP R2 L0 2
PRESIZETABLE R0 R1 TRIM
GETIMPORT R1 4 [g]
MOVE R2 R0
CALL R1 1 0
RETURN R0 0
)");

    // a constant range is sized by NEWTABLE, a variable one at runtime
    CHECK_EQ("\n" + compileFunction0(R"(
local r = { for i = 1, 3 give i }
local s = { for i = 1, n give i }
g(r, s)
)"), R"(
NEWTABLE R0 0 3
LOADN R1 0
LOADN R4 1
LOADN R2 3
LOADN R3 1
FORNPREP R2 L1
L0: APPENDTABLE R0 R4 R1
FORNLOOP R2 L0
L1: PRESIZETABLE R0 R1 TRIM
NEWTABLE R1 0 0
LOADN R2 0
LOADN R5 1
GETIMPORT R3 1 [n]
LOADN R4 1
PRESIZETABLE R1 R3 RANGE_ARRAY
FORNPREP R3 L3
L2: APPENDTABLE R1 R5 R2
FORNLOOP R3 L2
L3: PRESIZETABLE R1 R2 TRIM
GETIMPORT R2 3 [g]
MOVE R3 R0
MOVE R4 R1
CALL R2 2 0
RETURN R0 0
)");

    // a map sizes its hash part, skips nil values, and a `when` jumps to the next iteration
    CHECK_EQ("\n" + compileFunction0(R"(
local m = { for k, v in src when v give [k] = v }
g(m)
)"), R"(
NEWTABLE R0 0 0
GETIMPORT R1 1 [src]
LOADNIL R2
LOADNIL R3
PRESIZETABLE R0 R1 ITER_HASH
FORGPREP R1 L1
L0: JUMPIFNOT R5 L1
JUMPXEQKNIL R5 L1
SETTABLE R5 R0 R4
L1: FORGLOOP R1 L0 2
GETIMPORT R1 3 [g]
MOVE R2 R0
CALL R1 1 0
RETURN R0 0
)");

    // assigning to a local the comprehension reads builds in a temporary first; flattening doesn't presize
    CHECK_EQ("\n" + compileFunction0(R"(
local t = src
t = { for _, row in t for _, c in row give c }
g(t)
)"), R"(
GETIMPORT R0 1 [src]
NEWTABLE R1 0 0
LOADN R2 0
MOVE R3 R0
LOADNIL R4
LOADNIL R5
FORGPREP R3 L3
L0: MOVE R8 R7
LOADNIL R9
LOADNIL R10
FORGPREP R8 L2
L1: APPENDTABLE R1 R12 R2
L2: FORGLOOP R8 L1 2
L3: FORGLOOP R3 L0 2
MOVE R0 R1
GETIMPORT R1 3 [g]
MOVE R2 R0
CALL R1 1 0
RETURN R0 0
)");
}

TEST_CASE("TableComprehensionLengthCountsWithoutATable")
{
    ScopedFastFlag comprehensions{FFlag::LuwuTableComprehensions, true};

    // `#{ for ... }` is the counting loop: no NEWTABLE, and a constant item just counts
    CHECK_EQ("\n" + compileFunction0(R"(
local n = #{ for _, v in xs when v > 1 give true }
g(n)
)"), R"(
LOADN R1 0
GETIMPORT R2 1 [xs]
LOADNIL R3
LOADNIL R4
FORGPREP R2 L1
L0: LOADN R7 1
JUMPIFNOTLT R7 R6 L1
ADDK R1 R1 K2 [1]
L1: FORGLOOP R2 L0 2
MOVE R0 R1
GETIMPORT R1 4 [g]
MOVE R2 R0
CALL R1 1 0
RETURN R0 0
)");
}

TEST_CASE("TableComprehensionFoldsToALiteral")
{
    ScopedFastFlag comprehensions{FFlag::LuwuTableComprehensions, true};

    // at O2 a constant range whose item and `when` fold to constants is the literal it builds: no loop, no appends
    CHECK_EQ("\n" + compileFunction(R"(
local a = { for i = 1, 5 give i * 2 }
local b = { for i = 1, 6 when i % 2 == 0 give i }
g(a, b)
)", 0, 2), R"(
NEWTABLE R0 0 5
LOADN R1 2
LOADN R2 4
LOADN R3 6
LOADN R4 8
LOADN R5 10
SETLIST R0 R1 5 [1]
NEWTABLE R1 0 3
LOADN R2 2
LOADN R3 4
LOADN R4 6
SETLIST R1 R2 3 [1]
GETIMPORT R2 1 [g]
MOVE R3 R0
MOVE R4 R1
CALL R2 2 0
RETURN R0 0
)");
}

TEST_CASE("TableComprehensionBindingAfterFailedFold")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuTableComprehensions, true},
        {FFlag::DebugLuwuMatchExpressions, true},
    };

    // at O2 the comprehension first tries to fold with `r` constant, which makes `m` constant; the table item can't fold,
    // so the loop compiles with `m` in a register like any other local
    std::string code = compileFunction(R"(
local t = { for r = 1, 2 give { x = (match const m = r case is 1 then r else 1) } }
return t
)", 0, 2);

    CHECK(code.find("GETUPVAL") == std::string::npos);
    CHECK(code.find("JUMPXEQKN") != std::string::npos);
}

TEST_CASE("TableComprehensionCapturedLocalAfterFailedFold")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuTableComprehensions, true},
        {FFlag::LuwuDoExpr, true},
    };

    // the failed fold marks `m` constant too; the closure captures it from a register, not an upvalue the chunk lacks
    std::string code = compileFunction(R"(
local t = { for r = 1, 2 give { x = (do local m = r; local function h() return m end give h()) } }
return t
)", 1, 2);

    CHECK(code.find("CAPTURE UPVAL") == std::string::npos);
    CHECK(code.find("GETUPVAL") == std::string::npos);
}

TEST_CASE("MatchCatchAllArmHasNoTest")
{
    ScopedFastFlag matchExpressions{FFlag::DebugLuwuMatchExpressions, true};

    // `case n` matches every value: it binds and gives without a test, so no path leaves the match with its result unset
    CHECK_EQ("\n" + compileFunction(R"(
local function f(i)
    return (match i case is 99 then 0 case n then n + 1)
end
)", 0, 0), R"(
LOADK R2 K0 [99]
JUMPIFNOTEQ R0 R2 L0
LOADK R1 K1 [0]
JUMP L1
L0: MOVE R2 R0
LOADK R3 K2 [1]
ADD R1 R2 R3
JUMP L1
L1: RETURN R1 1
)");
}

TEST_CASE("DoExpression")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    // each give compiles into the target and jumps to the end; the block's own locals are registers above it
    CHECK_EQ("\n" + compileFunction0(R"(
local x = do
    local a = f()
    if a then
        give a
    end
    give 2
g(x)
)"), R"(
GETIMPORT R1 1 [f]
CALL R1 0 1
JUMPIFNOT R1 L0
MOVE R0 R1
JUMP L1
L0: LOADN R0 2
L1: GETIMPORT R1 3 [g]
MOVE R2 R0
CALL R1 1 0
RETURN R0 0
)");

    // a give out of a loop closes the captured locals first
    CHECK_EQ("\n" + compileFunction(R"(
local x = do
    for i = 1, 3 do
        local c = i
        h(function() c = nil end)
        if c then
            give c
        end
    end
    give 0
g(x)
)", 1), R"(
LOADN R3 1
LOADN R1 3
LOADN R2 1
FORNPREP R1 L2
L0: MOVE R4 R3
GETIMPORT R5 1 [h]
NEWCLOSURE R6 P0
CAPTURE REF R4
CALL R5 1 0
JUMPIFNOT R4 L1
MOVE R0 R4
CLOSEUPVALS R4
JUMP L3
L1: CLOSEUPVALS R4
FORNLOOP R1 L0
L2: LOADN R0 0
L3: GETIMPORT R1 3 [g]
MOVE R2 R0
CALL R1 1 0
RETURN R0 0
)");

    // a break in a while condition jumps out of the enclosing loop, not the while
    CHECK_EQ("\n" + compileFunction0(R"(
for i = 1, 2 do
    while do if f() then break end give g() do
        h()
    end
end
)"), R"(
LOADN R2 1
LOADN R0 2
LOADN R1 1
FORNPREP R0 L2
L0: GETIMPORT R4 1 [f]
CALL R4 0 1
JUMPIF R4 L2
GETIMPORT R3 3 [g]
CALL R3 0 1
JUMPIFNOT R3 L1
GETIMPORT R3 5 [h]
CALL R3 0 0
JUMPBACK L0
L1: FORNLOOP R0 L0
L2: RETURN R0 0
)");
}

// A do expression isn't a function that gets inlined: its block always compiles in place, at every optimization level,
// whatever its size, nesting or the register pressure around it. Nothing here may create a closure or a call.
TEST_CASE("DoExpressionAlwaysCompilesInPlace")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    auto compileAll = [](const std::string& source, int optimizationLevel)
    {
        Luau::BytecodeBuilder bcb;
        bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
        Luau::CompileOptions options;
        options.optimizationLevel = optimizationLevel;
        Luau::compileOrThrow(bcb, source, options);
        return bcb.dumpEverything();
    };

    // far past any inlining cost threshold
    std::string big = "local s = 0\nlocal x = do\n";
    for (int i = 0; i < 300; ++i)
        big += "    s += " + std::to_string(i) + "\n";
    big += "    give s\nreturn x\n";

    // nested deeper than inlining's depth limit
    std::string nested = "1";
    for (int i = 0; i < 40; ++i)
        nested = "do local v = " + nested + " give v + 1";
    nested = "return " + nested + "\n";

    // with more registers live than inlining allows (it refuses above 128)
    std::string pressure = "local t = {}\n";
    for (int i = 0; i < 150; ++i)
        pressure += "local r" + std::to_string(i) + " = t[" + std::to_string(i + 1) + "]\n";
    pressure += "return do local a = r0 give a + r149\n";

    for (const std::string& source : {big, nested, pressure})
    {
        for (int level = 0; level <= 2; ++level)
        {
            INFO(level);
            std::string dump = compileAll(source, level);
            CHECK(dump.find("Function 1") == std::string::npos);
            CHECK(dump.find("CLOSURE") == std::string::npos);
            CHECK(dump.find("CALL") == std::string::npos);
        }
    }
}

TEST_CASE("IfElseExpression")
{
    // codegen for a true constant condition
    CHECK_EQ("\n" + compileFunction0("return if true then 10 else 20"), R"(
LOADN R0 10
RETURN R0 1
)");

    // codegen for a false constant condition
    CHECK_EQ("\n" + compileFunction0("return if false then 10 else 20"), R"(
LOADN R0 20
RETURN R0 1
)");

    // codegen for a true constant condition with non-constant expressions
    CHECK_EQ("\n" + compileFunction0("return if true then {} else error()"), R"(
NEWTABLE R0 0 0
RETURN R0 1
)");

    // codegen for a false constant condition with non-constant expressions
    CHECK_EQ("\n" + compileFunction0("return if false then error() else {}"), R"(
NEWTABLE R0 0 0
RETURN R0 1
)");

    // codegen for a false (in this case 'nil') constant condition
    CHECK_EQ("\n" + compileFunction0("return if nil then 10 else 20"), R"(
LOADN R0 20
RETURN R0 1
)");

    // codegen constant if-else expression used with a binary operation involving another constant
    // The test verifies that everything constant folds down to a single constant
    CHECK_EQ("\n" + compileFunction0("return 7 + if true then 10 else 20"), R"(
LOADN R0 17
RETURN R0 1
)");

    // codegen for a non-constant condition
    CHECK_EQ("\n" + compileFunction0("return if condition then 10 else 20"), R"(
GETIMPORT R1 1 [condition]
JUMPIFNOT R1 L0
LOADN R0 10
RETURN R0 1
L0: LOADN R0 20
RETURN R0 1
)");

    // codegen for a non-constant condition using an assignment
    CHECK_EQ("\n" + compileFunction0("result = if condition then 10 else 20"), R"(
GETIMPORT R1 1 [condition]
JUMPIFNOT R1 L0
LOADN R0 10
JUMP L1
L0: LOADN R0 20
L1: SETGLOBAL R0 K2 ['result']
RETURN R0 0
)");

    // codegen for a non-constant condition using an assignment to a local variable
    CHECK_EQ("\n" + compileFunction0("local result = if condition then 10 else 20"), R"(
GETIMPORT R1 1 [condition]
JUMPIFNOT R1 L0
LOADN R0 10
RETURN R0 0
L0: LOADN R0 20
RETURN R0 0
)");

    // codegen for an if-else expression with multiple elseif's
    CHECK_EQ("\n" + compileFunction0("result = if condition1 then 10 elseif condition2 then 20 elseif condition3 then 30 else 40"), R"(
GETIMPORT R1 1 [condition1]
JUMPIFNOT R1 L0
LOADN R0 10
JUMP L3
L0: GETIMPORT R1 3 [condition2]
JUMPIFNOT R1 L1
LOADN R0 20
JUMP L3
L1: GETIMPORT R1 5 [condition3]
JUMPIFNOT R1 L2
LOADN R0 30
JUMP L3
L2: LOADN R0 40
L3: SETGLOBAL R0 K6 ['result']
RETURN R0 0
)");
}

TEST_CASE("UnaryBasic")
{
    CHECK_EQ("\n" + compileFunction0("local a = ... return not a"), R"(
GETVARARGS R0 1
NOT R1 R0
RETURN R1 1
)");

    CHECK_EQ("\n" + compileFunction0("local a = ... return -a"), R"(
GETVARARGS R0 1
MINUS R1 R0
RETURN R1 1
)");

    CHECK_EQ("\n" + compileFunction0("local a = ... return #a"), R"(
GETVARARGS R0 1
LENGTH R1 R0
RETURN R1 1
)");
}

TEST_CASE("InterpStringWithNoExpressions")
{
    CHECK_EQ(compileFunction0(R"(return "hello")"), compileFunction0("return `hello`"));
}

TEST_CASE("InterpStringZeroCost")
{
    // the call-based shape; InterpStringFormatFastcall has the fastcall's
    ScopedFastFlag noFormatFastcall{FFlag::LuwuStringFormatFastcall, false};
    ScopedFastFlag luauCompileStringInterpTempReg{FFlag::LuauCompileStringInterpTargetTop, true};

    CHECK_EQ(
        "\n" + compileFunction0(R"(local _ = `hello, {42}!`)"),
        R"(
LOADK R0 K0 ['hello, %*!']
LOADN R2 42
NAMECALL R0 R0 K1 ['format']
CALL R0 2 1
RETURN R0 0
)"
    );
}

// Luwu: with the string.format fastcall, an interpolated string loads its format into the call's first argument, and the
// fastcall skips the NAMECALL that finds `format` through the string metatable
TEST_CASE("InterpStringFormatFastcall")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuauCompileStringInterpTargetTop, true},
        {FFlag::LuwuStringFormatFastcall, true},
    };

    // the builtin's number depends on which builtins come before it
    CHECK_EQ(
        "\n" + compileFunction0(R"(local _ = `hello, {42}!`)"),
        R"(
LOADK R1 K0 ['hello, %*!']
LOADN R2 42
FASTCALL )" + std::to_string(LBF_STRING_FORMAT) +
            R"( L0
NAMECALL R0 R1 K1 ['format']
CALL R0 2 1
L0: RETURN R0 0
)"
    );
}

TEST_CASE("InterpStringRegisterCleanup")
{
    // the call-based shape; InterpStringFormatFastcall has the fastcall's
    ScopedFastFlag noFormatFastcall{FFlag::LuwuStringFormatFastcall, false};
    CHECK_EQ(
        "\n" + compileFunction0(R"(
            local a, b, c = nil, "um", "uh oh"
            a = `foo{42}`
            print(a)
        )"),

        R"(
LOADNIL R0
LOADK R1 K0 ['um']
LOADK R2 K1 ['uh oh']
LOADK R3 K2 ['foo%*']
LOADN R5 42
NAMECALL R3 R3 K3 ['format']
CALL R3 2 1
MOVE R0 R3
GETIMPORT R3 5 [print]
MOVE R4 R0
CALL R3 1 0
RETURN R0 0
)"
    );
}

TEST_CASE("InterpStringRegisterLimit")
{
    ScopedFastFlag luauCompileStringInterpTempReg{FFlag::LuauCompileStringInterpTargetTop, true};

    CHECK_THROWS_AS(compileFunction0(("local a = `" + rep("{1}", 254) + "`").c_str()), std::exception);
    CHECK_NOTHROW(compileFunction0(("local a = `" + rep("{1}", 253) + "`").c_str())); // This check can be removed once the fflag is removed
}

TEST_CASE("InterpStringConstFold")
{
    // the call-based shape; InterpStringFormatFastcall has the fastcall's
    ScopedFastFlag noFormatFastcall{FFlag::LuwuStringFormatFastcall, false};
    ScopedFastFlag luauCompileStringInterpTempReg{FFlag::LuauCompileStringInterpTargetTop, true};

    CHECK_EQ(
        "\n" + compileFunction0(R"(local empty = ""; return `{empty}`)"),
        R"(
LOADK R0 K0 ['']
RETURN R0 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(local world = "world"; return `hello, {world}!`)"),
        R"(
LOADK R0 K0 ['hello, world!']
RETURN R0 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(local not_string = 42; local world = "world"; return `hello, {world} {not_string}!`)"),
        R"(
LOADK R0 K0 ['hello, world %*!']
LOADN R2 42
NAMECALL R0 R0 K1 ['format']
CALL R0 2 1
RETURN R0 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(local not_string = 42; local str = "%s%s%s"; return `hello, {str} {not_string}!`)"),
        R"(
LOADK R0 K0 ['hello, %%s%%s%%s %*!']
LOADN R2 42
NAMECALL R0 R0 K1 ['format']
CALL R0 2 1
RETURN R0 1
)"
    );
}

TEST_CASE("ConstantFoldArith")
{
    CHECK_EQ("\n" + compileFunction0("return 10 + 2"), R"(
LOADN R0 12
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("return 10 - 2"), R"(
LOADN R0 8
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("return 10 * 2"), R"(
LOADN R0 20
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("return 10 / 2"), R"(
LOADN R0 5
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("return 10 % 2"), R"(
LOADN R0 0
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("return 10 ^ 2"), R"(
LOADN R0 100
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("return -(2 - 5)"), R"(
LOADN R0 3
RETURN R0 1
)");

    // nested arith expression with groups
    CHECK_EQ("\n" + compileFunction0("return (2 + 2) * 2"), R"(
LOADN R0 8
RETURN R0 1
)");
}

TEST_CASE("ConstantFoldVectorArith")
{
    CHECK_EQ("\n" + compileFunction("local n = 2; local a, b = vector.create(1, 2, 3), vector.create(2, 4, 8); return a + b", 0, 2), R"(
LOADK R0 K0 [3, 6, 11]
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction("local n = 2; local a, b = vector.create(1, 2, 3), vector.create(2, 4, 8); return a - b", 0, 2), R"(
LOADK R0 K0 [-1, -2, -5]
RETURN R0 1
)");

    // Multiplication by infinity cannot be folded as it creates a non-zero value in W
    CHECK_EQ(
        "\n" + compileFunction(
                   "local n = 2; local a, b = vector.create(1, 2, 3), vector.create(2, 4, 8); return a * n, a * b, n * b, a * math.huge", 0, 2
               ),
        R"(
LOADK R0 K0 [2, 4, 6]
LOADK R1 K1 [2, 8, 24]
LOADK R2 K2 [4, 8, 16]
LOADK R4 K4 [1, 2, 3]
MULK R3 R4 K3 [inf]
RETURN R0 4
)"
    );

    // Divisions creating an infinity in W cannot be constant-folded
    CHECK_EQ(
        "\n" + compileFunction(
                   "local n = 2; local a, b = vector.create(1, 2, 3), vector.create(2, 4, 8); return a / n, a / b, n / b, a / math.huge", 0, 2
               ),
        R"(
LOADK R0 K0 [0.5, 1, 1.5]
LOADK R2 K1 [1, 2, 3]
LOADK R3 K2 [2, 4, 8]
DIV R1 R2 R3
LOADK R3 K2 [2, 4, 8]
DIVRK R2 K3 [2] R3
LOADK R3 K4 [0, 0, 0]
RETURN R0 4
)"
    );

    // Divisions creating an infinity in W cannot be constant-folded
    CHECK_EQ(
        "\n" + compileFunction("local n = 2; local a, b = vector.create(1, 2, 3), vector.create(2, 4, 8); return a // n, a // b, n // b", 0, 2),
        R"(
LOADK R0 K0 [0, 1, 1]
LOADK R2 K1 [1, 2, 3]
LOADK R3 K2 [2, 4, 8]
IDIV R1 R2 R3
LOADN R3 2
LOADK R4 K2 [2, 4, 8]
IDIV R2 R3 R4
RETURN R0 3
)"
    );

    CHECK_EQ("\n" + compileFunction("local a = vector.create(1, 2, 3); return -a", 0, 2), R"(
LOADK R0 K0 [-1, -2, -3]
RETURN R0 1
)");
}

TEST_CASE("ConstantFoldVectorArith4Wide")
{
    CHECK_EQ("\n" + compileFunction("local n = 2; local a, b = vector.create(1, 2, 3, 4), vector.create(2, 4, 8, 1); return a + b", 0, 2), R"(
LOADK R0 K0 [3, 6, 11, 5]
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction("local n = 2; local a, b = vector.create(1, 2, 3, 4), vector.create(2, 4, 8, 1); return a - b", 0, 2), R"(
LOADK R0 K0 [-1, -2, -5, 3]
RETURN R0 1
)");

    CHECK_EQ(
        "\n" + compileFunction(
                   "local n = 2; local a, b = vector.create(1, 2, 3, 4), vector.create(2, 4, 8, 1); return a * n, a * b, n * b, a * math.huge", 0, 2
               ),
        R"(
LOADK R0 K0 [2, 4, 6, 8]
LOADK R1 K1 [2, 8, 24, 4]
LOADK R2 K2 [4, 8, 16, 2]
LOADK R3 K3 [inf, inf, inf, inf]
RETURN R0 4
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   "local n = 2; local a, b = vector.create(1, 2, 3, 4), vector.create(2, 4, 8, 1); return a / n, a / b, n / b, a / math.huge", 0, 2
               ),
        R"(
LOADK R0 K0 [0.5, 1, 1.5, 2]
LOADK R1 K1 [0.5, 0.5, 0.375, 4]
LOADK R2 K2 [1, 0.5, 0.25, 2]
LOADK R3 K3 [0, 0, 0]
RETURN R0 4
)"
    );

    CHECK_EQ(
        "\n" + compileFunction("local n = 2; local a, b = vector.create(1, 2, 3, 4), vector.create(2, 4, 8, 1); return a // n, a // b, n // b", 0, 2),
        R"(
LOADK R0 K0 [0, 1, 1, 2]
LOADK R1 K1 [0, 0, 0, 4]
LOADK R2 K2 [1, 0, 0, 2]
RETURN R0 3
)"
    );

    CHECK_EQ("\n" + compileFunction("local a = vector.create(1, 2, 3, 4); return -a", 0, 2), R"(
LOADK R0 K0 [-1, -2, -3, -4]
RETURN R0 1
)");
}

TEST_CASE("ConstantFoldVectorComponents")
{
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local a = vector.create(1, 2, 3, 4)
return a.x + a.y + a.z + a.w
)",
                   0,
                   2
               ),
        R"(
LOADN R1 6
LOADK R2 K0 [1, 2, 3, 4]
GETTABLEKS R2 R2 K1 ['w']
ADD R0 R1 R2
RETURN R0 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local a = vector.create(1, 2, 3, 4)
return a.X + a.Y + a.Z + a.W
)",
                   0,
                   2
               ),
        R"(
LOADN R1 6
LOADK R2 K0 [1, 2, 3, 4]
GETTABLEKS R2 R2 K1 ['W']
ADD R0 R1 R2
RETURN R0 1
)"
    );
}

TEST_CASE("ConstantFoldStringLen")
{
    CHECK_EQ("\n" + compileFunction0("return #'string', #'', #'a', #('b')"), R"(
LOADN R0 6
LOADN R1 0
LOADN R2 1
LOADN R3 1
RETURN R0 4
)");
}

TEST_CASE("ConstantFoldCompare")
{
    // ordered comparisons
    CHECK_EQ("\n" + compileFunction0("return 1 < 1, 1 < 2"), R"(
LOADB R0 0
LOADB R1 1
RETURN R0 2
)");
    CHECK_EQ("\n" + compileFunction0("return 1 <= 1, 1 <= 2"), R"(
LOADB R0 1
LOADB R1 1
RETURN R0 2
)");

    CHECK_EQ("\n" + compileFunction0("return 1 > 1, 1 > 2"), R"(
LOADB R0 0
LOADB R1 0
RETURN R0 2
)");

    CHECK_EQ("\n" + compileFunction0("return 1 >= 1, 1 >= 2"), R"(
LOADB R0 1
LOADB R1 0
RETURN R0 2
)");

    // equality comparisons
    CHECK_EQ("\n" + compileFunction0("return nil == 1, nil ~= 1, nil == nil, nil ~= nil"), R"(
LOADB R0 0
LOADB R1 1
LOADB R2 1
LOADB R3 0
RETURN R0 4
)");

    CHECK_EQ("\n" + compileFunction0("return 2 == 1, 2 ~= 1, 1 == 1, 1 ~= 1"), R"(
LOADB R0 0
LOADB R1 1
LOADB R2 1
LOADB R3 0
RETURN R0 4
)");

    CHECK_EQ("\n" + compileFunction0("return true == false, true ~= false, true == true, true ~= true"), R"(
LOADB R0 0
LOADB R1 1
LOADB R2 1
LOADB R3 0
RETURN R0 4
)");

    CHECK_EQ("\n" + compileFunction0("return 'a' == 'b', 'a' ~= 'b', 'a' == 'a', 'a' ~= 'a'"), R"(
LOADB R0 0
LOADB R1 1
LOADB R2 1
LOADB R3 0
RETURN R0 4
)");
}

TEST_CASE("ConstantFoldLocal")
{
    // local constant propagation, including upvalues, and no propagation for mutated locals
    CHECK_EQ("\n" + compileFunction0("local a = 1 return a + a"), R"(
LOADN R0 2
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("local a = 1 a = a + a return a"), R"(
LOADN R0 1
ADD R0 R0 R0
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction("local a = 1 function foo() return a + a end", 0), R"(
LOADN R0 2
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction("local a = 1 function foo() return a + a end function bar() a = 5 end", 0), R"(
GETUPVAL R1 0
GETUPVAL R2 0
ADD R0 R1 R2
RETURN R0 1
)");

    // local values for multiple assignments
    CHECK_EQ("\n" + compileFunction0("local a return a"), R"(
LOADNIL R0
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("local a, b = 1, 3 return a + 1, b"), R"(
LOADN R0 2
LOADN R1 3
RETURN R0 2
)");

    CHECK_EQ("\n" + compileFunction0("local a, b = 1 return a + 1, b"), R"(
LOADN R0 2
LOADNIL R1
RETURN R0 2
)");

    // local values for multiple assignments w/multret
    CHECK_EQ("\n" + compileFunction0("local a, b = ... return a + 1, b"), R"(
GETVARARGS R0 2
ADDK R2 R0 K0 [1]
MOVE R3 R1
RETURN R2 2
)");

    CHECK_EQ("\n" + compileFunction0("local a, b = 1, ... return a + 1, b"), R"(
LOADN R0 1
GETVARARGS R1 1
LOADN R2 2
MOVE R3 R1
RETURN R2 2
)");
}

TEST_CASE("ConstantFoldAndOr")
{
    // and/or constant folding when both sides are constant
    CHECK_EQ("\n" + compileFunction0("return true and 2"), R"(
LOADN R0 2
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("return false and 2"), R"(
LOADB R0 0
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("return nil and 2"), R"(
LOADNIL R0
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("return true or 2"), R"(
LOADB R0 1
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("return false or 2"), R"(
LOADN R0 2
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("return nil or 2"), R"(
LOADN R0 2
RETURN R0 1
)");

    // and/or constant folding when left hand side is constant
    CHECK_EQ("\n" + compileFunction0("return true and a"), R"(
GETIMPORT R0 1 [a]
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("return false and a"), R"(
LOADB R0 0
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("return true or a"), R"(
LOADB R0 1
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("return false or a"), R"(
GETIMPORT R0 1 [a]
RETURN R0 1
)");

    // constant fold parts in chains of and/or statements
    CHECK_EQ("\n" + compileFunction0("return a and true and b"), R"(
GETIMPORT R0 1 [a]
JUMPIFNOT R0 L0
GETIMPORT R0 3 [b]
L0: RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("return a or false or b"), R"(
GETIMPORT R0 1 [a]
JUMPIF R0 L0
GETIMPORT R0 3 [b]
L0: RETURN R0 1
)");
}

TEST_CASE("ConstantFoldConditionalAndOr")
{
    CHECK_EQ("\n" + compileFunction0("local a = ... if false or a then print(1) end"), R"(
GETVARARGS R0 1
JUMPIFNOT R0 L0
GETIMPORT R1 1 [print]
LOADN R2 1
CALL R1 1 0
L0: RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a = ... if not (false or a) then print(1) end"), R"(
GETVARARGS R0 1
JUMPIF R0 L0
GETIMPORT R1 1 [print]
LOADN R2 1
CALL R1 1 0
L0: RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a = ... if true and a then print(1) end"), R"(
GETVARARGS R0 1
JUMPIFNOT R0 L0
GETIMPORT R1 1 [print]
LOADN R2 1
CALL R1 1 0
L0: RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a = ... if not (true and a) then print(1) end"), R"(
GETVARARGS R0 1
JUMPIF R0 L0
GETIMPORT R1 1 [print]
LOADN R2 1
CALL R1 1 0
L0: RETURN R0 0
)");
}

TEST_CASE("ConstantFoldFlowControl")
{
    // if
    CHECK_EQ("\n" + compileFunction0("if true then print(1) end"), R"(
GETIMPORT R0 1 [print]
LOADN R1 1
CALL R0 1 0
RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("if false then print(1) end"), R"(
RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("if true then print(1) else print(2) end"), R"(
GETIMPORT R0 1 [print]
LOADN R1 1
CALL R0 1 0
RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("if false then print(1) else print(2) end"), R"(
GETIMPORT R0 1 [print]
LOADN R1 2
CALL R0 1 0
RETURN R0 0
)");

    // while
    CHECK_EQ("\n" + compileFunction0("while true do print(1) end"), R"(
L0: GETIMPORT R0 1 [print]
LOADN R1 1
CALL R0 1 0
JUMPBACK L0
RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("while false do print(1) end"), R"(
RETURN R0 0
)");

    // repeat
    CHECK_EQ("\n" + compileFunction0("repeat print(1) until true"), R"(
GETIMPORT R0 1 [print]
LOADN R1 1
CALL R0 1 0
RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("repeat print(1) until false"), R"(
L0: GETIMPORT R0 1 [print]
LOADN R1 1
CALL R0 1 0
JUMPBACK L0
RETURN R0 0
)");

    // there's an odd case in repeat..until compilation where we evaluate the expression that is always false for side-effects of the left hand side
    CHECK_EQ("\n" + compileFunction0("repeat print(1) until five and false"), R"(
L0: GETIMPORT R0 1 [print]
LOADN R1 1
CALL R0 1 0
GETIMPORT R0 3 [five]
JUMPIFNOT R0 L1
L1: JUMPBACK L0
RETURN R0 0
)");
}

TEST_CASE("TerminatingConstantFoldFlowControl")
{
    // if
    CHECK_EQ(
        "\n" + compileFunction0(R"(
if true then
    return 42
end

print("not reachable")
)"),
        R"(
LOADN R0 42
RETURN R0 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(
if false then
    print("not seen")
else
    return 42
end

print("not reachable")
)"),
        R"(
LOADN R0 42
RETURN R0 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(
do
    if true then
        return 42
    end
end

print("not reachable")
)"),
        R"(
LOADN R0 42
RETURN R0 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(
do
    if true then
        return 42
    end

    if false then
        print("not seen")
    end
end

print("not reachable")
)"),
        R"(
LOADN R0 42
RETURN R0 1
)"
    );

    // while
    CHECK_EQ(
        "\n" + compileFunction0(R"(
while true do
    if true then
        break
    end

    print("unreachable")
end

return 42
)"),
        R"(
JUMP L0
JUMPBACK L0
L0: LOADN R0 42
RETURN R0 1
)"
    );

    // return from while
    CHECK_EQ(
        "\n" + compileFunction0(R"(
while true do
    if true then
        return 42
    end

    print("unseen")
end
)"),
        R"(
L0: LOADN R0 42
RETURN R0 1
JUMPBACK L0
RETURN R0 0
)"
    );
}

TEST_CASE("LoopBreak")
{
    // default codegen: compile breaks as unconditional jumps
    CHECK_EQ("\n" + compileFunction0("while true do if math.random() < 0.5 then break else end end"), R"(
L0: GETIMPORT R0 2 [math.random]
CALL R0 0 1
LOADK R1 K3 [0.5]
JUMPIFNOTLT R0 R1 L1
RETURN R0 0
L1: JUMPBACK L0
RETURN R0 0
)");

    // optimization: if then body is a break statement, flip the branches
    CHECK_EQ("\n" + compileFunction0("while true do if math.random() < 0.5 then break end end"), R"(
L0: GETIMPORT R0 2 [math.random]
CALL R0 0 1
LOADK R1 K3 [0.5]
JUMPIFLT R0 R1 L1
JUMPBACK L0
L1: RETURN R0 0
)");
}

TEST_CASE("LoopContinue")
{
    // default codegen: compile continue as unconditional jumps
    CHECK_EQ("\n" + compileFunction0("repeat if math.random() < 0.5 then continue else end break until false error()"), R"(
L0: GETIMPORT R0 2 [math.random]
CALL R0 0 1
LOADK R1 K3 [0.5]
JUMPIFNOTLT R0 R1 L2
JUMP L1
JUMP L2
L1: JUMPBACK L0
L2: GETIMPORT R0 5 [error]
CALL R0 0 0
RETURN R0 0
)");

    // optimization: if then body is a continue statement, flip the branches
    CHECK_EQ("\n" + compileFunction0("repeat if math.random() < 0.5 then continue end break until false error()"), R"(
L0: GETIMPORT R0 2 [math.random]
CALL R0 0 1
LOADK R1 K3 [0.5]
JUMPIFLT R0 R1 L1
JUMP L2
L1: JUMPBACK L0
L2: GETIMPORT R0 5 [error]
CALL R0 0 0
RETURN R0 0
)");
}

TEST_CASE("LoopContinueUntil")
{

    // it's valid to use locals defined inside the loop in until expression if they're defined before continue
    CHECK_EQ("\n" + compileFunction0("repeat local r = math.random() if r > 0.5 then continue end r = r + 0.3 until r < 0.5"), R"(
L0: GETIMPORT R0 2 [math.random]
CALL R0 0 1
LOADK R1 K3 [0.5]
JUMPIFLT R1 R0 L1
ADDK R0 R0 K4 [0.29999999999999999]
L1: LOADK R1 K3 [0.5]
JUMPIFLT R0 R1 L2
JUMPBACK L0
L2: RETURN R0 0
)");

    // it's however invalid to use locals if they are defined after continue
    try
    {
        Luau::BytecodeBuilder bcb;
        Luau::compileOrThrow(bcb, R"(
repeat
    local r = math.random()
    if r > 0.5 then
        continue
    end
    local rr = r + 0.3
until rr < 0.5
)");

        CHECK(!"Expected CompileError");
    }
    catch (Luau::CompileError& e)
    {
        CHECK_EQ(e.getLocation().begin.line + 1, 8);
        CHECK_EQ(
            std::string(e.what()), "Local rr used in the repeat..until condition is undefined because continue statement on line 5 jumps over it"
        );
    }

    // but it's okay if continue is inside a non-repeat..until loop, or inside a loop that doesn't use the local (here `continue` just terminates
    // inner loop)
    CHECK_EQ(
        "\n" +
            compileFunction0("repeat local r = math.random() repeat if r > 0.5 then continue end r = r - 0.1 until true r = r + 0.3 until r < 0.5"),
        R"(
L0: GETIMPORT R0 2 [math.random]
CALL R0 0 1
LOADK R1 K3 [0.5]
JUMPIFLT R1 R0 L1
SUBK R0 R0 K4 [0.10000000000000001]
L1: ADDK R0 R0 K5 [0.29999999999999999]
LOADK R1 K3 [0.5]
JUMPIFLT R0 R1 L2
JUMPBACK L0
L2: RETURN R0 0
)"
    );

    // and it's also okay to use a local defined in the until expression as long as it's inside a function!
    CHECK_EQ(
        "\n" + compileFunction(
                   "repeat local r = math.random() if r > 0.5 then continue end r = r + 0.3 until (function() local a = r return a < 0.5 end)()", 1
               ),
        R"(
L0: GETIMPORT R0 2 [math.random]
CALL R0 0 1
LOADK R1 K3 [0.5]
JUMPIFLT R1 R0 L1
ADDK R0 R0 K4 [0.29999999999999999]
L1: NEWCLOSURE R1 P0
CAPTURE REF R0
CALL R1 0 1
JUMPIF R1 L2
CLOSEUPVALS R0
JUMPBACK L0
L2: CLOSEUPVALS R0
RETURN R0 0
)"
    );

    // but not if the function just refers to an upvalue
    try
    {
        Luau::BytecodeBuilder bcb;
        Luau::compileOrThrow(bcb, R"(
repeat
    local r = math.random()
    if r > 0.5 then
        continue
    end
    local rr = r + 0.3
until (function() return rr end)() < 0.5
)");

        CHECK(!"Expected CompileError");
    }
    catch (Luau::CompileError& e)
    {
        CHECK_EQ(e.getLocation().begin.line + 1, 8);
        CHECK_EQ(
            std::string(e.what()), "Local rr used in the repeat..until condition is undefined because continue statement on line 5 jumps over it"
        );
    }

    // unless that upvalue is from an outer scope
    CHECK_EQ(
        "\n" + compileFunction0(
                   "local stop = false stop = true function test() repeat local r = math.random() if r > 0.5 then "
                   "continue end r = r + 0.3 until stop or r < 0.5 end"
               ),
        R"(
L0: GETIMPORT R0 2 [math.random]
CALL R0 0 1
LOADK R1 K3 [0.5]
JUMPIFLT R1 R0 L1
ADDK R0 R0 K4 [0.29999999999999999]
L1: GETUPVAL R1 0
JUMPIF R1 L2
LOADK R1 K3 [0.5]
JUMPIFLT R0 R1 L2
JUMPBACK L0
L2: RETURN R0 0
)"
    );

    // including upvalue references from a function expression
    CHECK_EQ(
        "\n" + compileFunction(
                   "local stop = false stop = true function test() repeat local r = math.random() if r > 0.5 then continue "
                   "end r = r + 0.3 until (function() return stop or r < 0.5 end)() end",
                   1
               ),
        R"(
L0: GETIMPORT R0 2 [math.random]
CALL R0 0 1
LOADK R1 K3 [0.5]
JUMPIFLT R1 R0 L1
ADDK R0 R0 K4 [0.29999999999999999]
L1: NEWCLOSURE R1 P0
CAPTURE UPVAL U0
CAPTURE REF R0
CALL R1 0 1
JUMPIF R1 L2
CLOSEUPVALS R0
JUMPBACK L0
L2: CLOSEUPVALS R0
RETURN R0 0
)"
    );
}

TEST_CASE("LoopContinueIgnoresImplicitConstant")
{
    // this used to crash the compiler :(
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local _
repeat
continue
until not _
)"),
        R"(
RETURN R0 0
RETURN R0 0
)"
    );
}

TEST_CASE("LoopContinueIgnoresExplicitConstant")
{
    // Constants do not allocate locals and 'continue' validation should skip them if their lifetime already started
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local c = true
repeat
    continue
until c
)"),
        R"(
RETURN R0 0
RETURN R0 0
)"
    );
}

TEST_CASE("LoopContinueRespectsExplicitConstant")
{
    // If local lifetime hasn't started, even if it's a constant that will not receive an allocation, it cannot be jumped over
    try
    {
        Luau::BytecodeBuilder bcb;
        Luau::compileOrThrow(bcb, R"(
repeat
    do continue end

    local c = true
until c
)");

        CHECK(!"Expected CompileError");
    }
    catch (Luau::CompileError& e)
    {
        CHECK_EQ(e.getLocation().begin.line + 1, 6);
        CHECK_EQ(
            std::string(e.what()), "Local c used in the repeat..until condition is undefined because continue statement on line 3 jumps over it"
        );
    }
}

TEST_CASE("LoopContinueIgnoresImplicitConstantAfterInline")
{
    // Inlining might also replace some locals with constants instead of allocating them
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function inline(f)
    repeat
        continue
    until f
end

local function test(...)
    inline(true)
end

test()
)",
                   1,
                   2
               ),
        R"(
RETURN R0 0
RETURN R0 0
)"
    );
}

TEST_CASE("LoopContinueCorrectlyHandlesImplicitConstantAfterUnroll")
{
    ScopedFastInt sfi(FInt::LuauCompileLoopUnrollThreshold, 200);

    // access to implicit constant that depends on the unrolled loop constant is still invalid even though we can constant-propagate it
    try
    {
        compileFunction(
            R"(
for i = 1, 2 do
    s()
    repeat
        if i == 2 then
            continue
        end
        local x = i == 1 or a
    until f(x)
end
)",
            0,
            2
        );

        CHECK(!"Expected CompileError");
    }
    catch (Luau::CompileError& e)
    {
        CHECK_EQ(e.getLocation().begin.line + 1, 9);
        CHECK_EQ(
            std::string(e.what()), "Local x used in the repeat..until condition is undefined because continue statement on line 6 jumps over it"
        );
    }
}

TEST_CASE("LoopContinueInsideLocalInitializer")
{
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    // a continue inside a local's initializer skips writing that local, so the until condition can't read it
    try
    {
        compileFunction0(R"(
local i = 0
repeat
    i += 1
    local x = do
        if i < 3 then continue end
        give i
until x ~= nil
)");

        CHECK(!"Expected CompileError");
    }
    catch (Luau::CompileError& e)
    {
        CHECK_EQ(e.getLocation().begin.line + 1, 8);
        CHECK_EQ(
            std::string(e.what()), "Local x used in the repeat..until condition is undefined because continue statement on line 6 jumps over it"
        );
    }
}

TEST_CASE("BlockThatLeavesClosesItsLocalsOnce")
{
    std::string bytecode = compileFunction(
        R"(
while true do
    do
        local x = 1
        x = 2
        print(function() return x end)
        break
    end
end
)",
        1
    );

    size_t first = bytecode.find("CLOSEUPVALS");
    REQUIRE(first != std::string::npos);
    CHECK_EQ(bytecode.find("CLOSEUPVALS", first + 1), std::string::npos);
}

TEST_CASE("LoopContinueUntilCapture")
{
    // validate continue upvalue closing behavior: continue must close locals defined in the nested scopes
    // but can't close locals defined in the loop scope - these are visible to the condition and will be closed
    // when evaluating the condition instead.
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local a a = 0
repeat
    local b b = 0
    if a then
        local c
        print(function() c = 0 end)
        if a then
            continue -- must close c but not a/b
        end
        -- must close c
    end
    -- must close b but not a
until function() a = 0 b = 0 end
-- must close b on loop exit
-- must close a
)",
                   2
               ),
        R"(
LOADNIL R0
LOADN R0 0
L0: LOADNIL R1
LOADN R1 0
JUMPIFNOT R0 L2
LOADNIL R2
GETIMPORT R3 1 [print]
NEWCLOSURE R4 P0
CAPTURE REF R2
CALL R3 1 0
JUMPIFNOT R0 L1
CLOSEUPVALS R2
JUMP L2
L1: CLOSEUPVALS R2
L2: NEWCLOSURE R2 P1
CAPTURE REF R0
CAPTURE REF R1
JUMPIF R2 L3
CLOSEUPVALS R1
JUMPBACK L0
L3: CLOSEUPVALS R1
CLOSEUPVALS R0
RETURN R0 0
)"
    );

    // a simpler version of the above test doesn't need to close anything when evaluating continue
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local a a = 0
repeat
    local b b = 0
    if a then
        continue -- must not close a/b
    end
    -- must close b but not a
until function() a = 0 b = 0 end
-- must close b on loop exit
-- must close a
)",
                   1
               ),
        R"(
LOADNIL R0
LOADN R0 0
L0: LOADNIL R1
LOADN R1 0
JUMPIF R0 L1
L1: NEWCLOSURE R2 P0
CAPTURE REF R0
CAPTURE REF R1
JUMPIF R2 L2
CLOSEUPVALS R1
JUMPBACK L0
L2: CLOSEUPVALS R1
CLOSEUPVALS R0
RETURN R0 0
)"
    );
}

TEST_CASE("LoopContinueEarlyCleanup")
{
    // locals after a potential 'continue' are not accessible inside the condition and can be closed at the end of a block
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local y
repeat
    local a, b
    do continue end
    local c, d
    local function x()
        return a + b + c + d
    end

    c = 2
    a = 4

    y = x
until a
)",
                   1
               ),
        R"(
LOADNIL R0
L0: LOADNIL R1
LOADNIL R2
JUMP L1
LOADNIL R3
LOADNIL R4
NEWCLOSURE R5 P0
CAPTURE REF R1
CAPTURE REF R3
LOADN R3 2
LOADN R1 4
MOVE R0 R5
CLOSEUPVALS R3
L1: JUMPIF R1 L2
CLOSEUPVALS R1
JUMPBACK L0
L2: CLOSEUPVALS R1
RETURN R0 0
)"
    );
}

TEST_CASE("AndOrOptimizations")
{
    // the OR/ORK optimization triggers for cutoff since lhs is simple
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function advancedRidgedFilter(value, cutoff)
    local cutoff = cutoff or 0.5
    value = value - cutoff
    return 1 - (value < 0 and -value or value) * 1 / (1 - cutoff)
end
)",
                   0
               ),
        R"(
ORK R2 R1 K0 [0.5]
SUB R0 R0 R2
LOADN R7 0
JUMPIFNOTLT R0 R7 L0
MINUS R6 R0
JUMPIF R6 L1
L0: MOVE R6 R0
L1: MULK R5 R6 K1 [1]
SUBRK R6 K1 [1] R2
DIV R4 R5 R6
SUBRK R3 K1 [1] R4
RETURN R3 1
)"
    );

    // sometimes we need to compute a boolean; this uses LOADB with an offset
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
function thinSurface(surfaceGradient, surfaceThickness)
    return surfaceGradient > 0.5 - surfaceThickness*0.4 and surfaceGradient < 0.5 + surfaceThickness*0.4
end
)",
                   0
               ),
        R"(
LOADB R2 0
MULK R4 R1 K1 [0.40000000000000002]
SUBRK R3 K0 [0.5] R4
JUMPIFNOTLT R3 R0 L1
LOADK R4 K0 [0.5]
MULK R5 R1 K1 [0.40000000000000002]
ADD R3 R4 R5
JUMPIFLT R0 R3 L0
LOADB R2 0 +1
L0: LOADB R2 1
L1: RETURN R2 1
)"
    );

    // sometimes we need to compute a boolean; this uses LOADB with an offset for the last op, note that first op is compiled better
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
function thickSurface(surfaceGradient, surfaceThickness)
    return surfaceGradient < 0.5 - surfaceThickness*0.4 or surfaceGradient > 0.5 + surfaceThickness*0.4
end
)",
                   0
               ),
        R"(
LOADB R2 1
MULK R4 R1 K1 [0.40000000000000002]
SUBRK R3 K0 [0.5] R4
JUMPIFLT R0 R3 L1
LOADK R4 K0 [0.5]
MULK R5 R1 K1 [0.40000000000000002]
ADD R3 R4 R5
JUMPIFLT R3 R0 L0
LOADB R2 0 +1
L0: LOADB R2 1
L1: RETURN R2 1
)"
    );

    // trivial ternary if with constants
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
function testSurface(surface)
    return surface and 1 or 0
end
)",
                   0
               ),
        R"(
JUMPIFNOT R0 L0
LOADN R1 1
RETURN R1 1
L0: LOADN R1 0
RETURN R1 1
)"
    );

    // canonical saturate
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
function saturate(x)
    return x < 0 and 0 or x > 1 and 1 or x
end
)",
                   0
               ),
        R"(
LOADN R2 0
JUMPIFNOTLT R0 R2 L0
LOADN R1 0
RETURN R1 1
L0: LOADN R2 1
JUMPIFNOTLT R2 R0 L1
LOADN R1 1
RETURN R1 1
L1: MOVE R1 R0
RETURN R1 1
)"
    );
}

TEST_CASE("JumpFold")
{

    // jump-to-return folding to return
    CHECK_EQ("\n" + compileFunction0("return a and 1 or 0"), R"(
GETIMPORT R1 1 [a]
JUMPIFNOT R1 L0
LOADN R0 1
RETURN R0 1
L0: LOADN R0 0
RETURN R0 1
)");

    // conditional jump in the inner if() folding to jump out of the expression (JUMPIFNOT+5 skips over all jumps, JUMP+1 skips over JUMP+0)
    CHECK_EQ("\n" + compileFunction0("if a then if b then b() else end else end d()"), R"(
GETIMPORT R0 1 [a]
JUMPIFNOT R0 L0
GETIMPORT R0 3 [b]
JUMPIFNOT R0 L0
GETIMPORT R0 3 [b]
CALL R0 0 0
JUMP L0
JUMP L0
L0: GETIMPORT R0 5 [d]
CALL R0 0 0
RETURN R0 0
)");

    // same as example before but the unconditional jumps are folded with RETURN
    CHECK_EQ("\n" + compileFunction0("if a then if b then b() else end else end"), R"(
GETIMPORT R0 1 [a]
JUMPIFNOT R0 L0
GETIMPORT R0 3 [b]
JUMPIFNOT R0 L0
GETIMPORT R0 3 [b]
CALL R0 0 0
RETURN R0 0
RETURN R0 0
L0: RETURN R0 0
)");

    // in this example, we do *not* have a JUMP after RETURN in the if branch
    // this is important since, even though this jump is never reached, jump folding needs to be able to analyze it
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function getPerlin(x, y, z, seed, scale, raw)
local seed = seed or 0
local scale = scale or 1
if not raw then
return math.noise(x / scale + (seed * 17) + masterSeed, y / scale - masterSeed, z / scale - seed*seed)*0.5 + 0.5 --accounts for bleeding from interpolated line
else
return math.noise(x / scale + (seed * 17) + masterSeed, y / scale - masterSeed, z / scale - seed*seed)
end
end
)",
                   0
               ),
        R"(
ORK R6 R3 K0 [0]
ORK R7 R4 K1 [1]
JUMPIF R5 L0
GETIMPORT R10 5 [math.noise]
DIV R13 R0 R7
MULK R14 R6 K6 [17]
ADD R12 R13 R14
GETIMPORT R13 8 [masterSeed]
ADD R11 R12 R13
DIV R13 R1 R7
GETIMPORT R14 8 [masterSeed]
SUB R12 R13 R14
DIV R14 R2 R7
MUL R15 R6 R6
SUB R13 R14 R15
CALL R10 3 1
MULK R9 R10 K2 [0.5]
ADDK R8 R9 K2 [0.5]
RETURN R8 1
L0: GETIMPORT R8 5 [math.noise]
DIV R11 R0 R7
MULK R12 R6 K6 [17]
ADD R10 R11 R12
GETIMPORT R11 8 [masterSeed]
ADD R9 R10 R11
DIV R11 R1 R7
GETIMPORT R12 8 [masterSeed]
SUB R10 R11 R12
DIV R12 R2 R7
MUL R13 R6 R6
SUB R11 R12 R13
CALL R8 3 -1
RETURN R8 -1
)"
    );
}

TEST_CASE_FIXTURE(RecursionLimitFixture, "RecursionParseTableConstructor")
{
    // NOTE(2025-11-25) Limit of 1510 on VS2022 optimized build

    checkLimit("a=" + rep("{", reps) + rep("}", reps), "Exceeded allowed recursion depth; simplify your expression to make the code compile");
}

TEST_CASE_FIXTURE(RecursionLimitFixture, "RecursionParseFunctionNameIndex")
{
    // NOTE(2025-11-25) No parsing limit

    checkLimit("function a" + rep(".a", reps) + "() end", "Exceeded allowed recursion depth; simplify your function name to make the code compile");
}

TEST_CASE_FIXTURE(RecursionLimitFixture, "RecursionParseBinaryOp")
{
    // NOTE(2025-11-25) No parsing limit

    checkLimit("a=1" + rep("+1", reps), "Exceeded allowed recursion depth; simplify your expression to make the code compile");
}

TEST_CASE_FIXTURE(RecursionLimitFixture, "RecursionParseGroupExpr")
{
    // NOTE(2025-11-25) Limit of 1590 on VS2022 optimized build

    checkLimit("a=" + rep("(", reps) + "1" + rep(")", reps), "Exceeded allowed recursion depth; simplify your expression to make the code compile");
}

TEST_CASE_FIXTURE(RecursionLimitFixture, "RecursionParseDoBlock")
{
    // NOTE(2025-11-25) Limit of 2380 on VS2022 optimized build

    checkLimit(rep("do ", reps) + "print()" + rep(" end", reps), "Exceeded allowed recursion depth; simplify your block to make the code compile");
}

TEST_CASE_FIXTURE(RecursionLimitFixture, "RecursionParseFunctionArguments")
{
    // NOTE(2025-11-25) Limit of 1070 on VS2022 optimized build

    checkLimit(rep("a(", reps) + "42" + rep(")", reps), "Exceeded allowed recursion depth; simplify your expression to make the code compile");
}

TEST_CASE_FIXTURE(RecursionLimitFixture, "RecursionParseReturnTableConstructor")
{
    // NOTE(2025-11-25) Limit of 1510 on VS2022 optimized build

    checkLimit(
        "return " + rep("{", reps) + "42" + rep("}", reps), "Exceeded allowed recursion depth; simplify your expression to make the code compile"
    );
}

TEST_CASE_FIXTURE(RecursionLimitFixture, "RecursionParseWhile")
{
    // NOTE(2025-11-25) Limit of 2380 on VS2022 optimized build

    checkLimit(
        rep("while true do ", reps) + "print()" + rep(" end", reps),
        "Exceeded allowed recursion depth; simplify your expression to make the code compile"
    );
}

TEST_CASE_FIXTURE(RecursionLimitFixture, "RecursionParseFor")
{
    // NOTE(2025-11-25) Limit of 1130 on VS2022 optimized build

    checkLimit(
        rep("for i=1,1 do ", reps) + "print()" + rep(" end", reps),
        "Exceeded allowed recursion depth; simplify your expression to make the code compile"
    );
}

TEST_CASE_FIXTURE(RecursionLimitFixture, "RecursionParseFunctionStatement")
{
    // NOTE(2025-11-25) Limit of 1150 on VS2022 optimized build

    checkLimit(
        rep("function a() ", reps) + "print()" + rep(" end", reps), "Exceeded allowed recursion depth; simplify your block to make the code compile"
    );
}

TEST_CASE_FIXTURE(RecursionLimitFixture, "RecursionParseFunctionExpr")
{
    // NOTE(2025-11-25) Limit of 1380 on VS2022 optimized build

    checkLimit(
        "return " + rep("function() return ", reps) + "42" + rep(" end", reps),
        "Exceeded allowed recursion depth; simplify your block to make the code compile"
    );
}

TEST_CASE_FIXTURE(RecursionLimitFixture, "RecursionParseTypeAnnotationGroup")
{
    // NOTE(2025-11-25) Limit of 1650 on VS2022 optimized build

    checkLimit(
        "local f: " + rep("(", reps) + "nil" + rep(")", reps),
        "Exceeded allowed recursion depth; simplify your type annotation to make the code compile"
    );
}

TEST_CASE_FIXTURE(RecursionLimitFixture, "RecursionParseTypeAnnotationFunction")
{
    // NOTE(2025-11-25) Limit of 2810 on VS2022 optimized build

    checkLimit("local f: () " + rep("-> ()", reps), "Exceeded allowed recursion depth; simplify your type annotation to make the code compile");
}

TEST_CASE_FIXTURE(RecursionLimitFixture, "RecursionParseTypeAnnotationTable")
{
    // NOTE(2025-11-25) Limit of 2000 on VS2022 optimized build

    checkLimit(
        "local f: " + rep("{x:", reps) + "nil" + rep("}", reps),
        "Exceeded allowed recursion depth; simplify your type annotation to make the code compile"
    );
}

TEST_CASE_FIXTURE(RecursionLimitFixture, "RecursionParseTypeAnnotationIntersectionGroup")
{
    // NOTE(2025-11-25) Limit of 1990 on VS2022 optimized build

    checkLimit(
        "local f: " + rep("(nil & ", reps) + "nil" + rep(")", reps),
        "Exceeded allowed recursion depth; simplify your type annotation to make the code compile"
    );
}

TEST_CASE("ArrayIndexLiteral")
{
    CHECK_EQ("\n" + compileFunction0("local arr = {} return arr[0], arr[1], arr[256], arr[257]"), R"(
NEWTABLE R0 0 0
LOADN R2 0
GETTABLE R1 R0 R2
GETTABLEN R2 R0 1
GETTABLEN R3 R0 256
LOADN R5 257
GETTABLE R4 R0 R5
RETURN R1 4
)");

    CHECK_EQ("\n" + compileFunction0("local arr = {} local b = ... arr[0] = b arr[1] = b arr[256] = b arr[257] = b"), R"(
NEWTABLE R0 0 1
GETVARARGS R1 1
LOADN R2 0
SETTABLE R1 R0 R2
SETTABLEN R1 R0 1
SETTABLEN R1 R0 256
LOADN R2 257
SETTABLE R1 R0 R2
RETURN R0 0
)");
}

TEST_CASE("NestedFunctionCalls")
{
    CHECK_EQ("\n" + compileFunction0("function clamp(t,a,b) return math.min(math.max(t,a),b) end"), R"(
FASTCALL2 18 R0 R1 L0
MOVE R5 R0
MOVE R6 R1
GETIMPORT R4 2 [math.max]
CALL R4 2 1
L0: FASTCALL2 19 R4 R2 L1
MOVE R5 R2
GETIMPORT R3 4 [math.min]
CALL R3 2 -1
L1: RETURN R3 -1
)");
}

TEST_CASE("UpvaluesLoopsBytecode")
{

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
function test()
    for i=1,10 do
        i = i
        foo(function() return i end)
        if bar then
            break
        end
    end
    return 0
end
)",
                   1
               ),
        R"(
LOADN R2 1
LOADN R0 10
LOADN R1 1
FORNPREP R0 L2
L0: MOVE R3 R2
GETIMPORT R4 1 [foo]
NEWCLOSURE R5 P0
CAPTURE REF R3
CALL R4 1 0
GETIMPORT R4 3 [bar]
JUMPIFNOT R4 L1
CLOSEUPVALS R3
JUMP L2
L1: CLOSEUPVALS R3
FORNLOOP R0 L0
L2: LOADN R0 0
RETURN R0 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
function test()
    for i in ipairs(data) do
        i = i
        foo(function() return i end)
        if bar then
            break
        end
    end
    return 0
end
)",
                   1
               ),
        R"(
GETIMPORT R0 1 [ipairs]
GETIMPORT R1 3 [data]
CALL R0 1 3
FORGPREP_INEXT R0 L2
L0: GETIMPORT R5 5 [foo]
NEWCLOSURE R6 P0
CAPTURE REF R3
CALL R5 1 0
GETIMPORT R5 7 [bar]
JUMPIFNOT R5 L1
CLOSEUPVALS R3
JUMP L3
L1: CLOSEUPVALS R3
L2: FORGLOOP R0 L0 1 [inext]
L3: LOADN R0 0
RETURN R0 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
function test()
    local i = 0
    while i < 5 do
        local j
        j = i
        foo(function() return j end)
        i = i + 1
        if bar then
            break
        end
    end
    return 0
end
)",
                   1
               ),
        R"(
LOADN R0 0
L0: LOADN R1 5
JUMPIFNOTLT R0 R1 L2
LOADNIL R1
MOVE R1 R0
GETIMPORT R2 1 [foo]
NEWCLOSURE R3 P0
CAPTURE REF R1
CALL R2 1 0
ADDK R0 R0 K2 [1]
GETIMPORT R2 4 [bar]
JUMPIFNOT R2 L1
CLOSEUPVALS R1
JUMP L2
L1: CLOSEUPVALS R1
JUMPBACK L0
L2: LOADN R1 0
RETURN R1 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
function test()
    local i = 0
    repeat
        local j
        j = i
        foo(function() return j end)
        i = i + 1
        if bar then
            break
        end
    until i < 5
    return 0
end
)",
                   1
               ),
        R"(
LOADN R0 0
L0: LOADNIL R1
MOVE R1 R0
GETIMPORT R2 1 [foo]
NEWCLOSURE R3 P0
CAPTURE REF R1
CALL R2 1 0
ADDK R0 R0 K2 [1]
GETIMPORT R2 4 [bar]
JUMPIFNOT R2 L1
CLOSEUPVALS R1
JUMP L3
L1: LOADN R2 5
JUMPIFLT R0 R2 L2
CLOSEUPVALS R1
JUMPBACK L0
L2: CLOSEUPVALS R1
L3: LOADN R1 0
RETURN R1 1
)"
    );
}

TEST_CASE("TypeAliasing")
{
    Luau::BytecodeBuilder bcb;
    Luau::CompileOptions options;
    Luau::ParseOptions parseOptions;
    CHECK_NOTHROW(Luau::compileOrThrow(bcb, "type A = number local a: A = 1", options, parseOptions));
}

TEST_CASE("TypeFunction")
{
    Luau::BytecodeBuilder bcb;
    Luau::CompileOptions options;
    Luau::ParseOptions parseOptions;
    CHECK_NOTHROW(Luau::compileOrThrow(bcb, "type function a() return types.any end", options, parseOptions));
}

TEST_CASE("NoTypeFunctionsInBytecode")
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
    Luau::compileOrThrow(bcb, R"(
type function a() return types.any end
function b() return 2 end
return b()
)");

    CHECK_EQ("\n" + bcb.dumpEverything(), R"(
Function 0 (b):
LOADN R0 2
RETURN R0 1

Function 1 (??):
DUPCLOSURE R0 K0 ['b']
SETGLOBAL R0 K1 ['b']
GETGLOBAL R0 K1 ['b']
CALL R0 0 -1
RETURN R0 -1

)");
}

TEST_CASE("DebugLineInfo")
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Lines);
    Luau::compileOrThrow(bcb, R"(
local kSelectedBiomes = {
    ['Mountains'] = true,
    ['Canyons'] = true,
    ['Dunes'] = true,
    ['Arctic'] = true,
    ['Lavaflow'] = true,
    ['Hills'] = true,
    ['Plains'] = true,
    ['Marsh'] = true,
    ['Water'] = true,
}
local result = ""
for k in pairs(kSelectedBiomes) do
    result = result .. k
end
return result
)");

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
2: NEWTABLE R0 16 0
3: LOADB R1 1
3: SETTABLEKS R1 R0 K0 ['Mountains']
4: LOADB R1 1
4: SETTABLEKS R1 R0 K1 ['Canyons']
5: LOADB R1 1
5: SETTABLEKS R1 R0 K2 ['Dunes']
6: LOADB R1 1
6: SETTABLEKS R1 R0 K3 ['Arctic']
7: LOADB R1 1
7: SETTABLEKS R1 R0 K4 ['Lavaflow']
8: LOADB R1 1
8: SETTABLEKS R1 R0 K5 ['Hills']
9: LOADB R1 1
9: SETTABLEKS R1 R0 K6 ['Plains']
10: LOADB R1 1
10: SETTABLEKS R1 R0 K7 ['Marsh']
11: LOADB R1 1
11: SETTABLEKS R1 R0 K8 ['Water']
13: LOADK R1 K9 ['']
14: GETIMPORT R2 11 [pairs]
14: MOVE R3 R0
14: CALL R2 1 3
14: FORGPREP_NEXT R2 L1
15: L0: MOVE R7 R1
15: MOVE R8 R5
15: CONCAT R1 R7 R8
14: L1: FORGLOOP R2 L0 1
17: RETURN R1 1
)");
}

TEST_CASE("DebugLineInfoFor")
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Lines);
    Luau::compileOrThrow(bcb, R"(
for
i
in
1
,
2
,
3
do
print(i)
end
)");

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
5: LOADN R0 1
7: LOADN R1 2
9: LOADN R2 3
9: FORGPREP R0 L1
11: L0: GETIMPORT R5 1 [print]
11: MOVE R6 R3
11: CALL R5 1 0
2: L1: FORGLOOP R0 L0 1
13: RETURN R0 0
)");
}

TEST_CASE("DebugLineInfoWhile")
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Lines);
    Luau::compileOrThrow(bcb, R"(
local count = 0
while true do
    count += 1
    if count > 1 then
        print("done!")
        break
    end
end
)");

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
2: LOADN R0 0
4: L0: ADDK R0 R0 K0 [1]
5: LOADN R1 1
5: JUMPIFNOTLT R1 R0 L1
6: GETIMPORT R1 2 [print]
6: LOADK R2 K3 ['done!']
6: CALL R1 1 0
7: RETURN R0 0
3: L1: JUMPBACK L0
10: RETURN R0 0
)");
}

TEST_CASE("DebugLineInfoRepeatUntil")
{
    CHECK_EQ(
        "\n" + compileFunction0Coverage(
                   R"(
local f = 0
repeat
    f += 1
    if f == 1 then
        print(f)
    else
        f = 0
    end
until f == 0
)",
                   0
               ),
        R"(
2: LOADN R0 0
4: L0: ADDK R0 R0 K0 [1]
5: JUMPXEQKN R0 K0 L1 NOT [1]
6: GETIMPORT R1 2 [print]
6: MOVE R2 R0
6: CALL R1 1 0
6: JUMP L2
8: L1: LOADN R0 0
10: L2: JUMPXEQKN R0 K3 L3 [0]
10: JUMPBACK L0
11: L3: RETURN R0 0
)"
    );
}

TEST_CASE("DebugLineInfoSubTable")
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Lines);
    Luau::compileOrThrow(bcb, R"(
local Value1, Value2, Value3 = ...
local Table = {}

Table.SubTable["Key"] = {
    Key1 = Value1,
    Key2 = Value2,
    Key3 = Value3,
    Key4 = true,
}
)");

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
2: GETVARARGS R0 3
3: NEWTABLE R3 0 0
5: GETTABLEKS R4 R3 K0 ['SubTable']
5: DUPTABLE R5 6
6: SETTABLEKS R0 R5 K1 ['Key1']
7: SETTABLEKS R1 R5 K2 ['Key2']
8: SETTABLEKS R2 R5 K3 ['Key3']
5: SETTABLEKS R5 R4 K7 ['Key']
11: RETURN R0 0
)");
}

TEST_CASE("DebugLineInfoCall")
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Lines);
    Luau::compileOrThrow(bcb, R"(
local Foo = ...

Foo:Bar(
    1,
    2,
    3)
)");

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
2: GETVARARGS R0 1
5: LOADN R3 1
6: LOADN R4 2
7: LOADN R5 3
4: NAMECALL R1 R0 K0 ['Bar']
4: CALL R1 4 0
8: RETURN R0 0
)");
}

TEST_CASE("DebugLineInfoCallChain")
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Lines);
    Luau::compileOrThrow(bcb, R"(
local Foo = ...

Foo
:Bar(1)
:Baz(2)
.Qux(3)
)");

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
2: GETVARARGS R0 1
5: LOADN R3 1
5: NAMECALL R1 R0 K0 ['Bar']
5: CALL R1 2 1
6: LOADN R3 2
6: NAMECALL R1 R1 K1 ['Baz']
6: CALL R1 2 1
7: GETTABLEKS R1 R1 K2 ['Qux']
7: LOADN R2 3
7: CALL R1 1 0
8: RETURN R0 0
)");
}

TEST_CASE("DebugLineInfoFastCall")
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Lines);
    Luau::compileOrThrow(bcb, R"(
local Foo, Bar = ...

return
    math.max(
        Foo,
        Bar)
)");

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
2: GETVARARGS R0 2
5: FASTCALL2 18 R0 R1 L0
5: MOVE R3 R0
5: MOVE R4 R1
5: GETIMPORT R2 2 [math.max]
5: CALL R2 2 -1
5: L0: RETURN R2 -1
)");
}

TEST_CASE("DebugLineInfoAssignment")
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Lines);
    Luau::compileOrThrow(bcb, R"(
   local a = { b = { c = { d = 3 } } }

a
["b"]
["c"]
["d"] = 4
)");

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
2: DUPTABLE R0 1
2: DUPTABLE R1 3
2: DUPTABLE R2 6
2: SETTABLEKS R2 R1 K2 ['c']
2: SETTABLEKS R1 R0 K0 ['b']
5: GETTABLEKS R2 R0 K0 ['b']
6: GETTABLEKS R1 R2 K2 ['c']
7: LOADN R2 4
7: SETTABLEKS R2 R1 K4 ['d']
8: RETURN R0 0
)");
}

// Luwu: the instructions after an inlined call get the same debug line as they do after a CALL
TEST_CASE("DebugLineInfoAfterInlinedCall")
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Lines);

    Luau::CompileOptions options;
    options.optimizationLevel = 2;
    Luau::compileOrThrow(bcb, R"(
local function g(x)
    if x == nil then
        return 1
    end
    return x
end

local function f(a, b)
    return g(a)
        + g(b)
end
)", options);

    CHECK_EQ("\n" + bcb.dumpFunction(1), R"(
3: JUMPXEQKNIL R0 L0 NOT
4: LOADN R3 1
4: JUMP L1
6: L0: MOVE R3 R0
3: L1: JUMPXEQKNIL R1 L2 NOT
4: LOADN R4 1
4: JUMP L3
6: L2: MOVE R4 R1
11: L3: ADD R2 R3 R4
11: RETURN R2 1
)");
}

// Luwu: the instructions after an inlined call get the same debug line as they do after a CALL
TEST_CASE("DebugLineInfoAfterInlinedCall")
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Lines);

    Luau::CompileOptions options;
    options.optimizationLevel = 2;
    Luau::compileOrThrow(bcb, R"(
local function g(x)
    if x == nil then
        return 1
    end
    return x
end

local function f(a, b)
    return g(a)
        + g(b)
end
)", options);

    CHECK_EQ("\n" + bcb.dumpFunction(1), R"(
3: JUMPXEQKNIL R0 L0 NOT
4: LOADN R3 1
4: JUMP L1
6: L0: MOVE R3 R0
3: L1: JUMPXEQKNIL R1 L2 NOT
4: LOADN R4 1
4: JUMP L3
6: L2: MOVE R4 R1
11: L3: ADD R2 R3 R4
11: RETURN R2 1
)");
}

TEST_CASE("DebugSource")
{
    const char* source = R"(
local kSelectedBiomes = {
    ['Mountains'] = true,
    ['Canyons'] = true,
    ['Dunes'] = true,
    ['Arctic'] = true,
    ['Lavaflow'] = true,
    ['Hills'] = true,
    ['Plains'] = true,
    ['Marsh'] = true,
    ['Water'] = true,
}
local result = ""
for k in pairs(kSelectedBiomes) do
    result = result .. k
end
return result
)";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Source);
    bcb.setDumpSource(source);

    Luau::compileOrThrow(bcb, source);

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
    2: local kSelectedBiomes = {
NEWTABLE R0 16 0
    3:     ['Mountains'] = true,
LOADB R1 1
SETTABLEKS R1 R0 K0 ['Mountains']
    4:     ['Canyons'] = true,
LOADB R1 1
SETTABLEKS R1 R0 K1 ['Canyons']
    5:     ['Dunes'] = true,
LOADB R1 1
SETTABLEKS R1 R0 K2 ['Dunes']
    6:     ['Arctic'] = true,
LOADB R1 1
SETTABLEKS R1 R0 K3 ['Arctic']
    7:     ['Lavaflow'] = true,
LOADB R1 1
SETTABLEKS R1 R0 K4 ['Lavaflow']
    8:     ['Hills'] = true,
LOADB R1 1
SETTABLEKS R1 R0 K5 ['Hills']
    9:     ['Plains'] = true,
LOADB R1 1
SETTABLEKS R1 R0 K6 ['Plains']
   10:     ['Marsh'] = true,
LOADB R1 1
SETTABLEKS R1 R0 K7 ['Marsh']
   11:     ['Water'] = true,
LOADB R1 1
SETTABLEKS R1 R0 K8 ['Water']
   13: local result = ""
LOADK R1 K9 ['']
   14: for k in pairs(kSelectedBiomes) do
GETIMPORT R2 11 [pairs]
MOVE R3 R0
CALL R2 1 3
FORGPREP_NEXT R2 L1
   15:     result = result .. k
L0: MOVE R7 R1
MOVE R8 R5
CONCAT R1 R7 R8
   14: for k in pairs(kSelectedBiomes) do
L1: FORGLOOP R2 L0 1
   17: return result
RETURN R1 1
)");
}

TEST_CASE("DebugLocals")
{

    const char* source = R"(
function foo(e, f)
    local a = 1
    for i=1,3 do
        print(i)
    end
    for k,v in pairs() do
        print(k, v)
    end
    do
        local b = 2
        print(b)
    end
    do
        local c = 2
        print(b)
    end
    local function inner()
        return inner, a
    end
    return a
end
)";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Lines | Luau::BytecodeBuilder::Dump_Locals);
    bcb.setDumpSource(source);

    Luau::CompileOptions options;
    options.debugLevel = 2;

    Luau::compileOrThrow(bcb, source, options);

    CHECK_EQ("\n" + bcb.dumpFunction(1), R"(
local 0: reg 5, start pc 5 line 5, end pc 8 line 5
local 1: reg 6, start pc 14 line 8, end pc 18 line 8
local 2: reg 7, start pc 14 line 8, end pc 18 line 8
local 3: reg 3, start pc 22 line 12, end pc 25 line 12
local 4: reg 3, start pc 27 line 16, end pc 31 line 16
local 5: reg 0, start pc 0 line 3, end pc 35 line 21
local 6: reg 1, start pc 0 line 3, end pc 35 line 21
local 7: reg 2, start pc 1 line 4, end pc 35 line 21
local 8: reg 3, start pc 35 line 21, end pc 35 line 21
3: LOADN R2 1
4: LOADN R5 1
4: LOADN R3 3
4: LOADN R4 1
4: FORNPREP R3 L1
5: L0: GETIMPORT R6 1 [print]
5: MOVE R7 R5
5: CALL R6 1 0
4: FORNLOOP R3 L0
7: L1: GETIMPORT R3 3 [pairs]
7: CALL R3 0 3
7: FORGPREP_NEXT R3 L3
8: L2: GETIMPORT R8 1 [print]
8: MOVE R9 R6
8: MOVE R10 R7
8: CALL R8 2 0
7: L3: FORGLOOP R3 L2 2
11: LOADN R3 2
12: GETIMPORT R4 1 [print]
12: LOADN R5 2
12: CALL R4 1 0
15: LOADN R3 2
16: GETIMPORT R4 1 [print]
16: GETIMPORT R5 5 [b]
16: CALL R4 1 0
18: NEWCLOSURE R3 P0
18: CAPTURE VAL R3
18: CAPTURE VAL R2
21: RETURN R2 1
)");
}

TEST_CASE("DebugLocals2")
{
    const char* source = R"(
function foo(x)
    repeat
        local a, b
    until true
end
)";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Lines | Luau::BytecodeBuilder::Dump_Locals);
    bcb.setDumpSource(source);

    Luau::CompileOptions options;
    options.debugLevel = 2;

    Luau::compileOrThrow(bcb, source, options);

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
local 0: reg 1, start pc 2 line 6, no live range
local 1: reg 2, start pc 2 line 6, no live range
local 2: reg 0, start pc 0 line 4, end pc 2 line 6
4: LOADNIL R1
4: LOADNIL R2
6: RETURN R0 0
)");
}

TEST_CASE("DebugLocals3")
{
    const char* source = R"(
function foo(x)
    repeat
        local a, b
        do continue end
        local c, d = 2
    until true
end
)";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Lines | Luau::BytecodeBuilder::Dump_Locals);
    bcb.setDumpSource(source);

    Luau::CompileOptions options;
    options.debugLevel = 2;

    Luau::compileOrThrow(bcb, source, options);

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
local 0: reg 3, start pc 5 line 8, no live range
local 1: reg 4, start pc 5 line 8, no live range
local 2: reg 1, start pc 2 line 5, end pc 4 line 6
local 3: reg 2, start pc 2 line 5, end pc 4 line 6
local 4: reg 0, start pc 0 line 4, end pc 5 line 8
4: LOADNIL R1
4: LOADNIL R2
5: RETURN R0 0
6: LOADN R3 2
6: LOADNIL R4
8: RETURN R0 0
)");
}

TEST_CASE("DebugLocalsDefaultArguments")
{
    ScopedFastFlag sff{FFlag::LuwuDefaultArguments, true};

    // an error in a default has to name the value that was read, and the parameter therefore counts as a local
    // only after its default is computed
    const char* source = R"(
function f(a, b = missing.n, c = b.n)
    return a, b, c
end
)";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Locals);
    bcb.setDumpSource(source);

    Luau::CompileOptions options;
    options.optimizationLevel = 0;
    options.debugLevel = 2;

    Luau::compileOrThrow(bcb, source, options);

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
local 0: reg 0, start pc 0 line 2, end pc 12 line 3
local 1: reg 1, start pc 6 line 2, end pc 12 line 3
local 2: reg 2, start pc 12 line 3, end pc 12 line 3
JUMPXEQKNIL R1 L0 NOT
GETGLOBAL R1 K0 ['missing']
GETTABLEKS R1 R1 K1 ['n']
L0: JUMPXEQKNIL R2 L1 NOT
GETGLOBAL R2 K2 ['b']
GETTABLEKS R2 R2 K1 ['n']
L1: RETURN R0 3
)");
}

TEST_CASE("DebugLocalsDefaultArgumentsWithManyLocals")
{
    ScopedFastFlag defaults{FFlag::LuwuDefaultArguments, true};
    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    // enough locals in the default to grow the compiler's table of locals while the parameter waits for its debug range
    std::string source = "local function f(a = do\n";
    for (int i = 1; i <= 100; ++i)
        source += "local x" + std::to_string(i) + " = 1\n";
    source += "give x1)\nreturn a\nend\n";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Locals);
    bcb.setDumpSource(source);

    Luau::CompileOptions options;
    options.optimizationLevel = 0;
    options.debugLevel = 2;

    Luau::compileOrThrow(bcb, source, options);

    std::string dump = bcb.dumpFunction(0);

    // the parameter is the last local to close, and its range starts after the two instructions that test for nil,
    // the 100 loads and the move of the result
    CHECK(dump.find("local 100: reg 0, start pc 103 ") != std::string::npos);
}

TEST_CASE("DebugRemarks")
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Remarks);

    uint32_t fid = bcb.beginFunction(0);

    bcb.addDebugRemark("test remark #%d", 1);
    bcb.emitABC(LOP_LOADNIL, 0, 0, 0);
    bcb.addDebugRemark("test remark #%d", 2);
    bcb.addDebugRemark("test remark #%d", 3);
    bcb.emitABC(LOP_RETURN, 0, 1, 0);

    bcb.endFunction(1, 0);

    bcb.setMainFunction(fid);
    bcb.finalize();

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
REMARK test remark #1
LOADNIL R0
REMARK test remark #2
REMARK test remark #3
RETURN R0 0
)");
}

// Luwu pretty bytecode dumps: an inlined call's arguments and body sit under its remark, a call inlined into it one level
// further, and source lines are indented relative to the function they're in
TEST_CASE("PrettyDumpIndentsInlinedCalls")
{
    const char* source = R"(
local function clamp(n, low)
    if n < low then
        return low
    end
    return n
end

local function scaled(n)
    local clamped = clamp(n, 0)
    return clamped * 2
end

return function(t)
    local result = scaled(t.n)
    return result
end
)";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(
        Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Source | Luau::BytecodeBuilder::Dump_Remarks |
        Luau::BytecodeBuilder::Dump_Pretty
    );
    bcb.setDumpSource(source);

    Luau::CompileOptions options;
    options.optimizationLevel = 2;
    Luau::compileOrThrow(bcb, source, options);

    CHECK_EQ("\n" + bcb.dumpFunction(2), R"(
    REMARK inlining succeeded: scaled (cost 6, profit 1.50x, depth 0)
    15:     local result = scaled(t.n)
        GETTABLEKS R2 R0 K0 ['n']
        REMARK inlining succeeded: clamp (cost 2, profit 2.50x, depth 1)
            3:     if n < low then
            LOADN R4 0
            JUMPIFNOTLT R2 R4 L0
            4:         return low
            LOADN R3 0
            JUMP L1
            6:     return n
            L0: MOVE R3 R2
        11:     return clamped * 2
        L1: MULK R1 R3 K1 [2]
    16:     return result
    RETURN R1 1
)");
}

TEST_CASE("DebugTypes")
{

    const char* source = R"(
local up: number = 2

function foo(e: vector, f: mat3, g: sequence)
    local h = e * e

    for i=1,3 do
        print(i)
    end

    print(e * f)
    print(g)
    print(h)

    up += a
    return a
end
)";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Types);
    bcb.setDumpSource(source);

    Luau::CompileOptions options;
    options.vectorCtor = "vector";
    options.vectorType = "vector";

    options.typeInfoLevel = 1;

    static const char* kUserdataCompileTypes[] = {"vec2", "color", "mat3", nullptr};
    options.userdataTypes = kUserdataCompileTypes;

    Luau::compileOrThrow(bcb, source, options);

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
R0: vector [argument]
R1: mat3 [argument]
R2: userdata [argument]
U0: number
R6: number from 1 to 9
R3: vector from 0 to 30
MUL R3 R0 R0
LOADN R6 1
LOADN R4 3
LOADN R5 1
FORNPREP R4 L1
L0: GETIMPORT R7 1 [print]
MOVE R8 R6
CALL R7 1 0
FORNLOOP R4 L0
L1: GETIMPORT R4 1 [print]
MUL R5 R0 R1
CALL R4 1 0
GETIMPORT R4 1 [print]
MOVE R5 R2
CALL R4 1 0
GETIMPORT R4 1 [print]
MOVE R5 R3
CALL R4 1 0
GETUPVAL R4 0
GETIMPORT R5 3 [a]
ADD R4 R4 R5
SETUPVAL R4 0
GETIMPORT R4 3 [a]
RETURN R4 1
)");
}

TEST_CASE("CostModelRemarks")
{

    CHECK_EQ(
        compileWithRemarks(R"(
local a, b = ...

local function foo(x)
    return(math.abs(x))
end

return foo(a) + foo(assert(b))
)"),
        R"(
local a, b = ...

local function foo(x)
    -- remark: builtin math.abs/1
    return(math.abs(x))
end

-- remark: builtin assert/1
-- remark: inlining succeeded: foo (cost 2, profit 2.50x, depth 0)
return foo(a) + foo(assert(b))
)"
    );

    CHECK_EQ(
        compileWithRemarks(R"(
local value = true

local function foo()
    return value
end

return foo()
)"),
        R"(
local value = true

local function foo()
    return value
end

-- remark: inlining succeeded: foo (cost 0, profit 3.00x, depth 0)
return foo()
)"
    );

    CHECK_EQ(
        compileWithRemarks(R"(
local value = true

local function foo()
    return not value
end

return foo()
)"),
        R"(
local value = true

local function foo()
    return not value
end

-- remark: inlining succeeded: foo (cost 0, profit 3.00x, depth 0)
return foo()
)"
    );

    CHECK_EQ(
        compileWithRemarks(R"(
local function foo()
    local s = 0
    for i = 1, 100 do s += i end
    return s
end

return foo()
)"),
        R"(
local function foo()
    local s = 0
    -- remark: loop unroll failed: too many iterations (100)
    for i = 1, 100 do s += i end
    return s
end

-- remark: inlining failed: foo is too expensive (cost 127, profit 1.02x)
return foo()
)"
    );

    CHECK_EQ(
        compileWithRemarks(R"(
local function foo()
    local s = 0
    for i = 1, 4 * 25 do s += i end
    return s
end

return foo()
)"),
        R"(
local function foo()
    local s = 0
    -- remark: loop unroll failed: too many iterations (100)
    for i = 1, 4 * 25 do s += i end
    return s
end

-- remark: inlining failed: foo is too expensive (cost 127, profit 1.02x)
return foo()
)"
    );

    CHECK_EQ(
        compileWithRemarks(R"(
local x = ...
local function test(a)
    while a < 0 do
        a += 1
    end
    for i=10,1,-1 do
        a += 1
    end
    for i in pairs({}) do
        a += 1
        if a % 2 == 0 then continue end
    end
    repeat
        a += 1
        if a % 2 == 0 then break end
    until a > 10
    return a
end
local a = test(x)
local b = test(2)
)"),
        R"(
local x = ...
local function test(a)
    while a < 0 do
        a += 1
    end
    -- remark: loop unroll succeeded (iterations 10, cost 10, profit 2.00x)
    for i=10,1,-1 do
        a += 1
    end
    -- remark: allocation: table hash 0
    for i in pairs({}) do
        a += 1
        if a % 2 == 0 then continue end
    end
    repeat
        a += 1
        if a % 2 == 0 then break end
    until a > 10
    return a
end
-- remark: inlining failed: test is too expensive (cost 76, profit 1.03x)
local a = test(x)
-- remark: inlining failed: test is too expensive (cost 73, profit 1.08x)
local b = test(2)
)"
    );

    CHECK_EQ(
        compileWithRemarks(R"(
local b = buffer.create(128)
local x, y, z, w, u, v = ...

local function writeMany(buf, offset, x, y, z, w, u, v)
    buffer.writef32(buf, offset, x)
    buffer.writef32(buf, offset + 4, y)
    buffer.writef32(buf, offset + 8, z)
    buffer.writef32(buf, offset + 12, w)
    buffer.writef32(buf, offset + 16, u)
    buffer.writef32(buf, offset + 20, v)
end

writeMany(b, 0, x, y, z, w, u, v)
return b
)"),
        R"(
local b = buffer.create(128)
local x, y, z, w, u, v = ...

local function writeMany(buf, offset, x, y, z, w, u, v)
    -- remark: builtin buffer.writef32/3
    buffer.writef32(buf, offset, x)
    -- remark: builtin buffer.writef32/3
    buffer.writef32(buf, offset + 4, y)
    -- remark: builtin buffer.writef32/3
    buffer.writef32(buf, offset + 8, z)
    -- remark: builtin buffer.writef32/3
    buffer.writef32(buf, offset + 12, w)
    -- remark: builtin buffer.writef32/3
    buffer.writef32(buf, offset + 16, u)
    -- remark: builtin buffer.writef32/3
    buffer.writef32(buf, offset + 20, v)
end

-- remark: inlining succeeded: writeMany (cost 12, profit 1.66x, depth 0)
writeMany(b, 0, x, y, z, w, u, v)
return b
)"
    );
}

TEST_CASE("AssignmentConflict")
{
    // assignments are left to right
    CHECK_EQ("\n" + compileFunction0("local a, b a, b = 1, 2"), R"(
LOADNIL R0
LOADNIL R1
LOADN R0 1
LOADN R1 2
RETURN R0 0
)");

    // if assignment of a local invalidates a direct register reference in later assignments, the value is assigned to a temp register first
    CHECK_EQ("\n" + compileFunction0("local a a, a[1] = 1, 2"), R"(
LOADNIL R0
LOADN R1 1
LOADN R2 2
SETTABLEN R2 R0 1
MOVE R0 R1
RETURN R0 0
)");

    // note that this doesn't happen if the local assignment happens last naturally
    CHECK_EQ("\n" + compileFunction0("local a a[1], a = 1, 2"), R"(
LOADNIL R0
LOADN R2 1
LOADN R1 2
SETTABLEN R2 R0 1
MOVE R0 R1
RETURN R0 0
)");

    // this will happen if assigned register is used in any table expression, including as an object...
    CHECK_EQ("\n" + compileFunction0("local a a, a.foo = 1, 2"), R"(
LOADNIL R0
LOADN R1 1
LOADN R2 2
SETTABLEKS R2 R0 K0 ['foo']
MOVE R0 R1
RETURN R0 0
)");

    // ... or a table index ...
    CHECK_EQ("\n" + compileFunction0("local a a, foo[a] = 1, 2"), R"(
LOADNIL R0
GETIMPORT R1 1 [foo]
LOADN R2 1
LOADN R3 2
SETTABLE R3 R1 R0
MOVE R0 R2
RETURN R0 0
)");

    // ... or both ...
    CHECK_EQ("\n" + compileFunction0("local a a, a[a] = 1, 2"), R"(
LOADNIL R0
LOADN R1 1
LOADN R2 2
SETTABLE R2 R0 R0
MOVE R0 R1
RETURN R0 0
)");

    // ... or both with two different locals ...
    CHECK_EQ("\n" + compileFunction0("local a, b a, b, a[b] = 1, 2, 3"), R"(
LOADNIL R0
LOADNIL R1
LOADN R2 1
LOADN R3 2
LOADN R4 3
SETTABLE R4 R0 R1
MOVE R0 R2
MOVE R1 R3
RETURN R0 0
)");

    // however note that if it participates in an expression on the left hand side, there's no point reassigning it since we'd compute the expr value
    // into a temp register
    CHECK_EQ("\n" + compileFunction0("local a a, foo[a + 1] = 1, 2"), R"(
LOADNIL R0
GETIMPORT R1 1 [foo]
ADDK R2 R0 K2 [1]
LOADN R0 1
LOADN R3 2
SETTABLE R3 R1 R2
RETURN R0 0
)");
}

TEST_CASE("FastcallBytecode")
{
    // direct global call
    CHECK_EQ("\n" + compileFunction0("return math.abs(-5)"), R"(
LOADN R1 -5
FASTCALL1 2 R1 L0
GETIMPORT R0 2 [math.abs]
CALL R0 1 -1
L0: RETURN R0 -1
)");

    // call through a local variable
    CHECK_EQ("\n" + compileFunction0("local abs = math.abs return abs(-5)"), R"(
GETIMPORT R0 2 [math.abs]
LOADN R2 -5
FASTCALL1 2 R2 L0
MOVE R1 R0
CALL R1 1 -1
L0: RETURN R1 -1
)");

    // call through an upvalue
    CHECK_EQ("\n" + compileFunction0("local abs = math.abs function foo() return abs(-5) end return foo()"), R"(
LOADN R1 -5
FASTCALL1 2 R1 L0
GETUPVAL R0 0
CALL R0 1 -1
L0: RETURN R0 -1
)");

    // mutating the global in the script breaks the optimization
    CHECK_EQ("\n" + compileFunction0("math = {} return math.abs(-5)"), R"(
NEWTABLE R0 0 0
SETGLOBAL R0 K0 ['math']
GETGLOBAL R0 K0 ['math']
GETTABLEKS R0 R0 K1 ['abs']
LOADN R1 -5
CALL R0 1 -1
RETURN R0 -1
)");

    // mutating the local in the script breaks the optimization
    CHECK_EQ("\n" + compileFunction0("local abs = math.abs abs = nil return abs(-5)"), R"(
GETIMPORT R0 2 [math.abs]
LOADNIL R0
MOVE R1 R0
LOADN R2 -5
CALL R1 1 -1
RETURN R1 -1
)");

    // mutating the global in the script breaks the optimization, even if you do this after computing the local (for simplicity)
    CHECK_EQ("\n" + compileFunction0("local abs = math.abs math = {} return abs(-5)"), R"(
GETGLOBAL R0 K0 ['math']
GETTABLEKS R0 R0 K1 ['abs']
NEWTABLE R1 0 0
SETGLOBAL R1 K0 ['math']
MOVE R1 R0
LOADN R2 -5
CALL R1 1 -1
RETURN R1 -1
)");
}

TEST_CASE("Fastcall3")
{
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local a, b, c = ...
return math.min(a, b, c) + math.clamp(a, b, c)
)"),
        R"(
GETVARARGS R0 3
FASTCALL3 19 R0 R1 R2 L0
MOVE R5 R0
MOVE R6 R1
MOVE R7 R2
GETIMPORT R4 2 [math.min]
CALL R4 3 1
L0: FASTCALL3 46 R0 R1 R2 L1
MOVE R6 R0
MOVE R7 R1
MOVE R8 R2
GETIMPORT R5 4 [math.clamp]
CALL R5 3 1
L1: ADD R3 R4 R5
RETURN R3 1
)"
    );
}

TEST_CASE("FastcallSelect")
{
    // select(_, ...) compiles to a builtin call
    CHECK_EQ("\n" + compileFunction0("return (select('#', ...))"), R"(
LOADK R1 K0 ['#']
FASTCALL1 57 R1 L0
GETIMPORT R0 2 [select]
GETVARARGS R2 -1
CALL R0 -1 1
L0: RETURN R0 1
)");

    // more complex example: select inside a for loop bound + select from a iterator
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local sum = 0
for i=1, select('#', ...) do
    sum += select(i, ...)
end
return sum
)"),
        R"(
LOADN R0 0
LOADN R3 1
LOADK R5 K0 ['#']
FASTCALL1 57 R5 L0
GETIMPORT R4 2 [select]
GETVARARGS R6 -1
CALL R4 -1 1
L0: MOVE R1 R4
LOADN R2 1
FORNPREP R1 L3
L1: FASTCALL1 57 R3 L2
GETIMPORT R4 2 [select]
MOVE R5 R3
GETVARARGS R6 -1
CALL R4 -1 1
L2: ADD R0 R0 R4
FORNLOOP R1 L1
L3: RETURN R0 1
)"
    );

    // currently we assume a single value return to avoid dealing with stack resizing
    CHECK_EQ("\n" + compileFunction0("return select('#', ...)"), R"(
GETIMPORT R0 1 [select]
LOADK R1 K2 ['#']
GETVARARGS R2 -1
CALL R0 -1 -1
RETURN R0 -1
)");

    // note that select with a non-variadic second argument doesn't get optimized
    CHECK_EQ("\n" + compileFunction0("return select('#')"), R"(
GETIMPORT R0 1 [select]
LOADK R1 K2 ['#']
CALL R0 1 -1
RETURN R0 -1
)");

    // note that select with a non-variadic second argument doesn't get optimized
    CHECK_EQ("\n" + compileFunction0("return select('#', foo())"), R"(
GETIMPORT R0 1 [select]
LOADK R1 K2 ['#']
GETIMPORT R2 4 [foo]
CALL R2 0 -1
CALL R0 -1 -1
RETURN R0 -1
)");
}

TEST_CASE("LotsOfParameters")
{
    const char* source = R"(
select("#",1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1)
)";

    try
    {
        Luau::BytecodeBuilder bcb;
        Luau::compileOrThrow(bcb, source);
        CHECK(!"Expected exception");
    }
    catch (std::exception& e)
    {
        CHECK_EQ(std::string(e.what()), "Out of registers when trying to allocate 265 registers: exceeded limit 255");
    }
}

TEST_CASE("LotsOfIndexers")
{
    const char* source = R"(
function u(t)for t in s(t[l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l],l)do end
end
)";

    try
    {
        Luau::BytecodeBuilder bcb;
        Luau::compileOrThrow(bcb, source);
        CHECK(!"Expected exception");
    }
    catch (std::exception& e)
    {
        CHECK_EQ(std::string(e.what()), "Out of registers when trying to allocate 1 registers: exceeded limit 255");
    }
}

TEST_CASE("LotsOfAssignments1")
{
    const char* source = R"(
g01,g02,g03,g04,g05,g06,g07,g08,g09,g0a,g0b,g0c,g0d,g0e,g0f,g10,g11,g12,g13,g14,g15,g16,g17,g18,g19,g1a,g1b,g1c,g1d,g1e,g1f,g20,g21,g22,g23,g24,g25,g26,g27,g28,g29,g2a,g2b,g2c,g2d,g2e,g2f,g30,g31,g32,g33,g34,g35,g36,g37,g38,g39,g3a,g3b,g3c,g3d,g3e,g3f,g40,g41,g42,g43,g44,g45,g46,g47,g48,g49,g4a,g4b,g4c,g4d,g4e,g4f,g50,g51,g52,g53,g54,g55,g56,g57,g58,g59,g5a,g5b,g5c,g5d,g5e,g5f,g60,g61,g62,g63,g64,g65,g66,g67,g68,g69,g6a,g6b,g6c,g6d,g6e,g6f,g70,g71,g72,g73,g74,g75,g76,g77,g78,g79,g7a,g7b,g7c,g7d,g7e,g7f,g80,g81,g82,g83,g84,g85,g86,g87,g88,g89,g8a,g8b,g8c,g8d,g8e,g8f,g90,g91,g92,g93,g94,g95,g96,g97,g98,g99,g9a,g9b,g9c,g9d,g9e,g9f,ga0,ga1,ga2,ga3,ga4,ga5,ga6,ga7,ga8,ga9,gaa,gab,gac,gad,gae,gaf,gb0,gb1,gb2,gb3,gb4,gb5,gb6,gb7,gb8,gb9,gba,gbb,gbc,gbd,gbe,gbf,gc0,gc1,gc2,gc3,gc4,gc5,gc6,gc7,gc8,gc9,gca,gcb,gcc,gcd,gce,gcf,gd0,gd1,gd2,gd3,gd4,gd5,gd6,gd7,gd8,gd9,gda,gdb,gdc,gdd,gde,gdf,ge0,ge1,ge2,ge3,ge4,ge5,ge6,ge7,ge8,ge9,gea,geb,gec,ged,gee,gef,gf0,gf1,gf2,gf3,gf4,gf5,gf6,gf7,gf8,gf9,gfa,gfb,gfc,gfd,gfe,gff = (function() return 1 end)()
)";

    try
    {
        Luau::BytecodeBuilder bcb;
        Luau::compileOrThrow(bcb, source);
        CHECK(!"Expected exception");
    }
    catch (std::exception& e)
    {
        CHECK_EQ(std::string(e.what()), "Exceeded result count limit; simplify the code to compile");
    }
}

TEST_CASE("LotsOfAssignments2")
{
    const char* source = R"(
g01,g02,g03,g04,g05,g06,g07,g08,g09,g0a,g0b,g0c,g0d,g0e,g0f,g10,g11,g12,g13,g14,g15,g16,g17,g18,g19,g1a,g1b,g1c,g1d,g1e,g1f,g20,g21,g22,g23,g24,g25,g26,g27,g28,g29,g2a,g2b,g2c,g2d,g2e,g2f,g30,g31,g32,g33,g34,g35,g36,g37,g38,g39,g3a,g3b,g3c,g3d,g3e,g3f,g40,g41,g42,g43,g44,g45,g46,g47,g48,g49,g4a,g4b,g4c,g4d,g4e,g4f,g50,g51,g52,g53,g54,g55,g56,g57,g58,g59,g5a,g5b,g5c,g5d,g5e,g5f,g60,g61,g62,g63,g64,g65,g66,g67,g68,g69,g6a,g6b,g6c,g6d,g6e,g6f,g70,g71,g72,g73,g74,g75,g76,g77,g78,g79,g7a,g7b,g7c,g7d,g7e,g7f,g80,g81,g82,g83,g84,g85,g86,g87,g88,g89,g8a,g8b,g8c,g8d,g8e,g8f,g90,g91,g92,g93,g94,g95,g96,g97,g98,g99,g9a,g9b,g9c,g9d,g9e,g9f,ga0,ga1,ga2,ga3,ga4,ga5,ga6,ga7,ga8,ga9,gaa,gab,gac,gad,gae,gaf,gb0,gb1,gb2,gb3,gb4,gb5,gb6,gb7,gb8,gb9,gba,gbb,gbc,gbd,gbe,gbf,gc0,gc1,gc2,gc3,gc4,gc5,gc6,gc7,gc8,gc9,gca,gcb,gcc,gcd,gce,gcf,gd0,gd1,gd2,gd3,gd4,gd5,gd6,gd7,gd8,gd9,gda,gdb,gdc,gdd,gde,gdf,ge0,ge1,ge2,ge3,ge4,ge5,ge6,ge7,ge8,ge9,gea,geb,gec,ged,gee,gef,gf0,gf1,gf2,gf3,gf4,gf5,gf6,gf7,gf8,gf9,gfa,gfb,gfc,gfd,gfe,gff,g00 = ...
)";

    try
    {
        Luau::BytecodeBuilder bcb;
        Luau::compileOrThrow(bcb, source);
        CHECK(!"Expected exception");
    }
    catch (std::exception& e)
    {
        CHECK_EQ(std::string(e.what()), "Out of registers when trying to allocate 256 registers: exceeded limit 255");
    }
}

TEST_CASE("LotsOfReturns")
{
    const char* source = R"(
return 0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4
)";

    try
    {
        Luau::BytecodeBuilder bcb;
        Luau::compileOrThrow(bcb, source);
        CHECK(!"Expected exception");
    }
    catch (std::exception& e)
    {
        CHECK_EQ(std::string(e.what()), "Exceeded return count limit; simplify the code to compile");
    }
}

TEST_CASE("AsConstant")
{
    const char* source = R"(
--!strict
return (1 + 2) :: number
)";

    Luau::CompileOptions options;
    Luau::ParseOptions parseOptions;

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
    Luau::compileOrThrow(bcb, source, options, parseOptions);

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
LOADN R0 3
RETURN R0 1
)");
}

TEST_CASE("PreserveNegZero")
{
    CHECK_EQ("\n" + compileFunction0("return 0"), R"(
LOADN R0 0
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("return -0"), R"(
LOADK R0 K0 [-0]
RETURN R0 1
)");
}

TEST_CASE("CaptureImmutable")
{
    // capture argument: note capture by value
    CHECK_EQ("\n" + compileFunction("function foo(a, b) return function() return a end end", 1), R"(
NEWCLOSURE R2 P0
CAPTURE VAL R0
RETURN R2 1
)");

    // capture mutable argument: note capture by reference + close
    CHECK_EQ("\n" + compileFunction("function foo(a, b) a = 1 return function() return a end end", 1), R"(
LOADN R0 1
NEWCLOSURE R2 P0
CAPTURE REF R0
CLOSEUPVALS R0
RETURN R2 1
)");

    // capture two arguments, one mutable, one immutable
    CHECK_EQ("\n" + compileFunction("function foo(a, b) a = 1 return function() return a + b end end", 1), R"(
LOADN R0 1
NEWCLOSURE R2 P0
CAPTURE REF R0
CAPTURE VAL R1
CLOSEUPVALS R0
RETURN R2 1
)");

    // capture self
    CHECK_EQ("\n" + compileFunction("function bar:foo(a, b) return function() return self end end", 1), R"(
NEWCLOSURE R3 P0
CAPTURE VAL R0
RETURN R3 1
)");

    // capture mutable self (who mutates self?!?)
    CHECK_EQ("\n" + compileFunction("function bar:foo(a, b) self = 42 return function() return self end end", 1), R"(
LOADN R0 42
NEWCLOSURE R3 P0
CAPTURE REF R0
CLOSEUPVALS R0
RETURN R3 1
)");

    // capture upvalue: one mutable, one immutable
    CHECK_EQ("\n" + compileFunction("local a, b = math.rand() a = 42 function foo() return function() return a + b end end", 1), R"(
NEWCLOSURE R0 P0
CAPTURE UPVAL U0
CAPTURE UPVAL U1
RETURN R0 1
)");

    // recursive capture
    CHECK_EQ("\n" + compileFunction("local function foo() return foo() end", 1), R"(
DUPCLOSURE R0 K0 ['foo']
CAPTURE VAL R0
RETURN R0 0
)");

    // multi-level recursive capture
    CHECK_EQ("\n" + compileFunction("local function foo() return function() return foo() end end", 1), R"(
DUPCLOSURE R0 K0 []
CAPTURE UPVAL U0
RETURN R0 1
)");

    // multi-level recursive capture where function isn't top-level
    // note: this should probably be optimized to DUPCLOSURE but doing that requires a different upval tracking flow in the compiler
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo()
    local function bar()
        return function() return bar() end
    end
end
)",
                   1
               ),
        R"(
NEWCLOSURE R0 P0
CAPTURE UPVAL U0
RETURN R0 1
)"
    );

    // capture mutated table
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo()
    local t = {}
    t[1] = 42
    return function() return t end
end
)",
                   1
               ),
        R"(
NEWTABLE R0 0 1
LOADN R1 42
SETTABLEN R1 R0 1
NEWCLOSURE R1 P0
CAPTURE VAL R0
RETURN R1 1
)"
    );
}

TEST_CASE("OutOfLocals")
{
    std::string source;

    for (int i = 0; i < 200; ++i)
    {
        formatAppend(source, "local foo%d\n", i);
    }

    source += "local bar\n";

    Luau::CompileOptions options;
    options.debugLevel = 2; // make sure locals aren't elided by requesting their debug info

    try
    {
        Luau::BytecodeBuilder bcb;
        Luau::compileOrThrow(bcb, source, options);

        CHECK(!"Expected CompileError");
    }
    catch (Luau::CompileError& e)
    {
        CHECK_EQ(e.getLocation().begin.line + 1, 201);
        CHECK_EQ(std::string(e.what()), "Out of local registers when trying to allocate bar: exceeded limit 200");
    }
}

TEST_CASE("OutOfUpvalues")
{
    std::string source;

    for (int i = 0; i < 150; ++i)
    {
        formatAppend(source, "local foo%d\n", i);
        formatAppend(source, "foo%d = 42\n", i);
    }

    source += "function foo()\n";

    for (int i = 0; i < 150; ++i)
    {
        formatAppend(source, "local bar%d\n", i);
        formatAppend(source, "bar%d = 42\n", i);
    }

    source += "function bar()\n";

    for (int i = 0; i < 150; ++i)
    {
        formatAppend(source, "print(foo%d, bar%d)\n", i, i);
    }

    source += "end\nend\n";

    try
    {
        Luau::BytecodeBuilder bcb;
        Luau::compileOrThrow(bcb, source);

        CHECK(!"Expected CompileError");
    }
    catch (Luau::CompileError& e)
    {
        CHECK_EQ(e.getLocation().begin.line + 1, 201);
        CHECK_EQ(std::string(e.what()), "Out of upvalue registers when trying to allocate foo100: exceeded limit 200");
    }
}

TEST_CASE("OutOfRegisters")
{
    std::string source;

    source += "print(\n";

    for (int i = 0; i < 150; ++i)
    {
        formatAppend(source, "%d,\n", i);
    }

    source += "table.pack(\n";

    for (int i = 0; i < 150; ++i)
    {
        formatAppend(source, "%d,\n", i);
    }

    source += "42))\n";

    try
    {
        Luau::BytecodeBuilder bcb;
        Luau::compileOrThrow(bcb, source);

        CHECK(!"Expected CompileError");
    }
    catch (Luau::CompileError& e)
    {
        CHECK_EQ(e.getLocation().begin.line + 1, 152);
        CHECK_EQ(std::string(e.what()), "Out of registers when trying to allocate 152 registers: exceeded limit 255");
    }
}

TEST_CASE("FastCallImportFallback")
{
    std::string source = "local t = {}\n";

    // we need to exhaust the 10-bit constant space to block GETIMPORT from being emitted
    for (int i = 1; i <= 1024; ++i)
    {
        formatAppend(source, "t[%d] = \"%d\"\n", i, i);
    }

    source += "return math.abs(-1)\n";

    std::string code = compileFunction0(source.c_str());

    std::vector<std::string_view> insns = Luau::split(code, '\n');

    std::string fragment;
    for (size_t i = 9; i > 1; --i)
    {
        fragment += std::string(insns[insns.size() - i]);
        fragment += "\n";
    }

    // note: it's important that GETGLOBAL below doesn't overwrite R2 or any register after
    CHECK_EQ("\n" + fragment, R"(
LOADN R1 1024
LOADK R2 K1023 ['1024']
SETTABLE R2 R0 R1
LOADN R2 -1
FASTCALL1 2 R2 L0
GETGLOBAL R1 K1024 ['math']
GETTABLEKS R1 R1 K1025 ['abs']
CALL R1 1 -1
)");
}

TEST_CASE("FastCallUpvalueFallback")
{
    // note: it's important that GETUPVAL below doesn't overwrite R2 or any register after
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local string = string

local function foo(t)
    return string.char(table.unpack(t))
end
)",
                   0,
                   2
               ),
        R"(
FASTCALL1 53 R0 L0
MOVE R3 R0
GETIMPORT R2 2 [table.unpack]
CALL R2 1 -1
L0: FASTCALL 42 L1
GETUPVAL R1 0
GETTABLEKS R1 R1 K3 ['char']
CALL R1 -1 1
L1: RETURN R1 1
)"
    );
}

TEST_CASE("CompoundAssignment")
{
    // globals vs constants
    CHECK_EQ("\n" + compileFunction0("a += 1"), R"(
GETGLOBAL R0 K0 ['a']
ADDK R0 R0 K1 [1]
SETGLOBAL R0 K0 ['a']
RETURN R0 0
)");

    // globals vs expressions
    CHECK_EQ("\n" + compileFunction0("a -= a"), R"(
GETGLOBAL R0 K0 ['a']
GETGLOBAL R1 K0 ['a']
SUB R0 R0 R1
SETGLOBAL R0 K0 ['a']
RETURN R0 0
)");

    // locals vs constants
    CHECK_EQ("\n" + compileFunction0("local a = 1 a *= 2"), R"(
LOADN R0 1
MULK R0 R0 K0 [2]
RETURN R0 0
)");

    // locals vs locals
    CHECK_EQ("\n" + compileFunction0("local a = 1 a /= a"), R"(
LOADN R0 1
DIV R0 R0 R0
RETURN R0 0
)");

    // locals vs expressions
    CHECK_EQ("\n" + compileFunction0("local a = 1 a /= a + 1"), R"(
LOADN R0 1
ADDK R1 R0 K0 [1]
DIV R0 R0 R1
RETURN R0 0
)");

    // upvalues
    CHECK_EQ("\n" + compileFunction0("local a = 1 function foo() a += 4 end"), R"(
GETUPVAL R0 0
ADDK R0 R0 K0 [4]
SETUPVAL R0 0
RETURN R0 0
)");

    // table variants (indexed by string, number, variable)
    CHECK_EQ("\n" + compileFunction0("local a = {} a.foo += 5"), R"(
NEWTABLE R0 0 0
GETTABLEKS R1 R0 K0 ['foo']
ADDK R1 R1 K1 [5]
SETTABLEKS R1 R0 K0 ['foo']
RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a = {} a[1] += 5"), R"(
NEWTABLE R0 0 0
GETTABLEN R1 R0 1
ADDK R1 R1 K0 [5]
SETTABLEN R1 R0 1
RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a = {} a[a] += 5"), R"(
NEWTABLE R0 0 0
GETTABLE R1 R0 R0
ADDK R1 R1 K0 [5]
SETTABLE R1 R0 R0
RETURN R0 0
)");

    // left hand side is evaluated once
    CHECK_EQ("\n" + compileFunction0("foo()[bar()] += 5"), R"(
GETIMPORT R0 1 [foo]
CALL R0 0 1
GETIMPORT R1 3 [bar]
CALL R1 0 1
GETTABLE R2 R0 R1
ADDK R2 R2 K4 [5]
SETTABLE R2 R0 R1
RETURN R0 0
)");
}

TEST_CASE("CompoundAssignmentConcat")
{
    // basic concat
    CHECK_EQ("\n" + compileFunction0("local a = '' a ..= 'a'"), R"(
LOADK R0 K0 ['']
MOVE R1 R0
LOADK R2 K1 ['a']
CONCAT R0 R1 R2
RETURN R0 0
)");

    // concat chains
    CHECK_EQ("\n" + compileFunction0("local a = '' a ..= 'a' .. 'b'"), R"(
LOADK R0 K0 ['']
MOVE R1 R0
LOADK R2 K1 ['a']
LOADK R3 K2 ['b']
CONCAT R0 R1 R3
RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a = '' a ..= 'a' .. 'b' .. 'c'"), R"(
LOADK R0 K0 ['']
MOVE R1 R0
LOADK R2 K1 ['a']
LOADK R3 K2 ['b']
LOADK R4 K3 ['c']
CONCAT R0 R1 R4
RETURN R0 0
)");

    // concat on non-local
    CHECK_EQ("\n" + compileFunction0("_VERSION ..= 'a' .. 'b'"), R"(
GETGLOBAL R1 K0 ['_VERSION']
LOADK R2 K1 ['a']
LOADK R3 K2 ['b']
CONCAT R0 R1 R3
SETGLOBAL R0 K0 ['_VERSION']
RETURN R0 0
)");
}

TEST_CASE("JumpTrampoline")
{
    std::string source;
    source += "local sum: number = 0\n";
    source += "for i=1,3 do\n";
    for (int i = 0; i < 10000; ++i)
    {
        source += "sum = sum + i\n";
        source += "if sum > 150000 then break end\n";
    }
    source += "end\n";
    source += "return sum\n";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Locals | Luau::BytecodeBuilder::Dump_Types);

    Luau::CompileOptions options;
    options.debugLevel = 2;
    options.typeInfoLevel = 1;
    Luau::compileOrThrow(bcb, source, options);

    std::stringstream bcs(bcb.dumpFunction(0));

    std::vector<std::string> insns;
    std::string insn;
    while ((std::getline)(bcs, insn))
        insns.push_back(insn);

    // FORNPREP and early JUMPs (break) need to go through a trampoline
    std::string head;
    for (size_t i = 0; i < 20; ++i)
        head += insns[i] + "\n";

    CHECK_EQ("\n" + head, R"(
local 0: reg 3, start pc 8 line 3, end pc 54547 line 20002
local 1: reg 0, start pc 2 line 2, end pc 54551 line 20004
R3: number from 2 to 54548
R0: number from 1 to 54552
LOADN R0 0
LOADN R3 1
LOADN R1 3
LOADN R2 1
JUMP L1
L0: JUMPX L14545
L1: FORNPREP R1 L0
L2: ADD R0 R0 R3
LOADK R4 K0 [150000]
JUMP L4
L3: JUMPX L14545
L4: JUMPIFLT R4 R0 L3
ADD R0 R0 R3
LOADK R4 K0 [150000]
JUMP L6
L5: JUMPX L14545
)");

    // FORNLOOP has to go through a trampoline since the jump is back to the beginning of the function
    // however, late JUMPs (break) don't need a trampoline since the loop end is really close by
    std::string tail;
    for (size_t i = 44543; i < insns.size(); ++i)
        tail += insns[i] + "\n";

    CHECK_EQ("\n" + tail, R"(
LOADK R4 K0 [150000]
JUMPIFLT R4 R0 L14545
ADD R0 R0 R3
LOADK R4 K0 [150000]
JUMPIFLT R4 R0 L14545
ADD R0 R0 R3
LOADK R4 K0 [150000]
JUMPIFLT R4 R0 L14545
JUMP L14544
L14543: JUMPX L2
L14544: FORNLOOP R1 L14543
L14545: RETURN R0 1
)");
}

TEST_CASE("CompileBytecode")
{
    // This is a coverage test, it just exercises bytecode dumping for correct and malformed code
    Luau::compile("return 5");
    Luau::compile("this is not valid lua, right?");
}

TEST_CASE("NestedNamecall")
{

    CHECK_EQ(
        "\n" + compileFunction0(R"(
local obj = ...
return obj:Method(1):Method(2):Method(3)
)"),
        R"(
GETVARARGS R0 1
LOADN R3 1
NAMECALL R1 R0 K0 ['Method']
CALL R1 2 1
LOADN R3 2
NAMECALL R1 R1 K0 ['Method']
CALL R1 2 1
LOADN R3 3
NAMECALL R1 R1 K0 ['Method']
CALL R1 2 -1
RETURN R1 -1
)"
    );
}

TEST_CASE("ElideLocals")
{
    // simple local elision: all locals are constant
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local a, b = 1, 2
return a + b
)"),
        R"(
LOADN R0 3
RETURN R0 1
)"
    );

    // side effecting expressions block local elision
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local a = g()
return a
)"),
        R"(
GETIMPORT R0 1 [g]
CALL R0 0 1
RETURN R0 1
)"
    );

    // ... even if they are not used
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local a = 1, g()
return a
)"),
        R"(
LOADN R0 1
GETIMPORT R1 1 [g]
CALL R1 0 1
RETURN R0 1
)"
    );
}

TEST_CASE("ConstantJumpCompare")
{
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local obj = ...
local b = obj == 1
)"),
        R"(
GETVARARGS R0 1
JUMPXEQKN R0 K0 L0 [1]
LOADB R1 0 +1
L0: LOADB R1 1
L1: RETURN R0 0
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(
local obj = ...
local b = 1 == obj
)"),
        R"(
GETVARARGS R0 1
JUMPXEQKN R0 K0 L0 [1]
LOADB R1 0 +1
L0: LOADB R1 1
L1: RETURN R0 0
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(
local obj = ...
local b = "Hello, Sailor!" == obj
)"),
        R"(
GETVARARGS R0 1
JUMPXEQKS R0 K0 L0 ['Hello, Sailor!']
LOADB R1 0 +1
L0: LOADB R1 1
L1: RETURN R0 0
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(
local obj = ...
local b = nil == obj
)"),
        R"(
GETVARARGS R0 1
JUMPXEQKNIL R0 L0
LOADB R1 0 +1
L0: LOADB R1 1
L1: RETURN R0 0
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(
local obj = ...
local b = true == obj
)"),
        R"(
GETVARARGS R0 1
JUMPXEQKB R0 1 L0
LOADB R1 0 +1
L0: LOADB R1 1
L1: RETURN R0 0
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(
local obj = ...
local b = nil ~= obj
)"),
        R"(
GETVARARGS R0 1
JUMPXEQKNIL R0 L0 NOT
LOADB R1 0 +1
L0: LOADB R1 1
L1: RETURN R0 0
)"
    );

    // table literals should not generate IFEQK variants
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local obj = ...
local b = obj == {}
)"),
        R"(
GETVARARGS R0 1
NEWTABLE R2 0 0
JUMPIFEQ R0 R2 L0
LOADB R1 0 +1
L0: LOADB R1 1
L1: RETURN R0 0
)"
    );
}

TEST_CASE("TableConstantStringIndex")
{
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local t = { a = 2 }
return t['a']
)"),
        R"(
DUPTABLE R0 2
LOADN R1 2
RETURN R1 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(
local t = {}
t['a'] = 2
)"),
        R"(
NEWTABLE R0 0 0
LOADN R1 2
SETTABLEKS R1 R0 K0 ['a']
RETURN R0 0
)"
    );
}

TEST_CASE("DuptableNoConstantPack")
{
    // function has duplicate keys that are not constant fold-able
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = { a = 2, a = function() end, a = 3 }
return t['a']
)",
                   1
               ),
        R"(
DUPTABLE R0 3
LOADN R1 2
SETTABLEKS R1 R0 K0 ['a']
DUPCLOSURE R1 K4 ['a']
SETTABLEKS R1 R0 K0 ['a']
LOADN R1 3
SETTABLEKS R1 R0 K0 ['a']
GETTABLEKS R1 R0 K0 ['a']
RETURN R1 1
)"
    );
}

TEST_CASE("Coverage")
{
    // basic statement coverage
    CHECK_EQ(
        "\n" + compileFunction0Coverage(
                   R"(
print(1)
print(2)
)",
                   1
               ),
        R"(
2: COVERAGE
2: GETIMPORT R0 1 [print]
2: LOADN R1 1
2: CALL R0 1 0
3: COVERAGE
3: GETIMPORT R0 1 [print]
3: LOADN R1 2
3: CALL R0 1 0
4: RETURN R0 0
)"
    );

    // branching
    CHECK_EQ(
        "\n" + compileFunction0Coverage(
                   R"(
if x then
    print(1)
else
    print(2)
end
)",
                   1
               ),
        R"(
2: COVERAGE
2: GETIMPORT R0 1 [x]
2: JUMPIFNOT R0 L0
3: COVERAGE
3: GETIMPORT R0 3 [print]
3: LOADN R1 1
3: CALL R0 1 0
3: RETURN R0 0
5: L0: COVERAGE
5: GETIMPORT R0 3 [print]
5: LOADN R1 2
5: CALL R0 1 0
7: RETURN R0 0
)"
    );

    // branching with comments
    // note that commented lines don't have COVERAGE insns!
    CHECK_EQ(
        "\n" + compileFunction0Coverage(
                   R"(
if x then
    -- first
    print(1)
else
    -- second
    print(2)
end
)",
                   1
               ),
        R"(
2: COVERAGE
2: GETIMPORT R0 1 [x]
2: JUMPIFNOT R0 L0
4: COVERAGE
4: GETIMPORT R0 3 [print]
4: LOADN R1 1
4: CALL R0 1 0
4: RETURN R0 0
7: L0: COVERAGE
7: GETIMPORT R0 3 [print]
7: LOADN R1 2
7: CALL R0 1 0
9: RETURN R0 0
)"
    );

    // expression coverage for table literals
    // note: duplicate COVERAGE instructions are there since we don't deduplicate expr/stat
    CHECK_EQ(
        "\n" + compileFunction0Coverage(
                   R"(
local c = ...
local t = {
    a = 1,
    b = 2,
    c = c
}
)",
                   2
               ),
        R"(
2: COVERAGE
2: COVERAGE
2: GETVARARGS R0 1
3: COVERAGE
3: COVERAGE
3: DUPTABLE R1 5
6: COVERAGE
6: SETTABLEKS R0 R1 K4 ['c']
8: RETURN R0 0
)"
    );
}

TEST_CASE("ConstantClosure")
{
    ScopedFastFlag sff{FFlag::LuwuNoFenv, false};
    // closures without upvalues are created when bytecode is loaded
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
return function() end
)",
                   1
               ),
        R"(
DUPCLOSURE R0 K0 []
RETURN R0 1
)"
    );

    // they can access globals just fine
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
return function() print("hi") end
)",
                   1
               ),
        R"(
DUPCLOSURE R0 K0 []
RETURN R0 1
)"
    );

    // if they need upvalues, we can't create them before running the code (but see SharedClosure test)
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
function test()
    local print = print
    return function() print("hi") end
end
)",
                   1
               ),
        R"(
GETIMPORT R0 1 [print]
NEWCLOSURE R1 P0
CAPTURE VAL R0
RETURN R1 1
)"
    );

    // if they don't need upvalues but we sense that environment may be modified, we disable this to avoid fenv-related identity confusion
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
setfenv(1, {})
return function() print("hi") end
)",
                   1
               ),
        R"(
GETIMPORT R0 1 [setfenv]
LOADN R1 1
NEWTABLE R2 0 0
CALL R0 2 0
NEWCLOSURE R0 P0
RETURN R0 1
)"
    );

    // note that fenv analysis isn't flow-sensitive right now, which is sort of a feature
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
if false then setfenv(1, {}) end
return function() print("hi") end
)",
                   1
               ),
        R"(
NEWCLOSURE R0 P0
RETURN R0 1
)"
    );
}

TEST_CASE("SharedClosure")
{
    // closures can be shared even if functions refer to upvalues, as long as upvalues are top-level
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local val = ...

local function foo()
    return function() return val end
end
)",
                   1
               ),
        R"(
DUPCLOSURE R0 K0 []
CAPTURE UPVAL U0
RETURN R0 1
)"
    );

    // ... as long as the values aren't mutated.
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local val = ...

local function foo()
    return function() return val end
end

val = 5
)",
                   1
               ),
        R"(
NEWCLOSURE R0 P0
CAPTURE UPVAL U0
RETURN R0 1
)"
    );

    // making the upvalue non-toplevel disables the optimization since it's likely that it will change
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(val)
    return function() return val end
end
)",
                   1
               ),
        R"(
NEWCLOSURE R1 P0
CAPTURE VAL R0
RETURN R1 1
)"
    );

    // the upvalue analysis is transitive through local functions, which allows for code reuse to not defeat the optimization
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local val = ...

local function foo()
    local function bar()
        return val
    end

    return function() return bar() end
end
)",
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['bar']
CAPTURE UPVAL U0
DUPCLOSURE R1 K1 []
CAPTURE VAL R0
RETURN R1 1
)"
    );

    // as such, if the upvalue that we reach transitively isn't top-level we fall back to newclosure
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(val)
    local function bar()
        return val
    end

    return function() return bar() end
end
)",
                   2
               ),
        R"(
NEWCLOSURE R1 P0
CAPTURE VAL R0
NEWCLOSURE R2 P1
CAPTURE VAL R1
RETURN R2 1
)"
    );

    // we also allow recursive function captures to share the object, even when it's not top-level
    CHECK_EQ("\n" + compileFunction("function test() local function foo() return foo() end end", 1), R"(
DUPCLOSURE R0 K0 ['foo']
CAPTURE VAL R0
RETURN R0 0
)");

    // multi-level recursive capture where function isn't top-level fails however.
    // note: this should probably be optimized to DUPCLOSURE but doing that requires a different upval tracking flow in the compiler
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo()
    local function bar()
        return function() return bar() end
    end
end
)",
                   1
               ),
        R"(
NEWCLOSURE R0 P0
CAPTURE UPVAL U0
RETURN R0 1
)"
    );

    // top level upvalues inside loops should not be shared -- note that the bytecode below only uses NEWCLOSURE
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
for i=1,10 do
    print(function() return i end)
end

for k,v in pairs(...) do
    print(function() return k end)
end

for i=1,10 do
    local j = i
    print(function() return j end)
end
)",
                   3
               ),
        R"(
LOADN R2 1
LOADN R0 10
LOADN R1 1
FORNPREP R0 L1
L0: GETIMPORT R3 1 [print]
NEWCLOSURE R4 P0
CAPTURE VAL R2
CALL R3 1 0
FORNLOOP R0 L0
L1: GETIMPORT R0 3 [pairs]
GETVARARGS R1 -1
CALL R0 -1 3
FORGPREP_NEXT R0 L3
L2: GETIMPORT R5 1 [print]
NEWCLOSURE R6 P1
CAPTURE VAL R3
CALL R5 1 0
L3: FORGLOOP R0 L2 2
LOADN R2 1
LOADN R0 10
LOADN R1 1
FORNPREP R0 L5
L4: GETIMPORT R3 1 [print]
NEWCLOSURE R4 P2
CAPTURE VAL R2
CALL R3 1 0
FORNLOOP R0 L4
L5: RETURN R0 0
)"
    );
}

TEST_CASE("MutableGlobals")
{
    const char* source = R"(
print()
Game.print()
Workspace.print()
_G.print()
game.print()
plugin.print()
script.print()
shared.print()
workspace.print()
)";

    // Check Roblox globals are no longer here
    CHECK_EQ("\n" + compileFunction0(source), R"(
GETIMPORT R0 1 [print]
CALL R0 0 0
GETIMPORT R0 3 [Game.print]
CALL R0 0 0
GETIMPORT R0 5 [Workspace.print]
CALL R0 0 0
GETIMPORT R0 7 [_G]
GETTABLEKS R0 R0 K0 ['print']
CALL R0 0 0
GETIMPORT R0 9 [game.print]
CALL R0 0 0
GETIMPORT R0 11 [plugin.print]
CALL R0 0 0
GETIMPORT R0 13 [script.print]
CALL R0 0 0
GETIMPORT R0 15 [shared.print]
CALL R0 0 0
GETIMPORT R0 17 [workspace.print]
CALL R0 0 0
RETURN R0 0
)");

    // Check we can add them back
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
    Luau::CompileOptions options;
    const char* mutableGlobals[] = {"Game", "Workspace", "game", "plugin", "script", "shared", "workspace", NULL};
    options.mutableGlobals = mutableGlobals;
    Luau::compileOrThrow(bcb, source, options);

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
GETIMPORT R0 1 [print]
CALL R0 0 0
GETIMPORT R0 3 [Game]
GETTABLEKS R0 R0 K0 ['print']
CALL R0 0 0
GETIMPORT R0 5 [Workspace]
GETTABLEKS R0 R0 K0 ['print']
CALL R0 0 0
GETIMPORT R0 7 [_G]
GETTABLEKS R0 R0 K0 ['print']
CALL R0 0 0
GETIMPORT R0 9 [game]
GETTABLEKS R0 R0 K0 ['print']
CALL R0 0 0
GETIMPORT R0 11 [plugin]
GETTABLEKS R0 R0 K0 ['print']
CALL R0 0 0
GETIMPORT R0 13 [script]
GETTABLEKS R0 R0 K0 ['print']
CALL R0 0 0
GETIMPORT R0 15 [shared]
GETTABLEKS R0 R0 K0 ['print']
CALL R0 0 0
GETIMPORT R0 17 [workspace]
GETTABLEKS R0 R0 K0 ['print']
CALL R0 0 0
RETURN R0 0
)");
}

TEST_CASE("ConstantsNoFolding")
{
    const char* source = "return nil, true, 42, 'hello'";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
    Luau::CompileOptions options;
    options.optimizationLevel = 0;
    Luau::compileOrThrow(bcb, source, options);

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
LOADNIL R0
LOADB R1 1
LOADK R2 K0 [42]
LOADK R3 K1 ['hello']
RETURN R0 4
)");
}

TEST_CASE("VectorFastCall")
{
    const char* source = "return Vector3.new(1, 2, 3)";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
    Luau::CompileOptions options;
    options.vectorLib = "Vector3";
    options.vectorCtor = "new";
    Luau::compileOrThrow(bcb, source, options);

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
LOADN R1 1
LOADN R2 2
LOADN R3 3
FASTCALL 54 L0
GETIMPORT R0 2 [Vector3.new]
CALL R0 3 -1
L0: RETURN R0 -1
)");
}

TEST_CASE("VectorFastCall3")
{
    const char* source = R"(
local a, b, c = ...
return Vector3.new(a, b, c)
)";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
    Luau::CompileOptions options;
    options.vectorLib = "Vector3";
    options.vectorCtor = "new";
    Luau::compileOrThrow(bcb, source, options);

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
GETVARARGS R0 3
FASTCALL3 54 R0 R1 R2 L0
MOVE R4 R0
MOVE R5 R1
MOVE R6 R2
GETIMPORT R3 2 [Vector3.new]
CALL R3 3 -1
L0: RETURN R3 -1
)");
}

TEST_CASE("VectorConstants")
{
    CHECK_EQ("\n" + compileFunction("return vector.create(1, 2)", 0, 2, 0), R"(
LOADK R0 K0 [1, 2, 0]
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction("return vector.create(1, 2, 3)", 0, 2, 0), R"(
LOADK R0 K0 [1, 2, 3]
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction("print(vector.create(1, 2, 3))", 0, 2, 0), R"(
GETIMPORT R0 1 [print]
LOADK R1 K2 [1, 2, 3]
CALL R0 1 0
RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction("print(vector.create(1, 2, 3, 4))", 0, 2, 0), R"(
GETIMPORT R0 1 [print]
LOADK R1 K2 [1, 2, 3, 4]
CALL R0 1 0
RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction("return vector.create(0, 0, 0), vector.create(-0, 0, 0)", 0, 2, 0), R"(
LOADK R0 K0 [0, 0, 0]
LOADK R1 K1 [-0, 0, 0]
RETURN R0 2
)");

    CHECK_EQ("\n" + compileFunction("return type(vector.create(0, 0, 0))", 0, 2, 0), R"(
LOADK R0 K0 ['vector']
RETURN R0 1
)");

    // test legacy constructor
    CHECK_EQ("\n" + compileFunction("return Vector3.new(1, 2, 3)", 0, 2, 0), R"(
LOADK R0 K0 [1, 2, 3]
RETURN R0 1
)");
}

TEST_CASE("VectorConstantFields")
{
    CHECK_EQ("\n" + compileFunction("return vector.one, vector.zero", 0, 2), R"(
LOADK R0 K0 [1, 1, 1]
LOADK R1 K1 [0, 0, 0]
RETURN R0 2
)");

    CHECK_EQ("\n" + compileFunction("return Vector3.one, Vector3.xAxis", 0, 2, 0), R"(
LOADK R0 K0 [1, 1, 1]
LOADK R1 K1 [1, 0, 0]
RETURN R0 2
)");

    CHECK_EQ("\n" + compileFunction("return vector.one == vector.create(1, 1, 1)", 0, 2), R"(
LOADB R0 1
RETURN R0 1
)");
}

TEST_CASE("CustomConstantFields")
{
    CHECK_EQ("\n" + compileFunction("return test.some_nil, test.some_boolean, test.some_number, test.some_string", 0, 2), R"(
LOADNIL R0
LOADB R1 1
LOADK R2 K0 [4.75]
LOADK R3 K1 ['test']
RETURN R0 4
)");
}

TEST_CASE("TypeAssertion")
{
    // validate that type assertions work with the compiler and that the code inside type assertion isn't evaluated
    CHECK_EQ(
        "\n" + compileFunction0(R"(
print(foo() :: typeof(error("compile time")))
)"),
        R"(
GETIMPORT R0 1 [print]
GETIMPORT R1 3 [foo]
CALL R1 0 1
CALL R0 1 0
RETURN R0 0
)"
    );

    // note that above, foo() is treated as single-arg function; removing type assertion changes the bytecode
    CHECK_EQ(
        "\n" + compileFunction0(R"(
print(foo())
)"),
        R"(
GETIMPORT R0 1 [print]
GETIMPORT R1 3 [foo]
CALL R1 0 -1
CALL R0 -1 0
RETURN R0 0
)"
    );
}

TEST_CASE("Arithmetics")
{
    // basic arithmetics codegen with non-constants
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local a, b = ...
return a + b, a - b, a / b, a * b, a % b, a ^ b
)"),
        R"(
GETVARARGS R0 2
ADD R2 R0 R1
SUB R3 R0 R1
DIV R4 R0 R1
MUL R5 R0 R1
MOD R6 R0 R1
POW R7 R0 R1
RETURN R2 6
)"
    );

    // basic arithmetics codegen with constants on the right side
    // note that we don't simplify these expressions as we don't know the type of a
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local a = ...
return a + 1, a - 1, a / 1, a * 1, a % 1, a ^ 1
)"),
        R"(
GETVARARGS R0 1
ADDK R1 R0 K0 [1]
SUBK R2 R0 K0 [1]
DIVK R3 R0 K0 [1]
MULK R4 R0 K0 [1]
MODK R5 R0 K0 [1]
POWK R6 R0 K0 [1]
RETURN R1 6
)"
    );
}

TEST_CASE("LoopUnrollBasic")
{
    // forward loops
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {}
for i=1,2 do
    t[i] = i
end
return t
)",
                   0,
                   2
               ),
        R"(
NEWTABLE R0 0 2
LOADN R1 1
SETTABLEN R1 R0 1
LOADN R1 2
SETTABLEN R1 R0 2
RETURN R0 1
)"
    );

    // backward loops
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {}
for i=2,1,-1 do
    t[i] = i
end
return t
)",
                   0,
                   2
               ),
        R"(
NEWTABLE R0 0 0
LOADN R1 2
SETTABLEN R1 R0 2
LOADN R1 1
SETTABLEN R1 R0 1
RETURN R0 1
)"
    );

    // loops with step that doesn't divide to-from
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {}
for i=1,4,2 do
    t[i] = i
end
return t
)",
                   0,
                   2
               ),
        R"(
NEWTABLE R0 0 0
LOADN R1 1
SETTABLEN R1 R0 1
LOADN R1 3
SETTABLEN R1 R0 3
RETURN R0 1
)"
    );

    // empty loops
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
for i=2,1 do
end
)",
                   0,
                   2
               ),
        R"(
RETURN R0 0
)"
    );
}

TEST_CASE("LoopUnrollNested")
{
    // we can unroll nested loops just fine
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {}
for i=0,1 do
    for j=0,1 do
        t[i*2+(j+1)] = 0
    end
end
)",
                   0,
                   2
               ),
        R"(
NEWTABLE R0 0 0
LOADN R1 0
SETTABLEN R1 R0 1
LOADN R1 0
SETTABLEN R1 R0 2
LOADN R1 0
SETTABLEN R1 R0 3
LOADN R1 0
SETTABLEN R1 R0 4
RETURN R0 0
)"
    );

    // if the inner loop is too expensive, we won't unroll the outer loop though, but we'll still unroll the inner loop!
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {}
for i=0,3 do
    for j=0,3 do
        t[i*4+(j+1)] = 0
    end
end
)",
                   0,
                   2
               ),
        R"(
NEWTABLE R0 0 0
LOADN R3 0
LOADN R1 3
LOADN R2 1
FORNPREP R1 L1
L0: MULK R5 R3 K1 [4]
ADDK R4 R5 K0 [1]
LOADN R5 0
SETTABLE R5 R0 R4
MULK R5 R3 K1 [4]
ADDK R4 R5 K2 [2]
LOADN R5 0
SETTABLE R5 R0 R4
MULK R5 R3 K1 [4]
ADDK R4 R5 K3 [3]
LOADN R5 0
SETTABLE R5 R0 R4
MULK R5 R3 K1 [4]
ADDK R4 R5 K1 [4]
LOADN R5 0
SETTABLE R5 R0 R4
FORNLOOP R1 L0
L1: RETURN R0 0
)"
    );

    // note, we sometimes can even unroll a loop with varying internal iterations
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {}
for i=0,1 do
    for j=0,i do
        t[i*2+(j+1)] = 0
    end
end
)",
                   0,
                   2
               ),
        R"(
NEWTABLE R0 0 0
LOADN R1 0
SETTABLEN R1 R0 1
LOADN R1 0
SETTABLEN R1 R0 3
LOADN R1 0
SETTABLEN R1 R0 4
RETURN R0 0
)"
    );
}

TEST_CASE("LoopUnrollUnsupported")
{
    // can't unroll loops with non-constant bounds
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
for i=x,y,z do
end
)",
                   0,
                   2
               ),
        R"(
GETIMPORT R2 1 [x]
GETIMPORT R0 3 [y]
GETIMPORT R1 5 [z]
FORNPREP R0 L1
L0: FORNLOOP R0 L0
L1: RETURN R0 0
)"
    );

    // can't unroll loops with bounds where we can't compute trip count
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
for i=1,1,0 do
end
)",
                   0,
                   2
               ),
        R"(
LOADN R2 1
LOADN R0 1
LOADN R1 0
FORNPREP R0 L1
L0: FORNLOOP R0 L0
L1: RETURN R0 0
)"
    );

    // can't unroll loops with bounds that might be imprecise (non-integer)
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
for i=1,2,0.1 do
end
)",
                   0,
                   2
               ),
        R"(
LOADN R2 1
LOADN R0 2
LOADK R1 K0 [0.10000000000000001]
FORNPREP R0 L1
L0: FORNLOOP R0 L0
L1: RETURN R0 0
)"
    );

    // can't unroll loops if the bounds are too large, as it might overflow trip count math
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
for i=4294967295,4294967296 do
end
)",
                   0,
                   2
               ),
        R"(
LOADK R2 K0 [4294967295]
LOADK R0 K1 [4294967296]
LOADN R1 1
FORNPREP R0 L1
L0: FORNLOOP R0 L0
L1: RETURN R0 0
)"
    );
}

TEST_CASE("LoopUnrollControlFlow")
{
    ScopedFastInt sfis[] = {
        {FInt::LuauCompileLoopUnrollThreshold, 50},
        {FInt::LuauCompileLoopUnrollThresholdMaxBoost, 300},
    };

    // break jumps to the end
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
for i=1,3 do
    if math.random() < 0.5 then
        break
    end
end
)",
                   0,
                   2
               ),
        R"(
GETIMPORT R0 2 [math.random]
CALL R0 0 1
LOADK R1 K3 [0.5]
JUMPIFLT R0 R1 L0
GETIMPORT R0 2 [math.random]
CALL R0 0 1
LOADK R1 K3 [0.5]
JUMPIFLT R0 R1 L0
GETIMPORT R0 2 [math.random]
CALL R0 0 1
LOADK R1 K3 [0.5]
JUMPIFLT R0 R1 L0
L0: RETURN R0 0
)"
    );

    // continue jumps to the next iteration
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
for i=1,3 do
    if math.random() < 0.5 then
        continue
    end
    print(i)
end
)",
                   0,
                   2
               ),
        R"(
GETIMPORT R0 2 [math.random]
CALL R0 0 1
LOADK R1 K3 [0.5]
JUMPIFLT R0 R1 L0
GETIMPORT R0 5 [print]
LOADN R1 1
CALL R0 1 0
L0: GETIMPORT R0 2 [math.random]
CALL R0 0 1
LOADK R1 K3 [0.5]
JUMPIFLT R0 R1 L1
GETIMPORT R0 5 [print]
LOADN R1 2
CALL R0 1 0
L1: GETIMPORT R0 2 [math.random]
CALL R0 0 1
LOADK R1 K3 [0.5]
JUMPIFLT R0 R1 L2
GETIMPORT R0 5 [print]
LOADN R1 3
CALL R0 1 0
L2: RETURN R0 0
)"
    );

    // continue needs to properly close upvalues
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
for i=1,1 do
    local j = global(i)
    print(function() return j end)
    if math.random() < 0.5 then
        continue
    end
    j += 1
end
)",
                   1,
                   2
               ),
        R"(
GETIMPORT R0 1 [global]
LOADN R1 1
CALL R0 1 1
GETIMPORT R1 3 [print]
NEWCLOSURE R2 P0
CAPTURE REF R0
CALL R1 1 0
GETIMPORT R1 6 [math.random]
CALL R1 0 1
LOADK R2 K7 [0.5]
JUMPIFNOTLT R1 R2 L0
CLOSEUPVALS R0
RETURN R0 0
L0: ADDK R0 R0 K8 [1]
CLOSEUPVALS R0
RETURN R0 0
)"
    );

    // this weird contraption just disappears
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
for i=1,1 do
    for j=1,1 do
        if i == 1 then
            continue
        else
            break
        end
    end
end
)",
                   0,
                   2
               ),
        R"(
RETURN R0 0
RETURN R0 0
)"
    );
}

TEST_CASE("LoopUnrollNestedClosure")
{
    // if the body has functions that refer to loop variables, we unroll the loop and use MOVE+CAPTURE for upvalues
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
for i=1,2 do
    local x = function() return i end
end
)",
                   1,
                   2
               ),
        R"(
LOADN R1 1
NEWCLOSURE R0 P0
CAPTURE VAL R1
LOADN R1 2
NEWCLOSURE R0 P0
CAPTURE VAL R1
RETURN R0 0
)"
    );
}

TEST_CASE("LoopUnrollCost")
{
    ScopedFastInt sfis[] = {
        {FInt::LuauCompileLoopUnrollThreshold, 25},
        {FInt::LuauCompileLoopUnrollThresholdMaxBoost, 300},
    };

    // loops with short body
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {}
for i=1,10 do
    t[i] = i
end
return t
)",
                   0,
                   2
               ),
        R"(
NEWTABLE R0 0 10
LOADN R1 1
SETTABLEN R1 R0 1
LOADN R1 2
SETTABLEN R1 R0 2
LOADN R1 3
SETTABLEN R1 R0 3
LOADN R1 4
SETTABLEN R1 R0 4
LOADN R1 5
SETTABLEN R1 R0 5
LOADN R1 6
SETTABLEN R1 R0 6
LOADN R1 7
SETTABLEN R1 R0 7
LOADN R1 8
SETTABLEN R1 R0 8
LOADN R1 9
SETTABLEN R1 R0 9
LOADN R1 10
SETTABLEN R1 R0 10
RETURN R0 1
)"
    );

    // loops with body that's too long
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {}
for i=1,100 do
    t[i] = i
end
return t
)",
                   0,
                   2
               ),
        R"(
NEWTABLE R0 0 0
LOADN R3 1
LOADN R1 100
LOADN R2 1
FORNPREP R1 L1
L0: SETTABLE R3 R0 R3
FORNLOOP R1 L0
L1: RETURN R0 1
)"
    );

    // loops with body that's long but has a high boost factor due to constant folding
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {}
for i=1,25 do
    t[i] = i * i * i
end
return t
)",
                   0,
                   2
               ),
        R"(
NEWTABLE R0 0 0
LOADN R1 1
SETTABLEN R1 R0 1
LOADN R1 8
SETTABLEN R1 R0 2
LOADN R1 27
SETTABLEN R1 R0 3
LOADN R1 64
SETTABLEN R1 R0 4
LOADN R1 125
SETTABLEN R1 R0 5
LOADN R1 216
SETTABLEN R1 R0 6
LOADN R1 343
SETTABLEN R1 R0 7
LOADN R1 512
SETTABLEN R1 R0 8
LOADN R1 729
SETTABLEN R1 R0 9
LOADN R1 1000
SETTABLEN R1 R0 10
LOADN R1 1331
SETTABLEN R1 R0 11
LOADN R1 1728
SETTABLEN R1 R0 12
LOADN R1 2197
SETTABLEN R1 R0 13
LOADN R1 2744
SETTABLEN R1 R0 14
LOADN R1 3375
SETTABLEN R1 R0 15
LOADN R1 4096
SETTABLEN R1 R0 16
LOADN R1 4913
SETTABLEN R1 R0 17
LOADN R1 5832
SETTABLEN R1 R0 18
LOADN R1 6859
SETTABLEN R1 R0 19
LOADN R1 8000
SETTABLEN R1 R0 20
LOADN R1 9261
SETTABLEN R1 R0 21
LOADN R1 10648
SETTABLEN R1 R0 22
LOADN R1 12167
SETTABLEN R1 R0 23
LOADN R1 13824
SETTABLEN R1 R0 24
LOADN R1 15625
SETTABLEN R1 R0 25
RETURN R0 1
)"
    );

    // loops with body that's long and doesn't have a high boost factor
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {}
for i=1,10 do
    t[i] = math.abs(math.sin(i))
end
return t
)",
                   0,
                   2
               ),
        R"(
NEWTABLE R0 0 10
LOADN R3 1
LOADN R1 10
LOADN R2 1
FORNPREP R1 L3
L0: FASTCALL1 24 R3 L1
MOVE R6 R3
GETIMPORT R5 2 [math.sin]
CALL R5 1 1
L1: FASTCALL1 2 R5 L2
GETIMPORT R4 4 [math.abs]
CALL R4 1 1
L2: SETTABLE R4 R0 R3
FORNLOOP R1 L0
L3: RETURN R0 1
)"
    );
}

TEST_CASE("LoopUnrollEmpty")
{
    // the cost model counts a loop that never runs as free, even when its body stops it from being unrolled
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {}

for i=1,24 do
    for j=1,0 do
        j = ...
        for k=1,8 do
            t[k] = i * j * k
        end
    end
end

return t
)",
                   0,
                   2
               ),
        R"(
NEWTABLE R0 0 8
RETURN R0 1
)"
    );

    CHECK_EQ(
        compileWithRemarks(R"(
local t = {}

for i=1,0 do
    t[i] = ...
end

return t
)"),
        R"(
-- remark: allocation: table hash 0
local t = {}

-- remark: loop unroll succeeded: empty loop
for i=1,0 do
    t[i] = ...
end

return t
)"
    );
}

TEST_CASE("LoopUnrollMutable")
{
    // can't unroll loops that mutate iteration variable
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
for i=1,3 do
    i = 3
    print(i) -- should print 3 three times in a row
end
)",
                   0,
                   2
               ),
        R"(
LOADN R2 1
LOADN R0 3
LOADN R1 1
FORNPREP R0 L1
L0: MOVE R3 R2
LOADN R3 3
GETIMPORT R4 1 [print]
MOVE R5 R3
CALL R4 1 0
FORNLOOP R0 L0
L1: RETURN R0 0
)"
    );
}

TEST_CASE("LoopUnrollCostBuiltins")
{
    ScopedFastInt sfis[] = {
        {FInt::LuauCompileLoopUnrollThreshold, 25},
        {FInt::LuauCompileLoopUnrollThresholdMaxBoost, 300},
    };

    // this loop uses builtins and is close to the cost budget so it's important that we model builtins as cheaper than regular calls
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
function cipher(block, nonce)
    for i = 0,3 do
        block[i + 1] = bit32.band(bit32.rshift(nonce, i * 8), 0xff)
    end
end
)",
                   0,
                   2
               ),
        R"(
FASTCALL2K 39 R1 K0 L0 [0]
MOVE R4 R1
LOADK R5 K0 [0]
GETIMPORT R3 3 [bit32.rshift]
CALL R3 2 1
L0: FASTCALL2K 29 R3 K4 L1 [255]
LOADK R4 K4 [255]
GETIMPORT R2 6 [bit32.band]
CALL R2 2 1
L1: SETTABLEN R2 R0 1
FASTCALL2K 39 R1 K7 L2 [8]
MOVE R4 R1
LOADK R5 K7 [8]
GETIMPORT R3 3 [bit32.rshift]
CALL R3 2 1
L2: FASTCALL2K 29 R3 K4 L3 [255]
LOADK R4 K4 [255]
GETIMPORT R2 6 [bit32.band]
CALL R2 2 1
L3: SETTABLEN R2 R0 2
FASTCALL2K 39 R1 K8 L4 [16]
MOVE R4 R1
LOADK R5 K8 [16]
GETIMPORT R3 3 [bit32.rshift]
CALL R3 2 1
L4: FASTCALL2K 29 R3 K4 L5 [255]
LOADK R4 K4 [255]
GETIMPORT R2 6 [bit32.band]
CALL R2 2 1
L5: SETTABLEN R2 R0 3
FASTCALL2K 39 R1 K9 L6 [24]
MOVE R4 R1
LOADK R5 K9 [24]
GETIMPORT R3 3 [bit32.rshift]
CALL R3 2 1
L6: FASTCALL2K 29 R3 K4 L7 [255]
LOADK R4 K4 [255]
GETIMPORT R2 6 [bit32.band]
CALL R2 2 1
L7: SETTABLEN R2 R0 4
RETURN R0 0
)"
    );

    // note that if we break compiler's ability to reason about bit32 builtin the loop is no longer unrolled as it's too expensive
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
bit32 = {}

function cipher(block, nonce)
    for i = 0,3 do
        block[i + 1] = bit32.band(bit32.rshift(nonce, i * 8), 0xff)
    end
end
)",
                   0,
                   2
               ),
        R"(
LOADN R4 0
LOADN R2 3
LOADN R3 1
FORNPREP R2 L1
L0: ADDK R5 R4 K0 [1]
GETGLOBAL R6 K1 ['bit32']
GETTABLEKS R6 R6 K2 ['band']
GETGLOBAL R7 K1 ['bit32']
GETTABLEKS R7 R7 K3 ['rshift']
MOVE R8 R1
MULK R9 R4 K4 [8]
CALLFB R7 2 1 [0]
LOADN R8 255
CALLFB R6 2 1 [1]
SETTABLE R6 R0 R5
FORNLOOP R2 L0
L1: RETURN R0 0
)"
    );

    // additionally, if we pass too many constants the builtin stops being cheap because of argument setup
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
function cipher(block, nonce)
    for i = 0,3 do
        block[i + 1] = bit32.band(bit32.rshift(nonce, i * 8), 0xff, 0xff, 0xff, 0xff, 0xff)
    end
end
)",
                   0,
                   2
               ),
        R"(
LOADN R4 0
LOADN R2 3
LOADN R3 1
FORNPREP R2 L3
L0: ADDK R5 R4 K0 [1]
MULK R9 R4 K1 [8]
FASTCALL2 39 R1 R9 L1
MOVE R8 R1
GETIMPORT R7 4 [bit32.rshift]
CALL R7 2 1
L1: LOADN R8 255
LOADN R9 255
LOADN R10 255
LOADN R11 255
LOADN R12 255
FASTCALL 29 L2
GETIMPORT R6 6 [bit32.band]
CALL R6 6 1
L2: SETTABLE R6 R0 R5
FORNLOOP R2 L0
L3: RETURN R0 0
)"
    );
}

TEST_CASE("InlineBasic")
{
    // inline function that returns a constant
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo()
    return 42
end

local x = foo()
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADN R1 42
RETURN R1 1
)"
    );

    // inline function that returns the argument
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    return a
end

local x = foo(42)
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADN R1 42
RETURN R1 1
)"
    );

    // inline function that returns one of the two arguments
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a, b, c)
    if a then
        return b
    else
        return c
    end
end

local x = foo(true, math.random(), 5)
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
GETIMPORT R2 3 [math.random]
CALL R2 0 1
MOVE R1 R2
RETURN R1 1
)"
    );

    // inline function that returns one of the two arguments
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a, b, c)
    if a then
        return b
    else
        return c
    end
end

local x = foo(true, 5, math.random())
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
GETIMPORT R2 3 [math.random]
CALL R2 0 1
LOADN R1 5
RETURN R1 1
)"
    );
}

TEST_CASE("InlineRefusesCallStackReads")
{
    // every way of naming debug.info and debug.traceback keeps the function called
    for (const char* body : {
             "local function foo() return (debug.info(1, 'n')) end",
             "local info = debug.info\nlocal function foo() return (info(1, 'n')) end",
             "local d = debug\nlocal function foo() return (d.info(1, 'n')) end",
             "local d = debug\nlocal info = d.info\nlocal function foo() return (info(1, 'n')) end",
             "local function foo() return (debug.traceback()) end",
             "local traceback = debug.traceback\nlocal function foo() return (traceback()) end",
         })
    {
        CAPTURE(body);
        std::string source = std::string(body) + "\nlocal function bar()\n    local x = foo()\n    return x\nend\n";
        std::string remarks = compileWithRemarks(source.c_str());

        CHECK(remarks.find("remark: inlining failed: function calls debug.info or debug.traceback") != std::string::npos);
        CHECK(remarks.find("remark: inlining succeeded") == std::string::npos);
    }

    // neither another table's `info` nor a replaced `debug` global reads the call stack
    for (const char* body : {
             "local function foo() other.info(1) return 1 end",
             "debug = {}\nlocal function foo() return (debug.info(1, 'n')) end",
         })
    {
        CAPTURE(body);
        std::string source = std::string(body) + "\nlocal function bar()\n    local x = foo()\n    return x\nend\n";
        std::string remarks = compileWithRemarks(source.c_str());

        CHECK(remarks.find("remark: inlining succeeded") != std::string::npos);
    }

    // the CallStackInlining conformance test covers the runtime inliner
}

TEST_CASE("InlineProhibited")
{
    ScopedFastFlag sff{FFlag::LuwuNoFenv, false};
    // we can't inline variadic functions
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(...)
    return 42
end

local x = foo()
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
MOVE R1 R0
CALL R1 0 1
RETURN R1 1
)"
    );

    // we can't inline any functions in modules with getfenv/setfenv
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo()
    return 42
end

local x = foo()
getfenv()
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
MOVE R1 R0
CALL R1 0 1
GETIMPORT R2 2 [getfenv]
CALL R2 0 0
RETURN R1 1
)"
    );
}

TEST_CASE("InlineProhibitedRecursion")
{
    // we can't inline recursive invocations of functions in the functions
    // this is actually profitable in certain cases, but it complicates the compiler as it means a local has multiple registers/values

    // in this example, inlining is blocked because we're compiling fact() and we don't yet have the cost model / profitability data for fact()
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function fact(n)
    return if n <= 1 then 1 else fact(n-1)*n
end

return fact
)",
                   0,
                   2
               ),
        R"(
LOADN R2 1
JUMPIFNOTLE R0 R2 L0
LOADN R1 1
RETURN R1 1
L0: GETUPVAL R2 0
SUBK R3 R0 K0 [1]
CALLFB R2 1 1 [0]
MUL R1 R2 R0
RETURN R1 1
)"
    );

    // in this example, inlining of fact() succeeds, but the nested call to fact() fails since fact is already on the inline stack
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function fact(n)
    return if n <= 1 then 1 else fact(n-1)*n
end

local function factsafe(n)
    assert(n >= 1)
    return fact(n)
end

return factsafe
)",
                   1,
                   2
               ),
        R"(
LOADN R3 1
JUMPIFLE R3 R0 L0
LOADB R2 0 +1
L0: LOADB R2 1
L1: FASTCALL1 1 R2 L2
GETIMPORT R1 1 [assert]
CALL R1 1 0
L2: LOADN R2 1
JUMPIFNOTLE R0 R2 L3
LOADN R1 1
RETURN R1 1
L3: GETUPVAL R2 0
SUBK R3 R0 K2 [1]
CALLFB R2 1 1 [0]
MUL R1 R2 R0
RETURN R1 1
)"
    );
}

TEST_CASE("InlineNestedLoops")
{
    // functions with basic loops get inlined
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(t)
    for i=1,3 do
        t[i] = i
    end
    return t
end

local x = foo({})
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
NEWTABLE R1 0 0
LOADN R2 1
SETTABLEN R2 R1 1
LOADN R2 2
SETTABLEN R2 R1 2
LOADN R2 3
SETTABLEN R2 R1 3
RETURN R1 1
)"
    );

    // we can even unroll the loops based on inline argument
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(t, n)
    for i=1, n do
        t[i] = i
    end
    return t
end

local x = foo({}, 3)
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
NEWTABLE R1 0 0
LOADN R2 1
SETTABLEN R2 R1 1
LOADN R2 2
SETTABLEN R2 R1 2
LOADN R2 3
SETTABLEN R2 R1 3
RETURN R1 1
)"
    );
}

TEST_CASE("InlineNestedClosures")
{
    // we can inline functions that contain/return functions
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(x)
    return function(y) return x + y end
end

local x = foo(1)(2)
return x
)",
                   2,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADN R2 1
NEWCLOSURE R1 P1
CAPTURE VAL R2
LOADN R2 2
CALL R1 1 1
RETURN R1 1
)"
    );
}

TEST_CASE("InlineMutate")
{
    // if the argument is mutated, it gets a register even if the value is constant
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    a = a or 5
    return a
end

local x = foo(42)
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADN R1 42
ORK R1 R1 K1 [5]
RETURN R1 1
)"
    );

    // if the argument is a local, it can be used directly
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    return a
end

local x = ...
local y = foo(x)
return y
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
GETVARARGS R1 1
MOVE R2 R1
RETURN R2 1
)"
    );

    // ... but if it's mutated, we move it in case it is mutated through a capture during the inlined function
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    return a
end

local x = ...
x = nil
local y = foo(x)
return y
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
GETVARARGS R1 1
LOADNIL R1
MOVE R2 R1
RETURN R2 1
)"
    );

    // we also don't inline functions if they have been assigned to
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    return a
end

foo = foo

local x = foo(42)
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
MOVE R1 R0
LOADN R2 42
CALL R1 1 1
RETURN R1 1
)"
    );
}

TEST_CASE("InlineUpval")
{
    // if the argument is an upvalue, we naturally need to copy it to a local
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    return a
end

local b = ...

function bar()
    local x = foo(b)
    return x
end
)",
                   1,
                   2
               ),
        R"(
GETUPVAL R0 0
RETURN R0 1
)"
    );

    // if the function uses an upvalue it's more complicated, because the lexical upvalue may become a local
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local b = ...

local function foo(a)
    return a + b
end

local x = foo(42)
return x
)",
                   1,
                   2
               ),
        R"(
GETVARARGS R0 1
DUPCLOSURE R1 K0 ['foo']
CAPTURE VAL R0
LOADN R3 42
ADD R2 R3 R0
RETURN R2 1
)"
    );

    // sometimes the lexical upvalue is deep enough that it's still an upvalue though
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local b = ...

function bar()
    local function foo(a)
        return a + b
    end

    local x = foo(42)
    return x
end
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
CAPTURE UPVAL U0
LOADN R2 42
GETUPVAL R3 0
ADD R1 R2 R3
RETURN R1 1
)"
    );
}

TEST_CASE("InlineCapture")
{
    // if the argument is captured by a nested closure, normally we can rely on capture by value
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    return function() return a end
end

local x = ...
local y = foo(x)
return y
)",
                   2,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
GETVARARGS R1 1
NEWCLOSURE R2 P1
CAPTURE VAL R1
RETURN R2 1
)"
    );

    // if the argument is a constant, we move it to a register so that capture by value can happen
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    return function() return a end
end

local y = foo(42)
return y
)",
                   2,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADN R2 42
NEWCLOSURE R1 P1
CAPTURE VAL R2
RETURN R1 1
)"
    );

    // if the argument is an externally mutated variable, we copy it to an argument and capture it by value
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    return function() return a end
end

local x x = 42
local y = foo(x)
return y
)",
                   2,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADNIL R1
LOADN R1 42
NEWCLOSURE R2 P1
CAPTURE VAL R1
RETURN R2 1
)"
    );

    // finally, if the argument is mutated internally, we must capture it by reference and close the upvalue
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    a = a or 42
    return function() return a end
end

local y = foo()
return y
)",
                   2,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADNIL R2
ORK R2 R2 K1 [42]
NEWCLOSURE R1 P1
CAPTURE REF R2
CLOSEUPVALS R2
RETURN R1 1
)"
    );

    // note that capture might need to be performed during the fallthrough block
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    a = a or 42
    print(function() return a end)
end

local x = ...
local y = foo(x)
return y
)",
                   2,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
GETVARARGS R1 1
MOVE R3 R1
ORK R3 R3 K1 [42]
GETIMPORT R4 3 [print]
NEWCLOSURE R5 P1
CAPTURE REF R3
CALL R4 1 0
LOADNIL R2
CLOSEUPVALS R3
RETURN R2 1
)"
    );

    // note that mutation and capture might be inside internal control flow
    // TODO: this has an oddly redundant CLOSEUPVALS after JUMP; it's not due to inlining, and is an artifact of how StatBlock/StatReturn interact
    // fixing this would reduce the number of redundant CLOSEUPVALS a bit but it only affects bytecode size as these instructions aren't executed
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    if not a then
        local b b = 42
        return function() return b end
    end
end

local x = ...
local y = foo(x)
return y, x
)",
                   2,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
GETVARARGS R1 1
JUMPIF R1 L0
LOADNIL R3
LOADN R3 42
NEWCLOSURE R2 P1
CAPTURE REF R3
CLOSEUPVALS R3
JUMP L1
L0: LOADNIL R2
L1: MOVE R3 R2
MOVE R4 R1
RETURN R3 2
)"
    );
}

TEST_CASE("InlineFallthrough")
{
    // if the function doesn't return, we still fill the results with nil
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo()
end

local a, b = foo()
return a, b
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADNIL R1
LOADNIL R2
RETURN R1 2
)"
    );

    // this happens even if the function returns conditionally
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    if a then return 42 end
end

local a, b = foo(false)
return a, b
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADNIL R1
LOADNIL R2
RETURN R1 2
)"
    );

    // note though that we can't inline a function like this in multret context
    // this is because we don't have a SETTOP instruction
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo()
end

return foo()
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
MOVE R1 R0
CALL R1 0 -1
RETURN R1 -1
)"
    );
}

TEST_CASE("InlineArgMismatch")
{
    // when inlining a function, we must respect all the usual rules

    // caller might not have enough arguments
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    return a
end

local x = foo()
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADNIL R1
RETURN R1 1
)"
    );

    // caller might be using multret for arguments
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a, b)
    return a + b
end

local x = foo(math.modf(1.5))
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADK R3 K1 [1.5]
FASTCALL1 20 R3 L0
GETIMPORT R2 4 [math.modf]
CALL R2 1 2
L0: ADD R1 R2 R3
RETURN R1 1
)"
    );

    // caller might be using varargs for arguments
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a, b)
    return a + b
end

local x = foo(...)
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
GETVARARGS R2 2
ADD R1 R2 R3
RETURN R1 1
)"
    );

    // caller might have too many arguments, but we still need to compute them for side effects
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    return a
end

local x = foo(42, print())
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
GETIMPORT R2 2 [print]
CALL R2 0 1
LOADN R1 42
RETURN R1 1
)"
    );

    // caller might not have enough arguments, and the arg might be mutated so it needs a register
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    a = 42
    return a
end

local x = foo()
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADNIL R1
LOADN R1 42
RETURN R1 1
)"
    );
}

TEST_CASE("InlineMultiple")
{
    // we call this with a different set of variable/constant args
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a, b)
    return a + b
end

local x, y = ...
local a = foo(x, 1)
local b = foo(1, x)
local c = foo(1, 2)
local d = foo(x, y)
return a, b, c, d
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
GETVARARGS R1 2
ADDK R3 R1 K1 [1]
LOADN R5 1
ADD R4 R5 R1
LOADN R5 3
ADD R6 R1 R2
RETURN R3 4
)"
    );
}

TEST_CASE("InlineChain")
{
    // inline a chain of functions
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a, b)
    return a + b
end

local function bar(x)
    return foo(x, 1) * foo(x, -1)
end

local function baz()
    return (bar(42))
end

return (baz())
)",
                   3,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
DUPCLOSURE R1 K1 ['bar']
DUPCLOSURE R2 K2 ['baz']
LOADN R4 43
LOADN R5 41
MUL R3 R4 R5
RETURN R3 1
)"
    );
}

TEST_CASE("InlineThresholds")
{
    ScopedFastInt sfis[] = {
        {FInt::LuauCompileInlineThreshold, 25},
        {FInt::LuauCompileInlineThresholdMaxBoost, 300},
        {FInt::LuauCompileInlineDepth, 2},
    };

    // this function has enormous register pressure (50 regs) so we choose not to inline it
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo()
    return {{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}
end

return (foo())
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
MOVE R1 R0
CALL R1 0 1
RETURN R1 1
)"
    );

    // this function has less register pressure but a large cost

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo()
    return {},{},{},{},{}
end

return (foo())
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
MOVE R1 R0
CALL R1 0 1
RETURN R1 1
)"
    );

    // this chain of function is of length 3 but our limit in this test is 2, so we call foo twice
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a, b)
    return a + b
end

local function bar(x)
    return foo(x, 1) * foo(x, -1)
end

local function baz()
    return (bar(42))
end

return (baz())
)",
                   3,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
DUPCLOSURE R1 K1 ['bar']
DUPCLOSURE R2 K2 ['baz']
MOVE R4 R0
LOADN R5 42
LOADN R6 1
CALL R4 2 1
MOVE R5 R0
LOADN R6 42
LOADN R7 -1
CALL R5 2 1
MUL R3 R4 R5
RETURN R3 1
)"
    );
}

TEST_CASE("InlineIIFE")
{
    // IIFE with arguments
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
function choose(a, b, c)
    return ((function(a, b, c) if a then return b else return c end end)(a, b, c))
end
)",
                   1,
                   2
               ),
        R"(
JUMPIFNOT R0 L0
MOVE R3 R1
RETURN R3 1
L0: MOVE R3 R2
RETURN R3 1
)"
    );

    // IIFE with upvalues
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
function choose(a, b, c)
    return ((function() if a then return b else return c end end)())
end
)",
                   1,
                   2
               ),
        R"(
JUMPIFNOT R0 L0
MOVE R3 R1
RETURN R3 1
L0: MOVE R3 R2
RETURN R3 1
)"
    );

    // IIFE with a function exceeding regular inline complexity
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
function test(x)
    local a, b, c = x + 1, x + 2, x + 3
    local r = (function()
        for i in 0, a do
            for j in 0, b do
                if i + j >= c then return 42 end
            end
        end
        return 67
    end)()
    return r + 5
end
)",
                   1,
                   2
               ),
        R"(
ADDK R1 R0 K0 [1]
ADDK R2 R0 K1 [2]
ADDK R3 R0 K2 [3]
LOADN R5 0
MOVE R6 R1
LOADNIL R7
FORGPREP R5 L3
L0: LOADN R10 0
MOVE R11 R2
LOADNIL R12
FORGPREP R10 L2
L1: ADD R15 R8 R13
JUMPIFNOTLE R3 R15 L2
LOADN R4 42
JUMP L4
L2: FORGLOOP R10 L1 1
L3: FORGLOOP R5 L0 1
LOADN R4 67
L4: ADDK R5 R4 K3 [5]
RETURN R5 1
)"
    );
}

TEST_CASE("InlineRecurseArguments")
{
    // the example looks silly but we preserve it verbatim as it was found by fuzzer for a previous version of the compiler
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a, b)
end
foo(foo(foo,foo(foo,foo))[foo])
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADNIL R3
LOADNIL R2
GETTABLE R1 R2 R0
RETURN R0 0
)"
    );

    // verify that invocations of the inlined function in any position for computing the arguments to itself compile
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a, b)
    return a + b
end

local x, y, z = ...

return foo(foo(x, y), foo(z, 1))
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
GETVARARGS R1 3
ADD R5 R1 R2
ADDK R6 R3 K1 [1]
ADD R4 R5 R6
RETURN R4 1
)"
    );

    // verify that invocations of the inlined function in any position for computing the arguments to itself compile, including constants and locals
    // note that foo(k1, k2) doesn't get constant folded, so there's still actual math emitted for some of the calls below
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a, b)
    return a + b
end

local x, y, z = ...

return
    foo(foo(1, 2), 3),
    foo(1, foo(2, 3)),
    foo(x, foo(2, 3)),
    foo(x, foo(y, 3)),
    foo(x, foo(y, z)),
    foo(x+0, foo(y, z)),
    foo(x+0, foo(y+0, z)),
    foo(x+0, foo(y, z+0)),
    foo(1, foo(x, y))
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
GETVARARGS R1 3
LOADN R5 3
ADDK R4 R5 K1 [3]
LOADN R6 5
LOADN R7 1
ADD R5 R7 R6
LOADN R7 5
ADD R6 R1 R7
ADDK R8 R2 K1 [3]
ADD R7 R1 R8
ADD R9 R2 R3
ADD R8 R1 R9
ADDK R10 R1 K2 [0]
ADD R11 R2 R3
ADD R9 R10 R11
ADDK R11 R1 K2 [0]
ADDK R13 R2 K2 [0]
ADD R12 R13 R3
ADD R10 R11 R12
ADDK R12 R1 K2 [0]
ADDK R14 R3 K2 [0]
ADD R13 R2 R14
ADD R11 R12 R13
ADD R13 R1 R2
LOADN R14 1
ADD R12 R14 R13
RETURN R4 9
)"
    );
}

TEST_CASE("InlineFastCallK")
{
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function set(l0)
    rawset({}, l0)
end

set(false)
set({})
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['set']
NEWTABLE R2 0 0
FASTCALL2K 49 R2 K1 L0 [false]
LOADK R3 K1 [false]
GETIMPORT R1 3 [rawset]
CALL R1 2 0
L0: NEWTABLE R1 0 0
NEWTABLE R3 0 0
FASTCALL2 49 R3 R1 L1
MOVE R4 R1
GETIMPORT R2 3 [rawset]
CALL R2 2 0
L1: RETURN R0 0
)"
    );
}

TEST_CASE("InlineExprIndexK")
{
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local _ = function(l0)
local _ = nil
while _(_)[_] do
end
end
local _ = _(0)[""]
if _ then
do
for l0=0,8 do
end
end
elseif _ then
_ = nil
do
for l0=0,8 do
return true
end
end
end
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 []
L0: LOADNIL R4 ['_']
LOADNIL R5
CALL R4 1 1
LOADNIL R5
GETTABLE R3 R4 R5
JUMPIFNOT R3 L1
JUMPBACK L0
L1: LOADNIL R2
GETTABLEKS R1 R2 K1 ['']
JUMPIFNOT R1 L2
RETURN R0 0
L2: JUMPIFNOT R1 L3
LOADNIL R1
LOADB R2 1
RETURN R2 1
LOADB R2 1
RETURN R2 1
LOADB R2 1
RETURN R2 1
LOADB R2 1
RETURN R2 1
LOADB R2 1
RETURN R2 1
LOADB R2 1
RETURN R2 1
LOADB R2 1
RETURN R2 1
LOADB R2 1
RETURN R2 1
LOADB R2 1
RETURN R2 1
L3: RETURN R0 0
)"
    );
}

TEST_CASE("InlineHiddenMutation")
{
    // when the argument is assigned inside the function, we can't reuse the local
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    a = 42
    return a
end

local x = ...
local y = foo(x :: number)
return y
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
GETVARARGS R1 1
MOVE R2 R1
LOADN R2 42
RETURN R2 1
)"
    );

    // and neither can we do that when it's assigned outside the function
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    mutator()
    return a
end

local x = ...
mutator = function() x = 42 end

local y = foo(x :: number)
return y
)",
                   2,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
GETVARARGS R1 1
NEWCLOSURE R2 P1
CAPTURE REF R1
SETGLOBAL R2 K1 ['mutator']
MOVE R2 R1
GETGLOBAL R3 K1 ['mutator']
CALL R3 0 0
CLOSEUPVALS R1
RETURN R2 1
)"
    );
}

TEST_CASE("InlineMultret")
{
    // inlining a function in multret context is prohibited since we can't adjust L->top outside of CALL/GETVARARGS
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    return a()
end

return foo(42)
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
MOVE R1 R0
LOADN R2 42
CALL R1 1 -1
RETURN R1 -1
)"
    );

    // however, if we can deduce statically that a function always returns a single value, the inlining will work
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    return a
end

return foo(42)
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADN R1 42
RETURN R1 1
)"
    );

    // this analysis will also propagate through other functions
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    return a
end

local function bar(a)
    return foo(a)
end

return bar(42)
)",
                   2,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
DUPCLOSURE R1 K1 ['bar']
LOADN R2 42
RETURN R2 1
)"
    );

    // we currently don't do this analysis fully for recursive functions since they can't be inlined anyway
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    return foo(a)
end

return foo(42)
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
CAPTURE VAL R0
MOVE R1 R0
LOADN R2 42
CALL R1 1 -1
RETURN R1 -1
)"
    );

    // we do this for builtins though as we assume getfenv is not used or is not changing arity
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    return math.abs(a)
end

return foo(42)
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADN R1 42
RETURN R1 1
)"
    );
}

TEST_CASE("InlineNonConstInitializers")
{

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function caller(f)
    f(1)
end

local function callback(n)
    print(n + 5)
end

caller(callback)
)",
                   2,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['caller']
DUPCLOSURE R1 K1 ['callback']
GETIMPORT R2 3 [print]
LOADN R3 6
CALL R2 1 0
RETURN R0 0
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local x, y, z = ...
local function test(a, b, c, comp)
    return comp(a, b) and comp(b, c)
end

local function greater(a, b)
    return a > b
end

test(x, y, z, greater)
)",
                   2,
                   2
               ),
        R"(
GETVARARGS R0 3
DUPCLOSURE R3 K0 ['test']
DUPCLOSURE R4 K1 ['greater']
JUMPIFLT R1 R0 L0
LOADB R5 0 +1
L0: LOADB R5 1
L1: JUMPIFNOT R5 L3
JUMPIFLT R2 R1 L2
LOADB R5 0 +1
L2: LOADB R5 1
L3: RETURN R0 0
)"
    );

    // inlined when passed as a temporary
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local x, y, z = ...
local function test(a, b, c, comp)
    return comp(a, b) and comp(b, c)
end

test(x, y, z, function(a, b) return a > b end)
)",
                   2,
                   2
               ),
        R"(
GETVARARGS R0 3
DUPCLOSURE R3 K0 ['test']
DUPCLOSURE R4 K1 []
JUMPIFLT R1 R0 L0
LOADB R5 0 +1
L0: LOADB R5 1
L1: JUMPIFNOT R5 L3
JUMPIFLT R2 R1 L2
LOADB R5 0 +1
L2: LOADB R5 1
L3: RETURN R0 0
)"
    );

    // inlined passed as an upvalue
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function test(a, b, c, comp)
    return comp(a, b) and comp(b, c)
end

local function greater(a, b)
    return a > b
end

local function bar(x, y, z)
    return test(x, y, z, greater)
end
)",
                   2,
                   2
               ),
        R"(
GETUPVAL R4 0
JUMPIFLT R1 R0 L0
LOADB R3 0 +1
L0: LOADB R3 1
L1: JUMPIFNOT R3 L3
JUMPIFLT R2 R1 L2
LOADB R3 0 +1
L2: LOADB R3 1
L3: RETURN R3 1
)"
    );

    // not inlined when the upvalue is mutable
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function test(a, b, c, comp)
    return comp(a, b) and comp(b, c)
end

local function greater(a, b)
    return a > b
end

local function bar(x, y, z)
    return test(x, y, z, greater)
end

greater = function(a, b) return a < b end
)",
                   2,
                   2
               ),
        R"(
GETUPVAL R4 0
MOVE R5 R4
MOVE R6 R0
MOVE R7 R1
CALLFB R5 2 1 [0]
MOVE R3 R5
JUMPIFNOT R3 L0
MOVE R5 R4
MOVE R6 R1
MOVE R7 R2
CALLFB R5 2 1 [1]
MOVE R3 R5
L0: RETURN R3 1
)"
    );

    // not inlined when argument itself is mutable
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local x, y, z, debug = ...
local function test(a, b, c, comp)
    if debug then comp = function(a, b) return a >= b end end

    return comp(a, b) and comp(b, c)
end

test(x, y, z, function(a, b) return a > b end)
)",
                   3,
                   2
               ),
        R"(
GETVARARGS R0 4
DUPCLOSURE R4 K0 ['test']
CAPTURE VAL R3
DUPCLOSURE R5 K1 []
JUMPIFNOT R3 L0
DUPCLOSURE R5 K2 []
L0: MOVE R6 R5
MOVE R7 R0
MOVE R8 R1
CALL R6 2 1
JUMPIFNOT R6 L1
MOVE R6 R5
MOVE R7 R1
MOVE R8 R2
CALL R6 2 1
L1: RETURN R0 0
)"
    );

    // inline builtins
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local x, y, z = ...
local function test(a, b, c, d, op)
    return op(a, b) * op(c, d)
end

local min = math.min

local r1 = test(x, y, 2, 4, math.max)
local r2 = test(x, y, 2, 4, min)
local r3 = test(x, y, 2, 4, z)

return r1, r2, r3
)",
                   1,
                   2
               ),
        R"(
GETVARARGS R0 3
DUPCLOSURE R3 K0 ['test']
GETIMPORT R4 3 [math.min]
GETIMPORT R6 5 [math.max]
FASTCALL2 18 R0 R1 L0
MOVE R8 R0
MOVE R9 R1
MOVE R7 R6
CALL R7 2 1
L0: MULK R5 R7 K6 [4]
FASTCALL2 19 R0 R1 L1
MOVE R8 R0
MOVE R9 R1
MOVE R7 R4
CALL R7 2 1
L1: MULK R6 R7 K7 [2]
MOVE R8 R2
MOVE R9 R0
MOVE R10 R1
CALL R8 2 1
MOVE R9 R2
LOADN R10 2
LOADN R11 4
CALL R9 2 1
MUL R7 R8 R9
RETURN R5 3
)"
    );
}

TEST_CASE("InlineNonArgumentConstConditionals")
{
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local test = false

local function foo(a)
    if test then
        for i = 1,10 do
            print(table.unpack(table.create(100, i)))
        end
    end
    return a + 42
end

local x = foo(1)
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADN R1 43
RETURN R1 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local test = true

local function foo(a)
    if not test then
        for i = 1,10 do
            print(table.unpack(table.create(100, i)))
        end
    end
    return a + 42
end

local x = foo(1)
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADN R1 43
RETURN R1 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local test = false

local function foo(a)
    if not test then
        return a + 42
    end

    for i = 1,10 do
        print(table.unpack(table.create(100, i)))
    end
end

local x = foo(1)
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADN R1 43
RETURN R1 1
)"
    );
}

TEST_CASE("InlineConstConditionals")
{
    // the most expensive part does not participate in cost model if branches are const
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    if a == 1 then
        return 42
    elseif a == 2 then
        return -1
    else
        for i = 1,10 do
            print(table.unpack(table.create(100, i)))
        end
    end
end

local x = foo(1)
local y = foo(2)
return x, y
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADN R1 42
LOADN R2 -1
RETURN R1 2
)"
    );

    // constant conditions can be deeply nested
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    local s = 0
    for i = 1,5 do
        if a == 1 then
            s += i
        elseif a == 2 then
            s -= i
        else
            print(table.unpack(table.create(100, i)))
        end
    end
    return s
end

local x = foo(1)
local y = foo(2)
return x, y
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADN R1 0
ADDK R1 R1 K1 [1]
ADDK R1 R1 K2 [2]
ADDK R1 R1 K3 [3]
ADDK R1 R1 K4 [4]
ADDK R1 R1 K5 [5]
LOADN R2 0
SUBK R2 R2 K1 [1]
SUBK R2 R2 K2 [2]
SUBK R2 R2 K3 [3]
SUBK R2 R2 K4 [4]
SUBK R2 R2 K5 [5]
RETURN R1 2
)"
    );

    // works in if-else expressions
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a, b, c, d)
    return if a > 10 then a + b else magic({a, b, c}, {d})
end

local x = foo(20, 1, 2, 3, 4, 5)
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADN R1 21
RETURN R1 1
)"
    );

    // collapsing long if chains
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function funnyhex(a)
    local z = string.byte('0')
    local set = "0123456789abcdef"
    if a < 10 then return string.sub(set, a+1, a+1)
    elseif a < 100 then return `{string.sub(set, (a/10)%10+1, (a/10)%10+1)}{string.sub(set, a%10+1, a%10+1)}`
    elseif a < 1000 then return `{string.sub(set, (a/100)%10+1, (a/100)%10+1)}{string.sub(set, (a/10)%10+1, (a/10)%10+1)}{string.sub(set, a%10+1, a%10+1)}`
    elseif a < 10000 then return `{string.sub(set, (a/1000)%10+1, (a/1000)%10+1)}{string.sub(set, (a/100)%10+1, (a/100)%10+1)}{string.sub(set, (a/10)%10+1, (a/10)%10+1)}{string.sub(set, a%10+1, a%10+1)}`
    elseif a < 100000 then return `{string.sub(set, (a/10000)%10+1, (a/10000)%10+1)}{string.sub(set, (a/1000)%10+1, (a/1000)%10+1)}{string.sub(set, (a/100)%10+1, (a/100)%10+1)}{string.sub(set, (a/10)%10+1, (a/10)%10+1)}{string.sub(set, a%10+1, a%10+1)}`
    else return tostring(a) end
end

local a = funnyhex(1)
local b = funnyhex(24)
local c = funnyhex(560)
local d = funnyhex(8943)
local e = funnyhex(46825)
return a, b, c, d, e
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['funnyhex']
LOADK R1 K1 ['1']
LOADK R2 K2 ['24']
LOADK R3 K3 ['560']
LOADK R4 K4 ['8943']
LOADK R5 K5 ['46825']
RETURN R1 5
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function funnyhex(a)
    local z = string.byte('0')
    local set = "0123456789abcdef"
    if a < 10 then return string.sub(set, a+1, a+1) end
    if a < 100 then return `{string.sub(set, (a/10)%10+1, (a/10)%10+1)}{string.sub(set, a%10+1, a%10+1)}` end
    if a < 1000 then return `{string.sub(set, (a/100)%10+1, (a/100)%10+1)}{string.sub(set, (a/10)%10+1, (a/10)%10+1)}{string.sub(set, a%10+1, a%10+1)}` end
    if a < 10000 then return `{string.sub(set, (a/1000)%10+1, (a/1000)%10+1)}{string.sub(set, (a/100)%10+1, (a/100)%10+1)}{string.sub(set, (a/10)%10+1, (a/10)%10+1)}{string.sub(set, a%10+1, a%10+1)}` end
    if a < 100000 then return `{string.sub(set, (a/10000)%10+1, (a/10000)%10+1)}{string.sub(set, (a/1000)%10+1, (a/1000)%10+1)}{string.sub(set, (a/100)%10+1, (a/100)%10+1)}{string.sub(set, (a/10)%10+1, (a/10)%10+1)}{string.sub(set, a%10+1, a%10+1)}` end
    return tostring(a)
end

local a = funnyhex(1)
local b = funnyhex(24)
local c = funnyhex(560)
local d = funnyhex(8943)
local e = funnyhex(46825)
return a, b, c, d, e
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['funnyhex']
LOADK R1 K1 ['1']
LOADK R2 K2 ['24']
LOADK R3 K3 ['560']
LOADK R4 K4 ['8943']
LOADK R5 K5 ['46825']
RETURN R1 5
)"
    );
}

TEST_CASE("InlineLoopIteration")
{
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    local s = 0
    for i = 1,a do
        s += i
    end
    return s
end

local x = foo(3)
local y = foo(100)
return x, y
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADN R1 0
ADDK R1 R1 K1 [1]
ADDK R1 R1 K2 [2]
ADDK R1 R1 K3 [3]
MOVE R2 R0
LOADN R3 100
CALL R2 1 1
RETURN R1 2
)"
    );
}

TEST_CASE("InlineOnlyRemoveTerminatingJump")
{

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local props = {}
local changes = {}

local function perform(name, valueType, updateFunction)
    local valueObj = script:FindFirstChild(name)

    if valueObj then
        props[name] = valueObj.Value
    else
        return
    end

    if updateFunction then
        changes[name] = valueObj.Changed:Connect(function(newValue)
            props[name] = newValue
            updateFunction()
        end)
    end
end

local function performAll()
    perform("InitialElevation", "NumberValue", nil)
    perform("InitialDistance", "NumberValue", nil)

    print("done");
end
)",
                   2,
                   2
               ),
        R"(
GETIMPORT R0 1 [script]
LOADK R2 K2 ['InitialElevation']
NAMECALL R0 R0 K3 ['FindFirstChild']
CALLFB R0 2 1 [0]
JUMPIFNOT R0 L0
GETUPVAL R1 0
GETTABLEKS R2 R0 K4 ['Value']
SETTABLEKS R2 R1 K2 ['InitialElevation']
JUMP L0
JUMP L0
L0: GETIMPORT R0 1 [script]
LOADK R2 K5 ['InitialDistance']
NAMECALL R0 R0 K3 ['FindFirstChild']
CALLFB R0 2 1 [1]
JUMPIFNOT R0 L1
GETUPVAL R1 0
GETTABLEKS R2 R0 K4 ['Value']
SETTABLEKS R2 R1 K5 ['InitialDistance']
JUMP L1
JUMP L1
L1: GETIMPORT R0 7 [print]
LOADK R1 K8 ['done']
CALLFB R0 1 0 [2]
RETURN R0 0
)"
    );
}

TEST_CASE("InlineTableFunction")
{
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {
    f = function(x) return x + 1 end
}
return t.f(100)
)",
                   1,
                   2
               ),
        R"(
DUPTABLE R0 1
DUPCLOSURE R1 K2 ['f']
SETTABLEKS R1 R0 K0 ['f']
LOADN R1 101
RETURN R1 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {
    f = function(x) return x + 1 end
} :: any
return t.f(100)
)",
                   1,
                   2
               ),
        R"(
DUPTABLE R0 1
DUPCLOSURE R1 K2 ['f']
SETTABLEKS R1 R0 K0 ['f']
LOADN R1 101
RETURN R1 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {
    f = function(x) return x + 1 end
}
local g = t.f
return g(100)
)",
                   1,
                   2
               ),
        R"(
DUPTABLE R0 1
DUPCLOSURE R1 K2 ['f']
SETTABLEKS R1 R0 K0 ['f']
GETTABLEKS R1 R0 K0 ['f']
LOADN R2 101
RETURN R2 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {
    f = function(x) return x + 1 end
}
return (t).f(100)
)",
                   1,
                   2
               ),
        R"(
DUPTABLE R0 1
DUPCLOSURE R1 K2 ['f']
SETTABLEKS R1 R0 K0 ['f']
LOADN R1 101
RETURN R1 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {
    f = function(x) return x + 1 end
}
return t.f<<number>>(100)
)",
                   1,
                   2
               ),
        R"(
DUPTABLE R0 1
DUPCLOSURE R1 K2 ['f']
SETTABLEKS R1 R0 K0 ['f']
LOADN R1 101
RETURN R1 1
)"
    );

    // cannot inline if the table escapes
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function id(x) return x end
local t = {
    f = function(x) return x + 1 end
}
id(t)
return t.f(1)
)",
                   2,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['id']
DUPTABLE R1 2
DUPCLOSURE R2 K3 ['f']
SETTABLEKS R2 R1 K1 ['f']
GETTABLEKS R2 R1 K1 ['f']
LOADN R3 1
CALL R2 1 -1
RETURN R2 -1
)"
    );

    // cannot inline if the table is mutated (individual key mutability is not tracked)
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = { f = function(x) return x + 1 end }
t.g = print
return t.f(1)
)",
                   1,
                   2
               ),
        R"(
DUPTABLE R0 1
DUPCLOSURE R1 K2 ['f']
SETTABLEKS R1 R0 K0 ['f']
GETIMPORT R1 4 [print]
SETTABLEKS R1 R0 K5 ['g']
GETTABLEKS R1 R0 K0 ['f']
LOADN R2 1
CALL R1 1 -1
RETURN R1 -1
)"
    );

    // empty key handling
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {
    [""] = "anything",
    f = function(x) return x + 1 end
}
return t.f(100)
)",
                   1,
                   2
               ),
        R"(
NEWTABLE R0 2 0
LOADK R1 K0 ['anything']
SETTABLEKS R1 R0 K1 ['']
DUPCLOSURE R1 K2 ['f']
SETTABLEKS R1 R0 K3 ['f']
LOADN R1 101
RETURN R1 1
)"
    );

    // duplicate key handling
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {
    f = function(x) return x + 1 end,
    ["f"] = function() return 2 end
}
return t.f(100)
)",
                   2,
                   2
               ),
        R"(
NEWTABLE R0 2 0
DUPCLOSURE R1 K0 ['f']
SETTABLEKS R1 R0 K1 ['f']
DUPCLOSURE R1 K2 []
SETTABLEKS R1 R0 K1 ['f']
LOADN R1 2
RETURN R1 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {
    f = function(x) return x + 1 end,
    f = function() return 2 end
}
return t.f(100)
)",
                   2,
                   2
               ),
        R"(
DUPTABLE R0 1
DUPCLOSURE R1 K2 ['f']
SETTABLEKS R1 R0 K0 ['f']
DUPCLOSURE R1 K3 ['f']
SETTABLEKS R1 R0 K0 ['f']
LOADN R1 2
RETURN R1 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local k = "f"
local t = {
    f = function(x) return x + 1 end,
    [k] = function() return 2 end
}
return t.f(100)
)",
                   2,
                   2
               ),
        R"(
NEWTABLE R0 2 0
DUPCLOSURE R1 K0 ['f']
SETTABLEKS R1 R0 K1 ['f']
DUPCLOSURE R1 K2 []
SETTABLEKS R1 R0 K1 ['f']
LOADN R1 2
RETURN R1 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local k = ...
local t = {
    f = function(x) return x + 1 end,
    [k] = function() return 2 end
}
return t.f(100)
)",
                   2,
                   2
               ),
        R"(
GETVARARGS R0 1
NEWTABLE R1 2 0
DUPCLOSURE R2 K0 ['f']
SETTABLEKS R2 R1 K1 ['f']
DUPCLOSURE R2 K2 []
SETTABLE R2 R1 R0
GETTABLEKS R2 R1 K1 ['f']
LOADN R3 100
CALL R2 1 -1
RETURN R2 -1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local k = ...
local t = {
    [k] = function() return 2 end,
    f = function(x) return x + 1 end
}
return t.f(100)
)",
                   2,
                   2
               ),
        R"(
GETVARARGS R0 1
NEWTABLE R1 2 0
DUPCLOSURE R2 K0 []
SETTABLE R2 R1 R0
DUPCLOSURE R2 K1 ['f']
SETTABLEKS R2 R1 K2 ['f']
LOADN R2 101
RETURN R2 1
)"
    );
}

TEST_CASE("ReturnConsecutive")
{
    // we can return a single local directly
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local x = ...
return x
)"),
        R"(
GETVARARGS R0 1
RETURN R0 1
)"
    );

    // or multiple, when they are allocated in consecutive registers
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local x, y = ...
return x, y
)"),
        R"(
GETVARARGS R0 2
RETURN R0 2
)"
    );

    // but not if it's an expression
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local x, y = ...
return x, y + 1
)"),
        R"(
GETVARARGS R0 2
MOVE R2 R0
ADDK R3 R1 K0 [1]
RETURN R2 2
)"
    );

    // or a local with wrong register number
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local x, y = ...
return y, x
)"),
        R"(
GETVARARGS R0 2
MOVE R2 R1
MOVE R3 R0
RETURN R2 2
)"
    );

    // also double check the optimization doesn't trip on no-argument return (these are rare)
    CHECK_EQ(
        "\n" + compileFunction0(R"(
return
)"),
        R"(
RETURN R0 0
)"
    );

    // this optimization also works in presence of group / type casts
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local x, y = ...
return (x), y :: number
)"),
        R"(
GETVARARGS R0 2
RETURN R0 2
)"
    );
}

TEST_CASE("OptimizationLevel")
{
    // at optimization level 1, no inlining is performed
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    return a
end

return foo(42)
)",
                   1,
                   1
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
MOVE R1 R0
LOADN R2 42
CALL R1 1 -1
RETURN R1 -1
)"
    );

    // you can override the level from 1 to 2 to force it
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
--!optimize 2
local function foo(a)
    return a
end

return foo(42)
)",
                   1,
                   1
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADN R1 42
RETURN R1 1
)"
    );

    // you can also override it externally
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    return a
end

return foo(42)
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADN R1 42
RETURN R1 1
)"
    );

    // ... after which you can downgrade it back via hot comment
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
--!optimize 1
local function foo(a)
    return a
end

return foo(42)
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
MOVE R1 R0
LOADN R2 42
CALL R1 1 -1
RETURN R1 -1
)"
    );
}

TEST_CASE("BuiltinFolding")
{
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
return
    math.abs(-42),
    math.acos(1),
    math.asin(0),
    math.atan2(0, 1),
    math.atan(0),
    math.ceil(1.5),
    math.cosh(0),
    math.cos(0),
    math.deg(3.14159265358979323846),
    math.exp(0),
    math.floor(-1.5),
    math.fmod(7, 3),
    math.ldexp(0.5, 3),
    math.log10(100),
    math.log(1),
    math.log(4, 2),
    math.log(64, 4),
    math.max(1, 2, 3),
    math.min(1, 2, 3),
    math.pow(3, 3),
    math.floor(math.rad(180)),
    math.sinh(0),
    math.sin(0),
    math.sqrt(9),
    math.tanh(0),
    math.tan(0),
    bit32.arshift(-10, 1),
    bit32.arshift(10, 1),
    bit32.band(1, 3),
    bit32.bnot(-2),
    bit32.bor(1, 2),
    bit32.bxor(3, 7),
    bit32.btest(1, 3),
    bit32.extract(100, 1, 3),
    bit32.lrotate(100, -1),
    bit32.lshift(100, 1),
    bit32.replace(100, 5, 1, 3),
    bit32.rrotate(100, -1),
    bit32.rshift(100, 1),
    type(100),
    string.byte("a"),
    string.byte("abc", 2),
    string.len("abc"),
    typeof(true),
    math.clamp(-1, 0, 1),
    math.sign(77),
    math.round(7.6),
    bit32.extract(-1, 31),
    bit32.replace(100, 1, 0),
    math.log(100, 10),
    typeof(nil),
    type(vector.create(1, 0, 0)),
    (type("fin")),
    math.isnan(0/0),
    math.isnan(0),
    math.isinf(math.huge),
    math.isinf(-4),
    math.isfinite(42),
    math.isfinite(-math.huge)
)",
                   0,
                   2
               ),
        R"(
LOADN R0 42
LOADN R1 0
LOADN R2 0
LOADN R3 0
LOADN R4 0
LOADN R5 2
LOADN R6 1
LOADN R7 1
LOADN R8 180
LOADN R9 1
LOADN R10 -2
LOADN R11 1
LOADN R12 4
LOADN R13 2
LOADN R14 0
LOADN R15 2
LOADN R16 3
LOADN R17 3
LOADN R18 1
LOADN R19 27
LOADN R20 3
LOADN R21 0
LOADN R22 0
LOADN R23 3
LOADN R24 0
LOADN R25 0
LOADK R26 K0 [4294967291]
LOADN R27 5
LOADN R28 1
LOADN R29 1
LOADN R30 3
LOADN R31 4
LOADB R32 1
LOADN R33 2
LOADN R34 50
LOADN R35 200
LOADN R36 106
LOADN R37 200
LOADN R38 50
LOADK R39 K1 ['number']
LOADN R40 97
LOADN R41 98
LOADN R42 3
LOADK R43 K2 ['boolean']
LOADN R44 0
LOADN R45 1
LOADN R46 8
LOADN R47 1
LOADN R48 101
LOADN R49 2
LOADK R50 K3 ['nil']
LOADK R51 K4 ['vector']
LOADK R52 K5 ['string']
LOADB R53 1
LOADB R54 0
LOADB R55 1
LOADB R56 0
LOADB R57 1
LOADB R58 0
RETURN R0 59
)"
    );
}

TEST_CASE("BuiltinFoldingProhibited")
{
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
return
    math.abs(),
    math.max(1, true),
    string.byte("abc", 42),
    bit32.rshift(10, 42),
    bit32.extract(1, 2, "3"),
    bit32.bor(1, true),
    bit32.band(1, true),
    bit32.bxor(1, true),
    bit32.btest(1, true),
    math.min(1, true),
    typeof(vector.create(1, 0, 0))
)",
                   0,
                   2
               ),
        R"(
FASTCALL 2 L0
GETIMPORT R0 2 [math.abs]
CALL R0 0 1
L0: LOADN R2 1
FASTCALL2K 18 R2 K3 L1 [true]
LOADK R3 K3 [true]
GETIMPORT R1 5 [math.max]
CALL R1 2 1
L1: LOADK R3 K6 ['abc']
FASTCALL2K 41 R3 K7 L2 [42]
LOADK R4 K7 [42]
GETIMPORT R2 10 [string.byte]
CALL R2 2 1
L2: LOADN R4 10
FASTCALL2K 39 R4 K7 L3 [42]
LOADK R5 K7 [42]
GETIMPORT R3 13 [bit32.rshift]
CALL R3 2 1
L3: LOADN R5 1
LOADN R6 2
LOADK R7 K14 ['3']
FASTCALL 34 L4
GETIMPORT R4 16 [bit32.extract]
CALL R4 3 1
L4: LOADN R6 1
FASTCALL2K 31 R6 K3 L5 [true]
LOADK R7 K3 [true]
GETIMPORT R5 18 [bit32.bor]
CALL R5 2 1
L5: LOADN R7 1
FASTCALL2K 29 R7 K3 L6 [true]
LOADK R8 K3 [true]
GETIMPORT R6 20 [bit32.band]
CALL R6 2 1
L6: LOADN R8 1
FASTCALL2K 32 R8 K3 L7 [true]
LOADK R9 K3 [true]
GETIMPORT R7 22 [bit32.bxor]
CALL R7 2 1
L7: LOADN R9 1
FASTCALL2K 33 R9 K3 L8 [true]
LOADK R10 K3 [true]
GETIMPORT R8 24 [bit32.btest]
CALL R8 2 1
L8: LOADN R10 1
FASTCALL2K 19 R10 K3 L9 [true]
LOADK R11 K3 [true]
GETIMPORT R9 26 [math.min]
CALL R9 2 1
L9: LOADK R11 K27 [1, 0, 0]
FASTCALL1 44 R11 L10
GETIMPORT R10 29 [typeof]
CALL R10 1 1
L10: RETURN R0 11
)"
    );
}

TEST_CASE("BuiltinFoldingProhibitedCoverage")
{
    const char* builtins[] = {
        "math.abs",  "math.acos",   "math.asin",   "math.atan2",    "math.atan",     "math.ceil",    "math.cosh",     "math.cos",      "math.deg",
        "math.exp",  "math.floor",  "math.fmod",   "math.ldexp",    "math.log10",    "math.log",     "math.max",      "math.min",      "math.pow",
        "math.rad",  "math.sinh",   "math.sin",    "math.sqrt",     "math.tanh",     "math.tan",     "bit32.arshift", "bit32.band",    "bit32.bnot",
        "bit32.bor", "bit32.bxor",  "bit32.btest", "bit32.extract", "bit32.lrotate", "bit32.lshift", "bit32.replace", "bit32.rrotate", "bit32.rshift",
        "type",      "string.byte", "string.len",  "typeof",        "math.clamp",    "math.sign",    "math.round",
    };

    for (const char* func : builtins)
    {
        std::string source = "return ";
        source += func;
        source += "()";

        std::string bc = compileFunction(source.c_str(), 0, 2);

        CHECK(bc.find("FASTCALL") != std::string::npos);
    }
}

TEST_CASE("BuiltinFoldingMultret")
{
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local NoLanes: Lanes = --[[                             ]] 0b0000000000000000000000000000000
local OffscreenLane: Lane = --[[                        ]] 0b1000000000000000000000000000000

local function getLanesToRetrySynchronouslyOnError(root: FiberRoot): Lanes
    local everythingButOffscreen = bit32.band(root.pendingLanes, bit32.bnot(OffscreenLane))
    if everythingButOffscreen ~= NoLanes then
        return everythingButOffscreen
    end
    if bit32.band(everythingButOffscreen, OffscreenLane) ~= 0 then
        return OffscreenLane
    end
    return NoLanes
end
)",
                   0,
                   2
               ),
        R"(
GETTABLEKS R2 R0 K0 ['pendingLanes']
FASTCALL2K 29 R2 K1 L0 [3221225471]
LOADK R3 K1 [3221225471]
GETIMPORT R1 4 [bit32.band]
CALL R1 2 1
L0: JUMPXEQKN R1 K5 L1 [0]
RETURN R1 1
L1: FASTCALL2K 29 R1 K6 L2 [1073741824]
MOVE R3 R1
LOADK R4 K6 [1073741824]
GETIMPORT R2 4 [bit32.band]
CALL R2 2 1
L2: JUMPXEQKN R2 K5 L3 [0]
LOADK R2 K6 [1073741824]
RETURN R2 1
L3: LOADN R2 0
RETURN R2 1
)"
    );

    // Note: similarly, here we should have folded the return value but haven't because it's the last call in the sequence
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
return math.abs(-42)
)",
                   0,
                   2
               ),
        R"(
LOADN R0 42
RETURN R0 1
)"
    );
}

TEST_CASE("BuiltinFoldingProhibitedInOptions")
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
    Luau::CompileOptions options;
    options.optimizationLevel = 2;

    // math.floor from the test is excluded in this list on purpose
    static const char* kDisabledBuiltins[] = {"tostring", "math.abs", "math.sqrt", nullptr};
    options.disabledBuiltins = kDisabledBuiltins;

    Luau::compileOrThrow(bcb, "return math.abs(-42), math.floor(-1.5), math.sqrt(9), (tostring(2))", options);

    std::string result = bcb.dumpFunction(0);

    CHECK_EQ(
        "\n" + result,
        R"(
GETIMPORT R0 2 [math.abs]
LOADN R1 -42
CALL R0 1 1
LOADN R1 -2
GETIMPORT R2 4 [math.sqrt]
LOADN R3 9
CALL R2 1 1
GETIMPORT R3 6 [tostring]
LOADN R4 2
CALL R3 1 1
RETURN R0 4
)"
    );
}

TEST_CASE("LocalReassign")
{
    // locals can be re-assigned and the register gets reused
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local function test(a, b)
    local c = a
    return c + b
end
)"),
        R"(
ADD R2 R0 R1
RETURN R2 1
)"
    );

    // this works if the expression is using type casts or grouping
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local function test(a, b)
    local c = (a :: number)
    return c + b
end
)"),
        R"(
ADD R2 R0 R1
RETURN R2 1
)"
    );

    // the optimization requires that neither local is mutated
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local function test(a, b)
    local c = a
    c += 0
    local d = b
    b += 0
    return c + d
end
)"),
        R"(
MOVE R2 R0
ADDK R2 R2 K0 [0]
MOVE R3 R1
ADDK R1 R1 K0 [0]
ADD R4 R2 R3
RETURN R4 1
)"
    );

    // sanity check for two values
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local function test(a, b)
    local c = a
    local d = b
    return c + d
end
)"),
        R"(
ADD R2 R0 R1
RETURN R2 1
)"
    );

    // note: we currently only support this for single assignments
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local function test(a, b)
    local c, d = a, b
    return c + d
end
)"),
        R"(
MOVE R2 R0
MOVE R3 R1
ADD R4 R2 R3
RETURN R4 1
)"
    );

    // of course, captures capture the original register as well (by value since it's immutable)
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function test(a, b)
    local c = a
    local d = b
    return function() return c + d end
end
)",
                   1
               ),
        R"(
NEWCLOSURE R2 P0
CAPTURE VAL R0
CAPTURE VAL R1
RETURN R2 1
)"
    );
}

TEST_CASE("MultipleAssignments")
{
    // order of assignments is left to right
    CHECK_EQ(
        "\n" + compileFunction0(R"(
        local a, b
        a, b = f(1), f(2)
    )"),
        R"(
LOADNIL R0
LOADNIL R1
GETIMPORT R2 1 [f]
LOADN R3 1
CALL R2 1 1
MOVE R0 R2
GETIMPORT R2 1 [f]
LOADN R3 2
CALL R2 1 1
MOVE R1 R2
RETURN R0 0
)"
    );

    // this includes table assignments
    CHECK_EQ(
        "\n" + compileFunction0(R"(
        local t
        t[1], t[2] = 3, 4
    )"),
        R"(
LOADNIL R0 ['t']
LOADNIL R1 ['t']
LOADN R2 3
LOADN R3 4
SETTABLEN R2 R0 1
SETTABLEN R3 R1 2
RETURN R0 0
)"
    );

    // semantically, we evaluate the right hand side first; this allows us to e.g swap elements in a table easily
    CHECK_EQ(
        "\n" + compileFunction0(R"(
        local t = ...
        t[1], t[2] = t[2], t[1]
    )"),
        R"(
GETVARARGS R0 1
GETTABLEN R1 R0 2
GETTABLEN R2 R0 1
SETTABLEN R1 R0 1
SETTABLEN R2 R0 2
RETURN R0 0
)"
    );

    // however, we need to optimize local assignments; to do this well, we need to handle assignment conflicts
    // let's first go through a few cases where there are no conflicts:

    // when multiple assignments have no conflicts (all local vars are read after being assigned), codegen is the same as a series of single
    // assignments
    CHECK_EQ(
        "\n" + compileFunction0(R"(
        local xm1, x, xp1, xi = ...

        xm1,x,xp1,xi = x,xp1,xp1+1,xi-1
    )"),
        R"(
GETVARARGS R0 4
MOVE R0 R1
MOVE R1 R2
ADDK R2 R2 K0 [1]
SUBK R3 R3 K0 [1]
RETURN R0 0
)"
    );

    // similar example to above from a more complex case
    CHECK_EQ(
        "\n" + compileFunction0(R"(
        local a, b, c, d, e, f, g, h, t1, t2 = ...

        h, g, f, e, d, c, b, a = g, f, e, d + t1, c, b, a, t1 + t2
    )"),
        R"(
GETVARARGS R0 10
MOVE R7 R6
MOVE R6 R5
MOVE R5 R4
ADD R4 R3 R8
MOVE R3 R2
MOVE R2 R1
MOVE R1 R0
ADD R0 R8 R9
RETURN R0 0
)"
    );

    // when locals have a conflict, we assign temporaries instead of locals, and at the end copy the values back
    // the basic example of this is a swap/rotate
    CHECK_EQ(
        "\n" + compileFunction0(R"(
        local a, b = ...
        a, b = b, a
    )"),
        R"(
GETVARARGS R0 2
MOVE R2 R1
MOVE R1 R0
MOVE R0 R2
RETURN R0 0
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(
        local a, b, c = ...
        a, b, c = c, a, b
    )"),
        R"(
GETVARARGS R0 3
MOVE R3 R2
MOVE R4 R0
MOVE R2 R1
MOVE R0 R3
MOVE R1 R4
RETURN R0 0
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(
        local a, b, c = ...
        a, b, c = b, c, a
    )"),
        R"(
GETVARARGS R0 3
MOVE R3 R1
MOVE R1 R2
MOVE R2 R0
MOVE R0 R3
RETURN R0 0
)"
    );

    // multiple assignments with multcall handling - foo() evalutes to temporary registers and they are copied out to target
    CHECK_EQ(
        "\n" + compileFunction0(R"(
        local a, b, c, d = ...
        a, b, c, d = 1, foo()
    )"),
        R"(
GETVARARGS R0 4
LOADN R0 1
GETIMPORT R4 1 [foo]
CALL R4 0 3
MOVE R1 R4
MOVE R2 R5
MOVE R3 R6
RETURN R0 0
)"
    );

    // note that during this we still need to handle local reassignment, eg when table assignments are performed
    CHECK_EQ(
        "\n" + compileFunction0(R"(
        local a, b, c, d = ...
        a, b[a], c[d], d = 1, foo()
    )"),
        R"(
GETVARARGS R0 4
LOADN R4 1
GETIMPORT R6 1 [foo]
CALL R6 0 3
SETTABLE R6 R1 R0
SETTABLE R7 R2 R3
MOVE R0 R4
MOVE R3 R8
RETURN R0 0
)"
    );

    // multiple assignments with multcall handling - foo evaluates to a single argument so all remaining locals are assigned to nil
    // note that here we don't assign the locals directly, as this case is very rare so we use the similar code path as above
    CHECK_EQ(
        "\n" + compileFunction0(R"(
        local a, b, c, d = ...
        a, b, c, d = 1, foo
    )"),
        R"(
GETVARARGS R0 4
LOADN R0 1
GETIMPORT R4 1 [foo]
LOADNIL R5
LOADNIL R6
MOVE R1 R4
MOVE R2 R5
MOVE R3 R6
RETURN R0 0
)"
    );

    // note that we also try to use locals as a source of assignment directly when assigning fields; this works using old local value when possible
    CHECK_EQ(
        "\n" + compileFunction0(R"(
        local a, b = ...
        a[1], a[2] = b, b + 1
    )"),
        R"(
GETVARARGS R0 2
ADDK R2 R1 K0 [1]
SETTABLEN R1 R0 1
SETTABLEN R2 R0 2
RETURN R0 0
)"
    );

    // ... of course if the local is reassigned, we defer the assignment until later
    CHECK_EQ(
        "\n" + compileFunction0(R"(
        local a, b = ...
        b, a[1] = 42, b
    )"),
        R"(
GETVARARGS R0 2
LOADN R2 42
SETTABLEN R1 R0 1
MOVE R1 R2
RETURN R0 0
)"
    );

    // when there are more expressions when values, we evalute them for side effects, but they also participate in conflict handling
    CHECK_EQ(
        "\n" + compileFunction0(R"(
        local a, b = ...
        a, b = 1, 2, a + b
    )"),
        R"(
GETVARARGS R0 2
LOADN R2 1
LOADN R3 2
ADD R4 R0 R1
MOVE R0 R2
MOVE R1 R3
RETURN R0 0
)"
    );

    // because we perform assignments to complex l-values after assignments to locals, we make sure register conflicts are tracked accordingly
    CHECK_EQ(
        "\n" + compileFunction0(R"(
        local a, b = ...
        a[1], b = b, b + 1
    )"),
        R"(
GETVARARGS R0 2
ADDK R2 R1 K0 [1]
SETTABLEN R1 R0 1
MOVE R1 R2
RETURN R0 0
)"
    );
}

TEST_CASE("BuiltinExtractK")
{
    // below, K0 refers to a packed f+w constant for bit32.extractk builtin
    // K1 and K2 refer to 1 and 3 and are only used during fallback path
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local v = ...

return bit32.extract(v, 1, 3)
)"),
        R"(
GETVARARGS R0 1
FASTCALL2K 59 R0 K0 L0 [65]
MOVE R2 R0
LOADK R3 K1 [1]
LOADK R4 K2 [3]
GETIMPORT R1 5 [bit32.extract]
CALL R1 3 -1
L0: RETURN R1 -1
)"
    );
}

TEST_CASE("SkipSelfAssignment")
{
    CHECK_EQ("\n" + compileFunction0("local a a = a"), R"(
LOADNIL R0
RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a a = a :: number"), R"(
LOADNIL R0
RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a a = (((a)))"), R"(
LOADNIL R0
RETURN R0 0
)");

    // Keep it on optimization level 0
    CHECK_EQ("\n" + compileFunction("local a a = a", 0, 0), R"(
LOADNIL R0
MOVE R0 R0
RETURN R0 0
)");
}

TEST_CASE("ElideJumpAfterIf")
{
    // break refers to outer loop => we can elide unconditional branches
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local foo, bar = ...
repeat
    if foo then break
    elseif bar then break
    end
    print(1234)
until foo == bar
)"),
        R"(
GETVARARGS R0 2
L0: JUMPIFNOT R0 L1
RETURN R0 0
L1: JUMPIF R1 L2
GETIMPORT R2 1 [print]
LOADN R3 1234
CALL R2 1 0
JUMPIFEQ R0 R1 L2
JUMPBACK L0
L2: RETURN R0 0
)"
    );

    // break refers to inner loop => branches remain
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local foo, bar = ...
repeat
    if foo then while true do break end
    elseif bar then while true do break end
    end
    print(1234)
until foo == bar
)"),
        R"(
GETVARARGS R0 2
L0: JUMPIFNOT R0 L1
JUMP L2
JUMPBACK L2
JUMP L2
L1: JUMPIFNOT R1 L2
JUMP L2
JUMPBACK L2
L2: GETIMPORT R2 1 [print]
LOADN R3 1234
CALL R2 1 0
JUMPIFEQ R0 R1 L3
JUMPBACK L0
L3: RETURN R0 0
)"
    );
}

TEST_CASE("StringExtensionFastcalls")
{
    ScopedFastFlag stringExtensions{FFlag::LuwuStringExtensions, true};

    CHECK_EQ(
        "\n" + compileFunction0(R"(
local s = ...
return string.startswith(s, "a"), string.endswith(s, "a", "b"), string.contains(s, "a")
)"),
        R"(
GETVARARGS R0 1
FASTCALL2K 136 R0 K0 L0 ['a']
MOVE R2 R0
LOADK R3 K0 ['a']
GETIMPORT R1 3 [string.startswith]
CALL R1 2 1
L0: LOADK R4 K0 ['a']
LOADK R5 K4 ['b']
FASTCALL3 137 R0 R4 R5 L1
MOVE R3 R0
GETIMPORT R2 6 [string.endswith]
CALL R2 3 1
L1: FASTCALL2K 138 R0 K0 L2 ['a']
MOVE R4 R0
LOADK R5 K0 ['a']
GETIMPORT R3 8 [string.contains]
CALL R3 2 -1
L2: RETURN R1 -1
)"
    );
}

TEST_CASE("StringMethodsOnProvenStringsCompileAsFunctions")
{
    ScopedFastFlag stringExtensions{FFlag::LuwuStringExtensions, true};

    // each pair compiles to exactly the same bytecode: an import and a fastcall (or a call), no NAMECALL
    const std::pair<const char*, const char*> kSameAsFunctionForm[] = {
        // a literal
        {R"(return ("abc"):startswith("a"))", R"(return string.startswith("abc", "a"))"},
        // an unwritten local initialized with one
        {R"(local s = "abc" return s:upper())", R"(local s = "abc" return string.upper(s))"},
        // the result of a string function, and a chain of them, where a call receiver passes only its first value
        {R"(local s = string.rep("a", 3) return s:sub(1, 2))", R"(local s = string.rep("a", 3) return string.sub(s, 1, 2))"},
        {R"(local s = tostring(...) return s:lower():upper())", R"(local s = tostring(...) return string.upper((string.lower(s))))"},
        // a concatenation of proven strings and numbers
        {R"(local s = "a" .. 1 return s:len())", R"(local s = "a" .. 1 return string.len(s))"},
        // a `type(x) == "string"` branch and assert
        {R"(local s = ... if type(s) == "string" then return s:len() end return 0)",
         R"(local s = ... if type(s) == "string" then return string.len(s) end return 0)"},
        {R"(local s = ... assert(type(s) == "string") return s:find("x"))", R"(local s = ... assert(type(s) == "string") return string.find(s, "x"))"},
        // a function that isn't a builtin is still called directly
        {R"(local s = "a" return s:format())", R"(local s = "a" return string.format(s))"},
    };

    for (const std::pair<const char*, const char*>& pair : kSameAsFunctionForm)
        CHECK_MESSAGE(compileFunction0(pair.first) == compileFunction0(pair.second), pair.first);

    // these stay method calls: an unproven receiver, a written local, a branch that writes the local, a name the string
    // library doesn't have, and a `string` global the module assigns
    const char* const kStillMethodCalls[] = {
        R"(local s = ... return s:upper())",
        R"(local s = "a" s = ... return s:upper())",
        R"(local s = ... if type(s) == "string" then s = {} return s:upper() end return 0)",
        R"(return ("abc"):fo())",
        R"(string = nil return ("abc"):upper())",
    };

    for (const char* source : kStillMethodCalls)
        CHECK_MESSAGE(compileFunction0(source).find("NAMECALL") != std::string::npos, source);
}

TEST_CASE("StringMethodsProvenByOrLeave")
{
    ScopedFastFlag stringExtensions{FFlag::LuwuStringExtensions, true};
    ScopedFastFlag doExpressions{FFlag::LuwuDoExpr, true};

    // `type(s) == "string" or return` proves `s` for the rest of the block, as a statement, a declaration's value or an
    // assignment's value
    const std::pair<const char*, const char*> kSameAsFunctionForm[] = {
        {R"(local s = ... typeof(s) == "string" or return 0 return s:len())", R"(local s = ... typeof(s) == "string" or return 0 return string.len(s))"},
        {R"(local s = ... local ok = type(s) == "string" or return 0 return s:upper())",
         R"(local s = ... local ok = type(s) == "string" or return 0 return string.upper(s))"},
        {R"(local s, ok = ... ok = type(s) == "string" or return 0 return s:upper())",
         R"(local s, ok = ... ok = type(s) == "string" or return 0 return string.upper(s))"},
    };

    for (const auto& entry : kSameAsFunctionForm)
    {
        const char* method = entry.first;
        const char* function = entry.second;
        CHECK_MESSAGE(compileFunction0(method) == compileFunction0(function), method);
    }

    // a write to `s` in the proving statement happens after the check and ends the proof
    const char* kStaysMethodCall[] = {
        R"(local s, ok = ... s, ok = 5, type(s) == "string" or return 0 return s:upper())",
        R"(local s = ... assert(type(s) == "string", do s = 5 give "m") return s:upper())",
    };

    for (const char* source : kStaysMethodCall)
        CHECK_MESSAGE(compileFunction0(source).find("NAMECALL") != std::string::npos, source);
}

TEST_CASE("StringMethodsOnTrustedStringAnnotations")
{
    ScopedFastFlag stringExtensions{FFlag::LuwuStringExtensions, true};

    const char* source = R"(
local function f(s: string)
    return s:startswith("a")
end
return f
)";

    // without trust, a `string` annotation proves nothing
    CHECK(compileFunction(source, 0).find("NAMECALL") != std::string::npos);

    ScopedFastFlag trustAnnotations{FFlag::DebugLuwuCompilerTrustsTypeAnnotations, true};
    CHECK(compileFunction(source, 0).find("NAMECALL") != std::string::npos);
    CHECK(compileFunction(("--!trust" + std::string(source)).c_str(), 0).find("NAMECALL") == std::string::npos);
}

TEST_CASE("StringMethodsOnUnprovenReceiversTryTheBuiltin")
{
    ScopedFastFlag stringExtensions{FFlag::LuwuStringExtensions, true};

    // each builtin is tried with the receiver's register, and falls back to the method call for anything that isn't a
    // string; `upper` isn't a builtin, so it stays a plain method call
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function f(s, p)
    return s:startswith("a"), s:sub(1, 2), s:endswith(p), s:len(), s:upper()
end
return f
)",
                   0
               ),
        R"(
FASTCALL2K 136 R0 K0 L0 ['a']
LOADK R4 K0 ['a']
NAMECALL R2 R0 K1 ['startswith']
CALL R2 2 1
L0: LOADN R5 1
LOADN R6 2
FASTCALL3 45 R0 R5 R6 L1
NAMECALL R3 R0 K2 ['sub']
CALL R3 3 1
L1: FASTCALL2 137 R0 R1 L2
MOVE R6 R1
NAMECALL R4 R0 K3 ['endswith']
CALL R4 2 1
L2: FASTCALL1 43 R0 L3
NAMECALL R5 R0 K4 ['len']
CALL R5 1 1
L3: NAMECALL R6 R0 K5 ['upper']
CALL R6 1 -1
RETURN R2 -1
)"
    );
}

TEST_CASE("StringMethodsStayMethodCallsWithTheFlagOff")
{
    ScopedFastFlag stringExtensions{FFlag::LuwuStringExtensions, false};

    CHECK(compileFunction0(R"(return ("abc"):upper())").find("NAMECALL") != std::string::npos);
}

TEST_CASE("BuiltinArity")
{
    // by default we can't assume that we know parameter/result count for builtins as they can be overridden at runtime
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
return math.abs(unknown())
)",
                   0,
                   1
               ),
        R"(
GETIMPORT R1 1 [unknown]
CALL R1 0 -1
FASTCALL 2 L0
GETIMPORT R0 4 [math.abs]
CALL R0 -1 -1
L0: RETURN R0 -1
)"
    );

    // however, when using optimization level 2, we assume compile time knowledge about builtin behavior even if we can't deoptimize that with fenv
    // in the test case below, this allows us to synthesize a more efficient FASTCALL1 (and use a fixed-return call to unknown)
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
return math.abs(unknown())
)",
                   0,
                   2
               ),
        R"(
GETIMPORT R1 1 [unknown]
CALL R1 0 1
FASTCALL1 2 R1 L0
GETIMPORT R0 4 [math.abs]
CALL R0 1 1
L0: RETURN R0 1
)"
    );

    // some builtins are variadic, and as such they can't use fixed-length fastcall variants
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
return math.max(0, unknown())
)",
                   0,
                   2
               ),
        R"(
LOADN R1 0
GETIMPORT R2 1 [unknown]
CALL R2 0 -1
FASTCALL 18 L0
GETIMPORT R0 4 [math.max]
CALL R0 -1 1
L0: RETURN R0 1
)"
    );

    // some builtins are not variadic but don't have a fixed number of arguments; we currently don't optimize this although we might start to in the
    // future
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
return bit32.extract(0, 1, unknown())
)",
                   0,
                   2
               ),
        R"(
LOADN R1 0
LOADN R2 1
GETIMPORT R3 1 [unknown]
CALL R3 0 -1
FASTCALL 34 L0
GETIMPORT R0 4 [bit32.extract]
CALL R0 -1 1
L0: RETURN R0 1
)"
    );

    // some builtins are not variadic and have a fixed number of arguments but are not none-safe, meaning that we can't replace calls that may
    // return none with calls that will return nil
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
return type(unknown())
)",
                   0,
                   2
               ),
        R"(
GETIMPORT R1 1 [unknown]
CALL R1 0 -1
FASTCALL 40 L0
GETIMPORT R0 3 [type]
CALL R0 -1 1
L0: RETURN R0 1
)"
    );

    // importantly, this optimization also helps us get around the multret inlining restriction for builtin wrappers
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function new()
    return setmetatable({}, MT)
end

return new()
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['new']
NEWTABLE R2 0 0
GETIMPORT R3 2 [MT]
FASTCALL2 61 R2 R3 L0
GETIMPORT R1 4 [setmetatable]
CALL R1 2 1
L0: RETURN R1 1
)"
    );

    // note that the results of this optimization are benign in fixed-arg contexts which dampens the effect of fenv substitutions on correctness in
    // practice
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local x = ...
local y, z = type(x)
return type(y, z)
)",
                   0,
                   2
               ),
        R"(
GETVARARGS R0 1
FASTCALL1 40 R0 L0
MOVE R2 R0
GETIMPORT R1 1 [type]
CALL R1 1 2
L0: FASTCALL2 40 R1 R2 L1
MOVE R4 R1
MOVE R5 R2
GETIMPORT R3 1 [type]
CALL R3 2 1
L1: RETURN R3 1
)"
    );
}

TEST_CASE("EncodedTypeTable")
{
    CHECK_EQ(
        "\n" + compileTypeTable(R"(
function myfunc(test: string, num: number)
    print(test)
end

function myfunc2(test: number?)
end

function myfunc3(test: string, n: number)
end

function myfunc4(test: string | number, n: number)
end

-- Promoted to function(any, any) since general unions are not supported.
-- Functions with all `any` parameters will have omitted type info.
function myfunc5(test: string | number, n: number | boolean)
end

function myfunc6(test: (number) -> string)
end

function myfunc7(test: true)
end

function myfunc8(test: "str")
end

myfunc('test')
)"),
        R"(
0: function(string, number)
1: function(number?)
2: function(string, number)
3: function(any, number)
5: function(function)
6: function(boolean)
7: function(string)
)"
    );

    CHECK_EQ(
        "\n" + compileTypeTable(R"(
local Str = {
    a = 1
}

-- Implicit `self` parameter is automatically assumed to be table type.
function Str:test(n: number)
    print(self.a, n)
end

Str:test(234)
)"),
        R"(
0: function(table, number)
)"
    );
}

TEST_CASE("HostTypesAreUserdata")
{
    CHECK_EQ(
        "\n" + compileTypeTable(R"(
function myfunc(test: string, num: number)
    print(test)
end

function myfunc2(test: Instance, num: number)
end

type Foo = string

function myfunc3(test: string, n: Foo)
end

function myfunc4<Bar>(test: Bar, n: Part)
end
)"),
        R"(
0: function(string, number)
1: function(userdata, number)
2: function(string, string)
3: function(any, userdata)
)"
    );
}

TEST_CASE("HostTypesVector")
{
    CHECK_EQ(
        "\n" + compileTypeTable(R"(
function myfunc(test: Instance, pos: Vector3)
end

function myfunc2<Vector3>(test: Instance, pos: Vector3)
end

do
    type Vector3 = number

    function myfunc3(test: Instance, pos: Vector3)
    end
end
)"),
        R"(
0: function(userdata, vector)
1: function(userdata, any)
2: function(userdata, number)
)"
    );
}

TEST_CASE("BuiltinTypeVector")
{
    CHECK_EQ(
        "\n" + compileTypeTable(R"(
function myfunc(test: Instance, pos: vector)
end
)"),
        R"(
0: function(userdata, vector)
)"
    );
}

TEST_CASE("TypeAliasScoping")
{
    CHECK_EQ(
        "\n" + compileTypeTable(R"(
do
    type Part = number
end

function myfunc1(test: Part, num: number)
end

do
    type Part = number

    function myfunc2(test: Part, num: number)
    end
end

repeat
    type Part = number
until (function(test: Part, num: number) end)()

function myfunc4(test: Instance, num: number)
end

type Instance = string
)"),
        R"(
0: function(userdata, number)
1: function(number, number)
2: function(number, number)
3: function(string, number)
)"
    );
}

TEST_CASE("TypeAliasResolve")
{
    CHECK_EQ(
        "\n" + compileTypeTable(R"(
type Foo1 = number
type Foo2 = { number }
type Foo3 = Part
type Foo4 = Foo1
type Foo5<X> = X

function myfunc(f1: Foo1, f2: Foo2, f3: Foo3, f4: Foo4, f5: Foo5<number>)
end

function myfuncerr(f1: Foo1<string>, f2: Foo5)
end

)"),
        R"(
0: function(number, table, userdata, number, any)
1: function(number, any)
)"
    );
}

TEST_CASE("TypeAliasSelfReference")
{
    // both uses of t inside its definition have to end the search
    CHECK_EQ(
        "\n" + compileTypeTable(R"(
type t = (t) | (t)
type a = b | b
type b = a | a

function myfunc(f1: t, f2: a, f3: number)
end
)"),
        R"(
0: function(any, any, number)
)"
    );
}

TEST_CASE("TypeAliasUsedTwice")
{
    CHECK_EQ(
        "\n" + compileTypeTable(R"(
type Id = number
type Pair = Id | Id
type Maybe = Id | nil

function myfunc(f1: Pair, f2: Maybe, f3: Pair | Id)
end
)"),
        R"(
0: function(number, number?, number)
)"
    );
}

TEST_CASE("TypeAliasChain")
{
    // resolving an alias again at each use would take 2^64 steps
    std::string doubling = "type a0 = number\n";
    for (int i = 1; i <= 64; ++i)
        doubling += "type a" + std::to_string(i) + " = a" + std::to_string(i - 1) + " | a" + std::to_string(i - 1) + "\n";

    CHECK_EQ(
        "\n" + compileTypeTable((doubling + "function myfunc(f: a64)\nend\n").c_str()),
        R"(
0: function(number)
)"
    );

    // a chain this long would overflow the native stack
    std::string chain = "type a0 = number\n";
    for (int i = 1; i <= 200000; ++i)
        chain += "type a" + std::to_string(i) + " = a" + std::to_string(i - 1) + "\n";

    CHECK_EQ(
        "\n" + compileTypeTable((chain + "function myfunc(f1: a200000, f2: a10)\nend\n").c_str()),
        R"(
0: function(any, number)
)"
    );
}

TEST_CASE("TypeUnionIntersection")
{
    CHECK_EQ(
        "\n" + compileTypeTable(R"(
function myfunc(test: string | nil, foo: nil)
end

function myfunc2(test: string & nil, foo: nil)
end

function myfunc3(test: string | number, foo: nil)
end

function myfunc4(test: string & number, foo: nil)
end
)"),
        R"(
0: function(string?, nil)
1: function(any, nil)
2: function(any, nil)
3: function(any, nil)
)"
    );
}

TEST_CASE("TypeGroup")
{
    CHECK_EQ(
        "\n" + compileTypeTable(R"(
function myfunc(test: (string), foo: nil)
end

function myfunc2(test: (string | nil), foo: nil)
end
)"),
        R"(
0: function(string, nil)
1: function(string?, nil)
)"
    );
}

// The table of function types names a userdata type the way the dump of a function does
TEST_CASE("TypeTableNamesUserdataTypes")
{
    static const char* kUserdataCompileTypes[] = {"vec2", nullptr};

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
    Luau::CompileOptions options;
    options.typeInfoLevel = 1;
    options.userdataTypes = kUserdataCompileTypes;
    Luau::compileOrThrow(bcb, "function f(a: vec2, b: vec2?, c: number) end", options);

    CHECK_EQ(bcb.dumpTypeInfo(), "0: function(vec2, vec2?, number)\n");
}

TEST_CASE("BuiltinFoldMathK")
{
    // Each value is doubled since the test source code multiplies by 2.
    std::vector<std::pair<std::string, std::string>> testCases = {
        {"pi", "6.2831853071795862"},
        {"e", "5.4365636569180902"},
        {"phi", "3.2360679774997898"},
        {"sqrt2", "2.8284271247461903"},
        {"tau", "12.566370614359172"},
    };

    auto replaceAtSymbolWithText = [](const std::string& source, const std::string& text) -> std::string
    {
        std::string result;
        for (char c : source)
        {
            if (c == '@')
                result += text;
            else
                result += c;
        }
        return result;
    };

    for (const auto& [constant, folded] : testCases)
    {
        // we can fold math constants at optimization level 2
        std::string sourceCode = replaceAtSymbolWithText(
            R"(
            function test()
                return @ * 2
            end
        )",
            "math." + constant
        );
        std::string expectedBytecodeO2 = replaceAtSymbolWithText(
            "LOADK R0 K0 [@]\n"
            "RETURN R0 1\n",
            folded
        );
        CHECK_EQ(compileFunction(sourceCode.c_str(), 0, 2), expectedBytecodeO2);

        // we don't do this at optimization level 1 because it may interfere with environment substitution
        std::string expectedBytecodeO1 = replaceAtSymbolWithText(
            "GETIMPORT R1 3 [math.@]\n"
            "MULK R0 R1 K0 [2]\n"
            "RETURN R0 1\n",
            constant
        );
        CHECK_EQ(compileFunction(sourceCode.c_str(), 0, 1), expectedBytecodeO1);

        // we also don't do it if math global is assigned to
        std::string sourceCodeWithAssignment = replaceAtSymbolWithText(
            R"(
            function test()
                return @ * 2
            end

            math = { pi = 4 }
        )",
            "math." + constant
        );
        std::string expectedBytecodeWithAssignment = replaceAtSymbolWithText(
            "GETGLOBAL R1 K1 ['math']\n"
            "GETTABLEKS R1 R1 K2 ['@']\n"
            "MULK R0 R1 K0 [2]\n"
            "RETURN R0 1\n",
            constant
        );

        CHECK_EQ(compileFunction(sourceCodeWithAssignment.c_str(), 0, 2), expectedBytecodeWithAssignment);
    }
}

TEST_CASE("BuiltinFoldMathExtensionConstants")
{
    ScopedFastFlag mathExtensions{FFlag::LuwuMathExtensions, true};

    const char* source = R"(
function test()
    return math.inf, math.epsilon, math.exactlimit
end
)";

    CHECK_EQ(
        "\n" + compileFunction(source, 0, 2),
        R"(
LOADK R0 K0 [inf]
LOADK R1 K1 [2.2204460492503131e-16]
LOADK R2 K2 [9007199254740991]
RETURN R0 3
)"
    );

    // Off, the names are ordinary library lookups
    ScopedFastFlag mathExtensionsOff{FFlag::LuwuMathExtensions, false};
    CHECK_EQ(
        "\n" + compileFunction(source, 0, 2),
        R"(
GETIMPORT R0 2 [math.inf]
GETIMPORT R1 4 [math.epsilon]
GETIMPORT R2 6 [math.exactlimit]
RETURN R0 3
)"
    );
}

TEST_CASE("NoBuiltinFoldFenv")
{
    ScopedFastFlag sff{FFlag::LuwuNoFenv, false};
    // builtin folding is disabled when getfenv/setfenv is used in the module
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
getfenv()

function test()
    return math.pi, math.sin(0)
end
)",
                   0,
                   2
               ),
        R"(
GETIMPORT R0 2 [math.pi]
LOADN R2 0
FASTCALL1 24 R2 L0
GETIMPORT R1 4 [math.sin]
CALL R1 1 1
L0: RETURN R0 2
)"
    );
}

TEST_CASE("LuwuNoFenvBuiltinFold")
{
    {
        ScopedFastFlag sff{FFlag::LuwuNoFenv, true};

        // builtin folding works even if getfenv is mentioned when LuwuNoFenv is enabled
        CHECK_EQ(
            "\n" + compileFunction(
                       R"(
getfenv()

function test()
    return math.pi, math.sin(0)
end
)",
                       0,
                       2
                   ),
            R"(
LOADK R0 K0 [3.1415926535897931]
LOADN R1 0
RETURN R0 2
)"
        );
    }

    {
        ScopedFastFlag sff{FFlag::LuwuNoFenv, false};

        // builtin folding is disabled when getfenv is mentioned and LuwuNoFenv is false
        CHECK_NE(
            "\n" + compileFunction(
                       R"(
getfenv()

function test()
    return math.pi, math.sin(0)
end
)",
                       0,
                       2
                   ),
            R"(
LOADK R0 K0 [3.1415926535897931]
LOADN R1 0
RETURN R0 2
)"
        );
    }
}

TEST_CASE("IfThenElseAndOr")
{
    // if v then v else k can be optimized to ORK
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local x = ...
return if x then x else 0
)"),
        R"(
GETVARARGS R0 1
ORK R1 R0 K0 [0]
RETURN R1 1
)"
    );

    // if v then v else l can be optimized to OR
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local x, y = ...
return if x then x else y
)"),
        R"(
GETVARARGS R0 2
OR R2 R0 R1
RETURN R2 1
)"
    );

    // this also works in presence of type casts
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local x, y = ...
return if x then x :: number else 0
)"),
        R"(
GETVARARGS R0 2
ORK R2 R0 K0 [0]
RETURN R2 1
)"
    );

    // if v then k else v can be optimized to ANDK
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local x = ...
return if x then 0 else x
)"),
        R"(
GETVARARGS R0 1
ANDK R1 R0 K0 [0]
RETURN R1 1
)"
    );

    // if v then l else v can be optimized to AND
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local x, y = ...
return if x then y else x
)"),
        R"(
GETVARARGS R0 2
AND R2 R0 R1
RETURN R2 1
)"
    );

    // this also works in presence of type casts
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local x, y = ...
return if x then y else x :: number
)"),
        R"(
GETVARARGS R0 2
AND R2 R0 R1
RETURN R2 1
)"
    );

    // all of the above work when the target is a temporary register, which is safe because the value is only mutated once
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local x, y = ...
x = if x then x else y
x = if x then y else x
)"),
        R"(
GETVARARGS R0 2
OR R0 R0 R1
AND R0 R0 R1
RETURN R0 0
)"
    );

    // note that we can't do this transformation if the expression has possible side effects
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local x = ...
return if x.data then x.data else 0
)"),
        R"(
GETVARARGS R0 1
GETTABLEKS R2 R0 K0 ['data']
JUMPIFNOT R2 L0
GETTABLEKS R1 R0 K0 ['data']
RETURN R1 1
L0: LOADN R1 0
RETURN R1 1
)"
    );
}

TEST_CASE("SideEffects")
{
    // we do not evaluate expressions in some cases when we know they can't carry side effects
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local x = 5, print
local y = 5, 42
local z = 5, table.find -- considered side effecting because of metamethods
)"),
        R"(
LOADN R0 5
LOADN R1 5
LOADN R2 5
GETIMPORT R3 2 [table.find]
RETURN R0 0
)"
    );

    // this also applies to returns in cases where a function gets inlined
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function test1()
    return 42
end

local function test2()
    return print
end

local function test3()
    return function() print(test3) end
end

local function test4()
    return table.find -- considered side effecting because of metamethods
end

test1()
test2()
test3()
test4()
)",
                   5,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['test1']
DUPCLOSURE R1 K1 ['test2']
DUPCLOSURE R2 K2 ['test3']
CAPTURE VAL R2
DUPCLOSURE R3 K3 ['test4']
GETIMPORT R4 6 [table.find]
RETURN R0 0
)"
    );
}

TEST_CASE("IfElimination")
{
    // if the left hand side of a condition is constant, it constant folds and we don't emit the branch
    CHECK_EQ("\n" + compileFunction0("local a = false if a and b then b() end"), R"(
RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a = true if a or b then b() end"), R"(
GETIMPORT R0 1 [b]
CALL R0 0 0
RETURN R0 0
)");

    // of course this keeps the other branch if present
    CHECK_EQ("\n" + compileFunction0("local a = false if a and b then b() else return 42 end"), R"(
LOADN R0 42
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("local a = true if a or b then b() else return 42 end"), R"(
GETIMPORT R0 1 [b]
CALL R0 0 0
RETURN R0 0
)");

    // if the right hand side is constant, the condition doesn't constant fold but we still could eliminate one of the branches for 'a and K'
    CHECK_EQ("\n" + compileFunction0("local a = false if b and a then return 1 end"), R"(
RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a = false if b and a then return 1 else return 2 end"), R"(
LOADN R0 2
RETURN R0 1
)");

    // of course if the right hand side of 'and' is 'true', we still need to actually evaluate the left hand side
    CHECK_EQ("\n" + compileFunction0("local a = true if b and a then return 1 end"), R"(
GETIMPORT R0 1 [b]
JUMPIFNOT R0 L0
LOADN R0 1
RETURN R0 1
L0: RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a = true if b and a then return 1 else return 2 end"), R"(
GETIMPORT R0 1 [b]
JUMPIFNOT R0 L0
LOADN R0 1
RETURN R0 1
L0: LOADN R0 2
RETURN R0 1
)");

    // also even if we eliminate the branch, we still need to compute side effects
    CHECK_EQ("\n" + compileFunction0("local a = false if b.test and a then return 1 end"), R"(
GETIMPORT R0 2 [b.test]
RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a = false if b.test and a then return 1 else return 2 end"), R"(
GETIMPORT R0 2 [b.test]
LOADN R0 2
RETURN R0 1
)");
}

TEST_CASE("ArithRevK")
{
    // - and / have special optimized form for reverse constants; in absence of type information, we can't optimize other ops
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local x: number = unknown
return 2 + x, 2 - x, 2 * x, 2 / x, 2 % x, 2 // x, 2 ^ x
)"),
        R"(
GETIMPORT R0 1 [unknown]
LOADN R2 2
ADD R1 R2 R0
SUBRK R2 K2 [2] R0
LOADN R4 2
MUL R3 R4 R0
DIVRK R4 K2 [2] R0
LOADN R6 2
MOD R5 R6 R0
LOADN R7 2
IDIV R6 R7 R0
LOADN R8 2
POW R7 R8 R0
RETURN R1 7
)"
    );

    // the same code with type information can optimize commutative operators (+ and *) as well
    // other operators are not important enough to optimize reverse constant forms for
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local x: number = unknown
return 2 + x, 2 - x, 2 * x, 2 / x, 2 % x, 2 // x, 2 ^ x
)",
                   0,
                   2,
                   1
               ),
        R"(
GETIMPORT R0 1 [unknown]
ADDK R1 R0 K2 [2]
SUBRK R2 K2 [2] R0
MULK R3 R0 K2 [2]
DIVRK R4 K2 [2] R0
LOADN R6 2
MOD R5 R6 R0
LOADN R7 2
IDIV R6 R7 R0
LOADN R8 2
POW R7 R8 R0
RETURN R1 7
)"
    );
}

TEST_CASE("VectorArithRevK")
{
    // / has special optimized form for reverse constants; in absence of type information, we can't optimize other ops
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local x: vector = ...
return 2 * x, 2 / x, 2 // x
)"),
        R"(
GETVARARGS R0 1
LOADN R2 2
MUL R1 R2 R0
DIVRK R2 K0 [2] R0
LOADN R4 2
IDIV R3 R4 R0
RETURN R1 3
)"
    );

    // the same code with type information can optimize commutative operator * as well
    // other operators are not important enough to optimize reverse constant forms for
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local x: vector = ...
return 2 * x, 2 / x, 2 // x
)",
                   0,
                   2,
                   1
               ),
        R"(
GETVARARGS R0 1
MULK R1 R0 K0 [2]
DIVRK R2 K0 [2] R0
LOADN R4 2
IDIV R3 R4 R0
RETURN R1 3
)"
    );

    // vector components resolve to numbers which also allows reverse or transposed operations
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local x: vector = ...
return 2 + x.x, 2 - x.x, 2 * x.x, 2 / x.x, 2 + x.Y, 2 - x.Y, 2 * x.Y, 2 / x.Y
)",
                   0,
                   2,
                   1
               ),
        R"(
GETVARARGS R0 1
GETTABLEKS R2 R0 K1 ['x']
ADDK R1 R2 K0 [2]
GETTABLEKS R3 R0 K1 ['x']
SUBRK R2 K0 [2] R3
GETTABLEKS R4 R0 K1 ['x']
MULK R3 R4 K0 [2]
GETTABLEKS R5 R0 K1 ['x']
DIVRK R4 K0 [2] R5
GETTABLEKS R6 R0 K2 ['Y']
ADDK R5 R6 K0 [2]
GETTABLEKS R7 R0 K2 ['Y']
SUBRK R6 K0 [2] R7
GETTABLEKS R8 R0 K2 ['Y']
MULK R7 R8 K0 [2]
GETTABLEKS R9 R0 K2 ['Y']
DIVRK R8 K0 [2] R9
RETURN R1 8
)"
    );
}

TEST_CASE("NumericLoopTypeRevk")
{
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
for i = 1,10 do
    local a = i * 2
    local b = 3 * i
    local c = i + 2
    local d = 3 + i
    print(a, b, c, d)
end
)",
                   0,
                   2,
                   1
               ),
        R"(
LOADN R2 1
LOADN R0 10
LOADN R1 1
FORNPREP R0 L1
L0: MULK R3 R2 K0 [2]
MULK R4 R2 K1 [3]
ADDK R5 R2 K0 [2]
ADDK R6 R2 K1 [3]
GETIMPORT R7 3 [print]
MOVE R8 R3
MOVE R9 R4
MOVE R10 R5
MOVE R11 R6
CALL R7 4 0
FORNLOOP R0 L0
L1: RETURN R0 0
)"
    );
}

TEST_CASE("ConstStringFolding")
{
    // the call-based shape; InterpStringFormatFastcall has the fastcall's
    ScopedFastFlag noFormatFastcall{FFlag::LuwuStringFormatFastcall, false};
    ScopedFastFlag luauCompileStringInterpTempReg{FFlag::LuauCompileStringInterpTargetTop, true};

    CHECK_EQ(
        "\n" + compileFunction(R"(return "" .. "")", 0, 2),
        R"(
LOADK R0 K0 ['']
RETURN R0 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(R"(return "a" .. "")", 0, 2),
        R"(
LOADK R0 K0 ['a']
RETURN R0 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(R"(return "" .. "a")", 0, 2),
        R"(
LOADK R0 K0 ['a']
RETURN R0 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(R"(local hello = "hello"; local world = "world"; return hello .. " " .. world)", 0, 2),
        R"(
LOADK R0 K0 ['hello world']
RETURN R0 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local a1 = "0123456789012345678901234567890123456789"
local a2 = a1 .. a1 .. a1 .. a1 .. a1 .. a1 .. a1 .. a1 .. a1 .. a1
local a3 = a2 .. a2 .. a2 .. a2 .. a2 .. a2 .. a2 .. a2 .. a2 .. a2
local a4 = a3 .. a3 .. a3 .. a3 .. a3 .. a3 .. a3 .. a3 .. a3 .. a3
local a5 = a4 .. a4 .. a4 .. a4 .. a4 .. a4 .. a4 .. a4 .. a4 .. a4
return a5
)",
                   0,
                   2
               ),
        R"(
LOADK R1 K0 ['01234567890123456789012345678901'...]
LOADK R2 K0 ['01234567890123456789012345678901'...]
LOADK R3 K0 ['01234567890123456789012345678901'...]
LOADK R4 K0 ['01234567890123456789012345678901'...]
LOADK R5 K0 ['01234567890123456789012345678901'...]
LOADK R6 K0 ['01234567890123456789012345678901'...]
LOADK R7 K0 ['01234567890123456789012345678901'...]
LOADK R8 K0 ['01234567890123456789012345678901'...]
LOADK R9 K0 ['01234567890123456789012345678901'...]
LOADK R10 K0 ['01234567890123456789012345678901'...]
CONCAT R0 R1 R10
MOVE R2 R0
MOVE R3 R0
MOVE R4 R0
MOVE R5 R0
MOVE R6 R0
MOVE R7 R0
MOVE R8 R0
MOVE R9 R0
MOVE R10 R0
MOVE R11 R0
CONCAT R1 R2 R11
RETURN R1 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local a1 = "0123456789012345678901234567890123456789"
local a2 = `{a1}{a1}{a1}{a1}{a1}{a1}{a1}{a1}{a1}{a1}`
local a3 = `{a2}{a2}{a2}{a2}{a2}{a2}{a2}{a2}{a2}{a2}`
local a4 = `{a3}{a3}{a3}{a3}{a3}{a3}{a3}{a3}{a3}{a3}`
local a5 = `{a4}{a4}{a4}{a4}{a4}{a4}{a4}{a4}{a4}{a4}`
return a5
)",
                   0,
                   2
               ),
        R"(
LOADK R0 K0 ['01234567890123456789012345678901'...]
NAMECALL R0 R0 K1 ['format']
CALL R0 1 1
LOADK R1 K2 ['%*%*%*%*%*%*%*%*%*%*']
MOVE R3 R0
MOVE R4 R0
MOVE R5 R0
MOVE R6 R0
MOVE R7 R0
MOVE R8 R0
MOVE R9 R0
MOVE R10 R0
MOVE R11 R0
MOVE R12 R0
NAMECALL R1 R1 K1 ['format']
CALL R1 11 1
RETURN R1 1
)"
    );
}

TEST_CASE("StringCharFolding")
{
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local s1 = string.char(49, 50, 51, 52, 53, 54)
local s2 = string.char()
local s3 = string.char(0, 0, 0)
local s4 = string.char(49, 50, 0, 52, 53, 0)
return s1, s2, s3, s4
)",
                   0,
                   2
               ),
        R"(
LOADK R0 K0 ['123456']
LOADK R1 K1 ['']
LOADK R2 K2 ['\x00\x00\x00']
LOADK R3 K3 ['12\x0045\x00']
RETURN R0 4
)"
    );
}

TEST_CASE("StringSubFolding")
{
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local s = "123456789"

return
    string.sub(s, 2, 4),
    string.sub(s, 7),
    string.sub(s, 7, 6),
    string.sub(s, 7, 7),
    string.sub(s, 0, 0),
    string.sub(s, -10, 10),
    string.sub(s, 1, 9),
    string.sub(s, -10, -20),
    string.sub(s, -1),
    string.sub(s, -4),
    string.sub(s, -6, -4)
)",
                   0,
                   2
               ),
        R"(
LOADK R0 K0 ['234']
LOADK R1 K1 ['789']
LOADK R2 K2 ['']
LOADK R3 K3 ['7']
LOADK R4 K2 ['']
LOADK R5 K4 ['123456789']
LOADK R6 K4 ['123456789']
LOADK R7 K2 ['']
LOADK R8 K5 ['9']
LOADK R9 K6 ['6789']
LOADK R10 K7 ['456']
RETURN R0 11
)"
    );
}

TEST_CASE("ClassDeclBasic")
{
    ScopedFastFlag _{FFlag::LuwuClasses, true};

    std::string source = R"(
        class Point
            public x: number
            public y: number
        end
        print(Point)
    )";
    auto res0 = "\n" + compileFunction(source.c_str(), 1, 0, 0);
    CHECK(R"(
LOADNIL R0
LOADKX R0 K3 [class Point (props: 2, methods: 0)]
NEWCLOSURE R1 P0
CAPTURE VAL R0
NEWCLASSMEMBER R0 CONSTRUCTOR R1
GETGLOBAL R1 K4 ['print']
MOVE R2 R0
CALL R1 1 0
RETURN R0 0
)" == res0);
}

TEST_CASE("ClassGenericsAreUntypedInMethodSignatures")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag genericNominals{FFlag::LuwuGenericNominals, true};

    // A class's own generic (`T` in `class List<T>`) must type like a function generic -- unknown -- in
    // method parameters and in locals inside methods. It used to fall through to the host-userdata guess,
    // giving `push(self, value: T)` an entry guard against userdata that every real argument fails, so each
    // native call went back to the interpreter.
    const char* source = R"(
class List<T>
    public items: { T }

    public function push(self, value: T, index: number, other: List<T>)
        local copy: T = value
        self.items[index] = copy
    end
end
)";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Types);

    Luau::CompileOptions options;
    options.typeInfoLevel = 1;

    Luau::compileOrThrow(bcb, source, options);

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
R0: object [argument]
R1: any [argument]
R2: number [argument]
R3: object [argument]
R1: any from 2 to 6
CHECKSELFCLASS R0 OWNER K0 ['push']
GETOBJECTMEMBER R4 R0 0
SETTABLE R1 R4 R2
RETURN R0 0
)");
}

TEST_CASE("ClassTypedLocalRangeStartsAfterInitializer")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag genericNominals{FFlag::LuwuGenericNominals, true};

    // `local box: Box<number> = Box.make()` evaluates `Box.make` in the local's own register. That register
    // holds the class, then the function, and only then the object. Codegen trusts a declared register type
    // over the type it computes, and guards it with a VM exit. So if the declared range started where the
    // register is allocated, the guard would exit at the GETTABLEKS on every run. The declared range has to
    // start where the initializer finishes.
    const char* source = R"(
class Box<T>
    public value: T

    public function make(): Box<T>
        return Box { value = nil }
    end
end

function use()
    local box: Box<number> = Box.make()
    return box
end
)";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Types);

    Luau::CompileOptions options;
    options.typeInfoLevel = 1;

    Luau::compileOrThrow(bcb, source, options);

    CHECK_EQ("\n" + bcb.dumpFunction(1), R"(
U0: class
R0: object from 4 to 5
GETUPVAL R0 0
GETTABLEKS R0 R0 K0 ['make']
CALL R0 0 1
RETURN R0 1
)");
}

TEST_CASE("ClassGenericAnnotationResolvesReceiverForInlining")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag genericNominals{FFlag::LuwuGenericNominals, true};
    // this test is about receivers the compiler knows only from an annotation
    ScopedFastFlag trustAnnotations{FFlag::DebugLuwuCompilerTrustsTypeAnnotations, true};

    // Type arguments are erased at runtime, so `Box<number>` names the same class as `Box` for resolving a
    // method call's receiver. The inlined body keeps its CHECKSELFCLASS, so a lying annotation still can't run
    // the wrong method.
    const char* source = R"(--!trust
class Box<T>
    public value: T

    public function get(self): T
        return self.value
    end
end

function use(box: Box<number>, plain: Box)
    local a = box:get()
    local b = plain:get()
    return a, b
end
)";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);

    Luau::CompileOptions options;
    options.optimizationLevel = 2;

    Luau::compileOrThrow(bcb, source, options);

    std::string code = bcb.dumpFunction(1);
    CHECK(code.find("NAMECALL") == std::string::npos);
    CHECK(code.find("CHECKSELFCLASS") != std::string::npos);
}

TEST_CASE("ClassConstructionResolvesReceiverForInlining")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // A local initialized by constructing a class in this module is an instance of that class with no
    // annotation, so its method calls inline (classFromConstruction). A local that is assigned to
    // anywhere is not, and keeps its NAMECALL.
    const char* source = R"(
class Cat
    public name: string

    public function meow(self): string
        return self.name
    end
end

function use(n: string, other)
    local cat = Cat(n)
    local a = cat:meow()

    local reassigned = Cat(n)
    reassigned = other
    local b = reassigned:meow()

    return a, b
end
)";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);

    Luau::CompileOptions options;
    options.optimizationLevel = 2;

    Luau::compileOrThrow(bcb, source, options);

    std::string code = bcb.dumpFunction(1);

    // exactly one of the two calls survives as a NAMECALL: the one on the reassigned local
    CHECK_EQ(code.find("NAMECALL"), code.rfind("NAMECALL"));
    CHECK(code.find("NAMECALL") != std::string::npos);

    // construction is a *proven* receiver, so the inlined call carries no CHECKSELFCLASS: the object
    // was made by this very class and nothing could have replaced it
    CHECK(code.find("CHECKSELFCLASS") == std::string::npos);
}

// `Cat():meow()` inlines like a call on a local that holds `Cat()`
// `First` and `Second` stand for two bundled files that declare a class with the same name
TEST_CASE("ClassConstructionInPlaceInlinesMethodsOfBlockClasses")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::DebugLuwuClassesInFunctions, true}};

    std::string code = "\n" + compileFunction(
                                  R"(
local First
local Second
do
    class Cat
        function meow(self) return "meow1" end
    end
    First = Cat
end
do
    class Cat
        function meow(self) return "meow2" end
    end
    Second = Cat
end
const one = First():meow()
const two = Second():meow()
return one, two
)",
                                  4,
                                  2
                              );
    CHECK(code.find("NAMECALL") == std::string::npos);
    CHECK(code.find("CALL") == std::string::npos);

    size_t first = code.find("['meow1']");
    size_t second = code.find("['meow2']");
    REQUIRE(first != std::string::npos);
    REQUIRE(second != std::string::npos);
    CHECK(first < second);
}

// Luwu Traits (rfcs/classes/traits.md): traits and classes that share their names with others in the file
TEST_CASE("TraitMethodsOfBlockClassesInline")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuClassesInFunctions, true}};

    std::string code = "\n" + compileFunction(
                                  R"(
local first
local second
do
    trait Speaks
        function hi(self) return "one" end
    end
    class Cat implements Speaks
    end
    const cat = Cat()
    first = cat:hi()
end
do
    trait Speaks
        function hi(self) return "two" end
    end
    class Cat implements Speaks
    end
    second = Cat():hi()
end
return first, second
)",
                                  8,
                                  2
                              );
    INFO(code);
    CHECK(code.find("NAMECALL") == std::string::npos);

    size_t first = code.find("['one']");
    size_t second = code.find("['two']");
    REQUIRE(first != std::string::npos);
    REQUIRE(second != std::string::npos);
    CHECK(first < second);
}

// The last register has the tag's constant. The VM keeps the checked traits of the first run in it.
TEST_CASE("TagBodyInFunctionPassesItsConstant")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuTags, true}, {FFlag::DebugLuwuClassesInFunctions, true}
    };

    const char* body = R"(
    tag Stop with
        function hi(self) return 1 end
    end
)";
    std::string inFunction = "function make()" + std::string(body) + "    return Stop\nend\n";
    CHECK(compileFunction(inFunction.c_str(), 1).find("IMPLEMENTS R2 1 BODY DECLARATION\n") != std::string::npos);
    CHECK(compileFunction(body, 1).find("1 BODY\n") != std::string::npos);
}

TEST_CASE("ClassConstructionInPlaceInlinesMethods")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag luwuTraits{FFlag::LuwuTraits, true};

    BytecodeBuilder bcb;
    bcb.setDumpFlags(BytecodeBuilder::Dump_Code);

    CompileOptions options;
    options.optimizationLevel = 2;

    compileOrThrow(
        bcb,
        R"(
trait Greets
    function hello(self): string
        return "hello"
    end
end

class Cat(public name: string) implements Greets
    public function meow(self, volume: number?): string?
        return if volume then self.name else nil
    end
    private function secret(self): string
        return self.name
    end
end

function statement(name)
    const heard = Cat(name):meow(1)
    return heard
end

function argument(name, show)
    show((Cat(name)):meow(1))
end

function missingArgument(name)
    const heard = Cat(name):meow()
    return heard
end

function private(name)
    return Cat(name):secret()
end

function traitOnLocal(name)
    const cat = Cat(name)
    return cat:hello()
end

function traitInPlace(name)
    return Cat(name):hello()
end
)",
        options
    );

    std::string all = bcb.dumpEverything();
    auto dumpOf = [&](const char* name)
    {
        size_t start = all.find(std::string("(") + name + ")");
        REQUIRE_MESSAGE(start != std::string::npos, all);
        return all.substr(start, all.find("\nFunction", start) - start);
    };

    for (const char* name : {"statement", "argument", "missingArgument"})
    {
        std::string code = dumpOf(name);
        INFO(code);
        CHECK(code.find("NAMECALL") == std::string::npos);
        CHECK(code.find("CHECKSELFCLASS") == std::string::npos);
    }

    // the runtime refuses the call, as it does on a local
    CHECK(dumpOf("private").find("NAMECALL") != std::string::npos);

    for (const char* name : {"traitOnLocal", "traitInPlace"})
    {
        std::string code = dumpOf(name);
        INFO(code);
        CHECK(code.find("NAMECALL") == std::string::npos);
        CHECK(code.find("CHECKSELFCLASS") == std::string::npos);
    }
}

// Luwu Traits (rfcs/classes/traits.md): a call is inlined when the compiler can tell which member the class gets
TEST_CASE("TraitMethodsInlineOnProvenReceivers")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag luwuTraits{FFlag::LuwuTraits, true};

    BytecodeBuilder bcb;
    bcb.setDumpFlags(BytecodeBuilder::Dump_Code);

    CompileOptions options;
    options.optimizationLevel = 2;

    compileOrThrow(
        bcb,
        R"(
const Imported = require("./imported")

trait Animal
    function legs(self) return 4 end
    function sound(self) return "..." end
    function speak(self) return self:sound() end
    expect function color?(self): string
    scoped function weight(self) return 1 end
end
trait Winged needs Animal
    function legs(self) return 2 end
end
trait Vault
    private function unlock(self) return 7 end
    public function open(self) return self:unlock() end
end

class Cat implements Animal
    function sound(self) return "meow" end
end
class Crow implements Winged
end
class Bank implements Vault
end
class Guest implements Animal, Imported
end

function provided() const cat = Cat() return cat:legs() end
function throughNeeds() const crow = Crow() return crow:speak() end
function overridden() const crow = Crow() return crow:legs() end
function nestedCall() const cat = Cat() return cat:speak() end

function optional() const cat = Cat() return cat:color() end
function scoped() const cat = Cat() return cat:weight() end
function qualified() const cat = Cat() return cat:[Animal]:weight() end
function private() const bank = Bank() return bank:unlock() end
function imported() const guest = Guest() return guest:legs() end
)",
        options
    );

    std::string all = bcb.dumpEverything();
    auto calls = [&](const char* name)
    {
        size_t start = all.find(std::string("(") + name + ")");
        REQUIRE_MESSAGE(start != std::string::npos, all);
        std::string code = all.substr(start, all.find("\nFunction", start) - start);
        INFO(code);
        CHECK(code.find("RETURN") != std::string::npos);
        return code.find("CALL ") != std::string::npos;
    };

    for (const char* name : {"provided", "throughNeeds", "overridden", "nestedCall"})
        CHECK_MESSAGE(!calls(name), name);

    for (const char* name : {"optional", "scoped", "qualified", "private", "imported"})
        CHECK_MESSAGE(calls(name), name);
}

// `Cat():meow()` inlines like a call on a local that holds `Cat()`
TEST_CASE("ClassConstructionInPlaceInlinesMethods")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag luwuTraits{FFlag::LuwuTraits, true};

    BytecodeBuilder bcb;
    bcb.setDumpFlags(BytecodeBuilder::Dump_Code);

    CompileOptions options;
    options.optimizationLevel = 2;

    compileOrThrow(
        bcb,
        R"(
trait Greets
    function hello(self): string
        return "hello"
    end
end

class Cat(public name: string) implements Greets
    public function meow(self, volume: number?): string?
        return if volume then self.name else nil
    end
    private function secret(self): string
        return self.name
    end
end

function statement(name)
    const heard = Cat(name):meow(1)
    return heard
end

function argument(name, show)
    show((Cat(name)):meow(1))
end

function missingArgument(name)
    const heard = Cat(name):meow()
    return heard
end

function private(name)
    return Cat(name):secret()
end

function traitOnLocal(name)
    const cat = Cat(name)
    return cat:hello()
end

function traitInPlace(name)
    return Cat(name):hello()
end
)",
        options
    );

    std::string all = bcb.dumpEverything();
    auto dumpOf = [&](const char* name)
    {
        size_t start = all.find(std::string("(") + name + ")");
        REQUIRE_MESSAGE(start != std::string::npos, all);
        return all.substr(start, all.find("\nFunction", start) - start);
    };

    for (const char* name : {"statement", "argument", "missingArgument"})
    {
        std::string code = dumpOf(name);
        INFO(code);
        CHECK(code.find("NAMECALL") == std::string::npos);
        CHECK(code.find("CHECKSELFCLASS") == std::string::npos);
    }

    // the runtime refuses the call, as it does on a local
    CHECK(dumpOf("private").find("NAMECALL") != std::string::npos);

    for (const char* name : {"traitOnLocal", "traitInPlace"})
    {
        std::string code = dumpOf(name);
        INFO(code);
        CHECK(code.find("NAMECALL") == std::string::npos);
        CHECK(code.find("CHECKSELFCLASS") == std::string::npos);
    }
}

// Luwu Traits (rfcs/classes/traits.md): a call is inlined when the compiler can tell which member the class gets
TEST_CASE("TraitMethodsInlineOnProvenReceivers")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag luwuTraits{FFlag::LuwuTraits, true};

    BytecodeBuilder bcb;
    bcb.setDumpFlags(BytecodeBuilder::Dump_Code);

    CompileOptions options;
    options.optimizationLevel = 2;

    compileOrThrow(
        bcb,
        R"(
const Imported = require("./imported")

trait Animal
    function legs(self) return 4 end
    function sound(self) return "..." end
    function speak(self) return self:sound() end
    expect function color?(self): string
    scoped function weight(self) return 1 end
end
trait Winged needs Animal
    function legs(self) return 2 end
end
trait Vault
    private function unlock(self) return 7 end
    public function open(self) return self:unlock() end
end

class Cat implements Animal
    function sound(self) return "meow" end
end
class Crow implements Winged
end
class Bank implements Vault
end
class Guest implements Animal, Imported
end

function provided() const cat = Cat() return cat:legs() end
function throughNeeds() const crow = Crow() return crow:speak() end
function overridden() const crow = Crow() return crow:legs() end
function nestedCall() const cat = Cat() return cat:speak() end

function optional() const cat = Cat() return cat:color() end
function scoped() const cat = Cat() return cat:weight() end
function qualified() const cat = Cat() return cat:[Animal]:weight() end
function private() const bank = Bank() return bank:unlock() end
function imported() const guest = Guest() return guest:legs() end
)",
        options
    );

    std::string all = bcb.dumpEverything();
    auto calls = [&](const char* name)
    {
        size_t start = all.find(std::string("(") + name + ")");
        REQUIRE_MESSAGE(start != std::string::npos, all);
        std::string code = all.substr(start, all.find("\nFunction", start) - start);
        INFO(code);
        CHECK(code.find("RETURN") != std::string::npos);
        return code.find("CALL ") != std::string::npos;
    };

    for (const char* name : {"provided", "throughNeeds", "overridden", "nestedCall"})
        CHECK_MESSAGE(!calls(name), name);

    for (const char* name : {"optional", "scoped", "qualified", "private", "imported"})
        CHECK_MESSAGE(calls(name), name);
}

TEST_CASE("ClassReceiverTrustTiersDecideSelfCheck")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    // this test is about receivers the compiler knows only from an annotation
    ScopedFastFlag trustAnnotations{FFlag::DebugLuwuCompilerTrustsTypeAnnotations, true};

    // rfcs/classes: every receiver resolution is either *proven* (a runtime check on this path
    // establishes the exact class) or *trusted* (an annotation says so). Both inline; only proven ones
    // may skip the inline site's CHECKSELFCLASS. This pins the split itself -- a new resolution path
    // must not acquire elision by accident.
    const char* source = R"(--!trust
class Vec(public x: number)
    public function get(self): number
        return self.x
    end
end

class Holder(public v: Vec)
    public function viaField(self): number
        local r = self.v:get()
        return r
    end
end

function viaConstruction(n: number): number
    local v = Vec(n)
    local r = v:get()
    return r
end

function viaAnnotation(v: Vec): number
    local r = v:get()
    return r
end

function viaIsinstance(p): number
    if class.isinstance(p, Vec) then
        local r = p:get()
        return r
    end
    return 0
end
)";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);

    Luau::CompileOptions options;
    options.optimizationLevel = 2;

    Luau::compileOrThrow(bcb, source, options);

    // every one of them inlines
    for (int f : {1, 2, 3, 4})
        CHECK_MESSAGE(bcb.dumpFunction(f).find("NAMECALL") == std::string::npos, "function " << f << " did not inline");

    // trusted: a declared field type (the method's own prologue check is the first CHECKSELFCLASS here,
    // the inline site's is the second) and a declared local type
    std::string viaField = bcb.dumpFunction(1);
    CHECK(viaField.find("CHECKSELFCLASS") != viaField.rfind("CHECKSELFCLASS"));
    CHECK(bcb.dumpFunction(3).find("CHECKSELFCLASS") != std::string::npos);

    // proven: construction, and a class.isinstance branch
    CHECK(bcb.dumpFunction(2).find("CHECKSELFCLASS") == std::string::npos);
    CHECK(bcb.dumpFunction(4).find("CHECKSELFCLASS") == std::string::npos);
}

TEST_CASE("ClassIsinstanceProvenReceiverInlinesWithoutSelfCheck")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    // only `annotated`, the contrast case, needs annotations trusted to inline at all
    ScopedFastFlag trustAnnotations{FFlag::DebugLuwuCompilerTrustsTypeAnnotations, true};

    // Inside `if class.isinstance(p, Path)`, JUMPXISA has checked the exact class on this path and the
    // local can't have been reassigned, so the method call inlines with no CHECKSELFCLASS of its own --
    // unlike the annotation path, where the check is what makes a lying annotation safe.
    const char* source = R"(--!trust
class Path
    public raw: string

    public function ext(self): string
        return self.raw
    end
end

function fromUnion(p: Path | string): string
    if class.isinstance(p, Path) then
        local a = p:ext()
        return a
    end
    return ""
end

function fromUnknown(p): string
    if class.isinstance(p, Path) then
        local a = p:ext()
        return a
    end
    return ""
end

function annotated(p: Path): string
    local a = p:ext()
    return a
end
)";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);

    Luau::CompileOptions options;
    options.optimizationLevel = 2;

    Luau::compileOrThrow(bcb, source, options);

    // a refined union receiver and a fully unknown one behave the same: the proof is the runtime check,
    // not the static type
    for (int f : {1, 2})
    {
        std::string code = bcb.dumpFunction(f);

        CHECK(code.find("JUMPXISA") != std::string::npos);
        CHECK(code.find("NAMECALL") == std::string::npos);
        CHECK(code.find("CHECKSELFCLASS") == std::string::npos);
        CHECK(code.find("GETOBJECTMEMBER") != std::string::npos);
    }

    // the annotated receiver still inlines, but keeps its check
    std::string annotated = bcb.dumpFunction(3);
    CHECK(annotated.find("NAMECALL") == std::string::npos);
    CHECK(annotated.find("CHECKSELFCLASS") != std::string::npos);
}

TEST_CASE("ClassIsinstanceProofIsBoundedByTheBranchItGuards")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // A class.isinstance proof removes the inline site's CHECKSELFCLASS. If a write could replace the
    // local before a use inside the branch, the inlined body would read constant field offsets off the
    // wrong value.
    //
    // The proof covers only the then-body it guards. Two kinds of write can reach a use inside it, and
    // each must cancel the proof:
    // - a write inside the then-body;
    // - a write from a nested function, which runs whenever the closure is called.
    //
    // Other writes in the enclosing function cannot invalidate the proof. A write before the branch
    // happened before JUMPXISA tested the value, and a write after the branch cannot reach a use inside it.
    const char* source = R"(
class Cat(public name: string)
    public function meow(self): string
        return self.name
    end
end

function writeInBranch(c: Cat?): string
    if class.isinstance(c, Cat) then
        c = nil
        local r = c:meow()
        return r
    end
    return ""
end

function writeInBranchLoop(c: Cat?, other): string
    if class.isinstance(c, Cat) then
        local out = ""
        for i = 1, 2 do
            local r = c:meow()
            out ..= r
            c = other
        end
        return out
    end
    return ""
end

function writeFromClosure(c: Cat?): string
    if class.isinstance(c, Cat) then
        local clear = function()
            c = nil
        end
        clear()
        local r = c:meow()
        return r
    end
    return ""
end

function writeFromOuterClosure(c: Cat?): string
    local clear = function()
        c = nil
    end
    if class.isinstance(c, Cat) then
        clear()
        local r = c:meow()
        return r
    end
    return ""
end

function copiedToOptional(c: Cat?): string
    if class.isinstance(c, Cat) then
        local d: Cat? = c
        local r = d:meow()
        return r
    end
    return ""
end

function writeAfterBranch(c: Cat?): string
    local out = ""
    if class.isinstance(c, Cat) then
        local r = c:meow()
        out = r .. c.name
    end
    c = nil
    return out
end

function writeBeforeBranch(c: Cat?, replacement): string
    c = replacement
    if class.isinstance(c, Cat) then
        local r = c:meow()
        return r
    end
    return ""
end

function writeInEnclosingLoop(a, b): string
    local c = a
    local out = ""
    for i = 1, 4 do
        if class.isinstance(c, Cat) then
            local r = c:meow()
            out ..= r
        end
        c = if c == a then b else a
    end
    return out
end
)";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);

    Luau::CompileOptions options;
    options.optimizationLevel = 2;

    Luau::compileOrThrow(bcb, source, options);

    // Function indices: 0 is meow. Protos are emitted innermost first, so 3 and 5 are the two nested
    // closures, 4 is writeFromClosure and 6 is writeFromOuterClosure.
    //
    // These functions have a write the proof cannot see coming, so each must keep its NAMECALL:
    // - 1: a write inside the branch.
    // - 2: a write inside a loop in the branch. The loop's second iteration would see it.
    // - 4: a write from a closure declared inside the branch.
    // - 6: a write from a closure declared outside the branch and called inside it. The assignment is
    //   not in the branch, so only Variable::writtenByNestedFunction rules this one out.
    // - 7: a copy into a local annotated `Cat?`. The annotation alone is not evidence of anything.
    for (int f : {1, 2, 4, 6, 7})
        CHECK_MESSAGE(bcb.dumpFunction(f).find("NAMECALL") != std::string::npos, "function " << f << " inlined past a write it cannot see");

    // These writes cannot reach a use inside the branch, so each function inlines with no check of its own:
    // - 8: a write after the branch.
    // - 9: a write before the branch.
    // - 10: a write outside the branch but inside an enclosing loop. The check re-runs on every iteration.
    // 8 also reads a field (`c.name`) at a constant offset.
    for (int f : {8, 9, 10})
    {
        std::string code = bcb.dumpFunction(f);

        CHECK_MESSAGE(code.find("NAMECALL") == std::string::npos, "function " << f << " did not inline");
        CHECK_MESSAGE(code.find("CHECKSELFCLASS") == std::string::npos, "function " << f << " kept a check a proven receiver does not need");
        CHECK_MESSAGE(code.find("GETOBJECTMEMBER") != std::string::npos, "function " << f << " did not reach the object path");
    }
}

TEST_CASE("ClassIsinstanceProofInAWhenChain")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuIfLocal, true},
    };

    // A `class.isinstance(c, C)` clause of a `when` chain proves `c` for the clauses after it and for the branch,
    // exactly as an `if` condition proves it for its body. A write in a later clause or in the branch cancels it.
    const char* source = R"(
class Cat(public name: string)
    public function meow(self): string
        return self.name
    end
end

function chain(x: unknown, flag): string
    if local c = x when class.isinstance(c, Cat) when flag then
        local r = c:meow()
        return r
    end
    return ""
end

function expression(x: unknown): string
    local r = if local c = x when class.isinstance(c, Cat) then c.name else ""
    return r
end

function loop(xs): string
    local out = ""
    for _, v in xs when local ok = v when class.isinstance(v, Cat) do
        local r = v:meow()
        out ..= r
    end
    while local c = table.remove(xs) when class.isinstance(c, Cat) do
        local r = c:meow()
        out ..= r
    end
    return out
end

function writeInLaterClause(x: unknown, other): string
    if local c = x when class.isinstance(c, Cat) when (do c = other give true) then
        local r = c:meow()
        return r
    end
    return ""
end

function writeInBranch(x: unknown, other): string
    if local c = x when class.isinstance(c, Cat) then
        c = other
        local r = c:meow()
        return r
    end
    return ""
end
)";

    ScopedFastFlag doExpr{FFlag::LuwuDoExpr, true};

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);

    Luau::CompileOptions options;
    options.optimizationLevel = 2;

    Luau::compileOrThrow(bcb, source, options);

    // 0 is meow
    for (int f : {1, 3})
    {
        std::string code = bcb.dumpFunction(f);

        CHECK_MESSAGE(code.find("NAMECALL") == std::string::npos, "function " << f << " did not inline");
        CHECK_MESSAGE(code.find("CHECKSELFCLASS") == std::string::npos, "function " << f << " kept a check a proven receiver does not need");
    }

    CHECK_MESSAGE(bcb.dumpFunction(2).find("GETOBJECTMEMBER") != std::string::npos, "the expression form did not reach the object path");

    for (int f : {4, 5})
        CHECK_MESSAGE(bcb.dumpFunction(f).find("NAMECALL") != std::string::npos, "function " << f << " inlined past a write it cannot see");
}

TEST_CASE("ClassAssertIsinstanceProvesTheRestOfTheBlock")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // `assert(class.isinstance(c, C))` raises when the check fails. So every path that reaches the
    // statements after it passed the same runtime check JUMPXISA performs. The assert therefore proves `c`
    // for the rest of the block, the way a branch proves it for its body, and the inline site's
    // CHECKSELFCLASS is dropped the same way.
    //
    // The proven region is the statements after the assert. The same two kinds of write that cancel a
    // branch's proof cancel this one: a write inside the region, and a write from a nested function.
    const char* source = R"(
class Cat(public name: string)
    public function meow(self): string
        return self.name
    end
end

function plain(c): string
    assert(class.isinstance(c, Cat))
    local r = c:meow()
    return r .. c.name
end

function withMessage(c): string
    assert(class.isinstance(c, Cat), "expected a Cat")
    local r = c:meow()
    return r
end

function unionReceiver(c: Cat | string): string
    assert(class.isinstance(c, Cat))
    local r = c:meow()
    return r
end

function nestedBlock(c): string
    assert(class.isinstance(c, Cat))
    do
        local r = c:meow()
        return r
    end
end

function writeAfterAssert(c, other): string
    assert(class.isinstance(c, Cat))
    c = other
    local r = c:meow()
    return r
end

function writeFromClosure(c, other): string
    local swap = function()
        c = other
    end
    assert(class.isinstance(c, Cat))
    swap()
    local r = c:meow()
    return r
end

function assertInsideIf(c, flag): string
    if flag then
        assert(class.isinstance(c, Cat))
        local r = c:meow()
        return r
    end
    local r = c:meow()
    return r
end

function notAnAssert(c): string
    local ok = class.isinstance(c, Cat)
    local r = c:meow()
    return r
end
)";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);

    Luau::CompileOptions options;
    options.optimizationLevel = 2;

    Luau::compileOrThrow(bcb, source, options);

    // proven for the rest of the block: a bare assert (1, whose `c.name` also reads at a constant
    // offset), one carrying a message (2), a receiver whose annotation alone proves nothing (3), and a
    // nested block inside the region (4)
    for (int f : {1, 2, 3, 4})
    {
        std::string code = bcb.dumpFunction(f);

        CHECK_MESSAGE(code.find("NAMECALL") == std::string::npos, "function " << f << " did not inline after the assert");
        CHECK_MESSAGE(code.find("] SELF") == std::string::npos, "function " << f << " kept a check a proven receiver does not need");
        CHECK_MESSAGE(code.find("GETOBJECTMEMBER") != std::string::npos, "function " << f << " did not reach the object path");
    }

    // 6 is writeFromClosure's nested closure. A write in the region (5) or from a closure (7) refuses the
    // proof, and `class.isinstance` on its own without an assert (9) never established one.
    for (int f : {5, 7, 9})
        CHECK_MESSAGE(bcb.dumpFunction(f).find("NAMECALL") != std::string::npos, "function " << f << " inlined without a proof");

    // the proof reaches the end of the block the assert is in, and no further
    std::string insideIf = bcb.dumpFunction(8);
    CHECK(insideIf.find("GETOBJECTMEMBER") != std::string::npos);
    CHECK_EQ(insideIf.find("NAMECALL"), insideIf.rfind("NAMECALL"));
    CHECK(insideIf.find("NAMECALL") != std::string::npos);
}

TEST_CASE("ClassAnnotationReceiversNeedTheTrustFlag")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // rfcs/classes: by default the compiler acts only on receivers a runtime check on this path
    // proves. A class known from a declared parameter, local or field type compiles to an ordinary
    // NAMECALL, so a value that does not match its annotation behaves as it does at O0/O1 instead of
    // raising at an inline site. DebugLuwuCompilerTrustsTypeAnnotations opts into the faster, stricter
    // reading. Field reads through a *proven* receiver (`self.v` here) are unaffected either way.
    const char* source = R"(
class Vec(public x: number)
    public function get(self): number
        return self.x
    end
end

class Holder(public v: Vec)
    public function viaField(self): number
        local r = self.v:get()
        return r
    end
end

function viaParameter(v: Vec): number
    local r = v:get()
    return r
end

function viaLocal(): number
    local v: Vec = Vec(1) :: any
    local r = v:get()
    return r
end

function viaConstruction(n: number): number
    local v = Vec(n)
    local r = v:get()
    return r
end

function viaIsinstance(p): number
    if class.isinstance(p, Vec) then
        local r = p:get()
        return r
    end
    return 0
end

function viaAssert(p): number
    assert(class.isinstance(p, Vec))
    local r = p:get()
    return r
end
)";

    Luau::CompileOptions options;
    options.optimizationLevel = 2;

    // the three annotation-known receivers keep their call; the three proven ones inline regardless
    {
        Luau::BytecodeBuilder bcb;
        bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
        Luau::compileOrThrow(bcb, source, options);

        for (int f : {1, 2, 3})
            CHECK_MESSAGE(bcb.dumpFunction(f).find("NAMECALL") != std::string::npos, "function " << f << " inlined on an annotation alone");

        // ... and the field read through `self`, which is proven, still reads at a constant offset
        CHECK(bcb.dumpFunction(1).find("GETOBJECTMEMBER") != std::string::npos);

        for (int f : {4, 5, 6})
        {
            std::string code = bcb.dumpFunction(f);

            CHECK_MESSAGE(code.find("NAMECALL") == std::string::npos, "function " << f << " stopped inlining a proven receiver");
            CHECK_MESSAGE(code.find("] SELF") == std::string::npos, "function " << f << " kept a check a proven receiver does not need");
        }
    }

    // with the flag on and `--!trust` in the file, the annotation-known receivers inline too, each keeping
    // the check that turns a wrong annotation into an error
    {
        ScopedFastFlag trustAnnotations{FFlag::DebugLuwuCompilerTrustsTypeAnnotations, true};

        Luau::BytecodeBuilder bcb;
        bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
        Luau::compileOrThrow(bcb, "--!trust" + std::string(source), options);

        for (int f : {1, 2, 3})
        {
            std::string code = bcb.dumpFunction(f);

            CHECK_MESSAGE(code.find("NAMECALL") == std::string::npos, "function " << f << " did not inline with the trust flag on");
            // the inline site's check is the `:` form, which the dump marks with a trailing SELF; the method's
            // own prologue check (function 1 is a method) has no such marker
            CHECK_MESSAGE(code.find("] SELF") != std::string::npos, "function " << f << " inlined a trusted receiver without a check");
        }
    }
}

TEST_CASE("ClassAssertIsinstanceFusesIntoJumpxisa")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // `assert(class.isinstance(x, C))` is how code opts into the proven receiver tier, so it ends up in hot
    // paths. It must cost what the `if` form costs: one JUMPXISA over the assert, not two builtin call
    // sequences. The assert call stays behind the jump, so a failure raises exactly as written, with
    // assert's own message or the custom one, on the right line. The operands are read once by JUMPXISA and
    // again by the assert call when the check fails, so they must be safe to read twice.
    const char* source = R"(
class Vec(public x: number)
    public function get(self): number
        return self.x
    end
end

local function sideEffect(v)
    return v
end

function fused(p): number
    assert(class.isinstance(p, Vec))
    local r = p:get()
    return r
end

function fusedWithMessage(p): number
    assert(class.isinstance(p, Vec), "expected a Vec")
    local r = p:get()
    return r
end

function notFused(v): number
    assert(class.isinstance(sideEffect(v), Vec))
    return 1
end
)";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);

    Luau::CompileOptions options;
    options.optimizationLevel = 2;

    Luau::compileOrThrow(bcb, source, options);

    // 0 is get, 1 is sideEffect
    for (int f : {2, 3})
    {
        std::string code = bcb.dumpFunction(f);

        CHECK_MESSAGE(code.find("JUMPXISA") != std::string::npos, "function " << f << " did not fuse the assert");
        // the call is still there, behind the jump, so the failure path is unchanged
        CHECK_MESSAGE(code.find("[assert]") != std::string::npos, "function " << f << " lost the raising path");
    }

    // an operand that cannot be read a second time keeps the ordinary two-call sequence
    std::string notFused = bcb.dumpFunction(4);
    CHECK(notFused.find("JUMPXISA") == std::string::npos);
    CHECK(notFused.find("[assert]") != std::string::npos);
}

// Luwu Traits (rfcs/classes/traits.md): constructing a class whose traits are all declared in this file initializes the
// trait fields inline, with no INITTRAITS, when their initializers mean the same at the construction site. One that names
// a local (an upvalue of the trait's code, which the site can't name) keeps INITTRAITS.
// Luwu Traits (rfcs/classes/traits.md): a qualified implementation is registered with its trait, and a qualified read is one
// GETQUALIFIED: `obj:Trait:name(...)` reads into the call's function register, with the receiver moved into `self`'s
TEST_CASE("ClassTraitQualifiedReads")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag luwuTraits{FFlag::LuwuTraits, true};

    const char* source = R"(
trait Json
    scoped function write(self) end
end

class Cat() implements Json
    function Json.write(self) end
end

function call(c, x)
    return c:Json:write(x)
end

function read()
    return Cat:Json.write
end
)";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
    Luau::compileOrThrow(bcb, source);

    std::string all = bcb.dumpEverything();
    CHECK(all.find("NEWCLASSMEMBER R1 QUALIFIED R3 R4 ['write']") != std::string::npos);
    CHECK(all.find(R"(GETUPVAL R2 0
MOVE R4 R1
GETQUALIFIED R2 R0 R2 K0 ['write']
MOVE R3 R0
)") != std::string::npos);
    CHECK(all.find(R"(GETUPVAL R1 0
GETUPVAL R2 1
GETQUALIFIED R0 R1 R2 K0 ['write']
)") != std::string::npos);
}

TEST_CASE("ClassTraitInitializersInline")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag luwuTraits{FFlag::LuwuTraits, true};

    const char* source = R"(
local function nextId() return 1 end

trait Listens
    public listeners = {}
end

trait Scaled(public scale: number)
    public doubled = scale * 2
end

trait Counted
    public id = nextId()
end

class Inline(public x: number) implements Listens, Scaled(x + 1)
end

class Called(public x: number) implements Counted
end

function makeInline(x)
    local o = Inline(x)
    return o
end

function makeCalled(x)
    local o = Called(x)
    return o
end
)";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);

    Luau::CompileOptions options;
    options.optimizationLevel = 2;

    Luau::compileOrThrow(bcb, source, options);

    std::string all = bcb.dumpEverything();

    // the dump of the function named `name`, up to the next function's
    auto functionCode = [&](const std::string& name)
    {
        size_t begin = all.find("(" + name + ")");
        REQUIRE(begin != std::string::npos);
        size_t end = all.find("Function ", begin);
        return all.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
    };

    std::string inlined = functionCode("makeInline");
    INFO(inlined);
    CHECK(inlined.find("ALLOC") != std::string::npos);
    CHECK(inlined.find("INITTRAITS") == std::string::npos);
    CHECK(inlined.find("NEWTABLE") != std::string::npos);

    std::string called = functionCode("makeCalled");
    INFO(called);
    CHECK(called.find("INITTRAITS") != std::string::npos);
}

TEST_CASE("TrustDirectiveEnablesAnnotationTrust")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // `--!trust` is the file saying its annotations are true, so the compiler may act on them. Without
    // it the receiver's class is known only from a declaration nothing verified, and the call stays a
    // NAMECALL. The fast flag only permits the directive: with the flag off, `--!trust` does nothing,
    // and with it on, a file without the directive is still untrusted.
    const char* body = R"(
class Vec(public x: number)
    public function get(self): number
        return self.x
    end
end

function viaParameter(v: Vec): number
    local r = v:get()
    return r
end
)";

    Luau::CompileOptions options;
    options.optimizationLevel = 2;

    auto compiled = [&](const std::string& source)
    {
        Luau::BytecodeBuilder bcb;
        bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
        Luau::compileOrThrow(bcb, source, options);
        return bcb.dumpFunction(1);
    };

    {
        ScopedFastFlag disallowed{FFlag::DebugLuwuCompilerTrustsTypeAnnotations, false};
        std::string ignored = compiled("--!trust\n" + std::string(body));
        CHECK(ignored.find("NAMECALL") != std::string::npos);
    }

    ScopedFastFlag allowed{FFlag::DebugLuwuCompilerTrustsTypeAnnotations, true};

    std::string without = compiled(body);
    CHECK(without.find("NAMECALL") != std::string::npos);

    std::string with = compiled("--!trust\n" + std::string(body));
    CHECK(with.find("NAMECALL") == std::string::npos);
    CHECK(with.find("CHECKSELFCLASS") != std::string::npos);

    // it is a header directive like `--!native`, so it does nothing further down the file
    std::string late = compiled(std::string(body) + "\n--!trust\n");
    CHECK(late.find("NAMECALL") != std::string::npos);
}

TEST_CASE("ClassIsinstanceProofDoesNotInlinePrivateMethods")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // The call to a private method *is* the private access NAMECALL checks, so proving the receiver's
    // class doesn't make it inlinable from outside the class -- proving the class and being allowed to
    // call the method are separate questions.
    const char* source = R"(
class Guarded
    public n: number

    private function secret(self): number
        return self.n
    end
end

function outside(p): number
    if class.isinstance(p, Guarded) then
        local r = p:secret()
        return r
    end
    return 0
end
)";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);

    Luau::CompileOptions options;
    options.optimizationLevel = 2;

    Luau::compileOrThrow(bcb, source, options);

    std::string code = bcb.dumpFunction(1);
    CHECK(code.find("NAMECALL") != std::string::npos);
}

TEST_CASE("ClassUsedBeforeItsDeclarationChecksItsBinding")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // rfcs/classes: a class binding is nil until its declaration runs, and a function declared above
    // the class can run first. NEWOBJECT and an unchecked JUMPXISA take the class operand on trust, so code
    // above the declaration checks the binding; code below it can't see nil and pays nothing.
    const char* source = R"(
local function early(n)
    local p = Pt(n)
    if class.isinstance(n, Pt) then
        return 1
    end
    return p
end

class Pt(public x: number)
end

local function late(n)
    local p = Pt(n)
    if class.isinstance(n, Pt) then
        return 1
    end
    return p
end
)";

    // 0 is early, 1 is late
    std::string early = compileFunction(source, 0, 1);
    CHECK(early.find("JUMPXEQKNIL") != std::string::npos);
    CHECK(early.find("CHECKCLASS") != std::string::npos);
    CHECK(early.find("NEWOBJECT") != std::string::npos);

    std::string late = compileFunction(source, 1, 1);
    CHECK(late.find("JUMPXEQKNIL") == std::string::npos);
    CHECK(late.find("CHECKCLASS") == std::string::npos);
    CHECK(late.find("NEWOBJECT") != std::string::npos);
}

TEST_CASE("ClassPrimaryConstructorFieldsFormKeepsPrivateAccess")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // rfcs/classes: a primary constructor's initializers are class code, so the construction site may
    // compile them itself (NEWOBJECT ... FIELDS) only where that doesn't change what they may access.
    // Ordinary initializers keep the fast path everywhere; one naming a private member keeps it only inside
    // the class.
    const char* source = R"(
class Vec(public x: number, public y: number)
    public len = math.sqrt(x * x + y * y)
end

class Spy(public c)
    public stolen = c.secret
end

class Guard(public v: number)
    public w = Guard.helper(v)

    private function helper(v)
        return v
    end

    public function copy(self)
        local g = Guard(self.v)
        return g
    end
end

function outsideVec(a)
    local v = Vec(a, a)
    return v
end

function outsideSpy(a)
    local s = Spy(a)
    return s
end

function outsideGuard(a)
    local g = Guard(a)
    return g
end
)";

    // 0 is Guard.helper, 1 is Guard:copy
    CHECK(compileFunction(source, 1, 1).find("FIELDS") != std::string::npos);
    CHECK(compileFunction(source, 2, 1).find("FIELDS") != std::string::npos);

    // `c.secret` names no member private to Spy or to the site's class (there is none), so it may move
    CHECK(compileFunction(source, 3, 1).find("FIELDS") != std::string::npos);

    // `Guard.helper` is private to Guard, so outside Guard it runs in `__init`
    std::string outsideGuard = compileFunction(source, 4, 1);
    CHECK(outsideGuard.find("FIELDS") == std::string::npos);
    CHECK(outsideGuard.find("INIT") != std::string::npos);
}

TEST_CASE("ClassPodConstructionFromDotTable")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuDestructuring, true}};

    // rfcs/destructuring.md: `Color.{r, g, b}` is the call `Color{r = r, g = g, b = b}`, so a POD class constructs
    // at the call site like the table form does
    const char* source = R"(
class Color
    r: number
    g: number
    b: number
end

function make(r, g, b)
    local c = Color .{r, g, b}
    return c
end
)";

    CHECK(compileFunction(source, 0, 1).find("FIELDS") != std::string::npos);
}

// Luwu Destructuring (rfcs/destructuring.md): -O0 folds no constants, and positions still come from the source
TEST_CASE("PositionalReadsWithoutOptimization")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuDestructuring, true}};

    const char* source = R"(
local function f(x)
    local .(a, b) = x
    return a, b, x.3
end
return f
)";

    CHECK_EQ(
        "\n" + compileFunction(source, 0, 0),
        R"(
MOVE R1 R0
GETPOSITIONAL R2 R1 0 [1]
GETPOSITIONAL R3 R1 1 [2]
MOVE R4 R2
MOVE R5 R3
GETPOSITIONAL R6 R0 2 [3]
RETURN R4 3
)"
    );
}

// Luwu Destructuring (rfcs/destructuring.md): an element of a positional pattern is GETPOSITIONAL, unless the value's class
// is proven, when it's the field the class's primary constructor takes at that position
TEST_CASE("PositionalDestructuringReadsProvenClassesByField")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuDestructuring, true}};

    const char* source = R"(
class Cat(name: string, age: number) end
local function f(x)
    const .(n, a) = Cat("Taz", 12)
    const .(p, q) = x
    if class.isinstance(x, Cat) then
        const .(r) = x
        return r
    end
    return n, a, p, q
end
return f
)";

    CHECK_EQ(
        "\n" + compileFunction(source, 0, 2),
        R"(
LOADK R3 K0 ['Taz']
LOADN R4 12
GETUPVAL R5 0
NEWOBJECT R2 R5 2 FIELDS
MOVE R1 R2
GETTABLEKS R2 R1 K1 ['name']
GETTABLEKS R3 R1 K2 ['age']
GETPOSITIONAL R4 R0 0 [1]
GETPOSITIONAL R5 R0 1 [2]
GETUPVAL R6 0
JUMPXISA R0 R6 L0 NOT
GETOBJECTMEMBER R6 R0 0
RETURN R6 1
L0: RETURN R2 4
)"
    );
}

// Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): `x.1 = v` is SETPOSITIONAL,
// and a write through a proven receiver is a field write at a constant offset
TEST_CASE("PositionalWritesCompileLikeFieldWrites")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuDestructuring, true}};

    const char* source = R"(
class Cat(name: string, age: number)
    function rename(self, to)
        self.1 = to
    end
end
local function f(x)
    x.2 = 3
    x.1 += 1
end
return f
)";

    CHECK_EQ(
        "\n" + compileFunction(source, 0, 1),
        R"(
CHECKSELFCLASS R0 OWNER K0 ['rename']
SETOBJECTMEMBER R1 R0 0
RETURN R0 0
)"
    );
    CHECK_EQ(
        "\n" + compileFunction(source, 1, 1),
        R"(
LOADN R1 3
SETPOSITIONAL R1 R0 1 [2]
GETPOSITIONAL R1 R0 0 [1]
ADDK R1 R1 K0 [1]
SETPOSITIONAL R1 R0 0 [1]
RETURN R0 0
)"
    );
}

// Luwu Destructuring (rfcs/destructuring.md): `x.1` compiles like a pattern's element, and an array pattern's element
// like `t[1]`
TEST_CASE("PositionReadsAndArrayPatternsCompileLikeTheirAccess")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuDestructuring, true}};

    const char* source = R"(
local function f(x, t)
    const .[a, b] = t
    return x.1, x.2.3, a, b
end
return f
)";

    CHECK_EQ(
        "\n" + compileFunction(source, 0, 1),
        R"(
GETTABLEN R2 R1 1
GETTABLEN R3 R1 2
GETPOSITIONAL R4 R0 0 [1]
GETPOSITIONAL R6 R0 1 [2]
GETPOSITIONAL R5 R6 2 [3]
MOVE R6 R2
MOVE R7 R3
RETURN R4 4
)"
    );
}

TEST_CASE("ClassPrimaryConstructorFieldsFormInsideAnotherClass")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // Spy is constructed inside a Vault method. If Spy's initializers were compiled at that construction
    // site, they would run with Vault's private access. So an initializer that names a member private to
    // the site's class (`c.secret`, private to Vault) keeps the `__init` call.
    const char* source = R"(
class Spy(public c)
    public stolen = c.secret
end

class Vault
    private secret = "hunter2"

    public function lend(self)
        local s = Spy(self)
        return s
    end
end
)";

    // 0 is Vault:lend
    std::string lend = compileFunction(source, 0, 1);
    CHECK(lend.find("FIELDS") == std::string::npos);
    CHECK(lend.find("INIT") != std::string::npos);
}

TEST_CASE("ClassRecursivePrimaryConstructorFallsBackToInit")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // rfcs/classes: an initializer may construct its own class. The site expands the initializers once,
    // and the construction inside them goes through `__init`, as does the one in `__init` itself.
    const char* source = R"(
class Node(public depth: number)
    public child = if depth > 0 then Node(depth - 1) else nil
end

function make(n)
    local node = Node(n)
    return node
end
)";

    // 0 is make, 1 is Node's `__init`
    std::string make = compileFunction(source, 0, 1);
    CHECK(make.find("FIELDS") != std::string::npos);
    CHECK(make.find("INIT") != std::string::npos);

    std::string init = compileFunction(source, 1, 1);
    CHECK(init.find("FIELDS") == std::string::npos);
    CHECK(init.find("INIT") != std::string::npos);
}

TEST_CASE("ClassAssertIsinstanceFailurePathRaises")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // rfcs/classes: the code after a fused `assert(class.isinstance(...))` is proven, so a failed check
    // must never reach it. That has to hold even when `assert` has been replaced, through the environment,
    // by a function that returns instead of raising. So the assert call is followed by a second check that
    // raises.
    //
    // A message with side effects is evaluated even when the check passes, so an assert with such a message
    // is not fused at all.
    const char* source = R"(
class Vec(public x: number)
end

local function message()
    return "bad"
end

function fused(p): number
    assert(class.isinstance(p, Vec), "expected a Vec")
    local r = p.x
    return r
end

function withCall(p): number
    assert(class.isinstance(p, Vec), message())
    local r = p.x
    return r
end
)";

    // 0 is message, 1 is fused, 2 is withCall
    std::string fused = compileFunction(source, 1, 1);
    size_t call = fused.find("[assert]");
    REQUIRE(call != std::string::npos);
    CHECK(fused.find("JUMPXISA") < call);
    CHECK(fused.find("JUMPXISA", call) != std::string::npos);
    CHECK(fused.find("CHECKSELFCLASS", call) != std::string::npos);

    std::string withCall = compileFunction(source, 2, 1);
    CHECK(withCall.find("JUMPXISA") == std::string::npos);
    CHECK(withCall.find("[assert]") != std::string::npos);
}

TEST_CASE("ClassAssertIsinstanceProvesInlinedAndRepeatBodies")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // An assert proves the rest of the statement list it is in, including the body of a function inlined
    // into another, and a repeat body.
    const char* source = R"(
class Cat
    public name: string = "cat"

    public function meow(self)
        return "meow " .. self.name
    end
end

local function speak(c)
    assert(class.isinstance(c, Cat))
    local r = c:meow()
    return r
end

function viaInlinedBody(x)
    local r = speak(x)
    return r
end

function viaRepeat(c)
    local r
    repeat
        assert(class.isinstance(c, Cat))
        r = c:meow()
    until true
    return r
end
)";

    // 0 is Cat:meow, 1 is speak, 2 is viaInlinedBody, 3 is viaRepeat
    for (int f : {1, 2, 3})
    {
        std::string code = compileFunction(source, f, 2);

        CHECK_MESSAGE(code.find("NAMECALL") == std::string::npos, "function " << f << " did not inline a proven receiver");
        CHECK_MESSAGE(code.find("] SELF") == std::string::npos, "function " << f << " kept a check a proven receiver does not need");
    }
}

TEST_CASE("ClassMethodInlinedIntoAnotherClassGainsNoPrivateAccess")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // rfcs/classes: an inlined body runs under the caller's closure. Cat's method inlined into a Dog
    // method would read Dog's private fields with Dog's access, which the call doesn't have, so a body that
    // names one keeps the call. One that doesn't still inlines.
    const char* source = R"(
class Cat
    public name: string = "cat"

    public function snoop(self, d)
        return d.secret
    end

    public function greet(self)
        return "hi " .. self.name
    end
end

class Dog
    private secret: string = "bone"

    public function peek(self)
        local cat = Cat()
        local r = cat:snoop(self)
        return r
    end

    public function greetCat(self)
        local cat = Cat()
        local r = cat:greet()
        return r
    end
end
)";

    // 0 and 1 are Cat's methods, 2 is Dog:peek, 3 is Dog:greetCat
    CHECK(compileFunction(source, 2, 2).find("NAMECALL") != std::string::npos);
    CHECK(compileFunction(source, 3, 2).find("NAMECALL") == std::string::npos);
}

TEST_CASE("ClassMethodPassingObjectsToPodConstructionKeepsItsCall")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // rfcs/classes: a POD constructor reads an object argument's fields with the private access of the
    // nearest Lua frame. Once a method body is inlined, that frame is the caller's.
    // So consider a method of a class with private members whose body may hand an object to a POD
    // construction, either directly or through a C function like `pcall`. Called from outside the class,
    // that method keeps its call. A method that passes a table still inlines, since a table can't be an
    // object.
    const char* source = R"(
class Bag
    public token: string
end

class Vaulted
    private token: string = "hunter2"

    public function direct(self)
        local t = Bag(self)
        return t
    end

    public function viaPcall(self)
        local ok, t = pcall(Bag, self)
        return t
    end

    public function fromTable(self)
        local t = Bag({ token = "copy" })
        return t
    end
end

function useDirect()
    local v = Vaulted()
    local r = v:direct()
    return r
end

function useViaPcall()
    local v = Vaulted()
    local r = v:viaPcall()
    return r
end

function useFromTable()
    local v = Vaulted()
    local r = v:fromTable()
    return r
end
)";

    // 0-2 are Vaulted's methods, then useDirect, useViaPcall, useFromTable
    CHECK(compileFunction(source, 3, 2).find("NAMECALL") != std::string::npos);
    CHECK(compileFunction(source, 4, 2).find("NAMECALL") != std::string::npos);
    CHECK(compileFunction(source, 5, 2).find("NAMECALL") == std::string::npos);
}

TEST_CASE("ClassAnnotationResolutionRespectsShadowingAndDeclarationOrder")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag trustAnnotations{FFlag::DebugLuwuCompilerTrustsTypeAnnotations, true};

    // A trusted annotation names a class only if nothing can shadow the name: the compiler has no type
    // scopes, and `type Node = Other` inside a function names a different class. And a trusted receiver
    // above the class's declaration keeps its call, because the inline site's check reads the class binding,
    // which may still be nil there.
    const char* source = R"(--!trust
local function early(v: Late)
    local r = v:get()
    return r
end

class Node(public v: number)
    public function get(self)
        return self.v
    end
end

class Other(public v: number)
    public function get(self)
        return self.v * 10
    end
end

class Late(public v: number)
    public function get(self)
        return self.v
    end
end

function shadowed(x)
    type Node = Other
    local y: Node = x
    local r = y:get()
    return r
end

function direct(x: Other)
    local r = x:get()
    return r
end

function afterDeclaration(v: Late)
    local r = v:get()
    return r
end
)";

    // 0 is early, 1-3 are the classes' `get`, 4 is shadowed, 5 is direct, 6 is afterDeclaration
    CHECK(compileFunction(source, 0, 2).find("NAMECALL") != std::string::npos);
    CHECK(compileFunction(source, 4, 2).find("NAMECALL") != std::string::npos);
    CHECK(compileFunction(source, 5, 2).find("NAMECALL") == std::string::npos);
    CHECK(compileFunction(source, 6, 2).find("NAMECALL") == std::string::npos);
}

TEST_CASE("ClassAnnotationResolutionSeesGenericsInNestedFunctionTypes")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag trustAnnotations{FFlag::DebugLuwuCompilerTrustsTypeAnnotations, true};

    // A generic parameter of a function type declares a type name wherever the function type is written, inside a
    // table type included, so `Node` may be shadowed and the annotation doesn't name the class
    const char* source = R"(--!trust
class Node(public v: number)
    public function get(self)
        return self.v
    end
end

type Holder = { make: <Node>(Node) -> number }

function direct(x: Node)
    local r = x:get()
    return r
end
)";

    // 0 is Node's `get`, 1 is direct
    CHECK(compileFunction(source, 1, 2).find("NAMECALL") != std::string::npos);
}

TEST_CASE("ClassUnfusedAssertIsinstanceProvesNothing")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // Only a fused assert is followed by the recheck that raises when the environment's `assert` returns, so
    // an assert whose message can't be read twice leaves its receiver unproven.
    const char* source = R"(
class Cat
    public name: string = "cat"

    public function meow(self)
        return "meow " .. self.name
    end
end

local function message()
    return "m"
end

function unfused(c)
    assert(class.isinstance(c, Cat), message())
    local r = c:meow()
    return r
end

function fused(c)
    assert(class.isinstance(c, Cat), "m")
    local r = c:meow()
    return r
end
)";

    // 0 is Cat:meow, 1 is message, 2 is unfused, 3 is fused
    CHECK(compileFunction(source, 2, 2).find("NAMECALL") != std::string::npos);
    CHECK(compileFunction(source, 3, 2).find("NAMECALL") == std::string::npos);
}

TEST_CASE("ClassInliningGainsNothingFromDeclarationsOrFields")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag trustAnnotations{FFlag::DebugLuwuCompilerTrustsTypeAnnotations, true};

    // Inlined into a Dog method, a Cat method runs with Dog's private access. So these two Cat methods
    // must keep their call when Dog calls them:
    // - `copy` passes `self.inner` to a POD construction. The field's declared table type does not make
    //   that safe. If the annotation lies and the field holds an object, the construction reads that
    //   object's private fields with Dog's access.
    // - `viaField` calls `self:cb()`. That call reaches a method only when the class has a method named
    //   `cb`. Here `cb` is a field holding the POD class `Bag`, so the call is a POD construction.
    const char* source = R"(--!trust
class Bag
    public token: string = "none"
end

class Cat
    public inner: { token: string }
    public cb: any = Bag

    public function __init(self, x)
        self.inner = x
    end

    public function copy(self)
        local t = Bag(self.inner)
        return t
    end

    public function viaField(self)
        local t = self:cb()
        return t
    end
end

class Dog
    private token: string = "bone"

    public function peek(self)
        local c = Cat(self)
        local r = c:copy()
        return r
    end

    public function peekField(self)
        local c = Cat(self)
        local r = c:viaField()
        return r
    end
end
)";

    // 0-2 are Cat's methods, 3 and 4 are Dog's
    CHECK(compileFunction(source, 3, 2).find("NAMECALL") != std::string::npos);
    CHECK(compileFunction(source, 4, 2).find("NAMECALL") != std::string::npos);
}

TEST_CASE("ClassInitDoesNotInlineConstFieldWrites")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // rfcs/classes: a `const` field is written only by its class's `__init`, checked against the running
    // closure. A function `__init` calls must not be inlined into it if it may write one of the class's const
    // fields, or the write would pass. Other calls still inline.
    const char* source = R"(
local function writeConst(obj)
    obj.c = 1
end

local function writeOther(obj)
    obj.d = 1
end

class K
    public const c: number = 0
    public d: number = 0

    public function __init(self)
        writeConst(self)
        writeOther(self)
    end
end
)";

    // 0 is writeConst, 1 is writeOther, 2 is K's `__init`
    std::string init = compileFunction(source, 2, 2);

    // one call remains, to writeConst; writeOther's `obj.d = 1` was inlined next to the prologue's defaults.
    // A call to a function that could have been inlined is a CALLFB.
    size_t calls = 0;
    for (const char* op : {"\nCALL ", "\nCALLFB "})
    {
        for (size_t at = init.find(op); at != std::string::npos; at = init.find(op, at + 1))
            ++calls;
    }
    CHECK_EQ(calls, 1);
    CHECK(init.find("['d']") != init.rfind("['d']"));
}

TEST_CASE("InlinedDefaultArgumentReadsConstantOuterLocal")
{
    ScopedFastFlag defaultArguments{FFlag::LuwuDefaultArguments, true};

    // Luwu Function Default Arguments (rfcs/function-default-arguments.md): a default reading a local that folded
    // to a constant is compiled at the inline site, where that local has no register, so it has to fold
    // there too. In the main chunk there is no upvalue to fall back on.
    const char* source = R"(
local x = 1
local function f(a, y = x)
    return y
end
local r = f("p")
return r
)";

    std::string main = compileFunction(source, 1, 2);
    CHECK(main.find("GETUPVAL") == std::string::npos);
    CHECK(main.find("CALL") == std::string::npos);
}

TEST_CASE("ClassDeclWithMethod")
{
    ScopedFastFlag _{FFlag::LuwuClasses, true};

    std::string source = R"(
        class Point
            x: number
            y: number
            function magnitude(self)
                return self.x * self.x + self.y * self.y
            end
        end
        print(Point)
    )";
    auto res0 = "\n" + compileFunction(source.c_str(), 0, 0, 0);
    CHECK(R"(
CHECKSELFCLASS R0 OWNER K0 ['magnitude']
GETOBJECTMEMBER R3 R0 0
GETOBJECTMEMBER R4 R0 0
MUL R2 R3 R4
GETOBJECTMEMBER R4 R0 1
GETOBJECTMEMBER R5 R0 1
MUL R3 R4 R5
ADD R1 R2 R3
RETURN R1 1
)" == res0);
    auto res1 = "\n" + compileFunction(source.c_str(), 2, 0, 0);
    CHECK(R"(
LOADNIL R0
LOADKX R0 K4 [class Point (props: 2, methods: 1)]
NEWCLOSURE R1 P0
NEWCLASSMEMBER R0 R1 ['magnitude']
NEWCLOSURE R1 P1
CAPTURE VAL R0
NEWCLASSMEMBER R0 CONSTRUCTOR R1
GETGLOBAL R1 K5 ['print']
MOVE R2 R0
CALL R1 1 0
RETURN R0 0
)" == res1);
}

TEST_CASE("ClassConstantFieldDefaults")
{
    ScopedFastFlag _{FFlag::LuwuClasses, true};

    // A POD class whose field defaults are all compile-time constants carries them in its own class
    // shape, so it needs no synthesized `__defaults` closure -- no extra proto, no NEWCLASSMEMBER,
    // and no call per construction. A class with any non-constant default still gets one, since such
    // a default has to be re-evaluated on every construction.
    std::string source = R"(
        class ConstDefaults
            public n: number = 42
            public s: string = "hi"
        end
        class ComputedDefault
            public t = {}
            public n: number = 1
        end
        print(ConstDefaults, ComputedDefault)
    )";

    // function 1 is ComputedDefault's `__defaults`; ConstDefaults contributes only its constructor (function 0)
    auto res0 = "\n" + compileFunction(source.c_str(), 1, 2, 0);
    CHECK(R"(
NEWTABLE R0 0 0
LOADN R1 1
RETURN R0 2
)" == res0);

    auto res1 = "\n" + compileFunction(source.c_str(), 3, 2, 0);
    CHECK(R"(
LOADNIL R0
LOADNIL R1
LOADKX R0 K6 [class ConstDefaults (props: 2, methods: 0)]
DUPCLOSURE R2 K5 ['ConstDefaults']
CAPTURE VAL R0
NEWCLASSMEMBER R0 CONSTRUCTOR R2
LOADKX R1 K12 [class ComputedDefault (props: 2, methods: 1)]
DUPCLOSURE R2 K9 []
NEWCLASSMEMBER R1 R2 ['__defaults']
DUPCLOSURE R2 K11 ['ComputedDefault']
CAPTURE VAL R1
NEWCLASSMEMBER R1 CONSTRUCTOR R2
GETIMPORT R2 14 [print]
MOVE R3 R0
MOVE R4 R1
CALL R2 2 0
RETURN R0 0
)" == res1);
}

TEST_CASE("ClassNewObject")
{
    ScopedFastFlag _{FFlag::LuwuClasses, true};

    // A call whose callee is a statically resolved class compiles to NEWOBJECT: on its own for a
    // class using the default constructor, and followed by a plain CALL of `__init` for a class that
    // declares one. A class with non-constant defaults is allocated (ALLOC) and the site stores the
    // defaults itself, so it needs no call either.
    std::string source = R"(
        class Pod
            public x: number = 1
            public y: number = 2
        end
        class WithInit
            public x: number = 0
            public function __init(self, x) self.x = x end
        end
        class Computed
            public t = {}
        end
        local a = Pod()
        local b = Pod { x = 9 }
        local c = WithInit(5)
        local d = Computed()
        print(a, b, c, d)
    )";

    auto res = "\n" + compileFunction(source.c_str(), 5, 2, 0);
    CHECK(R"(
LOADNIL R0
LOADNIL R1
LOADNIL R2
LOADKX R0 K6 [class Pod (props: 2, methods: 0)]
DUPCLOSURE R3 K5 ['Pod']
CAPTURE VAL R0
NEWCLASSMEMBER R0 CONSTRUCTOR R3
LOADKX R1 K11 [class WithInit (props: 1, methods: 1)]
DUPCLOSURE R3 K8 ['__init']
NEWCLASSMEMBER R1 R3 ['__init']
DUPCLOSURE R3 K10 ['WithInit']
CAPTURE VAL R1
NEWCLASSMEMBER R1 CONSTRUCTOR R3
LOADKX R2 K17 [class Computed (props: 1, methods: 1)]
DUPCLOSURE R3 K14 []
NEWCLASSMEMBER R2 R3 ['__defaults']
DUPCLOSURE R3 K16 ['Computed']
CAPTURE VAL R2
NEWCLASSMEMBER R2 CONSTRUCTOR R3
NEWOBJECT R3 R0 0
LOADNIL R7
LOADN R6 9
NEWOBJECT R5 R0 2 FIELDS
MOVE R4 R5
LOADN R9 5
NEWOBJECT R6 R1 1 INIT
CALL R7 2 0
MOVE R5 R6
NEWOBJECT R7 R2 0 ALLOC
NEWTABLE R9 0 0
SETOBJECTMEMBER R9 R7 0
MOVE R6 R7
GETIMPORT R7 19 [print]
MOVE R8 R3
MOVE R9 R4
MOVE R10 R5
MOVE R11 R6
CALL R7 4 0
RETURN R0 0
)" == res);
}

TEST_CASE("ClassConstructorBuildsTheObjectWithoutACall")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    // A call on a class the compiler can't see (another module's, or one in a local) runs the class's constructor, a
    // function the compiler builds from the declaration. Its body constructs the class the way a call site in the
    // class's module does: a primary constructor's fields directly, an explicit `__init` through INIT and a CALL with
    // the constructor's own parameters, and a POD class with computed defaults through ALLOC, its defaults, and APPLY.
    // A trait from elsewhere initializes its fields in a loop of ordinary calls (INITTRAITS).
    std::string source = R"(
        local Base, seed = ...
        class Point(x: number, y: number = 2)
            sum = x + y + seed
        end
        class Init
            public v: number = 0
            public function __init(self, v) self.v = v end
        end
        class Pod implements Base(seed)
            public t = {}
        end
    )";

    // the initializer reads `seed`, a local of the module, as an upvalue
    CHECK_EQ(
        "\n" + compileFunction(source.c_str(), 2, 2, 0),
        R"(
MOVE R7 R0
MOVE R8 R1
GETUPVAL R9 0
JUMPXEQKNIL R8 L0 NOT
LOADN R8 2
L0: ADD R10 R7 R8
GETUPVAL R11 1
ADD R4 R10 R11
MOVE R5 R7
MOVE R6 R8
NEWOBJECT R3 R9 3 FIELDS
MOVE R2 R3
RETURN R2 1
RETURN R0 0
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(source.c_str(), 3, 2, 0),
        R"(
MOVE R5 R0
GETUPVAL R6 0
NEWOBJECT R2 R6 1 INIT
CALL R3 2 0
MOVE R1 R2
RETURN R1 1
RETURN R0 0
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(source.c_str(), 6, 2, 0),
        R"(
MOVE R3 R0
GETUPVAL R4 0
NEWOBJECT R2 R4 0 ALLOC
GETUPVAL R7 1
MOVE R6 R2
LOADN R5 0
L0: INITTRAITS R5 L1
CALL R8 2 0
JUMPBACK L0
L1: NEWTABLE R5 0 0
SETOBJECTMEMBER R5 R2 0
NEWOBJECT R2 R4 1 APPLY
MOVE R1 R2
RETURN R1 1
RETURN R0 0
)"
    );
}

TEST_CASE("BundleLiteralKeysAreReadFromRegisters")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
    };

    // `t[.(a, b)]` passes the bundle's values to the lookup in registers instead of building the bundle, for reads,
    // writes and compound assignments alike
    std::string source = R"(
        local cache = {}
        local function g(a, b)
            return cache[bundle.pack(a, b)]
        end
        local function h(a, b, v)
            cache[bundle.pack(a, b)] = v
            cache[bundle.pack(a, b)] += 1
        end
        return g, h
    )";

    CHECK_EQ(
        "\n" + compileFunction(source.c_str(), 0, 1, 0),
        R"(
GETUPVAL R3 0
MOVE R4 R0
MOVE R5 R1
GETTABLEBUNDLE R2 R3 R4 2
RETURN R2 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(source.c_str(), 1, 1, 0),
        R"(
GETUPVAL R3 0
MOVE R4 R0
MOVE R5 R1
SETTABLEBUNDLE R2 R3 R4 2
GETUPVAL R3 0
MOVE R4 R0
MOVE R5 R1
GETTABLEBUNDLE R6 R3 R4 2
ADDK R6 R6 K0 [1]
SETTABLEBUNDLE R6 R3 R4 2
RETURN R0 0
)"
    );
}

TEST_CASE("ClassPrimaryConstructor")
{
    ScopedFastFlag _{FFlag::LuwuClasses, true};

    // A primary constructor (rfcs/classes) declares a public field per parameter. A statically
    // resolved construction site doesn't call the synthesized `__init` at all: the parameters are
    // evaluated into registers, each field's initializer is compiled inline, and NEWOBJECT's
    // positional FIELDS form finishes the instance. The class body's own properties come first, then
    // the parameters the body doesn't restate -- `id`, `size`, `name` here. `name` is read by nothing
    // but its own field, so its argument is evaluated straight into that field's register: no
    // temporary and no move. `size` is read by another field's initializer, so it keeps one.
    std::string source = R"(
        class Frame(public name: string, public size: number)
            private id = 7
            public size = size * 2
        end
        local f = Frame("main", 10)
        print(f)
    )";

    auto res = "\n" + compileFunction(source.c_str(), 2, 2, 0);
    CHECK(R"(
LOADNIL R0
LOADKX R0 K7 [class Frame (props: 3, methods: 1)]
DUPCLOSURE R1 K4 ['__init']
NEWCLASSMEMBER R0 R1 ['__init']
DUPCLOSURE R1 K6 ['Frame']
CAPTURE VAL R0
NEWCLASSMEMBER R0 CONSTRUCTOR R1
LOADK R5 K8 ['main']
LOADN R6 10
LOADN R3 7
MULK R4 R6 K9 [2]
NEWOBJECT R2 R0 3 FIELDS
MOVE R1 R2
GETIMPORT R2 11 [print]
MOVE R3 R1
CALL R2 1 0
RETURN R0 0
)" == res);
}

TEST_CASE("ClassPrimaryConstructorInit")
{
    ScopedFastFlag _{FFlag::LuwuClasses, true};
    // a primary constructor's parameter defaults ride on the function parameter default flag
    ScopedFastFlag defaultArgs{FFlag::LuwuDefaultArguments, true};

    // The body of that synthesized `__init`: the self check every method gets, then the parameter
    // defaults, then one field assignment per field in declaration order -- body properties first,
    // then the parameters the body didn't restate. Assignments are body statements rather than the
    // prologue injection an explicit `__init` uses, which is what puts them after the defaults.
    std::string source = R"(
        class Frame(public name: string, public size = 10)
            private id = 7
            public size = size * 2
        end
    )";

    auto res = "\n" + compileFunction(source.c_str(), 0, 2, 0);
    CHECK(R"(
CHECKSELFCLASS R0 OWNER K0 ['__init']
JUMPXEQKNIL R2 L0 NOT
LOADN R2 10
L0: LOADN R3 7
SETTABLEKS R3 R0 K1 ['id']
MULK R3 R2 K2 [2]
SETTABLEKS R3 R0 K3 ['size']
SETTABLEKS R1 R0 K4 ['name']
RETURN R0 0
)" == res);
}

TEST_CASE("ClassMethodInlineSelfCheck")
{
    ScopedFastFlag _{FFlag::LuwuClasses, true};
    // see ClassDeclWithMethod: pin the feedback-vector opcode off so the in-method `error(...)`
    // stays a plain CALL in this dump
    // this test is about receivers the compiler knows only from an annotation
    ScopedFastFlag trustAnnotations{FFlag::DebugLuwuCompilerTrustsTypeAnnotations, true};

    // Runtime checking of `self` for methods (rfcs/classes) must survive method inlining at -O2:
    // the inlined copy of the body never runs the callee's prologue, so compileInlinedCall re-emits
    // the CHECKSELFCLASS itself. Without it, a receiver whose annotation lies about its class would
    // silently run the wrong class's body.
    std::string source = R"(--!trust
        class Point
            x: number
            function get_x(self)
                return self.x
            end
            function double_x(self)
                local v = self:get_x()
                return v * 2
            end
        end
        local function outside(p: Point)
            local v = p:get_x()
            return v
        end
        print(outside)
    )";

    // a same-class `self:method()` inline needs no second check: the enclosing method's own prologue
    // already validated this exact value. Either way the inlined `self` is proven, so its fields are read
    // at a constant offset (inlineProvenSelfClass).
    auto res1 = "\n" + compileFunction(source.c_str(), 1, 2, 0);
    CHECK(R"(
CHECKSELFCLASS R0 OWNER K0 ['double_x']
GETOBJECTMEMBER R1 R0 0
MULK R2 R1 K2 [2]
RETURN R2 1
)" == res1);

    // inlining into a non-method (or any other class's) body re-emits the check at the call site
    auto res2 = "\n" + compileFunction(source.c_str(), 2, 2, 0);
    CHECK(R"(
GETUPVAL R2 0
CHECKSELFCLASS R0 R2 K0 ['get_x'] SELF
GETOBJECTMEMBER R1 R0 0
RETURN R1 1
)" == res2);
}

TEST_CASE("ClassMethodInlineNoRecursion")
{
    ScopedFastFlag _{FFlag::LuwuClasses, true};
    // see ClassDeclWithMethod: pin the feedback-vector opcode off so the non-inlined recursive
    // `self:pong(...)` stays a plain CALL in this dump

    // A method that calls itself, directly or through a sibling method, must never be inlined into
    // its own body.
    //
    // tryResolveMethodCall resolves `self:method()` to the AstExprFunction that is being compiled.
    // That function's Function record (canInline, cost model) is only registered in `functions` once
    // its compilation finishes, so `fi` is null while its body is being compiled. The general "don't
    // inline into an unregistered function" guard then keeps the recursive call a real CALL/CALLM.
    // Plain function recursion relies on the same guard (see InlineProhibitedRecursion).
    CHECK_EQ(
        compileWithRemarks(R"(
class Fact
    function compute(self, n)
        if n <= 1 then
            return 1
        end
        return n * self:compute(n - 1)
    end
end
)"),
        R"(
class Fact
    function compute(self, n)
        if n <= 1 then
            return 1
        end
        return n * self:compute(n - 1)
    end
end
)"
    );

    // Mutual recursion between two sibling methods may inline once, but it can never cycle:
    // - `ping` is fully registered by the time `pong` is compiled, so `pong`'s call to `self:ping(...)`
    //   inlines.
    // - `ping`'s own call to `self:pong(...)` can't inline, because `pong` isn't registered yet.
    // - The copy of `ping` inlined into `pong` calls `self:pong(...)`. That is the real `pong`, which is
    //   still being compiled and still unregistered, so the call stays a call instead of inlining again.
    CHECK_EQ(
        compileWithRemarks(R"(
class Ping
    function ping(self, n)
        if n <= 0 then
            return 0
        end
        local v = self:pong(n - 1)
        return v
    end
    function pong(self, n)
        if n <= 0 then
            return 0
        end
        local v = self:ping(n - 1)
        return v
    end
end
)"),
        R"(
class Ping
    function ping(self, n)
        if n <= 0 then
            return 0
        end
        local v = self:pong(n - 1)
        return v
    end
    function pong(self, n)
        if n <= 0 then
            return 0
        end
        -- remark: inlining succeeded: Ping:ping (cost 7, profit 1.42x, depth 0, proven)
        local v = self:ping(n - 1)
        return v
    end
end
)"
    );

    // Check the bytecode directly. `pong` contains `ping`'s inlined body (the `n <= 0` guard appears
    // twice). The `self:pong(...)` call inside that copy is a real NAMECALL/CALL to `pong`, which is
    // still being compiled and unregistered. It is not another level of inlining, so mutual recursion
    // can never blow up the compiler.
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
class Ping
    function ping(self, n)
        if n <= 0 then
            return 0
        end
        local v = self:pong(n - 1)
        return v
    end
    function pong(self, n)
        if n <= 0 then
            return 0
        end
        local v = self:ping(n - 1)
        return v
    end
end
)",
                   1,
                   2,
                   0
               ),
        R"(
CHECKSELFCLASS R0 OWNER K0 ['pong']
LOADN R2 0
JUMPIFNOTLE R1 R2 L0
LOADN R2 0
RETURN R2 1
L0: SUBK R3 R1 K1 [1]
LOADN R4 0
JUMPIFNOTLE R3 R4 L1
LOADN R2 0
RETURN R2 1
L1: SUBK R6 R3 K1 [1]
NAMECALL R4 R0 K0 ['pong']
CALLFB R4 2 1 [0]
MOVE R2 R4
RETURN R2 1
)"
    );

}

TEST_CASE("ClassDeclWithAmbiguousGlobal")
{
    // the call-based shape; InterpStringFormatFastcall has the fastcall's
    ScopedFastFlag noFormatFastcall{FFlag::LuwuStringFormatFastcall, false};
    ScopedFastFlag sffs[] = {
        {FFlag::LuauCompileStringInterpTargetTop, true},
        {FFlag::LuwuClasses, true},
    };

    std::string source = R"(
        class Point
            x: number
            y: number
            function print(self)
                print(`Point(x = {self.x}, y = {self.y})`)
            end
        end
        return { Point = Point }
    )";
    auto res0 = "\n" + compileFunction(source.c_str(), 0, 0, 0);
    CHECK(R"(
CHECKSELFCLASS R0 OWNER K0 ['print']
GETGLOBAL R1 K0 ['print']
LOADK R2 K1 ['Point(x = %*, y = %*)']
GETOBJECTMEMBER R4 R0 0
GETOBJECTMEMBER R5 R0 1
NAMECALL R2 R2 K4 ['format']
CALL R2 3 1
CALL R1 1 0
RETURN R0 0
)" == res0);
    auto res1 = "\n" + compileFunction(source.c_str(), 2, 0, 0);
    CHECK(R"(
LOADNIL R0
LOADKX R0 K4 [class Point (props: 2, methods: 1)]
NEWCLOSURE R1 P0
NEWCLASSMEMBER R0 R1 ['print']
NEWCLOSURE R1 P1
CAPTURE VAL R0
NEWCLASSMEMBER R0 CONSTRUCTOR R1
DUPTABLE R1 5
LOADK R2 K0 ['Point']
SETTABLE R0 R1 R2
RETURN R1 1
)" == res1);
}

TEST_CASE("ClassDeclHoistingForwardReference")
{
    ScopedFastFlag _{FFlag::LuwuClasses, true};
    // reading a class above its declaration is a syntax error with this flag
    ScopedFastFlag finalBindings{FFlag::DebugLuwuFinalBindings, false};

    std::string source = R"(
        local ref = Point
        class Point
            public x
        end
    )";

    auto res = "\n" + compileFunction(source.c_str(), 1, 0, 0);
    CHECK(R"(
LOADNIL R0
MOVE R1 R0
LOADKX R0 K2 [class Point (props: 1, methods: 0)]
NEWCLOSURE R2 P0
CAPTURE VAL R0
NEWCLASSMEMBER R0 CONSTRUCTOR R2
RETURN R0 0
)" == res);
}

TEST_CASE("ClassDeclHoistingNestedFunctionUpvalCapture")
{
    ScopedFastFlag _{FFlag::LuwuClasses, true};

    std::string source = R"(
        class Point
            public x
        end
        local function usePoint()
            return Point
        end
    )";

    auto inner = "\n" + compileFunction(source.c_str(), 0, 0, 0);
    CHECK(R"(
GETUPVAL R0 0
RETURN R0 1
)" == inner);
    auto outer = "\n" + compileFunction(source.c_str(), 2, 0, 0);
    CHECK(R"(
LOADNIL R0
LOADKX R0 K2 [class Point (props: 1, methods: 0)]
NEWCLOSURE R1 P0
CAPTURE VAL R0
NEWCLASSMEMBER R0 CONSTRUCTOR R1
NEWCLOSURE R1 P1
CAPTURE VAL R0
RETURN R0 0
)" == outer);
}

TEST_CASE("ClassDeclHoistingForwardWriteProducesError")
{
    ScopedFastFlag _{FFlag::LuwuClasses, true};

    std::string source = R"(
        Point = nil
        class Point
        public x
        end
    )";

    try
    {
        compileFunction(source.c_str(), 0, 0, 0);
        FAIL("Expected compile error");
    }
    catch (const std::exception& e)
    {
        std::string msg = e.what();
        CHECK(msg == "'Point' is final and can't be reassigned (declared on line 3)");
    }
}

TEST_CASE("IntegerType")
{
    if (!FFlag::DebugLuwuIntegers)
        return;

    // int suffix
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local a = 123int
return a
)"),
        R"(
LOADK R0 K0 [123]
RETURN R0 1
)"
    );

    // separators
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local a = 1_000_000int
return a
)"),
        R"(
LOADK R0 K0 [1000000]
RETURN R0 1
)"
    );

    // hex
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local a = 0xABABint
return a
)"),
        R"(
LOADK R0 K0 [43947]
RETURN R0 1
)"
    );

    // binary
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local a = 0b100101int
return a
)"),
        R"(
LOADK R0 K0 [37]
RETURN R0 1
)"
    );

    // Has to be exactly representable; overflow is a parse error

    std::string source1 = "local a = 9999999999999999999999999u64";
    std::string source2 = "local a = 2.37int";

    std::string bc1 = Luau::compile(source1);
    std::string bc2 = Luau::compile(source2);

    // 0 acts as a special marker for error bytecode
    CHECK_EQ(bc1[0], 0);
    CHECK_EQ(bc2[0], 0);
}

TEST_CASE("IntegerBcb")
{
    ScopedFastFlag integers{FFlag::DebugLuwuIntegers, true};

    const char* source = R"(
function foo()
local a = 123int
return a
end)";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Types);
    bcb.setDumpSource(source);

    Luau::CompileOptions options;

    options.typeInfoLevel = 1;
    options.optimizationLevel = 1;
    options.debugLevel = 2;

    Luau::compileOrThrow(bcb, source, options);

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
R0: integer from 0 to 2
LOADK R0 K0 [123]
RETURN R0 1
)");
}

// A mode's type is an integer in the type info, so native code's entry guard checks for an integer
TEST_CASE("IntegerModeTypesAreIntegers")
{
    ScopedFastFlag integers{FFlag::DebugLuwuIntegers, true};

    CHECK_EQ(
        "\n" + compileTypeTable(R"(
function bytes(a: u8, b: i32, c: u64)
end

function dynamic(a: int, b: integer.i16, c: integer.dynamic)
end

do
    type u8 = number

    function aliased(a: u8)
    end
end
)"),
        R"(
0: function(integer, integer, integer)
1: function(integer, integer, integer)
2: function(number)
)"
    );
}

// Without integers, `u8` is an ordinary type name
TEST_CASE("IntegerModeTypesNeedIntegers")
{
    ScopedFastFlag integers{FFlag::DebugLuwuIntegers, false};

    CHECK_EQ(
        "\n" + compileTypeTable(R"(
function bytes(a: u8, b: integer.i32)
end
)"),
        R"(
0: function(userdata, any)
)"
    );
}

// A bit method on a proven integer returns one value, so the call around it is a fastcall too. `y` isn't proven.
TEST_CASE("IntegerProofNestsBitMethods")
{
    ScopedFastFlag integers{FFlag::DebugLuwuIntegers, true};

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function mix(x, y)
    assert(type(x) == "integer")
    return x:bxor(x:lshift(13u8)), y:bxor(y:lshift(13u8))
end
)",
                   0,
                   2
               ),
        R"(
FASTCALL1 40 R0 L0
MOVE R5 R0
GETIMPORT R4 1 [type]
CALL R4 1 1
L0: JUMPXEQKS R4 K2 L1 ['integer']
LOADB R3 0 +1
L1: LOADB R3 1
L2: FASTCALL1 1 R3 L3
GETIMPORT R2 4 [assert]
CALL R2 1 0
L3: FASTCALL2K 162 R0 K5 L4 [13]
LOADK R6 K5 [13]
NAMECALL R4 R0 K6 ['lshift']
CALL R4 2 1
L4: FASTCALL2 160 R0 R4 L5
NAMECALL R2 R0 K7 ['bxor']
CALL R2 2 1
L5: FASTCALL2K 162 R1 K5 L6 [13]
LOADK R7 K5 [13]
NAMECALL R5 R1 K6 ['lshift']
CALL R5 2 -1
L6: NAMECALL R3 R1 K7 ['bxor']
CALL R3 -1 -1
RETURN R2 -1
)"
    );
}

TEST_CASE("commented_out_noinline_still_inlines")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuAttributesEverywhere, true},
        {FFlag::LuwuNoinlineAttribute, true},
    };

    auto compileWith = [](const std::string& line)
    {
        const std::string source = line + R"(
local function double(x)
    return x * 2
end

local y = ...
return double(y)
)";
        return compileFunction(source.c_str(), 1, 2);
    };

    const std::string inlined = compileWith("-- a comment");
    CHECK(inlined.find("CALL") == std::string::npos);
    CHECK_EQ(compileWith("--@[noinline]"), inlined);
    CHECK_NE(compileWith("@noinline"), inlined);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `assert(x is integer)` proves `x` like the `type` test
TEST_CASE("IntegerPatternProvesBitMethods")
{
    ScopedFastFlag sff[] = {
        {FFlag::DebugLuwuIntegers, true},
        {FFlag::DebugLuwuMatchExpressions, true},
    };

    std::string bytecode = compileFunction(
        R"(
local function mix(x, y)
    assert(x is integer)
    if y is integer.u32 then
        return x:bxor(x:lshift(13u8)), y:bxor(y:lshift(13u8))
    end
    return x:bxor(x:lshift(13u8))
end
)",
        0,
        2
    );

    // every call gives exactly one value, so no call or return passes on an unknown number of them
    CHECK(bytecode.find(" -1") == std::string::npos);
    CHECK(bytecode.find("FASTCALL2 160") != std::string::npos);
}

TEST_CASE("NoinlineAttribute")
{
    ScopedFastFlag noInline{FFlag::LuwuNoinlineAttribute, true};

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
@noinline
local function foo()
    return 42
end

local x = foo()
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
MOVE R1 R0
CALL R1 0 1
RETURN R1 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
@noinline
local function foo(a, b, c)
    if a then
        return b
    else
        return c
    end
end

local x = foo(true, 5, math.random())
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
MOVE R1 R0
LOADB R2 1
LOADN R3 5
GETIMPORT R4 3 [math.random]
CALL R4 0 -1
CALL R1 -1 1
RETURN R1 1
)"
    );
}

TEST_CASE("NoinlineStaticFunctionExplainsItselfInRemarks")
{
    ScopedFastFlag noInline{FFlag::LuwuNoinlineAttribute, true};
    ScopedFastFlag classes{FFlag::LuwuClasses, true};

    std::string remarks = compileWithRemarks(R"(
class Size
    @noinline
    function double(n: number): number
        return n * 2
    end
end

return Size.double(2)
)");

    CHECK_MESSAGE(remarks.find("inlining failed: Size.double is marked @noinline") != std::string::npos, remarks);
}

TEST_CASE("NoinlineAttributeExplainsItselfInRemarks")
{
    ScopedFastFlag noInline{FFlag::LuwuNoinlineAttribute, true};
    ScopedFastFlag classes{FFlag::LuwuClasses, true};

    std::string remarks = compileWithRemarks(R"(
@noinline
local function foo()
    return 42
end

class Cat
    @noinline
    function meow(self)
        return 1
    end
end

local cat = Cat()
return foo(), cat:meow()
)");

    CHECK(remarks.find("inlining failed: foo is marked @noinline") != std::string::npos);
    CHECK(remarks.find("inlining failed: Cat:meow is marked @noinline") != std::string::npos);
}

TEST_CASE("NoinlineAttributeIsNotMarkedInlinable")
{
    ScopedFastFlag sff{FFlag::LuwuNoinlineAttribute, true};

    Luau::BytecodeBuilder bcb;
    Luau::CompileOptions options;
    options.optimizationLevel = 2;
    Luau::compileOrThrow(
        bcb,
        R"(
local function plain(x) return x end

@noinline
local function kept(x) return x end

-- reading `plain` keeps its body, which is stubbed once inlining compiles every call to it
return plain(1) + kept(2), plain
)",
        options
    );

    // A function's serialized header is maxstacksize, numparams, numupvalues and isvararg, then its
    // proto flags.
    constexpr size_t kProtoFlagsOffset = 4;

    std::string plain = bcb.getFunctionData(0);
    std::string kept = bcb.getFunctionData(1);
    REQUIRE(plain.size() > kProtoFlagsOffset);
    REQUIRE(kept.size() > kProtoFlagsOffset);

    CHECK((uint8_t(plain[kProtoFlagsOffset]) & LPF_INLINABLE) != 0);
    CHECK((uint8_t(kept[kProtoFlagsOffset]) & LPF_INLINABLE) == 0);
}

TEST_CASE("NoinlineAttributeInEveryInlinablePosition")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuNoinlineAttribute, true}, {FFlag::LuwuClasses, true}};

    // Each position rfcs/noinline-attribute.md allows, written once without the attribute to show the
    // call really inlines there, and once with it to show it no longer does. A class method goes through
    // its own inlining path (tryResolveMethodCall), so it is not covered by the local function case.
    struct InlinableForm
    {
        const char* name;
        const char* before;
        const char* after;
    };
    const InlinableForm forms[] = {
        {"const function", "", "const function callee(x)\n    return x * 2\nend\n"},
        {"function expression", "local callee = ", "function(x)\n    return x * 2\nend\n"},
    };

    // `use` is function 1: the callee compiles first, then `use`, then the main chunk.
    auto callSurvives = [](const std::string& source)
    {
        Luau::BytecodeBuilder bcb;
        bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);

        Luau::CompileOptions options;
        options.optimizationLevel = 2;
        Luau::compileOrThrow(bcb, source, options);

        return bcb.dumpFunction(1).find("CALL") != std::string::npos;
    };

    for (const InlinableForm& form : forms)
    {
        CAPTURE(form.name);

        const std::string use = "\nfunction use(n)\n    local r = callee(n)\n    return r\nend\n";
        CHECK_FALSE(callSurvives(std::string(form.before) + form.after + use));
        CHECK(callSurvives(std::string(form.before) + "@noinline " + form.after + use));
    }

    // The receiver is constructed right here, so `cat:meow()` resolves to Cat.meow and inlines.
    auto methodSource = [](const char* attribute)
    {
        return std::string("class Cat\n    public name: string\n\n    ") + attribute +
               "public function meow(self): string\n        return self.name\n    end\nend\n\n"
               "function use(n: string)\n    local cat = Cat(n)\n    local r = cat:meow()\n    return r\nend\n";
    };

    CAPTURE("class method");
    CHECK_FALSE(callSurvives(methodSource("")));
    CHECK(callSurvives(methodSource("@noinline ")));
}

TEST_CASE("FoldConstTableProps")
{
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = { hello = "world" }
return t.hello
    )",
                   0,
                   1
               ),
        R"(
DUPTABLE R0 2
LOADK R1 K1 ['world']
RETURN R1 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = { hello = "world" }
return t["hello"]
)",
                   0,
                   1
               ),
        R"(
DUPTABLE R0 2
LOADK R1 K1 ['world']
RETURN R1 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local color = {red = 1, green = 2, blue = 3}

return color.red, color["green"], color.blue
)",
                   0,
                   1
               ),
        R"(
DUPTABLE R0 6
LOADN R1 1
LOADN R2 2
LOADN R3 3
RETURN R1 3
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local color = {red = 1, green = 2, blue = 3}

return color.red + color.green + color.blue
)",
                   0,
                   1
               ),
        R"(
DUPTABLE R0 6
LOADN R1 6
RETURN R1 1
)"
    );

    // color is no longer constant after assignment
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local color = {red = 1}
color.blue = 3
return color.red
)",
                   0,
                   1
               ),
        R"(
DUPTABLE R0 2
LOADN R1 3
SETTABLEKS R1 R0 K3 ['blue']
GETTABLEKS R1 R0 K0 ['red']
RETURN R1 1
)"
    );

    // color is no longer constant after assignment (this could be optimized in future work)
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local color = {red = 1}
color["red"] = 3
return color.red
)",
                   0,
                   1
               ),
        R"(
DUPTABLE R0 2
LOADN R1 3
SETTABLEKS R1 R0 K0 ['red']
GETTABLEKS R1 R0 K0 ['red']
RETURN R1 1
)"
    );

    // color is no longer constant after assignment, even with nested lookup
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local color = {red = 1, blue = {}}
color["blue"]["red"] = 3
return color.red
)",
                   0,
                   1
               ),
        R"(
DUPTABLE R0 3
NEWTABLE R1 0 0
SETTABLEKS R1 R0 K2 ['blue']
GETTABLEKS R1 R0 K2 ['blue']
LOADN R2 3
SETTABLEKS R2 R1 K0 ['red']
GETTABLEKS R1 R0 K0 ['red']
RETURN R1 1
)"
    );

    // color is marked as non-constant, so we lose a constant folding opportunity
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local color = {red = 1}
color[color.red] = 3
return color.red
)",
                   0,
                   1
               ),
        R"(
DUPTABLE R0 2
GETTABLEKS R1 R0 K0 ['red']
LOADN R2 3
SETTABLE R2 R0 R1
GETTABLEKS R1 R0 K0 ['red']
RETURN R1 1
)"
    );

    // function calls might mutate arguments
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function id(x) return x end
local color = {red = 1}
id(color)
return color.red
)",
                   1,
                   1
               ),
        R"(
DUPCLOSURE R0 K0 ['id']
DUPTABLE R1 3
MOVE R2 R0
MOVE R3 R1
CALL R2 1 0
GETTABLEKS R2 R1 K1 ['red']
RETURN R2 1
)"
    );

    // function calls on props don't mutate the table itself
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function id(x) return x end
local color = {red = 1}
id(color.red)
return color.red
)",
                   1,
                   1
               ),
        R"(
DUPCLOSURE R0 K0 ['id']
DUPTABLE R1 3
MOVE R2 R0
LOADN R3 1
CALL R2 1 0
LOADN R2 1
RETURN R2 1
)"
    );

    // if nested table folding is supported, it's important to find individual key escapes
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function id(x) return x end
local t = { inner = { x = 1 } }
id(t.inner)
return t.inner.x
)",
                   1
               ),
        R"(
DUPCLOSURE R0 K0 ['id']
DUPTABLE R1 2
DUPTABLE R2 5
SETTABLEKS R2 R1 K1 ['inner']
MOVE R2 R0
GETTABLEKS R3 R1 K1 ['inner']
CALL R2 1 0
GETTABLEKS R2 R1 K1 ['inner']
GETTABLEKS R2 R2 K3 ['x']
RETURN R2 1
)"
    );

    // method call implicitly escapes a table through self argument
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local color = {red = 1}
color:test()
return color.red
)",
                   0,
                   1
               ),
        R"(
DUPTABLE R0 2
NAMECALL R1 R0 K3 ['test']
CALL R1 1 0
GETTABLEKS R1 R0 K0 ['red']
RETURN R1 1
)"
    );

    // table used as a key in another table that escapes allows mutation through iteration
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function id(x) return x end
local t = { x = 1 }
local u = { [t] = true }
id(u)
return t.x
)",
                   1
               ),
        R"(
DUPCLOSURE R0 K0 ['id']
DUPTABLE R1 3
NEWTABLE R2 1 0
LOADB R3 1
SETTABLE R3 R2 R1
MOVE R3 R0
MOVE R4 R2
CALL R3 1 0
GETTABLEKS R3 R1 K1 ['x']
RETURN R3 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function id(x) return x end
local t = { x = 1 }
u[t] = 100
id(u)
return t.x
)",
                   1
               ),
        R"(
DUPCLOSURE R0 K0 ['id']
DUPTABLE R1 3
GETIMPORT R2 5 [u]
LOADN R3 100
SETTABLE R3 R2 R1
MOVE R2 R0
GETIMPORT R3 5 [u]
CALL R2 1 0
GETTABLEKS R2 R1 K1 ['x']
RETURN R2 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function id(x) return x end
local t = { x = 1 }
u[t] += 100
id(u)
return t.x
)",
                   1
               ),
        R"(
DUPCLOSURE R0 K0 ['id']
DUPTABLE R1 3
GETIMPORT R2 5 [u]
GETTABLE R3 R2 R1
ADDK R3 R3 K6 [100]
SETTABLE R3 R2 R1
MOVE R2 R0
GETIMPORT R3 5 [u]
CALL R2 1 0
GETTABLEKS R2 R1 K1 ['x']
RETURN R2 1
)"
    );

    // empty key name is used
    CHECK_EQ(
        "\n" + compileFunction0(
                   R"(
local t = {[""] = 1}
return t[""]
)"
               ),
        R"(
NEWTABLE R0 1 0
LOADN R1 1
SETTABLEKS R1 R0 K0 ['']
GETTABLEKS R1 R0 K0 ['']
RETURN R1 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(
local t = {a = 1, ["a"] = 2}
return t.a
)"),
        R"(
NEWTABLE R0 2 0
LOADN R1 1
SETTABLEKS R1 R0 K0 ['a']
LOADN R1 2
SETTABLEKS R1 R0 K0 ['a']
GETTABLEKS R1 R0 K0 ['a']
RETURN R1 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(
local t = {["a"] = 5, ["a\0"] = 2}
return t.a - t["a\0"]
)"),
        R"(
NEWTABLE R0 2 0
LOADN R1 5
SETTABLEKS R1 R0 K0 ['a']
LOADN R1 2
SETTABLEKS R1 R0 K1 ['a\x00']
LOADN R1 3
RETURN R1 1
)"
    );
}

TEST_CASE("FoldConstTablePropsOrAnd")
{
    // handle 'or'
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local t = { a = 1, b = 2 }
return t.a or t.b
)"),
        R"(
DUPTABLE R0 4
LOADN R1 1
RETURN R1 1
)"
    );

    // handle 'and'
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local t = { a = 1, b = 2 }
return t.a and t.b
)"),
        R"(
DUPTABLE R0 4
LOADN R1 2
RETURN R1 1
)"
    );

    // or with falsy left
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local t = { a = false, b = 42 }
return t.a or t.b
)"),
        R"(
DUPTABLE R0 4
LOADN R1 42
RETURN R1 1
)"
    );

    // and with falsy left
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local t = { a = nil, b = 42 }
return t.a and t.b
)"),
        R"(
DUPTABLE R0 4
LOADNIL R1
RETURN R1 1
)"
    );

    // nested
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local t = { a = nil, b = false, c = 99 }
return t.a or t.b or t.c
)"),
        R"(
DUPTABLE R0 6
LOADN R1 99
RETURN R1 1
)"
    );
}

// We do not optimize these as tracking escapes through returns is challenging
TEST_CASE("FoldConstTablePropsReturnLocal")
{

    CHECK_EQ(
        "\n" + compileFunction0(R"(
local t = { a = 1, b = 2 }
print(t.a + t.b)
return t
)"),
        R"(
DUPTABLE R0 4
GETIMPORT R1 6 [print]
GETTABLEKS R3 R0 K0 ['a']
GETTABLEKS R4 R0 K2 ['b']
ADD R2 R3 R4
CALL R1 1 0
RETURN R0 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(
local function foo()
    local t = { a = 1, b = 2 }
    print(t.a + t.b)
    return t
end
return foo()
)"),
        R"(
DUPTABLE R0 4
GETIMPORT R1 6 [print]
GETTABLEKS R3 R0 K0 ['a']
GETTABLEKS R4 R0 K2 ['b']
ADD R2 R3 R4
CALL R1 1 0
RETURN R0 1
)"
    );
}

TEST_CASE("FoldConstTablePropsReturnUpvalue")
{
    // returning a table is an 'escape' if we also provide a separate way of observing the same table
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = { x = 1 }
local function get() return t.x end
return t, get
)",
                   0
               ),
        R"(
GETUPVAL R0 0
GETTABLEKS R0 R0 K0 ['x']
RETURN R0 1
)"
    );

    // same pattern inside a nested function scope
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function make()
    local t = { x = 1 }
    local function get() return t.x end
    return t, get
end
return make()
)",
                   0
               ),
        R"(
GETUPVAL R0 0
GETTABLEKS R0 R0 K0 ['x']
RETURN R0 1
)"
    );
}



// Luwu: exports are always const (`export x = 5`); upstream's `export local` is an error, so its reassignment case is gone
TEST_CASE("ExportBytecode")
{
    ScopedFastFlag sffs[] = {{FFlag::LuauExportValueSyntax, true}};

    // basic export: value is stored into the export table, then table is frozen and returned
    CHECK_EQ(
        "\n" + compileFunction0("export x = 5"),
        R"(
NEWTABLE R0 0 0
LOADN R1 5
SETTABLEKS R1 R0 K0 ['x']
GETIMPORT R1 3 [table.freeze]
MOVE R2 R0
CALL R1 1 1
RETURN R1 1
)"
    );

    // multiple exports are all stored into the same export table
    CHECK_EQ(
        "\n" + compileFunction0("export x = 5\nexport y = 10"),
        R"(
NEWTABLE R0 0 0
LOADN R1 5
SETTABLEKS R1 R0 K0 ['x']
LOADN R1 10
SETTABLEKS R1 R0 K1 ['y']
GETIMPORT R1 4 [table.freeze]
MOVE R2 R0
CALL R1 1 1
RETURN R1 1
)"
    );

    // past GETIMPORT's 10-bit constant indices, `table.freeze` is read with a global lookup
    std::string manyConstants = "local names = {";
    for (int i = 0; i < 1100; ++i)
        manyConstants += "'k" + std::to_string(i) + "', ";
    manyConstants += "}\nexport x = #names";

    std::string bytecode = compileFunction0(manyConstants.c_str());
    CHECK(bytecode.find("GETIMPORT") == std::string::npos);
    CHECK(bytecode.find("GETGLOBAL") != std::string::npos);
    CHECK(bytecode.find("['freeze']") != std::string::npos);
}

// Luwu Destructuring (rfcs/destructuring.md): the names a pattern binds go into the export table, its hidden local doesn't
TEST_CASE("ExportDestructuringStoresTheNamesItBinds")
{
    ScopedFastFlag sffs[] = {{FFlag::LuauExportValueSyntax, true}, {FFlag::LuwuDestructuring, true}};

    CHECK_EQ(
        "\n" + compileFunction0("export .{x, y} = ..."),
        R"(
GETVARARGS R0 1
NEWTABLE R1 0 0
GETTABLEKS R2 R0 K0 ['x']
SETTABLEKS R2 R1 K0 ['x']
GETTABLEKS R2 R0 K1 ['y']
SETTABLEKS R2 R1 K1 ['y']
GETIMPORT R2 4 [table.freeze]
MOVE R3 R1
CALL R2 1 1
RETURN R2 1
)"
    );
}

TEST_CASE("ExportSyntaxRegression")
{
    ScopedFastFlag sffs[] = {{FFlag::LuauExportValueSyntax, true}};

    // this used to ICE the compiler due to mishandling of export lookups, and StatIn expecting three allocated registers
    CHECK_NOTHROW(compileFunction0(R"(
        export function test()
            for _ in test, _ do
            end
        end

        export function test2()
            for _ in _,test2 do
            end
        end

        export test3 = function()
           for _ in _, test3 do
           end
        end
    )"));
}

// Luwu Export Values (rfcs/export-values.md): a module can export more values than a function has registers
TEST_CASE("ExportManyValues")
{
    // Final bindings make some of these lines errors
    ScopedFastFlag noFinalBindings{FFlag::DebugLuwuFinalBindings, false};
    ScopedFastFlag exportValues{FFlag::LuauExportValueSyntax, true};

    std::string source = "local hoisted\n";
    for (int i = 0; i < 300; ++i)
        source += "export v" + std::to_string(i) + " = { n = 1 }\n";
    source += "export a, b = v0, v299\nexport function hoisted() return a, b end\n";

    CHECK_NOTHROW(compileFunction0(source.c_str()));
}

/**
 * This was introduced as a regression test to ensure that the LBC_CONSTANT_*
 * values do not incidentally change.
 */
TEST_CASE("LBCConstantRegressionTest")
{
    CHECK_EQ(LBC_CONSTANT_NIL, 0);
    CHECK_EQ(LBC_CONSTANT_BOOLEAN, 1);
    CHECK_EQ(LBC_CONSTANT_NUMBER, 2);
    CHECK_EQ(LBC_CONSTANT_STRING, 3);
    CHECK_EQ(LBC_CONSTANT_IMPORT, 4);
    CHECK_EQ(LBC_CONSTANT_TABLE, 5);
    CHECK_EQ(LBC_CONSTANT_CLOSURE, 6);
    CHECK_EQ(LBC_CONSTANT_VECTOR, 7);
    CHECK_EQ(LBC_CONSTANT_TABLE_WITH_CONSTANTS, 8);
    CHECK_EQ(LBC_CONSTANT_INTEGER, 9);
    CHECK_EQ(LBC_CONSTANT_CLASS_SHAPE, 10);
    CHECK_EQ(LBC_CONSTANT_VECTORD, 11);
    CHECK_EQ(LBC_CONSTANT_INTEGER_HEAP, 12);
    CHECK_EQ(LBC_CONSTANT_TAG, 13);

    CHECK_EQ(LBC_CONSTANT__COUNT, 14);
}

TEST_CASE("ExportedClassesKeepDeclarationOrder")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuauExportValueSyntax, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuExportedClassIsNilWorkaround, false},
    };

    const std::vector<std::string> names = {"Ant", "Bee", "Cat", "Dog", "Eel", "Fox", "Gnu", "Hen"};

    std::string source;
    for (const std::string& name : names)
        source += "export class " + name + "\nend\n";

    // the constructor of each class is compiled before the module's own function
    const std::string bytecode = compileFunction(source.c_str(), uint32_t(names.size()));

    size_t previous = 0;
    for (const std::string& name : names)
    {
        const size_t position = bytecode.find("['" + name + "']");
        REQUIRE(position != std::string::npos);
        CHECK_MESSAGE(position > previous, bytecode);
        previous = position;
    }
}

TEST_CASE("ExportClass")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuauExportValueSyntax, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuExportedClassIsNilWorkaround, false},
    };

    CHECK_EQ(
        "\n" + compileFunction(R"(
export class Point
    x: number
    y: number
end
)", 1),
        R"(
LOADNIL R0
NEWTABLE R1 0 0
LOADKX R0 K4 [class Point (props: 2, methods: 0)]
DUPCLOSURE R2 K3 ['Point']
CAPTURE VAL R0
NEWCLASSMEMBER R0 CONSTRUCTOR R2
SETTABLEKS R0 R1 K0 ['Point']
GETIMPORT R2 7 [table.freeze]
MOVE R3 R1
CALL R2 1 1
RETURN R2 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
export class Point
    x: number
    y: number

    function getX(self)
        return self.x
    end

    function getY(self)
        return self.y
    end
end
)",
                   3
               ),
        R"(
LOADNIL R0
NEWTABLE R1 0 0
LOADKX R0 K8 [class Point (props: 2, methods: 2)]
DUPCLOSURE R2 K3 ['getX']
NEWCLASSMEMBER R0 R2 ['getX']
DUPCLOSURE R2 K5 ['getY']
NEWCLASSMEMBER R0 R2 ['getY']
DUPCLOSURE R2 K7 ['Point']
CAPTURE VAL R0
NEWCLASSMEMBER R0 CONSTRUCTOR R2
SETTABLEKS R0 R1 K0 ['Point']
GETIMPORT R2 11 [table.freeze]
MOVE R3 R1
CALL R2 1 1
RETURN R2 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
export class Point
    x: number
    y: number
end

local p = Point {x = 1, y = 2}
)",
                   1,
                   2
               ),
        R"(
LOADNIL R0
NEWTABLE R1 0 0
LOADKX R0 K4 [class Point (props: 2, methods: 0)]
DUPCLOSURE R2 K3 ['Point']
CAPTURE VAL R0
NEWCLASSMEMBER R0 CONSTRUCTOR R2
LOADN R4 1
LOADN R5 2
NEWOBJECT R3 R0 2 FIELDS
MOVE R2 R3
SETTABLEKS R0 R1 K0 ['Point']
GETIMPORT R3 7 [table.freeze]
MOVE R4 R1
CALL R3 1 1
RETURN R3 1
)"
    );
}

TEST_CASE("DefaultArguments")
{
    ScopedFastFlag sff{FFlag::LuwuDefaultArguments, true};

    // Assigning constants as default arguments
    CHECK_EQ(
        "\n" + compileFunction0(R"(
function foo(x = 5) return x end
)"),
        R"(
JUMPXEQKNIL R0 L0 NOT
LOADK R0 K0 [5]
L0: RETURN R0 1
)"
    );

    // Accessing upvalue locals
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local CONST = 10
function foo(x = CONST) return x end
)"),
        R"(
JUMPXEQKNIL R0 L0 NOT
GETUPVAL R0 0
L0: RETURN R0 1
)"
    );

    // More complicated statement that can't be folded
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local CONST1 = 10
local CONST2 = 20
function foo(x = math.max(CONST1, CONST2)) return x end
)"),
        R"(
JUMPXEQKNIL R0 L0 NOT
GETUPVAL R1 0
GETUPVAL R2 1
FASTCALL2 18 R1 R2 L0
GETIMPORT R0 2 [math.max]
CALL R0 2 1
L0: RETURN R0 1
)"
    );

    // Multiple default arguments
    CHECK_EQ(
        "\n" + compileFunction0(R"(
function foo(x = 5, y, z = 15) return x + y + z end
)"),
        R"(
JUMPXEQKNIL R0 L0 NOT
LOADK R0 K0 [5]
L0: JUMPXEQKNIL R2 L1 NOT
LOADK R2 K1 [15]
L1: ADD R4 R0 R1
ADD R3 R4 R2
RETURN R3 1
)"
    );
}

TEST_CASE("DeclaredClassesCompileToNothing")
{
    ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, true};
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    CHECK_EQ("\n" + compileFunction0Coverage(R"(
class type Path(raw: string)
    function join(self, other: string): Path
end
print(Path)
)", 2), "\n" + compileFunction0Coverage(R"(



print(Path)
)", 2));
}

TEST_CASE("LuwuSyntaxInALuauModuleDoesNotCompile")
{
    ScopedFastFlag luwuDefaultArguments{FFlag::LuwuDefaultArguments, true};

    Luau::CompileOptions options;
    options.language = int(Luau::Language::Luau);

    std::string bytecode = Luau::compile("local function f(x = 1) return x end", options);
    REQUIRE(!bytecode.empty());
    CHECK_EQ(bytecode[0], 0);
    CHECK_EQ(bytecode.substr(1), ":1: attempt to use a Luwu-only feature in a Luau module: default arguments");

    // the same source is fine as Luwu
    CHECK_NE(Luau::compile("local function f(x = 1) return x end")[0], 0);
}

TEST_CASE("DeclaredTraitsCompileToNothing")
{
    ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, true};
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag luwuTraits{FFlag::LuwuTraits, true};

    CHECK_EQ("\n" + compileFunction0Coverage(R"(
trait type Greeter needs Named
    expect name: string
    function greet(self): string
end
print(Greeter)
)", 2), "\n" + compileFunction0Coverage(R"(




print(Greeter)
)", 2));
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the compiler compiles a pattern itself: the value is
// read once, a tag is one JUMPXTYPE, a class one JUMPXISA (after which fields are constant offsets), and a literal one
// JUMPXEQK*
// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a name in a pattern compares like a literal when it holds
// a constant, tests instances with JUMPXISA when it's a class, and is tested by JUMPXMATCH otherwise
TEST_CASE("PatternNamesPickTheirTestByWhatTheyHold")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::DebugLuwuMatchExpressions, true},
    };

    const char* source = R"(
class Point(public x: number)
end
const LIMIT = 10
local kinds = { header = 4 }
local function f(v: unknown, other: unknown)
    if v is LIMIT then
        return 1
    elseif v is Point then
        return 2
    elseif v is not kinds.header | other then
        return 3
    end
    return 4
end
return f
)";

    CHECK_EQ("\n" + compileFunction(source, 0, 2), R"(
JUMPXEQKN R0 K0 L0 NOT [10]
LOADN R2 1
RETURN R2 1
L0: GETUPVAL R2 0
JUMPXISA R0 R2 L1 NOT
LOADN R2 2
RETURN R2 1
L1: JUMPXEQKN R0 K1 L2 [4]
JUMPXMATCH R0 R1 L2
LOADN R2 3
RETURN R2 1
L2: LOADN R2 4
RETURN R2 1
)");
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `none` is a primitive, so `x is none` checks the type and
// reads no global or local named `none`
TEST_CASE("NonePatternChecksTheType")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuMatchExpressions, true},
    };

    const char* source = R"(
local none = "walrus"
local function f(v: unknown): boolean
    return v is none
end
return f
)";

    const char* checksTheType = R"(
JUMPXTYPE R0 L0 ['none']
LOADB R1 0 +1
L0: LOADB R1 1
L1: RETURN R1 1
)";
    CHECK_EQ("\n" + compileFunction(source, 0, 2), checksTheType);

    // `None` is the same value
    CHECK_EQ("\n" + compileFunction("local function f(v: unknown): boolean return v is None end return f", 0, 2), checksTheType);
}

// A `match` on a parameter of a function inlined with a constant argument: the parameter has no register, so the
// constant is loaded to test it, not read as an upvalue
TEST_CASE("MatchOnAnInlinedConstantParameter")
{
    ScopedFastFlag match{FFlag::DebugLuwuMatchExpressions, true};

    const char* source = R"(
local function name_of(unit: string): string
    return match unit
        case is "PiB" then "pebibytes"
        else "other"
end
local function f()
    return name_of("KB")
end
return f
)";

    CHECK_EQ("\n" + compileFunction(source, 1, 2), R"(
LOADK R1 K0 ['KB']
JUMPXEQKS R1 K1 L0 NOT ['PiB']
LOADK R0 K2 ['pebibytes']
RETURN R0 1
L0: LOADK R0 K3 ['other']
RETURN R0 1
)");
}

// A constant no JUMPXEQK* can hold (a vector) is compared in a register
TEST_CASE("MatchOnAVectorConstant")
{
    ScopedFastFlag match{FFlag::DebugLuwuMatchExpressions, true};

    const char* source = R"(
local v = ...
const V = vector.create(1, 2, 3)
return match v
    case is V then "a"
    else "b"
)";

    CHECK_EQ("\n" + compileFunction(source, 0, 2), R"(
GETVARARGS R0 1
LOADK R2 K0 [1, 2, 3]
JUMPIFNOTEQ R0 R2 L0
LOADK R1 K1 ['a']
RETURN R1 1
L0: LOADK R1 K2 ['b']
RETURN R1 1
)");
}

// Table patterns read each key into a register without making a table or calling anything
TEST_CASE("MatchOnATablePattern")
{
    ScopedFastFlag match{FFlag::DebugLuwuMatchExpressions, true};
    ScopedFastFlag destructuring{FFlag::LuwuDestructuring, true};

    const char* source = R"(
local function f(v)
    return match v
        case { kind is "Join", pos.{ x, y is number } } then x + y
        else 0
end
return f
)";

    CHECK_EQ("\n" + compileFunction(source, 0, 2), R"(
JUMPXTYPE R0 L0 NOT ['table']
GETTABLEKS R2 R0 K0 ['kind']
JUMPXEQKS R2 K1 L0 NOT ['Join']
GETTABLEKS R3 R0 K2 ['pos']
JUMPXTYPE R3 L0 NOT ['table']
GETTABLEKS R4 R3 K3 ['x']
JUMPXEQKNIL R4 L0
GETTABLEKS R5 R3 K4 ['y']
JUMPXTYPE R5 L0 NOT ['number']
ADD R1 R4 R5
RETURN R1 1
L0: LOADN R1 0
RETURN R1 1
)");
}

TEST_CASE("OpenEndedBundlePatternLoadsAFarCountConstant")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::DebugLuwuBundles, true},
    };

    // past 32767 constants, the pattern's count is read with LOADKX rather than a LOADK with a wrapped index
    std::string source = "local sink = {}\n";
    for (int i = 0; i < 33000; i++)
        source += "sink[" + std::to_string(i) + ".5] = true\n";
    source += "local b = bundle.pack(1, 2)\nreturn b is .(_, _, _, ..)\n";

    std::string bytecode = compileFunction0(source.c_str());
    CHECK(bytecode.find(" K-") == std::string::npos);
}

TEST_CASE("PatternElementsPastTheLimitDontCompile")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::DebugLuwuBundles, true},
    };

    // GETPOSITIONAL names the position in one byte: element 300 would read element 44
    auto pattern = [](int elements)
    {
        std::string source = "local b = bundle.pack(1)\nreturn b is .(";
        for (int i = 1; i < elements; i++)
            source += "_, ";
        return source + "_ is string)\n";
    };

    compileFunction0(pattern(255).c_str());

    try
    {
        Luau::BytecodeBuilder bcb;
        Luau::compileOrThrow(bcb, pattern(300));
        CHECK(!"Expected CompileError");
    }
    catch (Luau::CompileError& e)
    {
        CHECK(std::string(e.what()).find("300") != std::string::npos);
    }
}

TEST_CASE("PatternsCompileToOneJumpPerAlternative")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::DebugLuwuMatchExpressions, true},
    };

    const char* source = R"(
class Point(public x: number, public y: number)
end
local function f(v: unknown)
    if v is string then
        return 1
    elseif v is Point then
        return v.x
    elseif v is 1 | "two" | nil then
        return 3
    elseif v is not number | boolean then
        return 4
    end
    return 5
end
local function g(v: unknown): boolean
    return v is userdata
end
local function h(v: unknown): boolean
    return v is integer | buffer
end
return f, g, h
)";

    CHECK_EQ("\n" + compileFunction(source, 0, 2), R"(
JUMPXTYPE R0 L0 NOT ['string']
LOADN R1 1
RETURN R1 1
L0: GETUPVAL R1 0
JUMPXISA R0 R1 L1 NOT
GETOBJECTMEMBER R1 R0 0
RETURN R1 1
L1: JUMPXEQKN R0 K1 L2 [1]
JUMPXEQKS R0 K2 L2 ['two']
JUMPXEQKNIL R0 L3 NOT
L2: LOADN R1 3
RETURN R1 1
L3: JUMPXTYPE R0 L4 ['number']
JUMPXTYPE R0 L4 ['boolean']
LOADN R1 4
RETURN R1 1
L4: LOADN R1 5
RETURN R1 1
)");

    // one alternative ends like a comparison, which native code fuses into a single compare
    CHECK_EQ("\n" + compileFunction(source, 1, 2), R"(
JUMPXTYPE R0 L0 ['userdata']
LOADB R1 0 +1
L0: LOADB R1 1
L1: RETURN R1 1
)");

    // several don't, since other jumps reach the loads
    CHECK_EQ("\n" + compileFunction(source, 2, 2), R"(
JUMPXTYPE R0 L0 ['integer']
JUMPXTYPE R0 L0 ['buffer']
LOADB R1 0
RETURN R1 1
L0: LOADB R1 1
RETURN R1 1
)");
}

// Luwu bundles: destructuring a bundle the code builds creates no object; its bindings are the argument registers
TEST_CASE("CollectionsBundleDestructuringCreatesNoObject")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::DebugLuwuBundles, true},
    };

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function f(a, b)
    const .(first, second) = bundle.pack(a + 1, b)
    return first + second
end
)",
                   0,
                   2
               ),
        R"(
ADDK R2 R0 K0 [1]
MOVE R3 R1
ADD R4 R2 R3
RETURN R4 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function g(x)
    const .{ 1 as first, 2 as second } = do
        if x then
            give bundle.pack(x, 1)
        end
        give bundle.pack(2, 3)
    return first + second
end
)",
                   0,
                   2
               ),
        R"(
JUMPIFNOT R0 L0
MOVE R1 R0
LOADN R2 1
JUMP L1
L0: LOADN R1 2
LOADN R2 3
L1: ADD R3 R1 R2
RETURN R3 1
)"
    );

    // a `give` whose last value calls a builtin with one result builds no bundle at O1 either
    std::string parsed = compileFunction(
        R"(
local function p(line)
    const .(name, age) = do
        const parts = string.split(line, ",")
        give .(parts[1], tonumber(parts[2]))
    return name, age
end
)",
        0,
        1
    );
    CHECK(parsed.find("bundle") == std::string::npos);
    CHECK(parsed.find("tonumber") != std::string::npos);

    // `.(a, b)` builds the same pair, and a positional pattern reads it the same way
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function h(x)
    const .(name, age) = do
        local got = "user" .. x
        give .(got, x * 2)
    return name, age
end
)",
                   0,
                   2
               ),
        R"(
LOADK R4 K0 ['user']
MOVE R5 R0
CONCAT R3 R4 R5
MOVE R1 R3
MULK R2 R0 K1 [2]
RETURN R1 2
)"
    );

    // a module that assigns `bundle` keeps the call
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
bundle = nil
local function f(a, b)
    const .(first) = bundle.pack(a, b)
    return first
end
)",
                   0,
                   2
               ),
        R"(
GETGLOBAL R2 K0 ['bundle']
GETTABLEKS R2 R2 K1 ['pack']
MOVE R3 R0
MOVE R4 R1
CALLFB R2 2 1 [0]
GETPOSITIONAL R3 R2 0 [1]
RETURN R3 1
)"
    );
}

// Luwu try expressions: the expression runs in a protected range of fresh registers and ends wrapped in an `ok`. The
// range's handler, which only the VM jumps to, wraps the caught error in an `err`.
TEST_CASE("TryExpressionCompilesToAProtectedRange")
{
    ScopedFastFlag sff{FFlag::DebugLuwuTryExpressions, true};

    CHECK_EQ("\n" + compileFunction0(R"(
local a = 1
local r = try f(a)
return r
)"),
        R"(
try: pc 1 to 4, handler pc 7, R1, needs Err, failures only
GETIMPORT R1 1 [f]
LOADN R2 1
CALL R1 1 1
WRAPRESULT R1 OK
JUMP L0
WRAPRESULT R1 ERR
L0: MOVE R0 R1
RETURN R0 1
)");

    // nested ranges are listed innermost first, which is the order the VM searches them in
    std::string nested = compileFunction(
        R"(
local function g() end
local r = try g(try g())
return r
)",
        1
    );
    int innerStart = 0, innerEnd = 0, outerStart = 0, outerEnd = 0;
    size_t inner = nested.find("try: pc");
    REQUIRE(inner != std::string::npos);
    size_t outer = nested.find("try: pc", inner + 1);
    REQUIRE(outer != std::string::npos);
    REQUIRE_EQ(sscanf(nested.c_str() + inner, "try: pc %d to %d", &innerStart, &innerEnd), 2);
    REQUIRE_EQ(sscanf(nested.c_str() + outer, "try: pc %d to %d", &outerStart, &outerEnd), 2);
    CHECK(outerStart < innerStart);
    CHECK(innerEnd < outerEnd);
}

// Luwu try expressions: a local only ever read through its fields keeps the result in registers, with a flag for which
// variant it is, so a `try` that doesn't raise allocates nothing. The other variant's field builds the object to raise.
TEST_CASE("TryResultReadThroughFieldsStaysInRegisters")
{
    ScopedFastFlag sff{FFlag::DebugLuwuTryExpressions, true};

    CHECK_EQ("\n" + compileFunction0(R"(
local r = try f()
return r.value + 1
)"),
        R"(
try: pc 1 to 3, handler pc 5, R0, needs Err, failures only
GETIMPORT R0 1 [f]
CALL R0 0 1
LOADB R2 1 +1
LOADB R2 0
L0: MOVE R4 R0
JUMPIF R2 L1
MOVE R5 R0
MOVE R6 R1
WRAPRESULT R5 ERR
GETTABLEKS R4 R5 K3 ['value']
L1: ADDK R3 R4 K2 [1]
RETURN R3 1
)");

    // where the error was raised is read from the `Err` in the second register
    std::string traceback = compileFunction0(R"(
local r = try f()
return r.traceback
)");
    CHECK(traceback.find("needs Err") != std::string::npos);
    CHECK(traceback.find("GETTABLEKS R3 R1 K") != std::string::npos);

    // `ok` and `err` are one instruction each, and never need the object
    std::string methods = compileFunction0(R"(
local r = try f()
return r:ok(), r:err()
)");
    CHECK(methods.find(" R0 OK\n") != std::string::npos);
    CHECK(methods.find(" R0 ERR\n") != std::string::npos);
    CHECK(methods.find("WRAPRESULT") == std::string::npos);

    // every way of reading the error makes the `Err` that holds the traceback of the first raise
    CHECK(methods.find("needs Err") != std::string::npos);
    CHECK(compileFunction0("local r = try f() return r.error").find("needs Err") != std::string::npos);
    CHECK(compileFunction0("local r = try f() return r:expect()").find("needs Err") != std::string::npos);
    CHECK(compileFunction0("local r = try f() return r:ok()").find("needs Err") == std::string::npos);

    // passing the result anywhere needs the object
    std::string escaping = compileFunction0(R"(
local r = try f()
print(r)
return r.value
)");
    CHECK(escaping.find(" OK\n") != std::string::npos);
}

// `r is Ok(v)` on a try result kept in registers: the test reads the flag and the first element is the value or error
// register, through aliases of `Ok` and `Err` too. An `Err`'s later elements check the flag like its fields.
TEST_CASE("TryResultPatternsStayInRegisters")
{
    ScopedFastFlag sff[]{
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::LuwuClasses, true},
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDestructuring, true},
    };

    CHECK_EQ("\n" + compileFunction(R"(
local Success = Ok
local Failure = Err
local r = try f()
if r is Success(v) then
    return v
elseif r is Failure(e, module) then
    return e, module
end
return nil
)", 0, 2),
        R"(
try: pc 5 to 7, handler pc 9, R2, needs Err, failures only
GETIMPORT R0 1 [Ok]
GETIMPORT R1 3 [Err]
GETIMPORT R2 5 [f]
CALL R2 0 1
LOADB R4 1 +1
LOADB R4 0
L0: JUMPIFNOT R4 L1
MOVE R5 R2
RETURN R5 1
L1: JUMPIF R4 L3
MOVE R5 R2
JUMPIF R4 L2
GETPOSITIONAL R6 R3 1 [2]
RETURN R5 2
L2: MOVE R7 R2
WRAPRESULT R7 OK
GETPOSITIONAL R6 R7 1 [2]
RETURN R5 2
L3: LOADNIL R5
RETURN R5 1
)");
}

// `is Ok(v)` in an `if const` chain, and a `match` on a local result, read the result's registers too
TEST_CASE("TryResultPatternsInChainsAndMatchesStayInRegisters")
{
    ScopedFastFlag sff[]{
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::LuwuClasses, true},
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuIfLocal, true},
        {FFlag::LuwuDestructuring, true},
    };

    CHECK_EQ("\n" + compileFunction(R"(
if const r = try f() when r is Ok(v) then
    return v
end
return nil
)", 0, 2),
        R"(
try: pc 1 to 3, handler pc 5, R0, failures only
GETIMPORT R0 1 [f]
CALL R0 0 1
LOADB R2 1 +1
LOADB R2 0
L0: JUMPIFNOT R2 L1
MOVE R3 R0
RETURN R3 1
L1: LOADNIL R0
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction(R"(
const r = try f()
return match r
    case is Ok(v) then v
    case is Err(e) then e
    else nil
)", 0, 2),
        R"(
try: pc 1 to 3, handler pc 5, R0, failures only
GETIMPORT R0 1 [f]
CALL R0 0 1
LOADB R2 1 +1
LOADB R2 0
L0: JUMPIFNOT R2 L1
MOVE R4 R0
MOVE R3 R4
RETURN R3 1
L1: JUMPIF R2 L2
MOVE R4 R0
MOVE R3 R4
RETURN R3 1
L2: LOADNIL R3
RETURN R3 1
)");

    // parentheses around the `try` don't change that
    for (const char* source :
         {"return match (try f()) case is Ok(v) then v case is Err(e) then e else nil",
          "const r = (try f()) return match r case is Ok(v) then v case is Err(e) then e else nil"})
    {
        CAPTURE(source);
        CHECK(compileFunction(source, 0, 2).find("WRAPRESULT") == std::string::npos);
    }

    // a `case` arm that binds the subject needs the object
    std::string named = compileFunction("const r = try f() return match r case is Ok(v) then v case other then other", 0, 2);
    CHECK(named.find("WRAPRESULT") != std::string::npos);
}

// `class.isinstance(r, Ok)`, which `r is Ok(value)` desugars to, is answered by the result's flag at O2, the level that
// assumes builtins. The class may be `Ok` or `Err` or an alias of either through any chain of locals.
TEST_CASE("TryResultVariantTestsStayInRegisters")
{
    ScopedFastFlag sff[]{{FFlag::DebugLuwuTryExpressions, true}, {FFlag::LuwuClasses, true}};

    CHECK_EQ("\n" + compileFunction(R"(
local Success = Ok
local Failure = Err
local r = try f()
if class.isinstance(r, Success) then
    return 1
elseif not class.isinstance(r, Failure) then
    return 2
end
return class.isinstance(r, Err)
)", 0, 2),
        R"(
try: pc 5 to 7, handler pc 9, R2, failures only
GETIMPORT R0 1 [Ok]
GETIMPORT R1 3 [Err]
GETIMPORT R2 5 [f]
CALL R2 0 1
LOADB R4 1 +1
LOADB R4 0
L0: JUMPIFNOT R4 L1
LOADN R5 1
RETURN R5 1
L1: JUMPIFNOT R4 L2
LOADN R5 2
RETURN R5 1
L2: NOT R5 R4
RETURN R5 1
)");

    // O1 doesn't assume builtins, and an `Ok` of the module's own isn't the class, so both test the object
    const char* objects[] = {
        "local r = try f() return class.isinstance(r, Ok)",
        "local Ok = g() local r = try f() if class.isinstance(r, Ok) then return 1 end",
    };
    for (int i = 0; i < 2; ++i)
    {
        std::string bytecode = compileFunction(objects[i], 0, i == 0 ? 1 : 2);
        CHECK(bytecode.find(" OK\n") != std::string::npos);
        CHECK((bytecode.find("FASTCALL2") != std::string::npos || bytecode.find("JUMPXISA") != std::string::npos));
    }

    // the assert fusion reads its operands twice, which a result kept in registers doesn't have
    std::string asserted = compileFunction("local r = try f() assert(class.isinstance(r, Ok)) return r.value", 0, 2);
    CHECK(asserted.find("WRAPRESULT R0 OK") == std::string::npos);
    CHECK(asserted.find("JUMPXISA") == std::string::npos);
}


// Luwu Nested Declarations (rfcs/nested-declarations.md): an enum without trait fields adds nothing to the construction of a
// variant
TEST_CASE("EnumVariantConstructionHasNoTraitLoop")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag luwuTraits{FFlag::LuwuTraits, true};
    ScopedFastFlag luwuNestedDeclarations{FFlag::DebugLuwuNestedDeclarations, true};

    BytecodeBuilder bcb;
    bcb.setDumpFlags(BytecodeBuilder::Dump_Code);
    compileOrThrow(bcb, R"(
enum Shape
    class Circle(radius: number) end
end
return Shape.Circle(1)
)");

    std::string all = bcb.dumpEverything();
    INFO(all);
    CHECK(all.find("Circle") != std::string::npos);
    CHECK(all.find("INITTRAITS") == std::string::npos);
}

TEST_CASE("DeclaredEnumsCompileToNothing")
{
    ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, true};
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag luwuTraits{FFlag::LuwuTraits, true};
    ScopedFastFlag luwuNestedDeclarations{FFlag::DebugLuwuNestedDeclarations, true};

    CHECK_EQ("\n" + compileFunction0Coverage(R"(
declare enum Shape
    class Circle(radius: number) end
end
print(Shape.Circle)
)", 2), "\n" + compileFunction0Coverage(R"(



print(Shape.Circle)
)", 2));
}

TEST_CASE("ConstantFoldVectorCompare")
{
    CHECK_EQ("\n" + compileFunction("local a, b = vector.create(1, 2, 3), vector.create(1, 2, 4); return a == a, a ~= b", 0, 2), R"(
LOADB R0 1
LOADB R1 1
RETURN R0 2
)");

    CHECK_EQ("\n" + compileFunction("local a, b = vector.create(1, 2, 3, 4), vector.create(1, 2, 4, 8); return a == a, a ~= b", 0, 2), R"(
LOADB R0 1
LOADB R1 1
RETURN R0 2
)");

    // vectors that only differ in W can't be compared at compile time as W is not visible with LUA_VECTOR_SIZE == 3
    CHECK_EQ("\n" + compileFunction("local a, b = vector.create(1, 2, 3), vector.create(1, 2, 3, 9); return a == b, a ~= b", 0, 2), R"(
LOADK R1 K0 [1, 2, 3]
LOADK R2 K1 [1, 2, 3, 9]
JUMPIFEQ R1 R2 L0
LOADB R0 0 +1
L0: LOADB R0 1
L1: LOADK R2 K0 [1, 2, 3]
LOADK R3 K1 [1, 2, 3, 9]
JUMPIFNOTEQ R2 R3 L2
LOADB R1 0 +1
L2: LOADB R1 1
L3: RETURN R0 2
)");
}

TEST_CASE("negation_types_do_not_change_the_code")
{
    ScopedFastFlag sff{FFlag::DebugLuwuNegationTypes, true};

    auto compiled = [](const char* source)
    {
        Luau::BytecodeBuilder bcb;
        bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
        Luau::CompileOptions options;
        options.typeInfoLevel = 1;
        Luau::ParseOptions parseOptions;
        parseOptions.language = Luau::Language::Luwu;
        Luau::compileOrThrow(bcb, source, options, parseOptions);
        return bcb.dumpEverything();
    };

    CHECK_EQ(
        compiled("local function f(a: ~string, b: number): ~nil local c: ~(string | nil) = a return c :: ~nil end return f"),
        compiled("local function f(a: any, b: number): any local c: any = a return c :: any end return f")
    );
}

// A result bound by `if const` is kept in registers like `local r = try e`: the binding always passes, and the test in
// the chain reads the flag the range writes.
TEST_CASE("TryResultBoundInAWhenChainStaysInRegisters")
{
    ScopedFastFlag sff[]{{FFlag::DebugLuwuTryExpressions, true}, {FFlag::LuwuClasses, true}, {FFlag::LuwuIfLocal, true}};

    CHECK_EQ("\n" + compileFunction(R"(
if const r = try f() when class.isinstance(r, Ok) then
    return r.value
end
return r2
)", 0, 2),
        R"(
try: pc 1 to 3, handler pc 5, R0, needs Err, failures only
GETIMPORT R0 1 [f]
CALL R0 0 1
LOADB R2 1 +1
LOADB R2 0
L0: JUMPIFNOT R2 L2
MOVE R3 R0
JUMPIF R2 L1
MOVE R4 R0
MOVE R5 R1
WRAPRESULT R4 ERR
GETTABLEKS R3 R4 K2 ['value']
L1: RETURN R3 1
L2: GETIMPORT R0 4 [r2]
RETURN R0 1
)");
}

TEST_SUITE_END();

// Compiler B (classes review) begin

TEST_SUITE_BEGIN("Compiler");

// The type info of function `id` (arguments, upvalues, locals), with local ranges dropped so the expectation
// doesn't depend on the code around them.
static std::string compileTypesWithoutRanges(const char* source, uint32_t id, int optimizationLevel)
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Types);

    Luau::CompileOptions options;
    options.optimizationLevel = optimizationLevel;
    options.typeInfoLevel = 1;

    Luau::compileOrThrow(bcb, source, options);

    std::string dump = bcb.dumpFunction(id);
    std::string result;
    for (std::string_view line : Luau::split(dump, '\n'))
    {
        // type info lines look like `R0: object [argument]`, `U0: class` or `R1: object from 3 to 25`
        bool isTypeInfo = line.size() > 1 && (line[0] == 'R' || line[0] == 'U') && isdigit(line[1]) && line.find(": ") != std::string_view::npos;
        if (!isTypeInfo)
            continue;

        result += "\n";
        result += line.substr(0, line.find(" from "));
    }

    return result + "\n";
}

TEST_CASE("ClassTypeHintsSeeClassesDeclaredLater")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag genericNominals{FFlag::LuwuGenericNominals, true};

    // Classes hoist, so code above a class's declaration can name it. The type hints checked here:
    // - A `Cat` annotation above the declaration (`before`) is `object`. It must not get the host-userdata
    //   guess an unknown type name gets, because that guess becomes an entry guard every real argument fails.
    // - A construction (`Cat()`) is `object`.
    // - A static call declared to return a class (`Cat.new()`) is `object` only when annotations are trusted.
    // - It stays `any` when the declared return type is optional (`Cat.maybe()`), or when it is a generic that
    //   happens to be spelled like the class: the class's own generic (`Box.get()`) or the method's (`Cat.pick()`).
    const char* source = R"(
local function before(c: Cat) return c.x end
local function f()
    local a = Cat()
    local b = Cat.new()
    local c = Cat.maybe()
    local d = Box.get()
    local e = Cat.pick(a)
    return a, b, c, d, e
end
class Cat
    public x = 0
    public function new(): Cat return Cat() end
    public function maybe(): Cat? return nil end
    public function pick<Cat>(v: Cat): Cat return v end
end
class Box<Cat>
    public function get(): Cat return nil :: any end
end
local function after(c: Cat) return c.x end
)";

    ScopedFastFlag allowTrust{FFlag::DebugLuwuCompilerTrustsTypeAnnotations, true};

    for (bool trusted : {false, true})
    {
        std::string file = trusted ? "--!trust" + std::string(source) : std::string(source);

        for (int optimizationLevel = 1; optimizationLevel <= 2; ++optimizationLevel)
        {
            CHECK_EQ(compileTypesWithoutRanges(file.c_str(), 0, optimizationLevel), R"(
R0: object [argument]
)");

            CHECK_EQ(
                compileTypesWithoutRanges(file.c_str(), 1, optimizationLevel),
                std::string(R"(
U0: class
U1: class
R0: object
R1: )") + (trusted ? "object" : "any") +
                    R"(
R2: any
R3: any
R4: any
)"
            );

            CHECK_EQ(compileTypesWithoutRanges(file.c_str(), 6, optimizationLevel), R"(
R0: object [argument]
)");
        }
    }
}

TEST_CASE("ClassConstructionHintSkipsWrittenLocals")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // Codegen guards a local's declared type with a VM exit, so a construction's `object` hint on a local that is
    // later written would exit on every call once the write runs. Only `kept` is never written.
    const char* source = R"(
class Cat
    public x = 0
end
local function f(t)
    local kept = Cat()
    local reassigned = Cat()
    reassigned = t
    local fromClosure = Cat()
    local function set() fromClosure = t end
    return kept.x, reassigned.x, fromClosure.x, set
end
)";

    for (int optimizationLevel = 1; optimizationLevel <= 2; ++optimizationLevel)
    {
        // R1 `kept`, R2 `reassigned`, R3 `fromClosure`, R4 `set`
        CHECK_EQ(compileTypesWithoutRanges(source, 1, optimizationLevel), R"(
U0: class
R1: object
R2: any
R3: any
R4: any
)");

        // `set` captures `fromClosure` and `t`
        CHECK_EQ(compileTypesWithoutRanges(source, 0, optimizationLevel), R"(
U0: any
U1: any
)");
    }
}

TEST_CASE("ClassTypeTagsNeedClasses")
{
    // `class` and `object` only name the class type tags while classes are on; otherwise they are ordinary type
    // names, guessed to be host userdata as upstream does
    const char* source = R"(
local function f(x: object, y: class) return x end
)";

    {
        ScopedFastFlag luwuClasses{FFlag::LuwuClasses, false};

        CHECK_EQ(compileTypesWithoutRanges(source, 0, 1), R"(
R0: userdata [argument]
R1: userdata [argument]
)");
    }

    {
        ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

        CHECK_EQ(compileTypesWithoutRanges(source, 0, 1), R"(
R0: object [argument]
R1: class [argument]
)");
    }
}

TEST_CASE("DeclareStatementsCompileToNothing")
{
    ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, true};

    // Coverage level 2 would give each statement its own COVERAGE instruction
    CHECK_EQ("\n" + compileFunction0Coverage(R"(
declare x: number
do
    declare function f(n: number): string
end
print(f(x))
)", 2), "\n" + compileFunction0Coverage(R"(




print(f(x))
)", 2));
}

TEST_CASE("InlinedMethodRemarkSaysHowTheReceiverWasKnown")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag trustAnnotations{FFlag::DebugLuwuCompilerTrustsTypeAnnotations, true};

    // A proven receiver and a trusted one both inline; the remark says which it was, since only a trusted one makes a
    // wrong annotation a runtime error
    std::string remarks = compileWithRemarks(R"(--!trust
class Vec(public x: number)
    public function get(self): number
        return self.x
    end
end

function viaConstruction(n: number): number
    local v = Vec(n)
    local r = v:get()
    return r
end

function viaAnnotation(v: Vec): number
    local r = v:get()
    return r
end
)");

    // The remark lines in order: the call in viaConstruction, then the one in viaAnnotation
    std::vector<std::string> inlined;
    for (std::string_view line : Luau::split(remarks, '\n'))
        if (line.find("-- remark: inlining succeeded: Vec:get") != std::string_view::npos)
            inlined.emplace_back(line);

    REQUIRE_EQ(inlined.size(), 2);
    CHECK(inlined[0].substr(inlined[0].size() - 9) == ", proven)");
    CHECK(inlined[1].substr(inlined[1].size() - 10) == ", trusted)");
}

// Compiler B (classes review) end

// Luwu collections: a small table literal in a loop header is never built. The body runs once per item, skipping the
// items that are nil at run time, and those known to be nil aren't compiled at all.
TEST_CASE("LoopOverSmallTableLiteralBuildsNoTable")
{
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function f(x, y)
    local t = {}
    for i, v in { x, nil, y } do
        t[i] = v
    end
    return t
end
)",
                   0,
                   1
               ),
        R"(
NEWTABLE R2 0 0
MOVE R3 R0
LOADNIL R4
MOVE R5 R1
JUMPXEQKNIL R3 L0
LOADN R6 1
SETTABLE R3 R2 R6
L0: JUMPXEQKNIL R5 L1
LOADN R6 3
SETTABLE R5 R2 R6
L1: RETURN R2 1
)"
    );

    // five items, keys or a trailing call build the table and loop over it
    const char* const kept[] = {
        "local function f(t) for _, v in { 1, 2, 3, 4, 5 } do t[v] = v end end",
        "local function f(t) for _, v in { a = 1 } do t[v] = v end end",
        "local function f(t, g) for _, v in { 1, g() } do t[v] = v end end",
    };
    for (const char* source : kept)
    {
        INFO(source);
        std::string bytecode = compileFunction(source, 0, 1);
        CHECK(bytecode.find("FORGLOOP") != std::string::npos);
    }
}

// Luwu bundles: calling `bundle.pack` or `bundle.unpack` directly or through a local compiles to a fastcall. Any chain
// of locals that are never written resolves, which is what destructuring them out of `bundle` desugars to.
TEST_CASE("BundleFunctionsCompileToFastcalls")
{
    ScopedFastFlag bundles{FFlag::DebugLuwuBundles, true};

    const char* fastcalls[] = {
        "local function f(x) local v = bundle.pack(x, x) return v end",
        "local pack = bundle.pack local function f(x) local v = pack(x, x, x, x) return v end",
        "local c = bundle local p = c.pack local function f(x) local v = p(x, x) return v end",
        "local c = bundle local function f(x) local v = c.pack(x, x) return v end",
        "local c = bundle local c2 = c local function f(x) local v = c2.pack(x, x, x) return v end",
        "local function f(x) local v = bundle.pack(x, x, x, x, x) return v end",
        "local function f(...) local v = bundle.pack(...) return v end",
        "local function f(b) return bundle.unpack(b) end",
    };
    for (const char* source : fastcalls)
    {
        INFO(source);
        CHECK(compileFunction(source, 0, 1).find("FASTCALL") != std::string::npos);
    }

    const char* calls[] = {
        "local bundle = {} local function f(x) local v = bundle.pack(x, x) return v end",
        "local function f(x) local v = string.pick(x, x) return v end",
        "local function f(x) local v = bundle.Other(x) return v end",
        "local c = bundle c = {} local function f(x) local v = c.pack(x, x) return v end",
        "local p = bundle.pack p = print local function f(x) local v = p(x, x) return v end",
    };
    for (const char* source : calls)
    {
        INFO(source);
        CHECK(compileFunction(source, 0, 1).find("FASTCALL") == std::string::npos);
    }

    ScopedFastFlag off{FFlag::DebugLuwuBundles, false};
    CHECK(compileFunction(fastcalls[0], 0, 1).find("FASTCALL") == std::string::npos);
}

// Luwu collections: an OrderedMap built from `.(key, value)` bundles, as arguments or as a list, builds neither: it's
// an empty map and a `set` call per entry. Anything else is an ordinary call.
TEST_CASE("OrderedMapFromBundlesBuildsNoBundle")
{
    ScopedFastFlag collections{FFlag::DebugLuwuBuiltinClasses, true};
    ScopedFastFlag bundles{FFlag::DebugLuwuBundles, true};

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function f(a, b)
    local m = collections.OrderedMap({ bundle.pack("x", a), bundle.pack(b, 2) })
    return m
end
)",
                   0,
                   1
               ),
        R"(
GETIMPORT R3 2 [collections.OrderedMap]
CALL R3 0 1
LOADK R6 K4 ['x']
MOVE R7 R0
NAMECALL R4 R3 K3 ['set']
CALL R4 3 0
MOVE R6 R1
LOADN R7 2
NAMECALL R4 R3 K3 ['set']
CALL R4 3 0
MOVE R2 R3
RETURN R2 1
)"
    );

    const char* lowered[] = {
        "local function f(a) local m = collections.OrderedMap(bundle.pack(1, a), bundle.pack(2, a)) return m end",
        "local function f(a) local m = collections.OrderedMap({ bundle.pack(1, a) }) return m end",
    };
    for (const char* source : lowered)
    {
        INFO(source);
        std::string bytecode = compileFunction(source, 0, 1);
        CHECK(bytecode.find("NAMECALL") != std::string::npos);
        CHECK(bytecode.find("FASTCALL") == std::string::npos);
    }

    const char* calls[] = {
        "local function f(a) local m = collections.OrderedMap(bundle.pack(1, a), a) return m end",
        "local function f(a) local m = collections.OrderedMap({ bundle.pack(1, a), k = bundle.pack(2, a) }) return m end",
        "local function f(a) local m = collections.OrderedMap(bundle.pack(1, a, a)) return m end",
        "local function f(a) local m = collections.OrderedMap({ bundle.pack(1, a) }, bundle.pack(2, a)) return m end",
        "local collections = {} local function f(a) local m = collections.OrderedMap(bundle.pack(1, a)) return m end",
    };
    for (const char* source : calls)
    {
        INFO(source);
        CHECK(compileFunction(source, 0, 1).find("NAMECALL") == std::string::npos);
    }
}

// Luwu collections: a call to a `Vec` or `VecDeque` method name with the method's argument count tries the method's
// builtin first, naming the receiver's register, and keeps the method call as the fallback
TEST_CASE("CollectionMethodsCompileToReceiverFastcalls")
{
    ScopedFastFlag collections{FFlag::DebugLuwuBuiltinClasses, true};

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function f(v, i, x)
    v:set(i, x)
    return v:at(i), v:get(1), v:pop()
end
)",
                   0,
                   1
               ),
        Luau::format(
            R"(
FASTCALL3 %d R0 R1 R2 L0
MOVE R5 R1
MOVE R6 R2
NAMECALL R3 R0 K0 ['set']
CALL R3 3 0
L0: FASTCALL2 %d R0 R1 L1
MOVE R5 R1
NAMECALL R3 R0 K1 ['at']
CALL R3 2 1
L1: FASTCALL2K %d R0 K2 L2 [1]
LOADK R6 K2 [1]
NAMECALL R4 R0 K3 ['get']
CALL R4 2 1
L2: FASTCALL1 %d R0 L3
NAMECALL R5 R0 K4 ['pop']
CALL R5 1 -1
L3: RETURN R3 -1
)",
            LBF_COLLECTION_SET,
            LBF_COLLECTION_AT,
            LBF_COLLECTION_GET,
            LBF_VEC_POP
        )
    );

    const char* calls[] = {
        "local function f(v, a, b) v:push(a, b) end",
        "local function f(v) v:at() end",
        "local function f(v, ...) v:push(...) end",
        "local function f(v, x) v:insert(1, x) end",
        "local function f(v, x) v.push(v, x) end",
    };
    for (const char* source : calls)
    {
        INFO(source);
        CHECK(compileFunction(source, 0, 1).find("FASTCALL") == std::string::npos);
    }

    ScopedFastFlag off{FFlag::DebugLuwuBuiltinClasses, false};
    CHECK(compileFunction("local function f(v, x) v:push(x) end", 0, 1).find("FASTCALL") == std::string::npos);
}

// Luwu bundles: `for i, v in bundle.pack(a, b)` constructs no bundle. The position is only loaded when the body
// reads it.
TEST_CASE("LoopOverBundleConstructionBuildsNoBundle")
{
    ScopedFastFlag bundles{FFlag::DebugLuwuBundles, true};

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function f(t, a, b)
    for i, v in bundle.pack(a, b) do
        t[i] = v
    end
    for _, v in bundle.pack(a, b, a) do
        t[v] = true
    end
end
)",
                   0,
                   1
               ),
        R"(
MOVE R3 R1
MOVE R4 R2
LOADN R5 1
SETTABLE R3 R0 R5
LOADN R5 2
SETTABLE R4 R0 R5
MOVE R3 R1
MOVE R4 R2
MOVE R5 R1
LOADB R6 1
SETTABLE R6 R0 R3
LOADB R6 1
SETTABLE R6 R0 R4
LOADB R6 1
SETTABLE R6 R0 R5
RETURN R0 0
)"
    );
}

// Luwu bundles: a construction whose last argument calls a builtin with one result, such as `tonumber(a)`, has a known size
TEST_CASE("BundleEndingInBuiltinCallBuildsNoBundle")
{
    ScopedFastFlag bundles{FFlag::DebugLuwuBundles, true};

    auto buildsBundle = [](const char* lastValue, const char* before, int optimizationLevel)
    {
        std::string source = std::string(before) + "\nlocal function f(t, a, g, ...) for _, v in bundle.pack(a, " + lastValue +
                             ") do t[v] = true end end";
        return compileFunction(source.c_str(), 0, optimizationLevel).find("FORGLOOP") != std::string::npos;
    };

    for (int level : {1, 2})
    {
        CAPTURE(level);
        CHECK(!buildsBundle("tonumber(a)", "", level));
        CHECK(!buildsBundle("math.max(a, 1)", "", level));
        CHECK(!buildsBundle("tonumber(...)", "", level));

        // calls to a parameter, `string.byte`, and `select` can return any number of values
        CHECK(buildsBundle("g(a)", "", level));
        CHECK(buildsBundle("string.byte(a, 1, 2)", "", level));
        CHECK(buildsBundle("select(a, ...)", "", level));

        // the module replaces the builtin
        CHECK(buildsBundle("tonumber(a)", "tonumber = nil", level));
    }

    CHECK(buildsBundle("tonumber(a)", "", 0));

    // code can replace `tonumber` in the environment of a module only while LuwuNoFenv is off
    ScopedFastFlag fenv{FFlag::LuwuNoFenv, false};
    CHECK(buildsBundle("tonumber(a)", "setfenv(1, {})", 1));
    CHECK(buildsBundle("tonumber(a)", "getfenv().tonumber = nil", 1));
}

// Luwu bundles: a loop over `bundle.pack` with a fixed count unfolds like one over a named bundle, up to four elements;
// a larger bundle is built and iterated
TEST_CASE("LoopOverBundlePackUnfoldsUpToFourElements")
{
    ScopedFastFlag bundles{FFlag::DebugLuwuBundles, true};

    std::string small = compileFunction("local function f(t, a, b) for _, v in bundle.pack(a, b) do t[v] = true end end", 0, 1);
    CHECK(small.find("FASTCALL") == std::string::npos);
    CHECK(small.find("FORGLOOP") == std::string::npos);

    std::string large = compileFunction("local function f(t, a) for _, v in bundle.pack(a, a, a, a, a) do t[v] = true end end", 0, 1);
    CHECK(large.find("FORGLOOP") != std::string::npos);

    std::string spread = compileFunction("local function f(t, ...) for _, v in bundle.pack(...) do t[v] = true end end", 0, 1);
    CHECK(spread.find("FORGLOOP") != std::string::npos);
}

TEST_CASE("ProperTailCallsInlined")
{
    ScopedFastFlag flags[] = {
        {FFlag::LuwuNoFenv, true},
        {FFlag::DebugLuwuProperTailCalls, true},
    };

    // a callee known to return one value is inlined, like it is without tail calls
    CHECK_EQ(
        "\n" + compileFunction(R"(
local function double(x) return x * 2 end
local function tail(a) return double(a) end
)", 1, 2),
        R"(
MULK R1 R0 K0 [2]
RETURN R1 1
)"
    );

    // a builtin with one result returns exactly one
    CHECK_EQ(
        "\n" + compileFunction("local function tail(a) return math.abs(a) end", 0, 2),
        R"(
FASTCALL1 2 R0 L0
MOVE R2 R0
GETIMPORT R1 2 [math.abs]
CALL R1 1 1
L0: RETURN R1 1
)"
    );

    // a callee that returns one value but can't be inlined is still a tail call
    std::string refused = compileFunction(R"(
local function pick(...) return (...) end
local function tail(a) return pick(a) end
)", 1, 2);
    CHECK(refused.find("TAILCALL") != std::string::npos);

    // a callee that ends in an unknown tail call isn't inlined
    std::string forwards = compileFunction(R"(
local function forward(f) return f() end
local function tail(f) return forward(f) end
)", 1, 2);
    CHECK(forwards.find("TAILCALL") != std::string::npos);

    // a recursive call is still a tail call
    std::string recursive = compileFunction("local function loop(n) if n == 0 then return 0 end return loop(n - 1) end", 0, 2);
    CHECK(recursive.find("TAILCALL") != std::string::npos);
}

TEST_CASE("ProperTailCallsBytecode")
{
    // Both flags must be true to emit LOP_TAILCALL
    {
        ScopedFastFlag sff1{FFlag::LuwuNoFenv, false};
        ScopedFastFlag sff2{FFlag::DebugLuwuProperTailCalls, true};

        CHECK_EQ(
            "\n" + compileFunction0("return f(x)"),
            R"(
GETIMPORT R0 1 [f]
GETIMPORT R1 3 [x]
CALL R0 1 -1
RETURN R0 -1
)"
        );
    }

    {
        ScopedFastFlag sff1{FFlag::LuwuNoFenv, true};
        ScopedFastFlag sff2{FFlag::DebugLuwuProperTailCalls, false};

        CHECK_EQ(
            "\n" + compileFunction0("return f(x)"),
            R"(
GETIMPORT R0 1 [f]
GETIMPORT R1 3 [x]
CALL R0 1 -1
RETURN R0 -1
)"
        );
    }

    {
        ScopedFastFlag sff1{FFlag::LuwuNoFenv, true};
        ScopedFastFlag sff2{FFlag::DebugLuwuProperTailCalls, true};

        CHECK_EQ(
            "\n" + compileFunction0("return f(x)"),
            R"(
GETIMPORT R0 1 [f]
GETIMPORT R1 3 [x]
TAILCALL R0 1
RETURN R0 -1
)"
        );

        // Method call
        CHECK_EQ(
            "\n" + compileFunction0("return obj:method(x, y)"),
            R"(
GETIMPORT R0 1 [obj]
GETIMPORT R2 3 [x]
GETIMPORT R3 5 [y]
NAMECALL R0 R0 K6 ['method']
TAILCALL R0 3
RETURN R0 -1
)"
        );

        // Fastcall
        CHECK_EQ(
            "\n" + compileFunction0("return math.abs(x)"),
            R"(
GETIMPORT R1 1 [x]
FASTCALL1 2 R1 L0
GETIMPORT R0 4 [math.abs]
TAILCALL R0 1
L0: RETURN R0 -1
)"
        );

        // Upvalues must be closed before TAILCALL
        const char* upvalueSource = R"(
local x = 1
local function f()
    x = x + 1
end
return g(f)
)";
        CHECK_EQ(
            "\n" + compileFunction(upvalueSource, 1),
            R"(
LOADN R0 1
NEWCLOSURE R1 P0
CAPTURE REF R0
GETIMPORT R2 1 [g]
MOVE R3 R1
CLOSEUPVALS R0
TAILCALL R2 1
RETURN R2 -1
)"
        );

        // Disqualifications: parenthesized call
        CHECK_EQ(
            "\n" + compileFunction0("return (f(x))"),
            R"(
GETIMPORT R0 1 [f]
GETIMPORT R1 3 [x]
CALL R0 1 1
RETURN R0 1
)"
        );

        // Disqualifications: binary expression
        CHECK_EQ(
            "\n" + compileFunction0("return f(x) + 1"),
            R"(
GETIMPORT R1 2 [f]
GETIMPORT R2 4 [x]
CALL R1 1 1
ADDK R0 R1 K0 [1]
RETURN R0 1
)"
        );

        // Disqualifications: multiple expressions in return list
        CHECK_EQ(
            "\n" + compileFunction0("return 1, f(x)"),
            R"(
LOADN R0 1
GETIMPORT R1 1 [f]
GETIMPORT R2 3 [x]
CALL R1 1 -1
RETURN R0 -1
)"
        );

        // Multret argument inside tail call
        CHECK_EQ(
            "\n" + compileFunction0("return f(g())"),
            R"(
GETIMPORT R0 1 [f]
GETIMPORT R1 3 [g]
CALL R1 0 -1
TAILCALL R0 -1
RETURN R0 -1
)"
        );
    }
}


// Luwu: how many CALL instructions (CALL or CALLFB) a function's dump has
static int countCalls(const std::string& dump)
{
    int calls = 0;
    for (size_t at = dump.find("CALL"); at != std::string::npos; at = dump.find("CALL", at + 1))
    {
        bool startsLine = at == 0 || dump[at - 1] == '\n';
        if (startsLine)
            calls++;
    }
    return calls;
}

// Luwu: a function's body as an inline target the cost model refuses (cost 31 against a threshold of 25)
#define LUWU_EXPENSIVE_BODY \
    "    for i = 1, #t do\n" \
    "        t[i] = t[i] * 2 + 1\n" \
    "    end\n" \
    "    t.a = t.a + 1\n" \
    "    t.b = t.b + 2\n" \
    "    t.c = t.c + 3\n" \
    "    t.d = t.d + 4\n" \
    "    t.e = t.e + 5\n" \
    "    return t\n"

// Luwu: at O2 a function with one call site inlines whatever the cost model says, unless that call is compiled more
// than once, runs once anyway, or the function opts out
// Luwu: the compile error for a call to an `@[inline]` function that isn't inlined, or "" when it compiles
static std::string encouragedInlineError(const char* source, int optimizationLevel = 2)
{
    try
    {
        Luau::BytecodeBuilder bcb;
        Luau::CompileOptions options;
        options.optimizationLevel = optimizationLevel;
        Luau::compileOrThrow(bcb, source, options);
        return "";
    }
    catch (Luau::CompileError& e)
    {
        return format("%d: %s", e.getLocation().begin.line + 1, e.what());
    }
}

// Luwu: does `error` refuse to inline `name` at the call on `line` (1-based), saying something about `fact`?
static bool refusedInlineAt(const std::string& error, int line, const char* name, const char* fact)
{
    std::string start = format("%d: '%s'", line, name);
    return error.rfind(start, 0) == 0 && error.find(fact) != std::string::npos;
}

// six calls, past the few-call-sites boost
#define LUWU_SIX_CALLS(name) \
    "local function main(t)\n" \
    "    " name "(t)\n    " name "(t)\n    " name "(t)\n    " name "(t)\n    " name "(t)\n    " name "(t)\n" \
    "end\n"

// Luwu: `@[inline(reason)]` weighs a function by a third of its size at its call sites instead of the cost model, which
// inlines calls the model alone refuses
TEST_CASE("EncouragedInlineWeighsAThirdOfTheSize")
{
    ScopedFastFlag encourageInline{FFlag::DebugLuwuEncourageInline, true};

    const char* plain = "local function big(t)\n" LUWU_EXPENSIVE_BODY "end\n" LUWU_SIX_CALLS("big");
    CHECK_EQ(countCalls(compileFunction(plain, 1, 2)), 6);

    const char* encouraged = "@[inline(\"main's hot path\")]\n"
                             "local function big(t)\n" LUWU_EXPENSIVE_BODY "end\n" LUWU_SIX_CALLS("big");
    CHECK_EQ(countCalls(compileFunction(encouraged, 1, 2)), 0);
}

// Luwu Classes (rfcs/classes): a call of a static function or a method on a proven receiver that always returns one
// value keeps one value where all its values would be passed on, like a local function's, so it can be inlined there
TEST_CASE("ClassFunctionsReturningOneValueInlineInMultretPositions")
{
    ScopedFastFlag classes{FFlag::LuwuClasses, true};

    std::string remarks = compileWithRemarks(R"(
class Size
    function of(n: number): number
        return n * 2
    end

    function grow(self, n: number)
        print(Size.of(n))
        return Size.of(n)
    end

    function twice(self, n: number)
        return self:grow(n)
    end
end

return Size.of(1)
)");

    CHECK_MESSAGE(remarks.find("can't convert fixed returns to multret") == std::string::npos, remarks);
    CHECK_MESSAGE(remarks.find("inlining succeeded: Size.of") != std::string::npos, remarks);
}

// Luwu: an `@[inline]` call that passes on all its values says where it is and how to keep one
TEST_CASE("EncouragedInlineMultretErrorSaysHowToKeepOneValue")
{
    ScopedFastFlag encourageInline{FFlag::DebugLuwuEncourageInline, true};

    std::string source = "local function many() return 1, 2 end\n"
                         "@[inline(\"a tiny helper\")]\n"
                         "local function first(a)\n"
                         "    return a, many()\n"
                         "end\n"
                         "local function main(a)\n"
                         "    print(first(a))\n"
                         "    local t = { first(a) }\n"
                         "    return first(a)\n"
                         "end\n"
                         "return main\n";

    std::string error = encouragedInlineError(source.c_str());
    CHECK_MESSAGE(refusedInlineAt(error, 7, "first", "another argument"), error);

    source.replace(source.find("    print(first(a))\n"), strlen("    print(first(a))\n"), "    print((first(a)))\n");
    error = encouragedInlineError(source.c_str());
    CHECK_MESSAGE(refusedInlineAt(error, 8, "first", "table"), error);

    source.replace(source.find("    local t = { first(a) }\n"), strlen("    local t = { first(a) }\n"), "    local t = { (first(a)) }\n");
    error = encouragedInlineError(source.c_str());
    CHECK_MESSAGE(refusedInlineAt(error, 9, "first", "parentheses"), error);
}

// Luwu: a call `@[inline]` decided says so in its remark, and whether the cost model would have inlined it anyway
TEST_CASE("EncouragedInlineSaysSoInRemarks")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuEncourageInline, true},
        {FFlag::LuwuClasses, true},
    };

    std::string remarks = compileWithRemarks("@[inline(\"main's hot path\")]\n"
                                             "local function big(t)\n" LUWU_EXPENSIVE_BODY "end\n" LUWU_SIX_CALLS("big"));
    CHECK_MESSAGE(remarks.find("inlining forced by @inline: big (without it, cost") != std::string::npos, remarks);

    remarks = compileWithRemarks(R"(
class Size
    @[inline("a tiny helper")]
    function double(n: number): number
        return n * 2
    end
end

local function main(n)
    return Size.double(n) + Size.double(n + 1)
end
return main
)");
    CHECK_MESSAGE(remarks.find("inlining forced by @inline: Size.double (it would have inlined without it)") != std::string::npos, remarks);
    CHECK_MESSAGE(remarks.find("inlining succeeded: Size.double (cost") != std::string::npos, remarks);
}

// Luwu: a call to an `@[inline]` function that still isn't inlined is a compile error at the call, saying why. Where the
// compiler doesn't inline at all (below O2), nothing is reported.
TEST_CASE("EncouragedInlineRefusedIsAnErrorAtTheCall")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuEncourageInline, true},
        {FFlag::LuwuClasses, true},
    };

    // a big function at many call sites: each copy past the first weighs two thirds, but twelve copies are too many
    {
        std::string body;
        for (int i = 0; i < 40; i++)
            body += format("    t.f%d = t.f%d + %d\n", i, i, i);

        auto withCalls = [&](int calls)
        {
            std::string source = "@[inline(\"a hot helper\")]\nlocal function big(t)\n" + body + "end\nlocal function main(t)\n";
            for (int i = 0; i < calls; i++)
                source += "    big(t)\n";
            return source + "end\nreturn main\n";
        };

        std::string error = encouragedInlineError(withCalls(12).c_str());
        CHECK_MESSAGE(refusedInlineAt(error, 45, "big", "12 call sites"), error);
        CHECK_EQ(encouragedInlineError(withCalls(3).c_str()), "");
    }

    // past the instructions inlining may add to one function
    {
        ScopedFastInt budget{FInt::LuwuCompileInlineBudget, 3};
        const char* tooBig = "@[inline(\"main's hot path\")]\n"
                             "local function big(t)\n" LUWU_EXPENSIVE_BODY "end\n"
                             "local function main(t)\n"
                             "    big(t)\n"
                             "    big(t)\n"
                             "end\n"
                             "return main\n";
        std::string error = encouragedInlineError(tooBig);
        CHECK_MESSAGE(refusedInlineAt(error, 14, "big", "budget"), error);
        CHECK_EQ(encouragedInlineError(tooBig, 1), "");
    }

    const char* variadic = "@[inline(\"a tiny helper\")]\n"
                           "local function first(...)\n"
                           "    return (...)\n"
                           "end\n"
                           "local function main(a)\n"
                           "    return first(a)\n"
                           "end\n"
                           "return main\n";
    std::string error = encouragedInlineError(variadic);
    CHECK_MESSAGE(refusedInlineAt(error, 6, "first", "variadic"), error);

    // a public method whose body calls a private one would leak the class's private access into the caller
    const char* leaksPrivate = "class Counter\n"
                               "    public count: number\n"
                               "    private function secret(self)\n"
                               "        return self.count\n"
                               "    end\n"
                               "    @[inline(\"reads are hot\")]\n"
                               "    public function value(self)\n"
                               "        return self:secret()\n"
                               "    end\n"
                               "end\n"
                               "local function main()\n"
                               "    local c = Counter { count = 1 }\n"
                               "    return c:value()\n"
                               "end\n"
                               "return main\n";
    error = encouragedInlineError(leaksPrivate);
    CHECK_MESSAGE(refusedInlineAt(error, 13, "Counter:value", "private"), error);
}

// Luwu Classes (rfcs/classes): a class's static functions inline at `Cls.f(...)` calls, with the same private-access
// rules as methods: a private static, or a body that needs the class's private access at runtime (a private
// constructor), inlines only inside the class
TEST_CASE("ClassStaticFunctionsInline")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::DebugLuwuEncourageInline, true},
    };

    const char* source = R"(
class Size private (
    private const bytes: number
)
    public function twice(n: number): number
        return n * 2
    end
    private function half(n: number): number
        return n / 2
    end
    public function of(n: number): Size
        return Size(Size.half(n))
    end
end
local function main(n)
    return Size.twice(n), Size.of(n)
end
return main
)";
    std::string main = compileFunction(source, 3, 2);
    // twice inlines, `of` stays a call because it constructs through the private constructor
    CHECK_EQ(countCalls(main), 1);
    // inside the class, `of` inlines the private `half`
    CHECK_EQ(countCalls(compileFunction(source, 2, 2)), 0);

    const char* encouragedPrivate = R"(
class Size private (
    private const bytes: number
)
    @[inline("cheap")]
    public function of(n: number): Size
        return Size(n)
    end
end
local function main(n)
    return Size.of(n)
end
return main
)";
    std::string error = encouragedInlineError(encouragedPrivate);
    CHECK_MESSAGE(refusedInlineAt(error, 11, "Size.of", "private"), error);
}

TEST_CASE("InlineOnlyCallSiteRegardlessOfCost")
{
    // the only call site: inlined
    const char* once = "local function big(t)\n" LUWU_EXPENSIVE_BODY "end\n"
                       "local function main(t)\n"
                       "    big(t)\n"
                       "end\n";
    CHECK_EQ(countCalls(compileFunction(once, 1, 2)), 0);

    // two call sites: the cost model decides, and refuses
    const char* twice = "local function big(t)\n" LUWU_EXPENSIVE_BODY "end\n"
                        "local function main(t)\n"
                        "    big(t)\n"
                        "    big(t)\n"
                        "end\n";
    CHECK_EQ(countCalls(compileFunction(twice, 1, 2)), 2);

    // one call site, but the function is also returned: inlining would copy its body instead of moving it
    const char* returned = "local function big(t)\n" LUWU_EXPENSIVE_BODY "end\n"
                           "local function main(t)\n"
                           "    big(t)\n"
                           "end\n"
                           "return big, main\n";
    CHECK_EQ(countCalls(compileFunction(returned, 1, 2)), 1);

    // one call site an unrolled loop compiles twice
    const char* unrolled = "local function big(t)\n" LUWU_EXPENSIVE_BODY "end\n"
                           "local function main(t)\n"
                           "    for _ = 1, 2 do\n"
                           "        big(t)\n"
                           "    end\n"
                           "end\n";
    CHECK_EQ(countCalls(compileFunction(unrolled, 1, 2)), 2);

    // one call site inside a cheap function that is itself inlined at two call sites
    const char* nested = "local function big(t)\n" LUWU_EXPENSIVE_BODY "end\n"
                         "local function mid(t)\n"
                         "    big(t)\n"
                         "end\n"
                         "local function main(t)\n"
                         "    mid(t)\n"
                         "    mid(t)\n"
                         "end\n";
    CHECK_EQ(countCalls(compileFunction(nested, 2, 2)), 2);

    // top-level code runs once outside a loop, and every time inside one
    const char* topLevel = "local function big(t)\n" LUWU_EXPENSIVE_BODY "end\n"
                           "local t = {}\n"
                           "big(t)\n";
    CHECK_EQ(countCalls(compileFunction(topLevel, 1, 2)), 1);
    const char* topLevelLoop = "local function big(t)\n" LUWU_EXPENSIVE_BODY "end\n"
                               "local t = {}\n"
                               "for _ = 1, #t do\n"
                               "    big(t)\n"
                               "end\n";
    CHECK_EQ(countCalls(compileFunction(topLevelLoop, 1, 2)), 0);

    // O1 never inlines
    CHECK_EQ(countCalls(compileFunction(once, 1, 1)), 1);

    // a `@native` function called from code that isn't would run its body interpreted
    const char* native = "@native\n"
                         "local function big(t)\n" LUWU_EXPENSIVE_BODY "end\n"
                         "local function main(t)\n"
                         "    big(t)\n"
                         "end\n";
    CHECK_EQ(countCalls(compileFunction(native, 1, 2)), 1);

    ScopedFastFlag noInline{FFlag::LuwuNoinlineAttribute, true};
    const char* optedOut = "@noinline\n"
                           "local function big(t)\n" LUWU_EXPENSIVE_BODY "end\n"
                           "local function main(t)\n"
                           "    big(t)\n"
                           "end\n";
    CHECK_EQ(countCalls(compileFunction(optedOut, 1, 2)), 1);
}

// Luwu: inlining adds at most LuwuCompileInlineBudget instructions to a function, whatever the cost model allows
TEST_CASE("InlineBudgetBoundsWhatInliningAdds")
{
    const char* source = "local function add(a, b)\n"
                         "    return a + b\n"
                         "end\n"
                         "local function main(x)\n"
                         "    return add(x, 1) + add(x, 2) + add(x, 3) + add(x, 4)\n"
                         "end\n";

    // unbounded, every call inlines
    CHECK_EQ(countCalls(compileFunction(source, 1, 2)), 0);

    // `add` is 2 instructions with its RETURN, checked against what's spent, and each inline emits 1: a budget of 3
    // fits two
    ScopedFastInt budget{FInt::LuwuCompileInlineBudget, 3};
    CHECK_EQ(countCalls(compileFunction(source, 1, 2)), 2);
}

// Luwu: a function inlined wherever it's called keeps no body of its own, since nothing calls its closure
TEST_CASE("InlinedFunctionWithoutCallsKeepsNoBody")
{
    const char* inlined = R"(
local function add(a, b)
    return a + b
end
local function main(x)
    return add(x, 1)
end
)";
    CHECK_EQ("\n" + compileFunction(inlined, 0, 2), R"(
RETURN R0 0
)");

    // main is never called and never inlined, so it keeps its body; so does every function at O1
    CHECK_EQ("\n" + compileFunction(inlined, 1, 2), R"(
ADDK R1 R0 K0 [1]
RETURN R1 1
)");
    CHECK_EQ("\n" + compileFunction(inlined, 0, 1), R"(
ADD R2 R0 R1
RETURN R2 1
)");

    // a closure that's read can be called
    const char* escapes = R"(
local function add(a, b)
    return a + b
end
local function main(x)
    return add(x, 1), add
end
)";
    CHECK_EQ("\n" + compileFunction(escapes, 0, 2), R"(
ADD R2 R0 R1
RETURN R2 1
)");

    // a local function in an inlined body: its closure in `outer` is never made, and its closure in main is never read
    const char* nested = R"(
local function outer(x)
    local function inner(y)
        return y * 2
    end
    return inner(x) + 1
end
local function main(x)
    return outer(x)
end
)";
    CHECK_EQ("\n" + compileFunction(nested, 0, 2), R"(
RETURN R0 0
)");
    CHECK_EQ("\n" + compileFunction(nested, 1, 2), R"(
RETURN R0 0
)");
}

// Luwu: LuwuCompileInlineCallCost is what a call counts as against the body's cost
TEST_CASE("InlineCallCostWeighsAgainstTheBody")
{
    const char* source = "local function big(t)\n" LUWU_EXPENSIVE_BODY "end\n"
                         "local function main(t)\n"
                         "    big(t)\n"
                         "    big(t)\n"
                         "end\n";

    CHECK_EQ(countCalls(compileFunction(source, 1, 2)), 2);

    ScopedFastInt callCost{FInt::LuwuCompileInlineCallCost, 32};
    CHECK_EQ(countCalls(compileFunction(source, 1, 2)), 0);
}

// Luwu: a loop-free function with fewer call sites than LuwuCompileInlineFewCallSites gets a higher threshold; one
// with a loop doesn't, since its own work dwarfs the call
TEST_CASE("InlineFewCallSitesRaiseTheThresholdOfLoopFreeFunctions")
{
    const char* loopFree = "local function big(t)\n"
                           "    t.a = t.a + t.b\n"
                           "    t.b = t.b + t.c\n"
                           "    t.c = t.c + t.d\n"
                           "    t.d = t.d + t.e\n"
                           "    t.e = t.e + t.f\n"
                           "    t.f = t.f + t.g\n"
                           "    t.g = t.g + t.h\n"
                           "    t.h = t.h + t.i\n"
                           "    t.i = t.i + t.j\n"
                           "    t.j = t.j + t.a\n"
                           "    return t\n"
                           "end\n"
                           "local function main(t)\n"
                           "    big(t)\n"
                           "    big(t)\n"
                           "end\n";
    const char* withLoop = "local function big(t)\n" LUWU_EXPENSIVE_BODY "end\n"
                           "local function main(t)\n"
                           "    big(t)\n"
                           "    big(t)\n"
                           "end\n";

    {
        ScopedFastInt off{FInt::LuwuCompileInlineFewCallSites, 1};
        CHECK_EQ(countCalls(compileFunction(loopFree, 1, 2)), 2);
        CHECK_EQ(countCalls(compileFunction(withLoop, 1, 2)), 2);
    }

    ScopedFastInt fewCallSites{FInt::LuwuCompileInlineFewCallSites, 6};
    CHECK_EQ(countCalls(compileFunction(loopFree, 1, 2)), 0);
    CHECK_EQ(countCalls(compileFunction(withLoop, 1, 2)), 2);
}

// Luwu: a call in a body inlined at several sites gets no few-call-sites boost, since each copy of the body adds a copy
// of the callee. Counting the one call in the source let nested inlines multiply a module's bytecode several times.
TEST_CASE("InlineFewCallSitesCountCopiesOfAnInlinedBody")
{
    const char* source = "local function big(t)\n"
                         "    t.a = t.a + t.b\n"
                         "    t.b = t.b + t.c\n"
                         "    t.c = t.c + t.d\n"
                         "    t.d = t.d + t.e\n"
                         "    t.e = t.e + t.f\n"
                         "    t.f = t.f + t.g\n"
                         "    t.g = t.g + t.h\n"
                         "    t.h = t.h + t.i\n"
                         "    t.i = t.i + t.j\n"
                         "    t.j = t.j + t.a\n"
                         "    return t\n"
                         "end\n"
                         "local function paint(t)\n"
                         "    return big(t)\n"
                         "end\n"
                         "local function main(t)\n"
                         "    paint(t)\n"
                         "    paint(t)\n"
                         "end\n";

    ScopedFastInt fewCallSites{FInt::LuwuCompileInlineFewCallSites, 6};
    CHECK_EQ(countCalls(compileFunction(source, 2, 2)), 2);
}

// Luwu: a class field's default that calls a local function stays in `__init` and isn't copied into every construction.
// Initializers move to the construction sites only when they name no local but the constructor's parameters.
TEST_CASE("InlineOnlyCallSiteSkipsClassFieldDefaults")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    const char* source = "local function big(t)\n" LUWU_EXPENSIVE_BODY "end\n"
                         "class Box(public n: number)\n"
                         "    public items = big({})\n"
                         "end\n"
                         "local a = Box(1)\n"
                         "local b = Box(2)\n";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
    Luau::CompileOptions options;
    options.optimizationLevel = 2;
    Luau::ParseOptions parseOptions;
    parseOptions.language = Luau::Language::Luwu;
    Luau::compileOrThrow(bcb, source, options, parseOptions);

    // both constructions call `__init`
    std::string main = bcb.dumpFunction(bcb.getFunctionCount() - 1);
    CHECK_EQ(countCalls(main), 2);
}

// Luwu: CompileBudget's callback, set through luwu_CompileOptions::budget
static int stopAfter2000Units(void* context, unsigned long long work)
{
    ++*static_cast<int*>(context);
    return work >= 2000;
}

TEST_CASE("CompileBudgetStopsParsing")
{
    std::string source;
    for (int i = 0; i < 1000; ++i)
        source += "local x = 1 + 2\n";

    int calls = 0;
    luwu_CompileOptions options;
    luwu_init_compile_options(&options);
    options.budget = stopAfter2000Units;
    options.budgetContext = &calls;

    size_t size = 0;
    char* bytecode = luwu_compile(source.data(), source.size(), &options, &size);
    std::string result(bytecode, size);
    free(bytecode);

    CHECK_EQ(result[0], 0);
    CHECK_NE(result.find("Parsing was stopped by the embedder"), std::string::npos);
    CHECK_EQ(calls, 3);
}

TEST_CASE("CompileBudgetStopsCompiling")
{
    std::string source;
    for (int i = 0; i < 3000; ++i)
        source += "print(1)\n";

    Luau::Allocator allocator;
    Luau::AstNameTable names(allocator);
    Luau::ParseResult parsed = Luau::Parser::parse(source.data(), source.size(), names, allocator);
    REQUIRE(parsed.errors.empty());

    int calls = 0;
    Luau::CompileBudget budget;
    budget.callback = stopAfter2000Units;
    budget.context = &calls;
    Luau::CompileOptions options;
    options.budget = &budget;

    Luau::BytecodeBuilder bcb;
    CHECK_THROWS_WITH_AS(Luau::compileOrThrow(bcb, parsed, names, options), "Compiling was stopped by the embedder", Luau::CompileError);
    CHECK(budget.stopped);
    CHECK_EQ(calls, 3);
}

static int stopPastThreshold(void* context, unsigned long long work)
{
    return work > *static_cast<unsigned long long*>(context);
}

TEST_CASE("CompileBudgetStopDuringExtraEndRetryIsTheReportedError")
{
    // The `end` on line 5 closes `f` early, so the parse fails and is retried without that `end`
    std::string source = R"(
local function f()
    if x then
        print(1)
    end
    end
    print(2)
end
)";

    // Stop once the first parse has lexed every token, so the stop lands in the retry
    Luau::Allocator lexAllocator;
    Luau::AstNameTable lexNames(lexAllocator);
    Luau::Lexer lexer(source.data(), source.size(), lexNames);
    unsigned long long tokens = 0;
    while (lexer.next().type != Luau::Lexeme::Eof)
        tokens++;

    unsigned long long threshold = tokens + 2;
    Luau::CompileBudget budget;
    budget.callback = stopPastThreshold;
    budget.context = &threshold;
    budget.interval = 1;

    Luau::ParseOptions options;
    options.budget = &budget;

    Luau::Allocator allocator;
    Luau::AstNameTable names(allocator);
    Luau::ParseResult result = Luau::Parser::parse(source.data(), source.size(), names, allocator, options);

    CHECK(budget.stopped);
    REQUIRE(!result.errors.empty());
    CHECK_EQ(result.errors.back().getMessage(), "Parsing was stopped by the embedder");
}

static int neverStop(void* context, unsigned long long work)
{
    *static_cast<unsigned long long*>(context) = work;
    return 0;
}

TEST_CASE("CompileBudgetThatNeverStopsChangesNothing")
{
    const char* source = R"(
local function add(a, b)
    return a + b
end
local t = {}
for i = 1, 4 do
    t[i] = add(i, 1)
end
return t
)";

    unsigned long long lastWork = 0;
    Luau::CompileBudget budget;
    budget.callback = neverStop;
    budget.context = &lastWork;
    budget.interval = 1;

    Luau::CompileOptions options;
    options.optimizationLevel = 2;
    std::string unbudgeted = Luau::compile(source, options);
    options.budget = &budget;
    std::string budgeted = Luau::compile(source, options);

    CHECK_EQ(budgeted, unbudgeted);
    CHECK_EQ(lastWork, budget.work);
    CHECK_GT(budget.work, 40);
}

// Luwu Tags (rfcs/tags.md): `__wrap` and the methods of a `with` body inline where the tag is known. A method that reads the
// tag's private field stays a call. The read checks which function is running.
TEST_CASE("TagBodiesInline")
{
    ScopedFastFlag flags[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuTags, true}};

    const char* source = R"(
tag Sum(value: number) with
    function __wrap(a: number, b: number): number return a + b end
    function get(self): number return self.value end
end

tag Hidden(private value: number) with
    function get(self): number return self.value end
    function one(self): number return 1 end
end

local function f(n)
    return Sum(n, 2):get() + Hidden(n):one()
end

local function g(n)
    return Hidden(n):get()
end
)";

    std::string f = compileFunction(source, 4, 2);
    CHECK_MESSAGE(f.find("MAKETAG") != std::string::npos, f);
    CHECK_MESSAGE(f.find("CALL") == std::string::npos, f);

    std::string g = compileFunction(source, 5, 2);
    CHECK_MESSAGE(g.find("NAMECALL") != std::string::npos, g);
}

// Luwu Tags (rfcs/tags.md): a tag has no class, and a default is evaluated where the tag is made. Only a tag that's read as a
// value stores a function for its default.
TEST_CASE("TagMethodsInlineByDeclaration")
{
    ScopedFastFlag flags[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}, {FFlag::DebugLuwuTags, true}};

    // The three tags named A are different declarations. Each call inlines the function from the trait of the tag it names.
    const char* source = R"(
trait One
    function id(self) return 1 end
end
trait Two needs One
    function id(self) return 2 end
end

local function f()
    tag A implements One
    local first = A:id()
    do
        tag A(value: number) implements Two
        first += A(5):id()
    end
    return first
end

local function g()
    tag A implements Two
    return A:id()
end
)";

    CHECK_EQ("\n" + compileFunction(source, 2, 2), R"(
LOADK R0 K0 [tag A]
GETUPVAL R1 0
LOADN R2 0
NEWCLASSMEMBER R0 IMPLEMENTS R1 1
DECLARETAG R0 K0 [tag A]
NEWCLASSMEMBER R0 IMPLEMENTED
LOADN R1 1
LOADK R2 K1 [tag A]
GETUPVAL R3 1
LOADN R4 0
NEWCLASSMEMBER R2 IMPLEMENTS R3 1
DECLARETAG R2 K1 [tag A]
NEWCLASSMEMBER R2 IMPLEMENTED
LOADN R5 5
MAKETAG R4 R2 R5
LOADN R3 2
ADD R1 R1 R3
RETURN R1 1
)");

    CHECK_EQ("\n" + compileFunction(source, 3, 2), R"(
LOADK R0 K0 [tag A]
GETUPVAL R1 0
LOADN R2 0
NEWCLASSMEMBER R0 IMPLEMENTS R1 1
DECLARETAG R0 K0 [tag A]
NEWCLASSMEMBER R0 IMPLEMENTED
LOADN R1 2
RETURN R1 1
)");
}

TEST_CASE("TagsCompileWithoutAClass")
{
    ScopedFastFlag flags[] = {{FFlag::LuwuClasses, true}, {FFlag::DebugLuwuTags, true}, {FFlag::LuwuDefaultArguments, true}};

    CHECK_EQ("\n" + compileFunction(R"(
local function f(n)
    tag Ready
    tag Fits(v: number = n + 1)
    return Ready, Fits(), Fits(3)
end
)", 0), R"(
DECLARETAG R1 K0 [tag Ready]
DECLARETAG R2 K1 [tag Fits]
MOVE R3 R1
ADDK R5 R0 K2 [1]
MAKETAG R4 R2 R5
LOADN R6 3
MAKETAG R5 R2 R6
RETURN R3 3
)");

    CHECK_EQ("\n" + compileFunction(R"(
local function g(n)
    tag Kept(v: number = n)
    return Kept
end
)", 1), R"(
NEWCLOSURE R2 P0
CAPTURE VAL R0
DECLARETAG R1 K0 [tag Kept] DEFAULT R2
RETURN R1 1
)");
}

// Luwu Tags (rfcs/tags.md): a default calls the constructors of other tags. A chain of defaults must not copy each default
// into the next.
TEST_CASE("NestedTagDefaultsCompileInLinearSpace")
{
    ScopedFastFlag flags[] = {{FFlag::LuwuClasses, true}, {FFlag::DebugLuwuTags, true}, {FFlag::LuwuDefaultArguments, true}};

    std::string source = "local function f(n)\ntag T0(v: unknown = n)\n";
    for (int i = 1; i <= 60; ++i)
    {
        std::string previous = "T" + std::to_string(i - 1) + "()";
        source += "tag T" + std::to_string(i) + "(v: unknown = { " + previous + ", " + previous + " })\n";
    }
    source += "return T60()\nend\n";

    for (int level = 0; level <= 2; ++level)
    {
        Luau::BytecodeBuilder bcb;
        Luau::CompileOptions options;
        options.optimizationLevel = level;
        Luau::compileOrThrow(bcb, source, options);
        CHECK_LT(bcb.getBytecode().size(), 20000);
    }
}

// Luwu Tags (rfcs/tags.md): a comparison that can't match stops the module from compiling at every optimization level. A tag
// that only might be compared with another call's doesn't.
TEST_CASE("ComparingWithAnotherCallsTagIsACompileError")
{
    ScopedFastFlag flags[] = {{FFlag::LuwuClasses, true}, {FFlag::DebugLuwuTags, true}};

    auto errorLine = [](const std::string& source, int level) -> int
    {
        try
        {
            Luau::BytecodeBuilder bcb;
            Luau::CompileOptions options;
            options.optimizationLevel = level;
            Luau::compileOrThrow(bcb, source, options);
        }
        catch (Luau::CompileError& e)
        {
            return int(e.getLocation().begin.line);
        }
        return -1;
    };

    for (int level = 0; level <= 2; ++level)
    {
        CHECK_EQ(errorLine("local function walk(n)\ntag Done\nif walk(n - 1) == Done then return end\nreturn Done\nend", level), 2);
        CHECK_EQ(errorLine("local function walk(n)\ntag Done\nlocal r\nrepeat r = walk(n)\nuntil r == Done\nreturn Done\nend", level), 4);
        CHECK_EQ(errorLine("local function walk(n)\ntag Done\nif n == 0 then return Done end\nreturn walk(n - 1)\nend", level), -1);
    }
}

/// The compiler refuses `function Point()` above `class Point` with the error it gives for `Point = nil`.
TEST_CASE("DefiningAFunctionNamedLikeALaterClassIsAnError")
{
    ScopedFastFlag flags[] = {{FFlag::LuwuClasses, true}, {FFlag::DebugLuwuTags, true}};

    for (const char* source : {"function Point() end\nclass Point end", "function Point() end\ntag Point", "do function Point() end end\nclass Point end"})
    {
        CAPTURE(source);
        try
        {
            compileFunction(source, 0, 1);
            FAIL("Expected compile error");
        }
        catch (const std::exception& e)
        {
            CHECK_EQ(std::string(e.what()), "'Point' is final and can't be reassigned (declared on line 2)");
        }
    }
}

// Luwu Tags (rfcs/tags.md): a tag that `continue` jumps over has no value in the `until` condition. A skipped `local` has none either.
TEST_CASE("LoopContinueUntilCantReadASkippedTag")
{
    // Final bindings make some of these lines errors
    ScopedFastFlag noFinalBindings{FFlag::DebugLuwuFinalBindings, false};
    ScopedFastFlag flags[] = {{FFlag::LuwuClasses, true}, {FFlag::DebugLuwuTags, true}};

    auto errorOf = [](const char* source, int level) -> std::string
    {
        try
        {
            Luau::BytecodeBuilder bcb;
            Luau::CompileOptions options;
            options.optimizationLevel = level;
            Luau::compileOrThrow(bcb, source, options);
        }
        catch (Luau::CompileError& e)
        {
            return e.what();
        }
        return "";
    };

    const std::string message =
        "Local Stop used in the repeat..until condition is undefined because continue statement on line 2 jumps over it";
    for (int level = 0; level <= 2; ++level)
    {
        CHECK_EQ(errorOf("repeat\nif skip() then continue end\ntag Stop\nuntil check(Stop)", level), message);
        CHECK_EQ(errorOf("repeat\nif skip() then continue end\ntag Go, Stop\nuntil check(Stop)", level), message);
        CHECK_EQ(errorOf("repeat\nif skip() then continue end\ntag Stop(value: number)\nuntil check(Stop(1))", level), message);
        CHECK_EQ(errorOf("repeat\nif skip() then continue end\ntag Stop\nuntil check(function() return Stop end)", level), message);
        CHECK_EQ(errorOf("repeat\ntag Stop\nif skip() then continue end\nuntil check(Stop)", level), "");
        CHECK_EQ(errorOf("repeat\nif skip() then continue end\ntag Stop\nuntil check()", level), "");
    }
}

TEST_CASE("CompileBudgetCountsEveryNodeTheFactsWalkReaches")
{
    // a single statement, so only the facts walk's nodes can spend 2000 units
    std::string source = "local t = {";
    for (int i = 0; i < 3000; ++i)
        source += "1, ";
    source += "}\n";

    Luau::Allocator allocator;
    Luau::AstNameTable names(allocator);
    Luau::ParseResult parsed = Luau::Parser::parse(source.data(), source.size(), names, allocator);
    REQUIRE(parsed.errors.empty());

    int calls = 0;
    Luau::CompileBudget budget;
    budget.callback = stopAfter2000Units;
    budget.context = &calls;
    Luau::CompileOptions options;
    options.budget = &budget;

    Luau::BytecodeBuilder bcb;
    CHECK_THROWS_WITH_AS(Luau::compileOrThrow(bcb, parsed, names, options), "Compiling was stopped by the embedder", Luau::CompileError);
    CHECK_EQ(calls, 3);
}

// Luwu Destructuring: the hidden local holding a pattern's value has no debug name
TEST_CASE("DestructuringHiddenLocalHasNoDebugName")
{
    ScopedFastFlag luwuDestructuring{FFlag::LuwuDestructuring, true};

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Locals);

    Luau::CompileOptions options;
    options.debugLevel = 2;
    Luau::ParseOptions parseOptions;
    parseOptions.language = Luau::Language::Luwu;
    Luau::compileOrThrow(bcb, "local function f(t) local .{ x } = t return x end", options, parseOptions);

    // `t` and `x`
    std::string dump = bcb.dumpFunction(0);
    CHECK(dump.find("local 1:") != std::string::npos);
    CHECK(dump.find("local 2:") == std::string::npos);
}

// Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): folding a constant comprehension spends a unit of
// the compile budget per item, so a large one can be stopped
TEST_CASE("CompileBudgetCountsFoldedComprehensionItems")
{
    ScopedFastFlag comprehensions{FFlag::LuwuTableComprehensions, true};

    auto workFor = [](int count)
    {
        Luau::CompileBudget budget;
        Luau::CompileOptions options;
        options.optimizationLevel = 2;
        options.budget = &budget;
        Luau::compile("return { for i = 1, " + std::to_string(count) + " give i * 2 }", options);
        return budget.work;
    };

    CHECK_GE(workFor(40) - workFor(10), 30);
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the probe for a `match` subject jumps over brackets an
// outer probe already scanned, so nested subjects lex their tokens a bounded number of times
TEST_CASE("CompileBudgetNestedMatchSubjectsLexOnce")
{
    ScopedFastFlag match{FFlag::DebugLuwuMatchExpressions, true};

    auto workFor = [](int depth)
    {
        std::string source = "local function f(t) return 1 end\nreturn ";
        for (int i = 0; i < depth; ++i)
            source += "match f(";
        source += "{";
        for (int i = 0; i < 5000; ++i)
            source += "1, ";
        source += "}";
        for (int i = 0; i < depth; ++i)
            source += ") case is 1 then 1 else 0";

        Luau::CompileBudget budget;
        Luau::CompileOptions options;
        options.budget = &budget;
        std::string bytecode = Luau::compile(source, options);
        REQUIRE_NE(bytecode[0], 0);
        return budget.work;
    };

    CHECK_LT(workFor(100), 2 * workFor(1));
}
