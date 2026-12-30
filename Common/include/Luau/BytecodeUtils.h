// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Bytecode.h"
#include "Luau/Common.h"

#include <stdint.h>

namespace Luau
{

inline int getOpLength(LuauOpcode op)
{
    switch (op)
    {
    case LOP_GETGLOBAL:
    case LOP_SETGLOBAL:
    case LOP_GETIMPORT:
    case LOP_GETTABLEKS:
    case LOP_SETTABLEKS:
    case LOP_NAMECALL:
    case LOP_JUMPIFEQ:
    case LOP_JUMPIFLE:
    case LOP_JUMPIFLT:
    case LOP_JUMPIFNOTEQ:
    case LOP_JUMPIFNOTLE:
    case LOP_JUMPIFNOTLT:
    case LOP_NEWTABLE:
    case LOP_SETLIST:
    case LOP_FORGLOOP:
    case LOP_LOADKX:
    case LOP_FASTCALL2:
    case LOP_FASTCALL2K:
    case LOP_FASTCALL3:
    case LOP_JUMPXEQKNIL:
    case LOP_JUMPXEQKB:
    case LOP_JUMPXEQKN:
    case LOP_JUMPXEQKS:
    case LOP_GETUDATAKS:
    case LOP_SETUDATAKS:
    case LOP_NAMECALLUDATA:
    case LOP_NEWCLASSMEMBER:
    case LOP_CALLFB:
    case LOP_CMPPROTO:
    case LOP_JUMPXISA:
    case LOP_CHECKSELFCLASS:
    case LOP_NEWOBJECT:
    case LOP_GETOBJECTMEMBER:
    case LOP_SETOBJECTMEMBER:
    case LOP_GETQUALIFIED:
    case LOP_GETTABLEBUNDLE:
    case LOP_SETTABLEBUNDLE:
    case LOP_JUMPXTYPE:
    case LOP_JUMPXMATCH:
    case LOP_SETQUALIFIED:
    case LOP_DECLARETAG:
    case LOP_GLOBDESTRUCTURE:
        return 2;

    default:
        return 1;
    }
}

inline bool isFastCall(LuauOpcode op)
{
    switch (op)
    {
    case LOP_FASTCALL:
    case LOP_FASTCALL1:
    case LOP_FASTCALL2:
    case LOP_FASTCALL2K:
    case LOP_FASTCALL3:
        return true;

    default:
        return false;
    }
}

inline bool isJumpD(LuauOpcode op)
{
    switch (op)
    {
    case LOP_JUMP:
    case LOP_JUMPIF:
    case LOP_JUMPIFNOT:
    case LOP_JUMPIFEQ:
    case LOP_JUMPIFLE:
    case LOP_JUMPIFLT:
    case LOP_JUMPIFNOTEQ:
    case LOP_JUMPIFNOTLE:
    case LOP_JUMPIFNOTLT:
    case LOP_FORNPREP:
    case LOP_FORNLOOP:
    case LOP_FORGPREP:
    case LOP_FORGLOOP:
    case LOP_FORGPREP_INEXT:
    case LOP_FORGPREP_NEXT:
    case LOP_JUMPBACK:
    case LOP_JUMPXEQKNIL:
    case LOP_JUMPXEQKB:
    case LOP_JUMPXEQKN:
    case LOP_JUMPXEQKS:
    case LOP_CMPPROTO:
    case LOP_JUMPXISA:
    case LOP_INITTRAITS:
    case LOP_JUMPXTYPE:
    case LOP_JUMPXMATCH:
        return true;

    default:
        return false;
    }
}

inline bool isSkipC(LuauOpcode op)
{
    switch (op)
    {
    case LOP_LOADB:
        return true;

    default:
        return false;
    }
}

// Luwu structured runtime errors: the variable that the compiler folded into a LOADNIL and named in the D operand
struct FoldedName
{
    int constant; // the index of the name's string constant, or -1
    bool isUpvalue;
};

inline FoldedName getFoldedName(uint32_t insn)
{
    int encoded = int(insn >> 16);
    return {encoded / 2 - 1, encoded % 2 != 0};
}

// The D of a LOADNIL for getFoldedName, or 0 when the constant's index doesn't fit
inline int16_t encodeFoldedName(int constant, bool isUpvalue)
{
    int encoded = (constant + 1) * 2 + int(isUpvalue);
    return encoded <= 0xffff ? int16_t(uint16_t(encoded)) : int16_t(0);
}

inline int getJumpTarget(uint32_t insn, uint32_t pc)
{
    LuauOpcode op = LuauOpcode(LUAU_INSN_OP(insn));

    if (isJumpD(op))
        return int(pc + LUAU_INSN_D(insn) + 1);
    else if (isFastCall(op))
        return int(pc + LUAU_INSN_C(insn) + 2);
    else if (isSkipC(op) && LUAU_INSN_C(insn))
        return int(pc + LUAU_INSN_C(insn) + 1);
    else if (op == LOP_JUMPX)
        return int(pc + LUAU_INSN_E(insn) + 1);
    else
        return -1;
}

inline bool isFallthrough(LuauOpcode op, uint8_t skipC = 0)
{
    switch (op)
    {
    case LOP_LOADB:
        return skipC == 0;
    case LOP_RETURN:
    case LOP_TAILCALL:
    case LOP_JUMP:
    case LOP_JUMPBACK:
    case LOP_JUMPX:
    case LOP_FORGPREP:
    case LOP_FORGPREP_NEXT:
    case LOP_FORGPREP_INEXT:
        return false;
    default:
        return true;
    }
}

inline bool isLoopJump(LuauOpcode op)
{
    switch (op)
    {
    case LOP_JUMPBACK:
    case LOP_FORGLOOP:
    case LOP_FORNLOOP:
        return true;
    default:
        return false;
    }
}

// The name dumps give an LBC_TYPE_*. It ignores LBC_TYPE_OPTIONAL_BIT. A tagged userdata type is "userdata" here. Its name is in
// the embedder's list of userdata types.
// allow(similar-code): the others turn names into types or types into VM tags
inline const char* getBytecodeTypeName(uint8_t type)
{
    type = type & ~LBC_TYPE_OPTIONAL_BIT;

    if (type >= LBC_TYPE_TAGGED_USERDATA_BASE && type < LBC_TYPE_TAGGED_USERDATA_END)
        return "userdata";

    switch (type)
    {
    case LBC_TYPE_NIL:
        return "nil";
    case LBC_TYPE_BOOLEAN:
        return "boolean";
    case LBC_TYPE_NUMBER:
        return "number";
    case LBC_TYPE_INTEGER:
        return "integer";
    case LBC_TYPE_STRING:
        return "string";
    case LBC_TYPE_TABLE:
        return "table";
    case LBC_TYPE_FUNCTION:
        return "function";
    case LBC_TYPE_THREAD:
        return "thread";
    case LBC_TYPE_USERDATA:
        return "userdata";
    case LBC_TYPE_VECTOR:
        return "vector";
    case LBC_TYPE_BUFFER:
        return "buffer";
    case LBC_TYPE_SYMNONE:
        return "none";
    case LBC_TYPE_CLASS:
        return "class";
    case LBC_TYPE_OBJECT:
        return "object";
    case LBC_TYPE_ANY:
        return "any";
    }

    LUAU_ASSERT(!"Unhandled type in getBytecodeTypeName");
    return nullptr;
}

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the name `type()` gives for an LBC_TYPE_* that JUMPXTYPE
// tests, or null when JUMPXTYPE can't test it
// allow(similar-code): it calls getBytecodeTypeName, which also names types JUMPXTYPE can't test
inline const char* getJumpxTypeName(uint8_t type)
{
    switch (type)
    {
    case LBC_TYPE_BOOLEAN:
    case LBC_TYPE_NUMBER:
    case LBC_TYPE_INTEGER:
    case LBC_TYPE_STRING:
    case LBC_TYPE_TABLE:
    case LBC_TYPE_FUNCTION:
    case LBC_TYPE_THREAD:
    case LBC_TYPE_USERDATA:
    case LBC_TYPE_VECTOR:
    case LBC_TYPE_BUFFER:
    case LBC_TYPE_OBJECT:
    case LBC_TYPE_SYMNONE:
        return getBytecodeTypeName(type);
    default:
        return nullptr;
    }
}
} // namespace Luau
