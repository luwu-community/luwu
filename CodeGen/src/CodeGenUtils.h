// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "lobject.h"

namespace Luau
{
namespace CodeGen
{

bool forgLoopTableIter(lua_State* L, LuaTable* h, int index, TValue* ra);
// Luwu Tags (rfcs/tags.md): luaC_barriertag for a tag native code holds as its parts
void barrierTag(lua_State* L, uint64_t value, int extra, int tag);
bool forgLoopNodeIter(lua_State* L, LuaTable* h, int index, TValue* ra);
int forgLoopNonTableFallback(lua_State* L, int insnA, int aux);
bool forgLoopNonTableFallback_DEPRECATED(lua_State* L, int insnA, int aux);

int invokeFastMethod(lua_State* L, LuauObject* object, uint32_t pcpos, int ra, int nargs, int nresults);

void forgPrepXnextFallback(lua_State* L, TValue* ra, int pc);

Closure* callProlog(lua_State* L, TValue* ra, StkId argtop, int nresults);
void callEpilogC(lua_State* L, int nresults, int n);

Udata* newUserdata(lua_State* L, size_t s, int tag);
LuauVector* newVector(lua_State* L, double x, double y, double z);

void getImport(lua_State* L, StkId res, unsigned id, unsigned pc);

#define CALL_FALLBACK_YIELD 1

Closure* callFallback(lua_State* L, StkId ra, StkId argtop, int nresults);
Closure* tailcallFallback(lua_State* L, StkId ra, StkId argtop);

Closure* callPrologRecordHit(lua_State* L, TValue* ra, StkId argtop, int nresults);
Closure* callFallbackRecordHit(lua_State* L, StkId ra, StkId argtop, int nresults);

const Instruction* executeGETGLOBAL(lua_State* L, const Instruction* pc, StkId base, TValue* k);
const Instruction* executeSETGLOBAL(lua_State* L, const Instruction* pc, StkId base, TValue* k);
const Instruction* executeGETTABLEKS(lua_State* L, const Instruction* pc, StkId base, TValue* k);
const Instruction* executeSETTABLEKS(lua_State* L, const Instruction* pc, StkId base, TValue* k);
const Instruction* executeNAMECALL(lua_State* L, const Instruction* pc, StkId base, TValue* k);
const Instruction* executeSETLIST(lua_State* L, const Instruction* pc, StkId base, TValue* k);
const Instruction* executeFORGPREP(lua_State* L, const Instruction* pc, StkId base, TValue* k);
const Instruction* executeNEWOBJECT(lua_State* L, const Instruction* pc, StkId base, TValue* k);
const Instruction* executeNEWCLASSMEMBER(lua_State* L, const Instruction* pc, StkId base, TValue* k);
const Instruction* executeINITTRAITS(lua_State* L, const Instruction* pc, StkId base, TValue* k);
const Instruction* executePRESIZETABLE(lua_State* L, const Instruction* pc, StkId base, TValue* k);
const Instruction* executeDECLARETAG(lua_State* L, const Instruction* pc, StkId base, TValue* k);
const Instruction* executeGETQUALIFIED(lua_State* L, const Instruction* pc, StkId base, TValue* k);
const Instruction* executeGETPOSITIONAL(lua_State* L, const Instruction* pc, StkId base, TValue* k);
const Instruction* executeSETPOSITIONAL(lua_State* L, const Instruction* pc, StkId base, TValue* k);
const Instruction* executeTABLEBUNDLE(lua_State* L, const Instruction* pc, StkId base, TValue* k);
const Instruction* executeSETQUALIFIED(lua_State* L, const Instruction* pc, StkId base, TValue* k);
const Instruction* executePUSH(lua_State* L, const Instruction* pc, StkId base, TValue* k);
const Instruction* executePOP(lua_State* L, const Instruction* pc, StkId base, TValue* k);
const Instruction* executeWRAPRESULT(lua_State* L, const Instruction* pc, StkId base, TValue* k);
const Instruction* executeGETQUALIFIED(lua_State* L, const Instruction* pc, StkId base, TValue* k);
void executeGETVARARGSMultRet(lua_State* L, const Instruction* pc, StkId base, int rai);
void executeGETVARARGSConst(lua_State* L, StkId base, int rai, int b);
const Instruction* executeDUPCLOSURE(lua_State* L, const Instruction* pc, StkId base, TValue* k);
const Instruction* executePREPVARARGS(lua_State* L, const Instruction* pc, StkId base, TValue* k);

} // namespace CodeGen
} // namespace Luau
