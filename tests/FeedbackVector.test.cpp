// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/Compiler.h"
#include "Luau/BytecodeBuilder.h"

#include "lua.h"
#include "lualib.h"
#include "lstate.h"

#include "Fixture.h"
#include "ScopedFlags.h"

#include "doctest.h"

#include <cstdlib>

LUAU_FASTFLAG(LuauCIProto)
LUAU_FASTFLAG(LuauPromoteProto)
LUAU_FASTINT(LuauCompileInlineDepth)
LUAU_FASTINT(LuauInlineHitsThreshold)

using namespace Luau;

void* alloc(void* ud, void* ptr, size_t osize, size_t nsize)
{
    (void)ud;
    (void)osize;
    if (nsize == 0)
    {
        std::free(ptr);
        return NULL;
    }
    else
        return std::realloc(ptr, nsize);
}

struct FeedbackVectorFixture
{
    ScopedFastFlag ciProto{FFlag::LuauCIProto, true};
    ScopedFastFlag promoteProto{FFlag::LuauPromoteProto, true};
    // leaves the calls for the runtime inliner
    ScopedFastInt noCompilerInlining{FInt::LuauCompileInlineDepth, 0};
    BytecodeBuilder bcb;
    std::unique_ptr<lua_State, void (*)(lua_State*)> L;
    Proto* (*onInline)(lua_State*, Closure*, Closure*, uint32_t) = nullptr;

    FeedbackVectorFixture()
        : L(lua_newstate(alloc, NULL), lua_close)
    {
    }

    void compile(std::string source)
    {
        bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
        CompileOptions opts;
        opts.optimizationLevel = 2; // lower levels never count calls
        compileOrThrow(bcb, source, opts);
    }

    Proto* load()
    {
        std::string bytecode = bcb.getBytecode();
        int res = luau_load(L.get(), "=FeedbackVectorTest", bytecode.data(), bytecode.size(), 0);
        LUAU_ASSERT(res == 0 && lua_isfunction(L.get(), -1));
        Closure* top = clvalue(L->top - 1);
        return top->l.p;
    }

    void run()
    {
        L->global->ecb.inlinefunction = onInline;
        int status = lua_resume(L.get(), nullptr, 0);
        LUAU_ASSERT(status == 0);
    }
};

TEST_SUITE_BEGIN("FeedbackVector");

Proto* idInliner(lua_State* L, Closure* caller, Closure* target, uint32_t pc)
{
    return caller->l.p;
}

Proto* sealingInliner(lua_State* L, Closure* caller, Closure* target, uint32_t pc)
{
    return nullptr;
}

struct AssertInlinerData
{
    Proto* proto;
    Proto* target;
    uint32_t pc;
    bool called = false;
};

Proto* idInlinerWithAssert(lua_State* L, Closure* caller, Closure* target, uint32_t pc)
{
    auto data = reinterpret_cast<AssertInlinerData*>(L->global->ecbdata);
    CHECK_EQ(data->proto, caller->l.p);
    CHECK_EQ(data->target, target->l.p);
    CHECK_EQ(data->pc, pc);
    data->called = true;
    return caller->l.p;
}

TEST_CASE_FIXTURE(FeedbackVectorFixture, "simple_call")
{
    ScopedFastInt inlineThreshold{FInt::LuauInlineHitsThreshold, 2};

    compile(R"(
        local function g() return 1 end
        local function f() return g() + 1 end
        f()
        f()
    )");

    CHECK_EQ("\n" + bcb.dumpFunction(1), R"(
GETUPVAL R1 0
CALLFB R1 0 1 [0]
ADDK R0 R1 K0 [1]
RETURN R0 1
)");

    Proto* top = load();
    Proto* g = top->p[0];
    CHECK_NE(g->flags & LPF_INLINABLE, 0);
    Proto* f = top->p[1];

    CHECK_EQ(f->feedbackvecsize, 1);

    FeedbackVectorSlot& fbslot = f->feedbackvec[0];
    CHECK_EQ(fbslot.kind, FeedbackVectorSlotKind::CALL_TARGET);
    CHECK_EQ(fbslot.call_target.pc, 1);
    CHECK_EQ(fbslot.call_target.proto, 0);
    CHECK_EQ(fbslot.call_target.hits, 0);
    CHECK_EQ(f->code[fbslot.call_target.pc + 1], 0);

    auto data = reinterpret_cast<AssertInlinerData*>(L->global->ecbdata);
    data->proto = f;
    data->target = g;
    data->pc = fbslot.call_target.pc;
    onInline = idInlinerWithAssert;

    run();

    CHECK_EQ(fbslot.call_target.pc, 1);
    CHECK_EQ(fbslot.call_target.proto, g->funid);
    CHECK_EQ(fbslot.call_target.hits, 2);
    CHECK_EQ(data->called, true);
}

TEST_CASE_FIXTURE(FeedbackVectorFixture, "simple_call_sealed")
{
    ScopedFastInt inlineThreshold{FInt::LuauInlineHitsThreshold, 2};

    compile(R"(
        local function g() return 1 end
        local function f() return g() + 1 end
        f()
        f()
    )");

    Proto* top = load();
    Proto* f = top->p[1];
    FeedbackVectorSlot& fbslot = f->feedbackvec[0];

    CHECK_EQ(f->code[fbslot.call_target.pc + 1], 0);
    // Sealing the slot
    f->code[fbslot.call_target.pc + 1] = 0xFFFFFFFF;

    onInline = idInliner;

    run();

    CHECK_EQ(fbslot.call_target.proto, 0);
    CHECK_EQ(fbslot.call_target.hits, 0);
}

TEST_CASE_FIXTURE(FeedbackVectorFixture, "simple_call_sealed_on_inline")
{
    ScopedFastInt inlineThreshold{FInt::LuauInlineHitsThreshold, 2};

    compile(R"(
        local function g() return 1 end
        local function f() return g() + 1 end
        f()
        f()
    )");

    Proto* top = load();
    Proto* f = top->p[1];
    FeedbackVectorSlot& fbslot = f->feedbackvec[0];

    CHECK_EQ(f->code[fbslot.call_target.pc + 1], 0);

    onInline = sealingInliner;

    run();

    CHECK_EQ(f->code[fbslot.call_target.pc + 1], 0xFFFFFFFF);
}

TEST_CASE_FIXTURE(FeedbackVectorFixture, "high_order_call")
{
    ScopedFastInt inlineThreshold{FInt::LuauInlineHitsThreshold, 2};

    compile(R"(
        local function g() return 1 end
        local function f(h) return h() + 1 end
        f(g)
        f(g)
    )");

    CHECK_EQ("\n" + bcb.dumpFunction(1), R"(
MOVE R2 R0
CALLFB R2 0 1 [0]
ADDK R1 R2 K0 [1]
RETURN R1 1
)");

    Proto* top = load();
    Proto* g = top->p[0];
    CHECK_NE(g->flags & LPF_INLINABLE, 0);
    Proto* f = top->p[1];

    CHECK_EQ(f->feedbackvecsize, 1);

    FeedbackVectorSlot& fbslot = f->feedbackvec[0];
    CHECK_EQ(fbslot.kind, FeedbackVectorSlotKind::CALL_TARGET);
    CHECK_EQ(fbslot.call_target.pc, 1);
    CHECK_EQ(fbslot.call_target.proto, 0);
    CHECK_EQ(fbslot.call_target.hits, 0);
    CHECK_EQ(f->code[fbslot.call_target.pc + 1], 0);

    auto data = reinterpret_cast<AssertInlinerData*>(L->global->ecbdata);
    data->proto = f;
    data->target = g;
    data->pc = fbslot.call_target.pc;
    onInline = idInlinerWithAssert;

    run();

    CHECK_EQ(fbslot.call_target.pc, 1);
    CHECK_EQ(fbslot.call_target.proto, g->funid);
    CHECK_EQ(fbslot.call_target.hits, 2);
    CHECK_EQ(data->called, true);
}

TEST_CASE_FIXTURE(FeedbackVectorFixture, "polymorphic_call_sealed")
{
    ScopedFastInt inlineThreshold{FInt::LuauInlineHitsThreshold, 2};

    compile(R"(
        local function g() return 1 end
        local function y() return 2 end
        local function f(h) return h() + 1 end
        f(g)
        f(y)
    )");

    Proto* top = load();
    Proto* f = top->p[2];
    FeedbackVectorSlot& fbslot = f->feedbackvec[0];

    CHECK_EQ(f->code[fbslot.call_target.pc + 1], 0);

    onInline = idInliner;

    run();

    CHECK_EQ(f->code[fbslot.call_target.pc + 1], 0xFFFFFFFF);
}

TEST_CASE_FIXTURE(FeedbackVectorFixture, "c_call_sealed")
{
    ScopedFastInt inlineThreshold{FInt::LuauInlineHitsThreshold, 2};

    compile(R"(
        local function f(h) return h(1) + 1 end
        f(tostring)
    )");

    Proto* top = load();
    Proto* f = top->p[0];
    FeedbackVectorSlot& fbslot = f->feedbackvec[0];

    CHECK_EQ(f->code[fbslot.call_target.pc + 1], 0);

    onInline = idInliner;

    // for tostring
    lua_pop(L.get(), luaopen_base(L.get()));

    run();

    CHECK_EQ(f->code[fbslot.call_target.pc + 1], 0xFFFFFFFF);
}

TEST_CASE_FIXTURE(FeedbackVectorFixture, "metamethod_call_sealed")
{
    ScopedFastInt inlineThreshold{FInt::LuauInlineHitsThreshold, 2};

    compile(R"(
        local function f(h) return h(1) + 1 end

        local callableTable = {}

        setmetatable(callableTable, { __call = function(self, arg) return arg + 42 end })

        f(callableTable)
    )");

    Proto* top = load();
    Proto* f = top->p[0];
    FeedbackVectorSlot& fbslot = f->feedbackvec[0];

    CHECK_EQ(f->code[fbslot.call_target.pc + 1], 0);

    onInline = idInliner;

    // for setmetatable
    lua_pop(L.get(), luaopen_base(L.get()));

    run();

    CHECK_EQ(f->code[fbslot.call_target.pc + 1], 0xFFFFFFFF);
}

TEST_CASE_FIXTURE(FeedbackVectorFixture, "namecall")
{
    ScopedFastInt inlineThreshold{FInt::LuauInlineHitsThreshold, 2};

    compile(R"(
        local t = { x = 1 }
        function t.g(self) return self.x end
        local function f(t) return t:g() + 1 end
        f(t)
        f(t)
    )");

    CHECK_EQ("\n" + bcb.dumpFunction(1), R"(
NAMECALL R2 R0 K1 ['g']
CALLFB R2 1 1 [0]
ADDK R1 R2 K0 [1]
RETURN R1 1
)");

    Proto* top = load();
    Proto* g = top->p[0];
    CHECK_NE(g->flags & LPF_INLINABLE, 0);
    Proto* f = top->p[1];

    CHECK_EQ(f->feedbackvecsize, 1);

    FeedbackVectorSlot& fbslot = f->feedbackvec[0];
    CHECK_EQ(fbslot.kind, FeedbackVectorSlotKind::CALL_TARGET);
    CHECK_EQ(fbslot.call_target.pc, 2);
    CHECK_EQ(fbslot.call_target.proto, 0);
    CHECK_EQ(fbslot.call_target.hits, 0);
    CHECK_EQ(f->code[fbslot.call_target.pc + 1], 0);

    auto data = reinterpret_cast<AssertInlinerData*>(L->global->ecbdata);
    data->proto = f;
    data->target = g;
    data->pc = fbslot.call_target.pc;
    onInline = idInlinerWithAssert;

    run();

    CHECK_EQ(fbslot.call_target.proto, g->funid);
    CHECK_EQ(fbslot.call_target.hits, 2);
    CHECK_EQ(data->called, true);
}

TEST_CASE_FIXTURE(FeedbackVectorFixture, "call_slot_after_long_jump")
{
    // A jump too long for its instruction gets a trampoline, which moves every instruction after it
    std::string source = "local function g(x) return x + 1 end\nlocal function f(c, n)\n  if c then\n";

    for (int i = 0; i < 40000; i++)
        source += "    n = n + 1\n";

    source += "  end\n  local r = g(n)\n  return r\nend\nreturn f(false, 1)\n";

    compile(source);

    Proto* top = load();
    Proto* f = top->p[1];

    REQUIRE_EQ(f->feedbackvecsize, 1);

    FeedbackVectorSlot& fbslot = f->feedbackvec[0];
    REQUIRE_EQ(fbslot.kind, FeedbackVectorSlotKind::CALL_TARGET);
    REQUIRE(fbslot.call_target.pc < uint32_t(f->sizecode));
    CHECK_EQ(LUAU_INSN_OP(f->code[fbslot.call_target.pc]), LOP_CALLFB);
}

TEST_CASE_FIXTURE(FeedbackVectorFixture, "global_functions_are_not_inlinable")
{
    compile(R"(
        local t = {}
        local up = 1
        function globalFunction() return 1 end
        function globalWithUpvalue() return up end
        function t.field() return 1 end
        local function localFunction() return 1 end
        up = 2
    )");

    Proto* top = load();

    CHECK_EQ(top->p[0]->flags & (LPF_INLINABLE | LPF_INLINABLE_WITH_UPVALUES), 0);
    CHECK_EQ(top->p[1]->flags & (LPF_INLINABLE | LPF_INLINABLE_WITH_UPVALUES), 0);
    CHECK_NE(top->p[2]->flags & LPF_INLINABLE, 0);
    CHECK_NE(top->p[3]->flags & LPF_INLINABLE, 0);
}

TEST_CASE_FIXTURE(FeedbackVectorFixture, "require_call_blocks_inline")
{
    compile(R"(
        local function withRequire() require("mod") return 1 end
        local function noRequire() return 1 end
        withRequire()
        noRequire()
    )");

    Proto* top = load();
    Proto* withRequire = top->p[0];
    Proto* noRequire = top->p[1];

    CHECK_EQ(withRequire->flags & LPF_INLINABLE, 0);
    CHECK_NE(noRequire->flags & LPF_INLINABLE, 0);
}

TEST_SUITE_END();
