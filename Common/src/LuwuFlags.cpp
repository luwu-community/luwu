// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/Common.h"

// Flags used by both Ast/Compiler/Analysis and VM/CodeGen. Those libraries don't link each other, but all of them
// link Common.

// Luwu Classes (rfcs/classes): enables classes. While it is on, the compiler emits WIP bytecode (version 200),
// whose format can still change.
LUAU_FASTFLAGVARIABLE(LuwuClasses)

// Luwu String Extensions (rfcs/string-extensions.md): trim, trimstart, trimend, startswith, endswith, contains, replace
// and split's maxpieces argument. Off, the string library is exactly upstream's. The compiler reads it to emit the
// startswith, endswith and contains fastcalls.
LUAU_FASTFLAGVARIABLE(LuwuStringExtensions)

// Luwu Unicode text handling: string.lowercase, uppercase, casefold, encoding, transcode, textsub and textlen, and
// utf8.graphemes, normalize, sub and reverse. In progress, and off means the libraries are exactly upstream's.
LUAU_FASTFLAGVARIABLE(DebugLuwuUnicodeText)

// Luwu Unicode Identifiers (rfcs/unicode-identifiers.md): names in .luwu files may use XID_Start and XID_Continue
// characters and are normalized to NFC. In progress; off, a non-ASCII name is a syntax error as upstream.
LUAU_FASTFLAGVARIABLE(DebugLuwuUnicodeIdentifiers)

// Luwu: the `@[inline(reason)]` attribute. The compiler weighs a marked function by a third of its size at its call sites,
// and a call it still can't inline is a compile error at the call. In progress, so a Debug flag.
LUAU_FASTFLAGVARIABLE(DebugLuwuEncourageInline)
