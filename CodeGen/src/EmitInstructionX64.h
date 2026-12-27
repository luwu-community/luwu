// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/RegisterX64.h"

#include <stdint.h>

namespace Luau
{
namespace CodeGen
{

struct Label;
struct ModuleHelpers;

namespace X64
{

class AssemblyBuilderX64;
struct IrRegAllocX64;

void emitInstCall(
    IrRegAllocX64& regs,
    AssemblyBuilderX64& build,
    ModuleHelpers& helpers,
    int ra,
    int nparams,
    int nresults,
    bool recordHit
);
void emitInstTailCall(IrRegAllocX64& regs, AssemblyBuilderX64& build, ModuleHelpers& helpers, int ra, int nparams);
void emitInstReturn(AssemblyBuilderX64& build, ModuleHelpers& helpers, int ra, int actualResults, bool functionVariadic);
void emitInstSetList(IrRegAllocX64& regs, AssemblyBuilderX64& build, int ra, int rb, int count, uint32_t index, int knownSize);
void emitInstForGLoop(IrRegAllocX64& regs, AssemblyBuilderX64& build, int ra, int aux, Label& loopRepeat);
void emitCopyStorageEntry(
    AssemblyBuilderX64& build,
    int ra,
    RegisterX64 storage,
    RegisterX64 slot,
    RegisterX64 temp,
    RegisterX64 mode,
    RegisterX64 fp
);

} // namespace X64
} // namespace CodeGen
} // namespace Luau
