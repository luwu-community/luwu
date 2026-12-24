// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Label.h"

#include "lua.h"

namespace Luau
{
namespace CodeGen
{

constexpr unsigned kTValueSizeLog2 = 4;
constexpr unsigned kLuaNodeSizeLog2 = 5;

// TKey.tt and TKey.next are packed together in a bitfield
constexpr unsigned kOffsetOfTKeyTagNext = 12; // offsetof cannot be used on a bit field
constexpr unsigned kTKeyTagBits = 5;
constexpr unsigned kTKeyTagMask = (1 << kTKeyTagBits) - 1;

constexpr unsigned kOffsetOfInstructionC = 3;

// Luwu Tags (rfcs/tags.md): the payloads NEW_TAG_EXTRA leaves to the fallback: nil, which takes the field's default, and
// the ones luaY_settag boxes
constexpr uint8_t kTagPayloadsRefused[] = {
    LUA_TNIL,
#if LUA_VECTOR_DOUBLE == 0
    LUA_TVECTOR,
#endif
    LUA_TLIGHTUSERDATA,
    LUA_TTAG,
    LUA_TGCTAG,
};

// `storesNil` is for MAKE_TAG_EXTRA: it stores a nil payload
inline bool tagPayloadRefused(uint8_t tag, bool storesNil)
{
    if (tag == LUA_TNIL && storesNil)
        return false;

    for (uint8_t refused : kTagPayloadsRefused)
        if (tag == refused)
            return true;

    return false;
}

// Luwu Tags (rfcs/tags.md): a payload whose `extra` is its integer mode, which the tag keeps
inline bool tagPayloadHasMode(uint8_t tag)
{
    return tag == LUA_TINTEGER || tag == LUA_THEAPINTEGER;
}

constexpr unsigned kLimitedGprRegCount = 7;
constexpr unsigned kLimitedSimdRegCount = 6;

// Leaf functions that are placed in every module to perform common instruction sequences
struct ModuleHelpers
{
    // A64/X64
    Label exitContinueVm;
    Label exitNoContinueVm;
    Label exitCFunction; // X64: a C function gave a negative result, in eax
    Label exitContinueVmClearNativeFlag;
    Label updatePcAndContinueInVm; // no reentry
    Label return_;
    Label interrupt;

    // A64
    Label continueCall; // x0: closure
};

} // namespace CodeGen
} // namespace Luau
