// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Common.h"

#include <initializer_list>
#include <stdint.h>
#include <string>
#include <vector>

namespace Luau
{
namespace CodeGen
{

struct LogBuilder;

namespace Wasm
{

// A WebAssembly value type, as its binary encoding
enum class WasmType : uint8_t
{
    I32 = 0x7f,
    I64 = 0x7e,
    F32 = 0x7d,
    F64 = 0x7c,
    V128 = 0x7b,
};

const char* toString(WasmType type);

// A local of the function being built (parameters first)
struct WasmLocal
{
    uint32_t index = ~0u;
    WasmType type = WasmType::I32;

    bool valid() const
    {
        return index != ~0u;
    }
};

// A structured control construct (block, loop or if) that br and br_if can target while it's open
struct WasmLabel
{
    uint32_t id = ~0u;
};

// Instructions without immediates: name, opcode (0xfd-prefixed ones have a SIMD sub-opcode)
#define LUAU_WASM_SIMPLE_OPS(X) \
    X(unreachable, "unreachable", 0x00) \
    X(nop, "nop", 0x01) \
    X(return_, "return", 0x0f) \
    X(drop, "drop", 0x1a) \
    X(select, "select", 0x1b) \
    X(i32_eqz, "i32.eqz", 0x45) \
    X(i32_eq, "i32.eq", 0x46) \
    X(i32_ne, "i32.ne", 0x47) \
    X(i32_lt_s, "i32.lt_s", 0x48) \
    X(i32_lt_u, "i32.lt_u", 0x49) \
    X(i32_gt_s, "i32.gt_s", 0x4a) \
    X(i32_gt_u, "i32.gt_u", 0x4b) \
    X(i32_le_s, "i32.le_s", 0x4c) \
    X(i32_le_u, "i32.le_u", 0x4d) \
    X(i32_ge_s, "i32.ge_s", 0x4e) \
    X(i32_ge_u, "i32.ge_u", 0x4f) \
    X(i64_eqz, "i64.eqz", 0x50) \
    X(i64_eq, "i64.eq", 0x51) \
    X(i64_ne, "i64.ne", 0x52) \
    X(i64_lt_s, "i64.lt_s", 0x53) \
    X(i64_lt_u, "i64.lt_u", 0x54) \
    X(i64_gt_s, "i64.gt_s", 0x55) \
    X(i64_gt_u, "i64.gt_u", 0x56) \
    X(i64_le_s, "i64.le_s", 0x57) \
    X(i64_le_u, "i64.le_u", 0x58) \
    X(i64_ge_s, "i64.ge_s", 0x59) \
    X(i64_ge_u, "i64.ge_u", 0x5a) \
    X(f64_eq, "f64.eq", 0x61) \
    X(f64_ne, "f64.ne", 0x62) \
    X(f64_lt, "f64.lt", 0x63) \
    X(f64_gt, "f64.gt", 0x64) \
    X(f64_le, "f64.le", 0x65) \
    X(f64_ge, "f64.ge", 0x66) \
    X(i32_clz, "i32.clz", 0x67) \
    X(i32_ctz, "i32.ctz", 0x68) \
    X(i32_popcnt, "i32.popcnt", 0x69) \
    X(i32_add, "i32.add", 0x6a) \
    X(i32_sub, "i32.sub", 0x6b) \
    X(i32_mul, "i32.mul", 0x6c) \
    X(i32_div_s, "i32.div_s", 0x6d) \
    X(i32_div_u, "i32.div_u", 0x6e) \
    X(i32_rem_s, "i32.rem_s", 0x6f) \
    X(i32_rem_u, "i32.rem_u", 0x70) \
    X(i32_and, "i32.and", 0x71) \
    X(i32_or, "i32.or", 0x72) \
    X(i32_xor, "i32.xor", 0x73) \
    X(i32_shl, "i32.shl", 0x74) \
    X(i32_shr_s, "i32.shr_s", 0x75) \
    X(i32_shr_u, "i32.shr_u", 0x76) \
    X(i32_rotl, "i32.rotl", 0x77) \
    X(i32_rotr, "i32.rotr", 0x78) \
    X(i64_clz, "i64.clz", 0x79) \
    X(i64_ctz, "i64.ctz", 0x7a) \
    X(i64_add, "i64.add", 0x7c) \
    X(i64_sub, "i64.sub", 0x7d) \
    X(i64_mul, "i64.mul", 0x7e) \
    X(i64_div_s, "i64.div_s", 0x7f) \
    X(i64_div_u, "i64.div_u", 0x80) \
    X(i64_rem_s, "i64.rem_s", 0x81) \
    X(i64_rem_u, "i64.rem_u", 0x82) \
    X(i64_and, "i64.and", 0x83) \
    X(i64_or, "i64.or", 0x84) \
    X(i64_xor, "i64.xor", 0x85) \
    X(i64_shl, "i64.shl", 0x86) \
    X(i64_shr_s, "i64.shr_s", 0x87) \
    X(i64_shr_u, "i64.shr_u", 0x88) \
    X(i64_rotl, "i64.rotl", 0x89) \
    X(i64_rotr, "i64.rotr", 0x8a) \
    X(f64_abs, "f64.abs", 0x99) \
    X(f64_neg, "f64.neg", 0x9a) \
    X(f64_ceil, "f64.ceil", 0x9b) \
    X(f64_floor, "f64.floor", 0x9c) \
    X(f64_trunc, "f64.trunc", 0x9d) \
    X(f64_nearest, "f64.nearest", 0x9e) \
    X(f64_sqrt, "f64.sqrt", 0x9f) \
    X(f64_add, "f64.add", 0xa0) \
    X(f64_sub, "f64.sub", 0xa1) \
    X(f64_mul, "f64.mul", 0xa2) \
    X(f64_div, "f64.div", 0xa3) \
    X(f64_min, "f64.min", 0xa4) \
    X(f64_max, "f64.max", 0xa5) \
    X(f64_copysign, "f64.copysign", 0xa6) \
    X(i32_wrap_i64, "i32.wrap_i64", 0xa7) \
    X(i64_extend_i32_s, "i64.extend_i32_s", 0xac) \
    X(i64_extend_i32_u, "i64.extend_i32_u", 0xad) \
    X(f32_demote_f64, "f32.demote_f64", 0xb6) \
    X(f64_convert_i32_s, "f64.convert_i32_s", 0xb7) \
    X(f64_convert_i32_u, "f64.convert_i32_u", 0xb8) \
    X(f64_convert_i64_s, "f64.convert_i64_s", 0xb9) \
    X(f64_convert_i64_u, "f64.convert_i64_u", 0xba) \
    X(f64_promote_f32, "f64.promote_f32", 0xbb) \
    X(i64_reinterpret_f64, "i64.reinterpret_f64", 0xbd) \
    X(f64_reinterpret_i64, "f64.reinterpret_i64", 0xbf) \
    X(i32_extend8_s, "i32.extend8_s", 0xc0) \
    X(i32_extend16_s, "i32.extend16_s", 0xc1) \
    X(f32_eq, "f32.eq", 0x5b) \
    X(f32_ne, "f32.ne", 0x5c) \
    X(f32_lt, "f32.lt", 0x5d) \
    X(f32_gt, "f32.gt", 0x5e) \
    X(f32_le, "f32.le", 0x5f) \
    X(f32_ge, "f32.ge", 0x60) \
    X(f32_abs, "f32.abs", 0x8b) \
    X(f32_neg, "f32.neg", 0x8c) \
    X(f32_ceil, "f32.ceil", 0x8d) \
    X(f32_floor, "f32.floor", 0x8e) \
    X(f32_trunc, "f32.trunc", 0x8f) \
    X(f32_nearest, "f32.nearest", 0x90) \
    X(f32_sqrt, "f32.sqrt", 0x91) \
    X(f32_add, "f32.add", 0x92) \
    X(f32_sub, "f32.sub", 0x93) \
    X(f32_mul, "f32.mul", 0x94) \
    X(f32_div, "f32.div", 0x95) \
    X(f32_min, "f32.min", 0x96) \
    X(f32_max, "f32.max", 0x97) \
    X(f32_copysign, "f32.copysign", 0x98) \
    X(f32_convert_i32_s, "f32.convert_i32_s", 0xb2) \
    X(f32_convert_i32_u, "f32.convert_i32_u", 0xb3)

// SIMD instructions without immediates (0xfd-prefixed): name, sub-opcode
#define LUAU_WASM_SIMD_OPS(X) \
    X(i32x4_splat, "i32x4.splat", 0x11) \
    X(f32x4_splat, "f32x4.splat", 0x13) \
    X(f32x4_eq, "f32x4.eq", 0x41) \
    X(f32x4_ne, "f32x4.ne", 0x42) \
    X(f32x4_lt, "f32x4.lt", 0x43) \
    X(f32x4_gt, "f32x4.gt", 0x44) \
    X(f32x4_le, "f32x4.le", 0x45) \
    X(f32x4_ge, "f32x4.ge", 0x46) \
    X(v128_not, "v128.not", 0x4d) \
    X(v128_and, "v128.and", 0x4e) \
    X(v128_andnot, "v128.andnot", 0x4f) \
    X(v128_or, "v128.or", 0x50) \
    X(v128_xor, "v128.xor", 0x51) \
    X(v128_bitselect, "v128.bitselect", 0x52) \
    X(f32x4_ceil, "f32x4.ceil", 0x67) \
    X(f32x4_floor, "f32x4.floor", 0x68) \
    X(f32x4_trunc, "f32x4.trunc", 0x69) \
    X(f32x4_nearest, "f32x4.nearest", 0x6a) \
    X(f32x4_abs, "f32x4.abs", 0xe0) \
    X(f32x4_neg, "f32x4.neg", 0xe1) \
    X(f32x4_sqrt, "f32x4.sqrt", 0xe3) \
    X(f32x4_add, "f32x4.add", 0xe4) \
    X(f32x4_sub, "f32x4.sub", 0xe5) \
    X(f32x4_mul, "f32x4.mul", 0xe6) \
    X(f32x4_div, "f32x4.div", 0xe7) \
    X(f32x4_min, "f32x4.min", 0xe8) \
    X(f32x4_max, "f32x4.max", 0xe9)

// SIMD lane instructions (0xfd-prefixed, with a lane immediate): name, sub-opcode, lane count
#define LUAU_WASM_LANE_OPS(X) \
    X(i32x4_replace_lane, "i32x4.replace_lane", 0x1c, 4) \
    X(f32x4_extract_lane, "f32x4.extract_lane", 0x1f, 4) \
    X(f32x4_replace_lane, "f32x4.replace_lane", 0x20, 4)

// Saturating truncations (0xfc-prefixed): name, sub-opcode
#define LUAU_WASM_SAT_OPS(X) \
    X(i32_trunc_sat_f64_s, "i32.trunc_sat_f64_s", 2) \
    X(i32_trunc_sat_f64_u, "i32.trunc_sat_f64_u", 3) \
    X(i64_trunc_sat_f64_s, "i64.trunc_sat_f64_s", 6) \
    X(i64_trunc_sat_f64_u, "i64.trunc_sat_f64_u", 7)

// Loads and stores: name, opcode, natural alignment (log2); the offset is an immediate
#define LUAU_WASM_MEMORY_OPS(X) \
    X(i32_load, "i32.load", 0x28, 2) \
    X(i64_load, "i64.load", 0x29, 3) \
    X(f32_load, "f32.load", 0x2a, 2) \
    X(f64_load, "f64.load", 0x2b, 3) \
    X(i32_load8_s, "i32.load8_s", 0x2c, 0) \
    X(i32_load8_u, "i32.load8_u", 0x2d, 0) \
    X(i32_load16_s, "i32.load16_s", 0x2e, 1) \
    X(i32_load16_u, "i32.load16_u", 0x2f, 1) \
    X(i32_store, "i32.store", 0x36, 2) \
    X(i64_store, "i64.store", 0x37, 3) \
    X(f32_store, "f32.store", 0x38, 2) \
    X(f64_store, "f64.store", 0x39, 3) \
    X(i32_store8, "i32.store8", 0x3a, 0) \
    X(i32_store16, "i32.store16", 0x3b, 1)

// Builds a WebAssembly module, one function at a time: emitted instructions go to the function being built, and finalize
// assembles the module into `code`. The module imports env.memory (the host's linear memory) and env.table (its function
// table), so the functions read the VM's data directly and call C functions through their table indices.
class AssemblyBuilderWasm
{
public:
    explicit AssemblyBuilderWasm(LogBuilder* logger);

    // Module structure
    uint32_t typeIndex(std::initializer_list<WasmType> params, std::initializer_list<WasmType> results);
    uint32_t typeIndexOf(const std::vector<WasmType>& params, const std::vector<WasmType>& results);
    // Imports function `name` of module `module` with signature `type`: imports come before the functions the module defines,
    // in the function index space, so every import is declared before the first beginFunction
    uint32_t importFunction(const std::string& module, const std::string& name, uint32_t type);
    uint32_t beginFunction(uint32_t type, const std::string& name, bool exported);
    void endFunction();
    // Discards the function being built, as if beginFunction wasn't called
    void abandonFunction();
    // Discards the functions from index `first` on, the one being built included
    void abandonFunctionsFrom(uint32_t first);
    WasmLocal param(uint32_t i) const;
    WasmLocal addLocal(WasmType type, const char* name = nullptr);
    uint32_t functionCount() const;
    // The locals of the function being built, besides its parameters
    uint32_t localCount() const;
    // The bytes of the finished functions' bodies
    uint32_t bodySize() const;

    // Whether the engine running the module has tail calls (return_call): without them, functions aren't split into chunks
    bool tailCalls = true;

    // Structured control flow; each construct is closed by end()
    WasmLabel block();
    WasmLabel loop();
    WasmLabel if_();
    void else_();
    void end();
    void br(WasmLabel target);
    void br_if(WasmLabel target);
    void br_table(const std::vector<WasmLabel>& targets, WasmLabel otherwise);
    uint32_t controlDepth() const;

    // Calls
    void call(uint32_t function);
    // Tail call (the tail call proposal, Wasm 3.0): the callee replaces the caller's frame, and its results are the caller's
    void return_call(uint32_t function);
    void call_indirect(uint32_t type);

    // Locals and constants
    void local_get(WasmLocal local);
    void local_set(WasmLocal local);
    void local_tee(WasmLocal local);
    void i32_const(int32_t value);
    void i64_const(int64_t value);
    void f32_const(float value);
    void f64_const(double value);

#define LUAU_WASM_DECLARE_SIMPLE(name, text, opcode) void name();
    LUAU_WASM_SIMPLE_OPS(LUAU_WASM_DECLARE_SIMPLE)
    LUAU_WASM_SAT_OPS(LUAU_WASM_DECLARE_SIMPLE)
    LUAU_WASM_SIMD_OPS(LUAU_WASM_DECLARE_SIMPLE)
#undef LUAU_WASM_DECLARE_SIMPLE

#define LUAU_WASM_DECLARE_LANE(name, text, opcode, lanes) void name(uint8_t lane);
    LUAU_WASM_LANE_OPS(LUAU_WASM_DECLARE_LANE)
#undef LUAU_WASM_DECLARE_LANE

#define LUAU_WASM_DECLARE_MEMORY(name, text, opcode, align) void name(uint32_t offset = 0);
    LUAU_WASM_MEMORY_OPS(LUAU_WASM_DECLARE_MEMORY)
#undef LUAU_WASM_DECLARE_MEMORY

    void v128_load(uint32_t offset = 0);
    void v128_store(uint32_t offset = 0);
    // Lane `lane` of a v128 as an i32: lane 0 of a TValue is its pointer (wasm32), lane 3 its tag
    void i32x4_extract_lane(uint8_t lane);

    // Text output: a comment line in the function's listing
    void comment(const char* text);

    // Assembles the module into `code`; false if a function is still open or a construct isn't closed
    bool finalize();

    // Size of the code emitted so far: function bodies before finalize, the module after
    uint32_t getCodeSize() const;
    unsigned getInstructionCount() const;

    std::vector<uint8_t> code;
    std::vector<uint8_t> data; // unused: constants are immediates

    LogBuilder* logger = nullptr;

private:
    struct FunctionType
    {
        std::vector<WasmType> params;
        std::vector<WasmType> results;
    };

    struct Function
    {
        uint32_t type = 0;
        std::string name;
        bool exported = false;
        std::vector<WasmType> locals; // after the parameters
        std::vector<uint8_t> body;
    };

    struct FunctionImport
    {
        std::string module;
        std::string name;
        uint32_t type = 0;
    };

    struct OpenConstruct
    {
        uint32_t labelId;
        bool isIf;
    };

    void place(uint8_t byte);
    void placeU32(uint32_t value);
    void placeS32(int32_t value);
    void placeS64(int64_t value);
    void placeMemArg(uint32_t align, uint32_t offset);
    void placeSimple(uint8_t opcode, const char* text);
    void placeMemory(uint8_t opcode, const char* text, uint32_t align, uint32_t offset);
    uint32_t depthOf(WasmLabel target) const;
    WasmLabel open(uint8_t opcode, const char* text, bool isIf);
    void log(const char* format, ...) LUAU_PRINTF_ATTR(2, 3);
    std::string localName(WasmLocal local) const;
    const std::string& functionName(uint32_t function) const;

    std::vector<FunctionType> types;
    std::vector<FunctionImport> functionImports;
    std::vector<Function> functions; // the defined functions, which follow the imports in the index space
    Function* current = nullptr;
    std::vector<OpenConstruct> constructs;
    uint32_t nextLabelId = 0;
    uint32_t bodyBytes = 0; // total body bytes of finished functions
    unsigned instructionCount = 0;
};

} // namespace Wasm
} // namespace CodeGen
} // namespace Luau
