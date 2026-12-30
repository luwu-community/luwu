// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/BytecodeDump.h"

namespace Luau
{
namespace Bytecode
{

int decomposeImportId(uint32_t ids, int32_t& id0, int32_t& id1, int32_t& id2)
{
    int count = ids >> 30;
    id0 = count > 0 ? int(ids >> 20) & 1023 : -1;
    id1 = count > 1 ? int(ids >> 10) & 1023 : -1;
    id2 = count > 2 ? int(ids) & 1023 : -1;
    return count;
}

const char* getBlockEdgeKindName(BcBlockEdgeKind kind)
{
    switch (kind)
    {
    case BcBlockEdgeKind::Branch:
        return "branch";
    case BcBlockEdgeKind::Fallthrough:
        return "fallthrough";
    case BcBlockEdgeKind::Loop:
        return "loop";
    }

    LUAU_ASSERT(!"unknown BcBlockEdgeKind");
    return "unknown";
}

const char* getLuauOpcodeName(LuauOpcode cmd)
{
    switch (cmd)
    {
    case LOP_LOADNIL:
        return "LOADNIL";
    case LOP_LOADB:
        return "LOADB";
    case LOP_LOADN:
        return "LOADN";
    case LOP_LOADK:
        return "LOADK";
    case LOP_MOVE:
        return "MOVE";
    case LOP_GETGLOBAL:
        return "GETGLOBAL";
    case LOP_SETGLOBAL:
        return "SETGLOBAL";
    case LOP_GETUPVAL:
        return "GETUPVAL";
    case LOP_SETUPVAL:
        return "SETUPVAL";
    case LOP_CLOSEUPVALS:
        return "CLOSEUPVALS";
    case LOP_GETIMPORT:
        return "GETIMPORT";
    case LOP_GETTABLE:
        return "GETTABLE";
    case LOP_SETTABLE:
        return "SETTABLE";
    case LOP_GETTABLEKS:
        return "GETTABLEKS";
    case LOP_SETTABLEKS:
        return "SETTABLEKS";
    case LOP_GETTABLEN:
        return "GETTABLEN";
    case LOP_SETTABLEN:
        return "SETTABLEN";
    case LOP_NEWCLOSURE:
        return "NEWCLOSURE";
    case LOP_NAMECALL:
        return "NAMECALL";
    case LOP_CALL:
        return "CALL";
    case LOP_CALLFB:
        return "CALLFB";
    case LOP_RETURN:
        return "RETURN";
    case LOP_JUMP:
        return "JUMP";
    case LOP_JUMPIF:
        return "JUMPIF";
    case LOP_JUMPIFNOT:
        return "JUMPIFNOT";
    case LOP_JUMPIFEQ:
        return "JUMPIFEQ";
    case LOP_JUMPIFLE:
        return "JUMPIFLE";
    case LOP_JUMPIFLT:
        return "JUMPIFLT";
    case LOP_JUMPIFNOTEQ:
        return "JUMPIFNOTEQ";
    case LOP_JUMPIFNOTLE:
        return "JUMPIFNOTLE";
    case LOP_JUMPIFNOTLT:
        return "JUMPIFNOTLT";
    case LOP_ADD:
        return "ADD";
    case LOP_SUB:
        return "SUB";
    case LOP_MUL:
        return "MUL";
    case LOP_DIV:
        return "DIV";
    case LOP_IDIV:
        return "IDIV";
    case LOP_MOD:
        return "MOD";
    case LOP_POW:
        return "POW";
    case LOP_ADDK:
        return "ADDK";
    case LOP_SUBK:
        return "SUBK";
    case LOP_MULK:
        return "MULK";
    case LOP_DIVK:
        return "DIVK";
    case LOP_IDIVK:
        return "IDIVK";
    case LOP_MODK:
        return "MODK";
    case LOP_POWK:
        return "POWK";
    case LOP_SUBRK:
        return "SUBRK";
    case LOP_DIVRK:
        return "DIVRK";
    case LOP_AND:
        return "AND";
    case LOP_OR:
        return "OR";
    case LOP_ANDK:
        return "ANDK";
    case LOP_ORK:
        return "ORK";
    case LOP_CONCAT:
        return "CONCAT";
    case LOP_NOT:
        return "NOT";
    case LOP_MINUS:
        return "MINUS";
    case LOP_LENGTH:
        return "LENGTH";
    case LOP_NEWTABLE:
        return "NEWTABLE";
    case LOP_DUPTABLE:
        return "DUPTABLE";
    case LOP_SETLIST:
        return "SETLIST";
    case LOP_FORNPREP:
        return "FORNPREP";
    case LOP_FORNLOOP:
        return "FORNLOOP";
    case LOP_FORGPREP:
        return "FORGPREP";
    case LOP_FORGLOOP:
        return "FORGLOOP";
    case LOP_FORGPREP_INEXT:
        return "FORGPREP_INEXT";
    case LOP_FORGPREP_NEXT:
        return "FORGPREP_NEXT";
    case LOP_GETVARARGS:
        return "GETVARARGS";
    case LOP_DUPCLOSURE:
        return "DUPCLOSURE";
    case LOP_PREPVARARGS:
        return "PREPVARARGS";
    case LOP_BREAK:
        return "BREAK";
    case LOP_JUMPBACK:
        return "JUMPBACK";
    case LOP_LOADKX:
        return "LOADKX";
    case LOP_JUMPX:
        return "JUMPX";
    case LOP_FASTCALL:
        return "FASTCALL";
    case LOP_FASTCALL1:
        return "FASTCALL1";
    case LOP_FASTCALL2:
        return "FASTCALL2";
    case LOP_FASTCALL2K:
        return "FASTCALL2K";
    case LOP_FASTCALL3:
        return "FASTCALL3";
    case LOP_COVERAGE:
        return "COVERAGE";
    case LOP_CAPTURE:
        return "CAPTURE";
    case LOP_JUMPXEQKNIL:
        return "JUMPXEQKNIL";
    case LOP_JUMPXEQKB:
        return "JUMPXEQKB";
    case LOP_JUMPXEQKN:
        return "JUMPXEQKN";
    case LOP_JUMPXEQKS:
        return "JUMPXEQKS";
    case LOP_GETUDATAKS:
        return "GETUDATAKS";
    case LOP_SETUDATAKS:
        return "SETUDATAKS";
    case LOP_NAMECALLUDATA:
        return "NAMECALLUDATA";
    case LOP_NEWCLASSMEMBER:
        return "NEWCLASSMEMBER";
    case LOP_CMPPROTO:
        return "CMPPROTO";
    case LOP_NOP:
        return "NOP";
    case LOP_NATIVECALL:
        return "NATIVECALL";
    case LOP_CHECKSELFCLASS:
        return "CHECKSELFCLASS";
    case LOP_JUMPXISA:
        return "JUMPXISA";
    case LOP_NEWOBJECT:
        return "NEWOBJECT";
    case LOP_GETOBJECTMEMBER:
        return "GETOBJECTMEMBER";
    case LOP_SETOBJECTMEMBER:
        return "SETOBJECTMEMBER";
    case LOP_INITTRAITS:
        return "INITTRAITS";
    case LOP_PRESIZETABLE:
        return "PRESIZETABLE";
    case LOP_APPENDTABLE:
        return "APPENDTABLE";
    case LOP_WRAPRESULT:
        return "WRAPRESULT";
    case LOP_RESULTGET:
        return "RESULTGET";
    case LOP_GETQUALIFIED:
        return "GETQUALIFIED";
    case LOP_JUMPXTYPE:
        return "JUMPXTYPE";
    case LOP_JUMPXMATCH:
        return "JUMPXMATCH";
    case LOP_GETTABLEBUNDLE:
        return "GETTABLEBUNDLE";
    case LOP_SETTABLEBUNDLE:
        return "SETTABLEBUNDLE";
    case LOP_SETQUALIFIED:
        return "SETQUALIFIED";
    case LOP_GETPOSITIONAL:
        return "GETPOSITIONAL";
    case LOP_PUSH:
        return "PUSH";
    case LOP_POP:
        return "POP";
    case LOP_OKTEST:
        return "OKTEST";
    case LOP_TAILCALL:
        return "TAILCALL";
    case LOP_SETPOSITIONAL:
        return "SETPOSITIONAL";
    case LOP_DECLARETAG:
        return "DECLARETAG";
    case LOP_MAKETAG:
        return "MAKETAG";
    case LOP_GETCLOSUREUPVAL:
        return "GETCLOSUREUPVAL";
    default:
        LUAU_ASSERT(!"Unsupported opcode");
        return "unknown";
    }
}

void toString(ToStringContext& ctx, const BcImm& imm)
{
    switch (imm.kind)
    {
    case BcImmKind::Boolean:
        formatAppend(ctx.result, "%s", imm.valueBoolean ? "true" : "false");
        break;
    case BcImmKind::Int:
        formatAppend(ctx.result, "%d", imm.valueInt);
        break;
    case BcImmKind::Import:
        formatAppend(ctx.result, "%u", imm.valueImport);
        break;
    }
}

void toString(ToStringContext& ctx, BcFunction<BcVmConst>& function, const BcVmConst& data, bool detailed)
{
    switch (data.kind)
    {
    case BcVmConstKind::Nil:
        formatAppend(ctx.result, "nil");
        break;
    case BcVmConstKind::Boolean:
        formatAppend(ctx.result, "%s", data.valueBoolean ? "true" : "false");
        break;
    case BcVmConstKind::Number:
        formatAppend(ctx.result, "%.17g", data.valueNumber);
        break;
    case BcVmConstKind::Vectorf:
        if (data.valueVectorf[3] == 0.0f)
            formatAppend(ctx.result, "%.9g, %.9g, %.9g", data.valueVectorf[0], data.valueVectorf[1], data.valueVectorf[2]);
        else
            formatAppend(ctx.result, "%.9g, %.9g, %.9g, %.9g", data.valueVectorf[0], data.valueVectorf[1], data.valueVectorf[2], data.valueVectorf[3]);
        break;
    case BcVmConstKind::Vectord:
        if (data.valueVectord[3] == 0.0)
            formatAppend(ctx.result, "%.17g, %.17g, %.17g", data.valueVectord[0], data.valueVectord[1], data.valueVectord[2]);
        else
            formatAppend(ctx.result, "%.17g, %.17g, %.17g, %.17g", data.valueVectord[0], data.valueVectord[1], data.valueVectord[2], data.valueVectord[3]);
        break;
    case BcVmConstKind::String:
        if (isPrintable(data.valueString))
        {
            if (data.valueString.length() < 32)
                formatAppend(ctx.result, "'%.*s'", int(data.valueString.length()), data.valueString.data());
            else
                formatAppend(ctx.result, "'%.*s'...", 32, data.valueString.data());
        }
        else
        {
            formatAppend(ctx.result, "'");

            for (size_t i = 0; i < data.valueString.length() && i < 32; ++i)
            {
                if (unsigned(data.valueString[i]) < ' ')
                    formatAppend(ctx.result, "\\x%02X", uint8_t(data.valueString[i]));
                else
                    formatAppend(ctx.result, "%c", data.valueString[i]);
            }

            if (data.valueString.length() >= 32)
                formatAppend(ctx.result, "'...");
            else
                formatAppend(ctx.result, "'");
        }
        break;
    case BcVmConstKind::Import:
    {
        int32_t id0 = -1, id1 = -1, id2 = -1;
        if (int count = decomposeImportId(data.valueImport, id0, id1, id2))
        {
            {
                const BcVmConst& id = function.constants[id0];
                LUAU_ASSERT(id.kind == BcVmConstKind::String);
                formatAppend(ctx.result, "%.*s", int(id.valueString.length()), id.valueString.data());
            }

            if (count > 1)
            {
                const BcVmConst& id = function.constants[id1];
                LUAU_ASSERT(id.kind == BcVmConstKind::String);
                formatAppend(ctx.result, ".%.*s", int(id.valueString.length()), id.valueString.data());
            }

            if (count > 2)
            {
                const BcVmConst& id = function.constants[id2];
                LUAU_ASSERT(id.kind == BcVmConstKind::String);
                formatAppend(ctx.result, ".%.*s", int(id.valueString.length()), id.valueString.data());
            }
        }
    }
    break;
    case BcVmConstKind::Table:
        // TODO: detailed mode
        formatAppend(ctx.result, "{...}");
        break;
    case BcVmConstKind::Closure:
        // TODO: detailed mode
        formatAppend(ctx.result, "%u", data.valueClosure);
        break;
    case BcVmConstKind::Integer:
        formatAppend(ctx.result, "%lldi", (long long)data.valueInteger);
        break;
    case BcVmConstKind::ClassShape:
    {
        const BytecodeBuilder::ClassShape& cs = function.classShapes[data.valueClassShape];
        const BcVmConst& className = function.constants[cs.className];
        LUAU_ASSERT(className.kind == BcVmConstKind::String);
        std::string_view str = className.valueString;
        LUAU_ASSERT(isPrintable(className.valueString));
        formatAppend(ctx.result, "class %.*s (props: %zu, methods: %zu)", int(str.length()), str.data(), cs.propertyNames.size(), cs.methodNames.size());

        // TODO: detailed mode
        break;
    }
    }
}

void toString(ToStringContext& ctx, BcFunction<TValue*>& function, TValue* data, bool detailed)
{
    // TODO: runtime representation like in dumpConstant from RuntimeBytecodeBuilder.h
}

std::string dump(BcFunction<BcVmConst>& function)
{
    std::string result = toString(function, true);

    printf("%s\n", result.c_str());

    return result;
}

std::string dump(BcFunction<TValue*>& function)
{
    std::string result = toString(function, true);

    printf("%s\n", result.c_str());

    return result;
}

} // namespace Bytecode
} // namespace Luau
