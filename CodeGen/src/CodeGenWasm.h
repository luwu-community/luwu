// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/CodeGenCommon.h"

#include <stdint.h>
#include <vector>

struct lua_State;
struct Proto;

namespace Luau
{
namespace CodeGen
{

struct LogBuilder;
struct ModuleHelpers;

namespace Wasm
{

class AssemblyBuilderWasm;

// Declares the module's helper functions (ModuleHelpers::wasm*) as imports from the common module, before the module's own
// functions
void assembleHelpers(LogBuilder* logger, AssemblyBuilderWasm& build, ModuleHelpers& helpers);

// Builds the common module, which defines and exports the helpers assembleHelpers imports
void assembleCommonModule(LogBuilder* logger, AssemblyBuilderWasm& build);

} // namespace Wasm

#if defined(CODEGEN_TARGET_WASM)
struct NativeContext;
struct CompilationOptions;
struct CompilationStats;
struct CompilationResult;

namespace Wasm
{

// Compiles protos to one WebAssembly module, instantiates it and binds the functions it has to their protos, which then
// start at codeEntry (LOP_NATIVECALL)
CompilationResult compileModule(const std::vector<Proto*>& protos, const CompilationOptions& options, CompilationStats* stats, const uint32_t* codeEntry);

// Runs proto's function from L->ci->savedpc: the VM's enter callback. Returns 1 to continue in the VM, 0 to stop.
int enter(lua_State* L, Proto* proto, NativeContext* context);

// Frees what compileModule bound to proto: its exec data, and its slot in the function table
void destroyFunction(Proto* proto);

// Frees proto's slot in the function table, so native code doesn't run it again (its exec data stays)
void releaseFunction(Proto* proto);

// Whether the engine has WebAssembly SIMD, which the generated code needs, and tail calls, which split functions need
bool hasSimd();
bool hasTailCalls();

} // namespace Wasm
#endif

} // namespace CodeGen
} // namespace Luau
