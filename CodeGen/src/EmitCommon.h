// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include <vector>

#include "Luau/Label.h"

#include <cstdint>
#include <cstring>

namespace Luau
{
namespace CodeGen
{

inline uint64_t getDoubleBits(double value)
{
    uint64_t result;
    static_assert(sizeof(result) == sizeof(value), "Expecting double to be 64-bit");
    memcpy(&result, &value, sizeof(value));
    return result;
}

inline uint32_t getFloatBits(float value)
{
    uint32_t result;
    static_assert(sizeof(result) == sizeof(value), "Expecting float to be 32-bit");
    memcpy(&result, &value, sizeof(value));
    return result;
}

constexpr unsigned kTValueSizeLog2 = 4;
constexpr unsigned kLuaNodeSizeLog2 = 5;

// TKey.tt and TKey.next are packed together in a bitfield
constexpr unsigned kOffsetOfTKeyTagNext = 12; // offsetof cannot be used on a bit field
constexpr unsigned kTKeyTagBits = 4;
constexpr unsigned kTKeyTagMask = (1 << kTKeyTagBits) - 1;

constexpr unsigned kOffsetOfInstructionC = 3;

constexpr unsigned kLimitedGprRegCount = 7;
constexpr unsigned kLimitedSimdRegCount = 6;

// Leaf functions that are placed in every module to perform common instruction sequences
struct ModuleHelpers
{
    // A64/X64
    Label exitContinueVm;
    Label exitNoContinueVm;
    Label exitContinueVmClearNativeFlag;
    Label updatePcAndContinueInVm; // no reentry
    Label return_;
    Label interrupt;

    // A64
    Label continueCall; // x0: closure

    // Wasm: functions of the module (see CodeGenWasm.cpp)
    uint32_t wasmExitContinueVm = ~0u;      // (L, code, pc) -> 1, after setting L->ci->savedpc and clearing its native flag
    uint32_t wasmExitClearNativeFlag = ~0u; // (L) -> 1, after clearing L->ci's native flag
    uint32_t wasmReturn = ~0u;              // (L, res, n) -> WasmExit, after returning n results from res
    uint32_t wasmInterrupt = ~0u;           // (L, code, pc) -> 0 to go on, else the WasmExit to leave with
    // The numbers the function lowered last keeps in its proto's exec data, as TValues after its segments
    std::vector<double> wasmNumberConstants;
};

} // namespace CodeGen
} // namespace Luau
