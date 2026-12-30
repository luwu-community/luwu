// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/LuwuFlags.h"

#include "Luau/Common.h"

// Flags used by both Ast/Compiler/Analysis and VM/CodeGen. Those libraries don't link each other, but all of them
// link Common.

// Luwu Classes (rfcs/classes): enables classes. While it is on, the compiler emits WIP bytecode (version 200),
// whose format can still change.
LUAU_FASTFLAGVARIABLE(LuwuClasses)

// Luwu Traits (rfcs/classes/traits.md): enables `trait` declarations and `implements` (in progress). Needs LuwuClasses.
LUAU_FASTFLAGVARIABLE(LuwuTraits)

// Luwu Destructuring (rfcs/destructuring.md): `.{x, y}` and `.(x, y)` patterns. The parser gates the syntax, and while it
// is on the compiler emits WIP bytecode (version 200), which positional patterns need for LOP_GETPOSITIONAL.
LUAU_FASTFLAGVARIABLE(LuwuDestructuring)

// Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): `{ for ... in ... when ... give item }` (in progress). While it
// is on, the compiler emits WIP bytecode (version 200), which has LOP_PRESIZETABLE.
LUAU_FASTFLAGVARIABLE(LuwuTableComprehensions)

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `match` and the `is` and `implements` patterns (in
// progress). While it is on, the compiler emits WIP bytecode (version 200), which has LOP_JUMPXTYPE and LOP_JUMPXMATCH.
LUAU_FASTFLAGVARIABLE(DebugLuwuMatchExpressions)

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): every AstVisitor visits the clauses a pattern makes unless
// it opts out, so a new visitor sees every local a pattern binds with its declaration. Tools that work on the source opt
// out.
LUAU_FASTFLAGVARIABLE(LuwuVisitPatternClauses)

// Luwu Push and Pop Operators (rfcs/push-pop-operators.md): `target <+ values` and `<-container` (in progress). While it
// is on, the compiler emits WIP bytecode (version 200), which has LOP_PUSH and LOP_POP.
LUAU_FASTFLAGVARIABLE(DebugLuwuPoperators)

// Luwu: Luau modules (a `.luau` file) accept upstream Luau's class syntax and see upstream's `class` library: members
// without an access specifier are public, `class.classof` instead of `class.of`. Luwu's classes run underneath, so it
// also needs LuwuClasses. Off by default: it is how far upstream classes and Luwu classes overlap, still being worked out.
LUAU_FASTFLAGVARIABLE(DebugLuwuLuauClassCompat)
// Upstream Luau's class flags. Luwu replaced them with LuwuClasses; an embedder that sets them asks for upstream
// classes, which turns on DebugLuwuLuauClassCompat (luauClassCompat).
LUAU_FASTFLAGVARIABLE(DebugLuauUserDefinedClasses)
LUAU_FASTFLAGVARIABLE(DebugLuauUserDefinedClassesRuntime)

namespace Luau
{

bool luauClassCompat()
{
    return FFlag::DebugLuwuLuauClassCompat || FFlag::DebugLuauUserDefinedClasses || FFlag::DebugLuauUserDefinedClassesRuntime;
}

} // namespace Luau

// Luwu String Extensions (rfcs/string-extensions.md): trim, trimstart, trimend, cutstart, cutend, startswith, endswith,
// contains, replace, and split's maxpieces argument. With the flag off, you get exactly upstream's string library. The
// compiler also reads the flag to emit the startswith, endswith, and contains fastcalls.
LUAU_FASTFLAGVARIABLE(LuwuStringExtensions)

// Luwu builtin classes: standard library classes written in C++, in the VM and in Analysis's builtin definitions. So far
// that's the `collections` library (`OrderedMap`, `Vec`, `VecDeque`). A prototype whose API can still change. Needs
// LuwuClasses.
LUAU_FASTFLAGVARIABLE(DebugLuwuBuiltinClasses)

// Luwu try expressions: `try expr` gives an `Ok` or an `Err`, and the `Ok`, `Err`, `Some` and `None` globals exist. A
// Debug flag while it's in progress: a function containing `try` doesn't compile to native code yet. Needs LuwuClasses
// and LuwuNonePrimitive. The parser gates the syntax, and while it is on the compiler emits WIP bytecode (version 200),
// which holds the protected ranges.
LUAU_FASTFLAGVARIABLE(DebugLuwuTryExpressions)

// Luwu Integers (rfcs/integers.md): integer literals (`7int`, `255u8`), integer arithmetic and the `integer` library. A
// Debug flag while it's in progress. The parser gates the syntax, and while it is on the compiler emits WIP bytecode
// (version 200), whose integer constants carry their mode.
LUAU_FASTFLAGVARIABLE(DebugLuwuIntegers)

// Luwu ok operators: `a ? b`, `x ?= v` and the `?.`, `?:` and `?[` chain steps, which test a value's `__ok`. A Debug
// flag while it's in progress: the operators are part of the error handling work that DebugLuwuTryExpressions gates, and
// their syntax and semantics can still change. The parser gates the syntax, and while it is on the compiler emits WIP
// bytecode (version 200) with OKTEST.
LUAU_FASTFLAGVARIABLE(DebugLuwuOkOperators)

// Luwu Tags (rfcs/tags.md): `tag Name` and `tag Name(field: T)`, values that compare by declaration and
// payload and live in the TValue. A Debug flag while it's in progress. The parser gates the syntax, and while it is on
// the compiler emits WIP bytecode (version 200), whose constants include tag declarations. Needs LuwuClasses.
LUAU_FASTFLAGVARIABLE(DebugLuwuTags)

// Luwu bundles: the `bundle` library, its classes, and the compiler's fastcalls and unfolding for it. A prototype whose
// API can still change. Needs LuwuClasses.
LUAU_FASTFLAGVARIABLE(DebugLuwuBundles)

// Luwu Unicode text handling: string.lowercase, uppercase, casefold, encoding, transcode, textsub and textlen, and
// utf8.graphemes, normalize, sub and reverse. In progress, and off means the libraries are exactly upstream's.
LUAU_FASTFLAGVARIABLE(DebugLuwuUnicodeText)

// Luwu Unicode Identifiers (rfcs/unicode-identifiers.md): names in .luwu files may use XID_Start and XID_Continue
// characters and are normalized to NFC. In progress; off, a non-ASCII name is a syntax error as upstream.
LUAU_FASTFLAGVARIABLE(DebugLuwuUnicodeIdentifiers)

// Luwu: hashes strings longer than 16 bytes with Luau::fastStringHash (Luau/StringHash.h) instead of upstream's hash, in
// the VM and in the slot hints the compiler writes into bytecode. A VM reads it once when it's created. Turning it off
// brings back upstream's hash, and with it upstream's `pairs` order for long string keys.
LUAU_FASTFLAGVARIABLE(LuwuFastStringHash)

// Disables getfenv/setfenv completely
//
// Required for multiple optimizations/features including:
// - proper tail calls.
// - SROA on classes (future opt.)
LUAU_FASTFLAGVARIABLE(LuwuNoFenv)

// proper tail calls: enables proper tail calls/tail call optimization
//
// Requires LuwuNoFenv.
LUAU_FASTFLAGVARIABLE(DebugLuwuProperTailCalls)

// Luwu: the `@[inline(reason)]` attribute. The compiler weighs a marked function by a third of its size at its call sites,
// and a call it still can't inline is a compile error at the call. In progress, so a Debug flag.
LUAU_FASTFLAGVARIABLE(DebugLuwuEncourageInline)

// Luwu Serialization (rfcs/serialization.md): the `serialization` library (`Codec`, `serialization.Json`) and its
// builtin definitions. A prototype whose API can still change. Needs LuwuClasses and LuwuTraits.
LUAU_FASTFLAGVARIABLE(DebugLuwuSerialization)

// Luwu Nested Declarations (rfcs/nested-declarations.md): types, classes and traits declared inside class and trait
// bodies, type entries in table types, dotted type declarations, and enums and `variant`. In progress, so a Debug flag;
// while it is on, the compiler emits WIP bytecode (version 200) for nested classes and enums.
LUAU_FASTFLAGVARIABLE(DebugLuwuNestedDeclarations)

// Luwu: string.format and interpolated strings compile to a fastcall (LBF_STRING_FORMAT). While it is on, the compiler
// emits WIP bytecode (version 200), which a VM without the builtin can't run.
LUAU_FASTFLAGVARIABLE(LuwuStringFormatFastcall)

// Luwu Math Extensions (rfcs/math-extensions.md): `math.inf`, `math.epsilon`, `math.exactlimit`, `math.isclose`,
// `math.ulp` and `vector.ulp`. The compiler folds the three constants. Turning it off
// leaves `math` and `vector` with upstream's members only.
LUAU_FASTFLAGVARIABLE(LuwuMathExtensions)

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

// Luwu ast library: the `ast` library, which parses Luwu source into syntax tree nodes Luwu code can read and query.
// A prototype whose API can still change. Needs LuwuClasses, LuwuTraits, DebugLuwuBuiltinClasses for its NodeList and
// DebugLuwuTryExpressions for the Ok and Err its parse functions give.
LUAU_FASTFLAGVARIABLE(DebugLuwuAstLibrary)

// Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): fields named by their position
// (`1: string`, `public const 2: Node`). In progress, so a Debug flag. It only changes what the parser accepts.
LUAU_FASTFLAGVARIABLE(DebugLuwuNamelessFields)

// Luwu Classes (rfcs/classes): classes, traits, enums, and the `with` bodies of tags in blocks, control flow, and functions.
// Each run of the declaration makes a new one. Still in progress. The parser gates the syntax. A class in a function
// uses a form of NEWCLASSMEMBER and class shape fields that only WIP bytecode (version 200) has. Needs LuwuClasses.
LUAU_FASTFLAGVARIABLE(DebugLuwuClassesInFunctions)
