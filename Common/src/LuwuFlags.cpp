// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/Common.h"

// Flags used by both Ast/Compiler/Analysis and VM/CodeGen. Those libraries don't link each other, but all of them
// link Common.

// Luwu Classes (rfcs/classes): enables classes. While it is on, the compiler emits WIP bytecode (version 200),
// whose format can still change.
LUAU_FASTFLAGVARIABLE(LuwuClasses)

// Luwu: the `@[inline(reason)]` attribute. The compiler weighs a marked function by a third of its size at its call sites,
// and a call it still can't inline is a compile error at the call. In progress, so a Debug flag.
LUAU_FASTFLAGVARIABLE(DebugLuwuEncourageInline)

// Luwu runtime types library: opens the `types` global at runtime with the values `v.type` gives for primitive types.
// In progress, so a Debug flag. Off, `types` is nil at runtime as it is in upstream Luau.
LUAU_FASTFLAGVARIABLE(DebugLuwuRuntimeTypesLibrary)

// Luwu runtime types library: gates type checking from a runtime. That is the Analysis C API (luaanalysis.h) now, and
// the `types` library's checker functions (`types.check`, `types.parse`, `types.analyze`) later. In progress, so a
// Debug flag. Off, `luwu_analysis_new` gives NULL.
LUAU_FASTFLAGVARIABLE(DebugLuwuRuntimeAnalysis)

// Luwu: `debug.fflags`, which lists the boolean fast flags and whether each is on. In progress, so a Debug flag; off,
// `debug` has no `fflags` as in upstream Luau.
LUAU_FASTFLAGVARIABLE(DebugLuwuFFlagsReflection)
