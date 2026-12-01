// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/Common.h"

// Flags used by both Ast/Compiler/Analysis and VM/CodeGen. Those libraries don't link each other, but all of them
// link Common.

// Luwu Classes (rfcs/classes): enables classes. While it is on, the compiler emits WIP bytecode (version 200),
// whose format can still change.
LUAU_FASTFLAGVARIABLE(LuwuClasses)

// Luwu: hashes strings longer than 16 bytes with Luau::fastStringHash (Luau/StringHash.h) instead of upstream's hash, in
// the VM and in the slot hints the compiler writes into bytecode. A VM reads it once when it's created. Turning it off
// brings back upstream's hash, and with it upstream's `pairs` order for long string keys.
LUAU_FASTFLAGVARIABLE(LuwuFastStringHash)

// Luwu: the `@[inline(reason)]` attribute. The compiler weighs a marked function by a third of its size at its call sites,
// and a call it still can't inline is a compile error at the call. In progress, so a Debug flag.
LUAU_FASTFLAGVARIABLE(DebugLuwuEncourageInline)
