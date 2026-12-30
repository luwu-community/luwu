// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

// clang-format off

// This header contains the bytecode definition for Luau interpreter
// Creating the bytecode is outside the scope of this file and is handled by bytecode builder (BytecodeBuilder.h) and bytecode compiler (Compiler.h)
// Note that ALL enums declared in this file are order-sensitive since the values are baked into bytecode that needs to be processed by legacy clients.

// # Bytecode definitions
// Bytecode instructions are using "word code" - each instruction is one or many 32-bit words.
// The first word in the instruction is always the instruction header, and *must* contain the opcode (enum below) in the least significant byte.
//
// Instruction word can be encoded using one of the following encodings:
//     ABC - least-significant byte for the opcode, followed by three bytes, A, B and C; each byte declares a register index, small index into some other table or an unsigned integral value
//     AD - least-significant byte for the opcode, followed by A byte, followed by D half-word (16-bit integer). D is a signed integer that commonly specifies constant table index or jump offset
//     E - least-significant byte for the opcode, followed by E (24-bit integer). E is a signed integer that commonly specifies a jump offset
//
// Instruction word is sometimes followed by one extra word, indicated as AUX - this is just a 32-bit word and is decoded according to the specification for each opcode.
// For each opcode the encoding is *static* - that is, based on the opcode you know apriori how large the instruction is, with the exception of NEWCLOSURE

// # Bytecode indices
// Bytecode instructions commonly refer to integer values that define offsets or indices for various entities. For each type, there's a maximum encodable value.
// Note that in some cases, the compiler will set a lower limit than the maximum encodable value is to prevent fragile code into bumping against the limits whenever we change the compilation details.
// Additionally, in some specific instructions such as ANDK, the limit on the encoded value is smaller; this means that if a value is larger, a different instruction must be selected.
//
// Registers: 0-254. Registers refer to the values on the function's stack frame, including arguments.
// Upvalues: 0-199. Upvalues refer to the values stored in the closure object.
// Constants: 0-2^23-1. Constants are stored in a table allocated with each proto; to allow for future bytecode tweaks the encodable value is limited to 23 bits.
// Closures: 0-2^15-1. Closures are created from child protos via a child index; the limit is for the number of closures immediately referenced in each function.
// Jumps: -2^23..2^23. Jump offsets are specified in word increments, so jumping over an instruction may sometimes require an offset of 2 or more. Note that for jump instructions with AUX, the AUX word is included as part of the jump offset.

// # Bytecode versions
// Bytecode serialized format embeds a version number, that dictates both the serialized form as well as the allowed instructions. As long as the bytecode version falls into supported
// range (indicated by LBC_BYTECODE_MIN / LBC_BYTECODE_MAX) and was produced by Luau compiler, it should load and execute correctly.
//
// Note that Luau runtime doesn't provide indefinite bytecode compatibility: support for older versions gets removed over time. As such, bytecode isn't a durable storage format and it's expected
// that Luau users can recompile bytecode from source on Luau version upgrades if necessary.

// # Bytecode version history
//
// Note: due to limitations of the versioning scheme, some bytecode blobs that carry version 2 are using features from version 3. Starting from version 3, version should be sufficient to indicate bytecode compatibility.
//
// Version 1: Baseline version for the open-source release. Supported until 0.521.
// Version 2: Adds Proto::linedefined. Supported until 0.544.
// Version 3: Adds FORGPREP/JUMPXEQK* and enhances AUX encoding for FORGLOOP. Removes FORGLOOP_NEXT/INEXT and JUMPIFEQK/JUMPIFNOTEQK. Currently supported.
// Version 4: Adds Proto::flags, typeinfo, and floor division opcodes IDIV/IDIVK. Currently supported.
// Version 5: Adds SUBRK/DIVRK and vector constants. Currently supported.
// Version 6: Adds FASTCALL3. Currently supported.
// Version 7: Adds LBC_CONSTANT_TABLE_WITH_CONSTANTS for DUPTABLE with pre-filled constant values. Currently supported.
// Version 8: Adds LBC_CONSTANT_INTEGER for 64-bit integer constants. Currently supported.
// Version 9: Adds atom-based userdata field access acceleration. Currently supported.
// Version 10: Adds LBC_CONSTANT_CLASS_SHAPE and NEWCLASSMEMBER for use with Luau Classes. Experimental.
// Version 11: Adds CALLFB, CMPPROTO and feedback vector description. Experimental.
// Version 12: Adds cost function serialized for proto and prepend each proto with size in bytes. Experimental.
//
// Luwu bytecode versioning: versions 3..12 are loaded as "legacy" Luau bytecode: what upstream Luau up to 0.731 emits, plus
// LBC_TYPE_SYMNONE and LBF_BUFFER_ISFROZEN, which the mluau-vendored Luau that preceded Luwu emitted under
// these same numbers. Upstream has since assigned 13 (double-precision vector constants), 14 (FASTPCALL)
// and 100 (work-in-progress classes); Luwu refuses those by name and never follows upstream's numbering.
// Legacy class shapes (upstream's experimental classes) are refused: Luwu classes are a different design.

// # Luwu bytecode version history
// A blob starting with LWBC_MAGIC is Luwu bytecode: LWBC_MAGIC, the Luwu version, the type encoding version,
// then the version 12 layout above (per-proto size prefix, feedback vector, inlining cost).
//
// Version 1: Baseline. Everything legacy version 12 has.
//
// Version 200 (WIP, like upstream's 100): in-progress format changes, emitted while their feature flags are on.
// Moves into the next released version when the feature ships.
//   Luwu Classes: CHECKSELFCLASS, JUMPXISA, NEWOBJECT, GETOBJECTMEMBER, SETOBJECTMEMBER, per-member flags,
//   and constant field defaults in LBC_CONSTANT_CLASS_SHAPE, LBC_TYPE_CLASS, LBC_TYPE_OBJECT, and
//   LBF_CLASS_ISINSTANCE.
//   Luwu Traits (rfcs/classes/traits.md): the shape flags varint in LBC_CONSTANT_CLASS_SHAPE (LBC_CLASSSHAPE_TRAIT,
//   LBC_CLASSSHAPE_IMPLEMENTS, LBC_CLASSSHAPE_EXPECTTARGETS), the placement, EXPECTED, OPTIONAL, and FINAL member
//   flags, NEWCLASSMEMBER's IMPLEMENTS form, and LBF_CLASS_OF.
//   Luwu try expressions: LBF_OPTION_SOME to LBF_RESULT_ERR.
//   Luwu try expressions: WRAPRESULT, RESULTGET, and each function's protected ranges after its inlining cost. The ranges are
//   a varint count, then for each range the varints start pc, end pc (exclusive), and handler pc, a byte for the target
//   register, and a byte of LuauTryRangeFlags.
//   Luwu bundles: LBF_BUNDLE_PACK and LBF_BUNDLE_UNPACK.
//   Luwu ok operators: OKTEST.
//   Luwu collections: LBF_VEC_PUSH to LBF_COLLECTION_BACK are the method builtins of `Vec` and `VecDeque`.
//   Luwu Integers (rfcs/integers.md): LBF_INTEGER_MODE, LBF_INTEGER_CAST, and LBF_INTEGER_BAND to LBF_INTEGER_BSWAP.
//   Luwu Nested Declarations (rfcs/nested-declarations.md): the NESTED member flag.
//   Luwu Enums (rfcs/nested-declarations.md): the ENUM and VARIANT shape flags.
//   Inlined calls: code compiled at -O2 lists the calls the compiler inlined and the instructions that came from each call.
//   The list follows the inlining cost of a proto. No flag turns the list off.
//   Luwu string.format fastcall: LBF_STRING_FORMAT, including after the format string of an interpolated string.
//   Inlined calls: code compiled at -O2 lists the calls the compiler inlined and the instructions that came from each call.
//   The list follows the inlining cost of a proto. No flag turns the list off.

// # Bytecode type information history
// Version 1: (from bytecode version 4) Type information for function signature. Currently supported.
// Version 2: (from bytecode version 4) Type information for arguments, upvalues, locals and some temporaries. Currently supported.
// Version 3: (from bytecode version 5) Type information for userdata type names and their index mapping. Currently supported.

// Bytecode opcode, part of the instruction header
enum LuauOpcode
{
    // NOP: noop
    LOP_NOP,

    // BREAK: debugger break
    LOP_BREAK,

    // LOADNIL: sets register to nil
    // A: target register
    // D: the folded variable that errors about indexing or calling the nil name (see getFoldedName), 0 for none
    LOP_LOADNIL,

    // LOADB: sets register to boolean and jumps to a given short offset (used to compile comparison results into a boolean)
    // A: target register
    // B: value (0/1)
    // C: jump offset
    LOP_LOADB,

    // LOADN: sets register to a number literal
    // A: target register
    // D: value (-32768..32767)
    LOP_LOADN,

    // LOADK: sets register to an entry from the constant table from the proto (number/vector/string)
    // A: target register
    // D: constant table index (0..32767)
    LOP_LOADK,

    // MOVE: move (copy) value from one register to another
    // A: target register
    // B: source register
    LOP_MOVE,

    // GETGLOBAL: load value from global table using constant string as a key
    // A: target register
    // C: predicted slot index (based on hash)
    // AUX: constant table index
    LOP_GETGLOBAL,

    // SETGLOBAL: set value in global table using constant string as a key
    // A: source register
    // C: predicted slot index (based on hash)
    // AUX: constant table index
    LOP_SETGLOBAL,

    // GETUPVAL: load upvalue from the upvalue table for the current function
    // A: target register
    // B: upvalue index
    LOP_GETUPVAL,

    // SETUPVAL: store value into the upvalue table for the current function
    // A: target register
    // B: upvalue index
    LOP_SETUPVAL,

    // CLOSEUPVALS: close (migrate to heap) all upvalues that were captured for registers >= target
    // A: target register
    LOP_CLOSEUPVALS,

    // GETIMPORT: load imported global table global from the constant table
    // A: target register
    // D: constant table index (0..32767); we assume that imports are loaded into the constant table
    // AUX: 3 10-bit indices of constant strings that, combined, constitute an import path; length of the path is set by the top 2 bits (1,2,3)
    LOP_GETIMPORT,

    // GETTABLE: load value from table into target register using key from register
    // A: target register
    // B: table register
    // C: index register
    LOP_GETTABLE,

    // SETTABLE: store source register into table using key from register
    // A: source register
    // B: table register
    // C: index register
    LOP_SETTABLE,

    // GETTABLEKS: load value from table into target register using constant string as a key
    // A: target register
    // B: table register
    // C: predicted slot index (based on hash)
    // AUX: constant table index
    LOP_GETTABLEKS,

    // SETTABLEKS: store source register into table using constant string as a key
    // A: source register
    // B: table register
    // C: predicted slot index (based on hash)
    // AUX: constant table index
    LOP_SETTABLEKS,

    // GETTABLEN: load value from table into target register using small integer index as a key
    // A: target register
    // B: table register
    // C: index-1 (index is 1..256)
    LOP_GETTABLEN,

    // SETTABLEN: store source register into table using small integer index as a key
    // A: source register
    // B: table register
    // C: index-1 (index is 1..256)
    LOP_SETTABLEN,

    // NEWCLOSURE: create closure from a child proto; followed by a CAPTURE instruction for each upvalue
    // A: target register
    // D: child proto index (0..32767)
    LOP_NEWCLOSURE,

    // NAMECALL: prepare to call specified method by name by loading function from source register using constant index into target register and copying source register into target register + 1
    // A: target register
    // B: source register
    // C: predicted slot index (based on hash)
    // AUX: constant table index
    // Note that this instruction must be followed directly by CALL; it prepares the arguments
    // This instruction is roughly equivalent to GETTABLEKS + MOVE pair, but we need a special instruction to support custom __namecall metamethod
    LOP_NAMECALL,

    // CALL: call specified function
    // A: register where the function object lives, followed by arguments; results are placed starting from the same register
    // B: argument count + 1, or 0 to preserve all arguments up to top (MULTRET)
    // C: result count + 1, or 0 to preserve all values and adjust top (MULTRET)
    LOP_CALL,

    // RETURN: returns specified values from the function
    // A: register where the returned values start
    // B: number of returned values + 1, or 0 to return all values up to top (MULTRET)
    LOP_RETURN,

    // JUMP: jumps to target offset
    // D: jump offset (-32768..32767; 0 means "next instruction" aka "don't jump")
    LOP_JUMP,

    // JUMPBACK: jumps to target offset; this is equivalent to JUMP but is used as a safepoint to be able to interrupt while/repeat loops
    // D: jump offset (-32768..32767; 0 means "next instruction" aka "don't jump")
    LOP_JUMPBACK,

    // JUMPIF: jumps to target offset if register is not nil/false
    // A: source register
    // D: jump offset (-32768..32767; 0 means "next instruction" aka "don't jump")
    LOP_JUMPIF,

    // JUMPIFNOT: jumps to target offset if register is nil/false
    // A: source register
    // D: jump offset (-32768..32767; 0 means "next instruction" aka "don't jump")
    LOP_JUMPIFNOT,

    // JUMPIFEQ, JUMPIFLE, JUMPIFLT, JUMPIFNOTEQ, JUMPIFNOTLE, JUMPIFNOTLT: jumps to target offset if the comparison is true (or false, for NOT variants)
    // A: source register 1
    // D: jump offset (-32768..32767; 1 means "next instruction" aka "don't jump")
    // AUX: source register 2
    LOP_JUMPIFEQ,
    LOP_JUMPIFLE,
    LOP_JUMPIFLT,
    LOP_JUMPIFNOTEQ,
    LOP_JUMPIFNOTLE,
    LOP_JUMPIFNOTLT,

    // ADD, SUB, MUL, DIV, MOD, POW: compute arithmetic operation between two source registers and put the result into target register
    // A: target register
    // B: source register 1
    // C: source register 2
    LOP_ADD,
    LOP_SUB,
    LOP_MUL,
    LOP_DIV,
    LOP_MOD,
    LOP_POW,

    // ADDK, SUBK, MULK, DIVK, MODK, POWK: compute arithmetic operation between the source register and a constant and put the result into target register
    // A: target register
    // B: source register
    // C: constant table index (0..255); must refer to a number
    LOP_ADDK,
    LOP_SUBK,
    LOP_MULK,
    LOP_DIVK,
    LOP_MODK,
    LOP_POWK,

    // AND, OR: perform `and` or `or` operation (selecting first or second register based on whether the first one is truthy) and put the result into target register
    // A: target register
    // B: source register 1
    // C: source register 2
    LOP_AND,
    LOP_OR,

    // ANDK, ORK: perform `and` or `or` operation (selecting source register or constant based on whether the source register is truthy) and put the result into target register
    // A: target register
    // B: source register
    // C: constant table index (0..255)
    LOP_ANDK,
    LOP_ORK,

    // CONCAT: concatenate all strings between B and C (inclusive) and put the result into A
    // A: target register
    // B: source register start
    // C: source register end
    LOP_CONCAT,

    // NOT, MINUS, LENGTH: compute unary operation for source register and put the result into target register
    // A: target register
    // B: source register
    LOP_NOT,
    LOP_MINUS,
    LOP_LENGTH,

    // NEWTABLE: create table in target register
    // A: target register
    // B: table size, stored as 0 for v=0 and ceil(log2(v))+1 for v!=0
    // AUX: array size
    LOP_NEWTABLE,

    // DUPTABLE: duplicate table using the constant table template to target register
    // A: target register
    // D: constant table index (0..32767)
    LOP_DUPTABLE,

    // SETLIST: set a list of values to table in target register
    // A: target register
    // B: source register start
    // C: value count + 1, or 0 to use all values up to top (MULTRET)
    // AUX: table index to start from
    LOP_SETLIST,

    // FORNPREP: prepare a numeric for loop, jump over the loop if first iteration doesn't need to run
    // A: target register; numeric for loops assume a register layout [limit, step, index, variable]
    // D: jump offset (-32768..32767)
    // limit/step are immutable, index isn't visible to user code since it's copied into variable
    LOP_FORNPREP,

    // FORNLOOP: adjust loop variables for one iteration, jump back to the loop header if loop needs to continue
    // A: target register; see FORNPREP for register layout
    // D: jump offset (-32768..32767)
    LOP_FORNLOOP,

    // FORGLOOP: adjust loop variables for one iteration of a generic for loop, jump back to the loop header if loop needs to continue
    // A: target register; generic for loops assume a register layout [generator, state, index, variables...]
    // D: jump offset (-32768..32767)
    // AUX: variable count (1..255) in the low 8 bits, high bit indicates whether to use ipairs-style traversal in the fast path
    // loop variables are adjusted by calling generator(state, index) and expecting it to return a tuple that's copied to the user variables
    // the first variable is then copied into index; generator/state are immutable, index isn't visible to user code
    LOP_FORGLOOP,

    // FORGPREP_INEXT: prepare FORGLOOP with 2 output variables (no AUX encoding), assuming generator is luaB_inext, and jump to FORGLOOP
    // A: target register (see FORGLOOP for register layout)
    // D: jump offset (-32768..32767)
    LOP_FORGPREP_INEXT,

    // FASTCALL3: perform a fast call of a built-in function using 3 register arguments
    // A: builtin function id (see LuauBuiltinFunction)
    // B: source argument register
    // C: jump offset to get to following CALL
    // AUX: source register 2 in least-significant byte
    // AUX: source register 3 in second least-significant byte
    LOP_FASTCALL3,

    // FORGPREP_NEXT: prepare FORGLOOP with 2 output variables (no AUX encoding), assuming generator is luaB_next, and jump to FORGLOOP
    // A: target register (see FORGLOOP for register layout)
    // D: jump offset (-32768..32767)
    LOP_FORGPREP_NEXT,

    // NATIVECALL: start executing new function in native code
    // this is a pseudo-instruction that is never emitted by bytecode compiler, but can be constructed at runtime to accelerate native code dispatch
    LOP_NATIVECALL,

    // GETVARARGS: copy variables into the target register from vararg storage for current function
    // A: target register
    // B: variable count + 1, or 0 to copy all variables and adjust top (MULTRET)
    LOP_GETVARARGS,

    // DUPCLOSURE: create closure from a pre-created function object (reusing it unless environments diverge)
    // A: target register
    // D: constant table index (0..32767)
    LOP_DUPCLOSURE,

    // PREPVARARGS: prepare stack for variadic functions so that GETVARARGS works correctly
    // A: number of fixed arguments
    LOP_PREPVARARGS,

    // LOADKX: sets register to an entry from the constant table from the proto (number/string)
    // A: target register
    // AUX: constant table index
    LOP_LOADKX,

    // JUMPX: jumps to the target offset; like JUMPBACK, supports interruption
    // E: jump offset (-2^23..2^23; 0 means "next instruction" aka "don't jump")
    LOP_JUMPX,

    // FASTCALL: perform a fast call of a built-in function
    // A: builtin function id (see LuauBuiltinFunction)
    // C: jump offset to get to following CALL
    // FASTCALL is followed by one of (GETIMPORT, MOVE, GETUPVAL) instructions and by CALL instruction
    // This is necessary so that if FASTCALL can't perform the call inline, it can continue normal execution
    // If FASTCALL *can* perform the call, it jumps over the instructions *and* over the next CALL
    // Note that FASTCALL will read the actual call arguments, such as argument/result registers and counts, from the CALL instruction
    LOP_FASTCALL,

    // COVERAGE: update coverage information stored in the instruction
    // E: hit count for the instruction (0..2^23-1)
    // The hit count is incremented by VM every time the instruction is executed, and saturates at 2^23-1
    LOP_COVERAGE,

    // CAPTURE: capture a local or an upvalue as an upvalue into a newly created closure; only valid after NEWCLOSURE
    // A: capture type, see LuauCaptureType
    // B: source register (for VAL/REF) or upvalue index (for UPVAL/UPREF)
    LOP_CAPTURE,

    // SUBRK, DIVRK: compute arithmetic operation between the constant and a source register and put the result into target register
    // A: target register
    // B: constant table index (0..255); must refer to a number
    // C: source register
    LOP_SUBRK,
    LOP_DIVRK,

    // FASTCALL1: perform a fast call of a built-in function using 1 register argument
    // A: builtin function id (see LuauBuiltinFunction)
    // B: source argument register
    // C: jump offset to get to following CALL
    LOP_FASTCALL1,

    // FASTCALL2: perform a fast call of a built-in function using 2 register arguments
    // A: builtin function id (see LuauBuiltinFunction)
    // B: source argument register
    // C: jump offset to get to following CALL
    // AUX: source register 2 in least-significant byte
    LOP_FASTCALL2,

    // FASTCALL2K: perform a fast call of a built-in function using 1 register argument and 1 constant argument
    // A: builtin function id (see LuauBuiltinFunction)
    // B: source argument register
    // C: jump offset to get to following CALL
    // AUX: constant index
    LOP_FASTCALL2K,

    // FORGPREP: prepare loop variables for a generic for loop, jump to the loop backedge unconditionally
    // A: target register; generic for loops assume a register layout [generator, state, index, variables...]
    // D: jump offset (-32768..32767)
    LOP_FORGPREP,

    // JUMPXEQKNIL, JUMPXEQKB: jumps to target offset if the comparison with constant is true (or false, see AUX)
    // A: source register 1
    // D: jump offset (-32768..32767; 1 means "next instruction" aka "don't jump")
    // AUX: constant value (for boolean) in low bit, NOT flag (that flips comparison result) in high bit
    LOP_JUMPXEQKNIL,
    LOP_JUMPXEQKB,

    // JUMPXEQKN, JUMPXEQKS: jumps to target offset if the comparison with constant is true (or false, see AUX)
    // A: source register 1
    // D: jump offset (-32768..32767; 1 means "next instruction" aka "don't jump")
    // AUX: constant table index in low 24 bits, NOT flag (that flips comparison result) in high bit
    LOP_JUMPXEQKN,
    LOP_JUMPXEQKS,

    // IDIV: compute floor division between two source registers and put the result into target register
    // A: target register
    // B: source register 1
    // C: source register 2
    LOP_IDIV,

    // IDIVK compute floor division between the source register and a constant and put the result into target register
    // A: target register
    // B: source register
    // C: constant table index (0..255)
    LOP_IDIVK,

    // Atom-based userdata field access acceleration
    // These are equivalent to their GETTABLEKS/SETTABLEKS/NAMECALL counterparts, except tailored towards userdata field accesses
    // If the user has registered metamethods for a userdata tag, callbacks will be called by these instructions
    LOP_GETUDATAKS,
    LOP_SETUDATAKS,
    LOP_NAMECALLUDATA,

    // NEWCLASSMEMBER: register this method on a class object.
    // A: target register of class
    // B: reserved
    // C: initial value of this member. currently must be a function.
    // AUX: The name of this member as a constant string
    // Luwu Classes (rfcs/classes): B is 0, C holds a Luau function, and AUX names a method of A's class shape
    // (LBC_CONSTANT_CLASS_SHAPE). Besides the declared methods, the compiler registers the synthesized `__init`
    // of a primary constructor and the `__defaults` closure for non-constant field defaults this way. Upstream
    // encodes it the same; its class shapes differ (see LBC_CONSTANT_CLASS_SHAPE).
    // Luwu Traits (rfcs/classes/traits.md): B is LBC_NEWCLASSMEMBER_IMPLEMENTS for a class's `implements` list, emitted once,
    // after every member of the class is registered. AUX has the number of entries N (LBC_IMPLEMENTS_COUNT); registers
    // C..C+N-1 hold the listed trait values, and C+N..C+2N-1 how many trait arguments each entry passes, as numbers. A can be
    // a tag.
    // Luwu Traits (rfcs/classes/traits.md): B is LBC_NEWCLASSMEMBER_QUALIFIED for a qualified implementation, `function
    // Json.name`: C holds the function, C+1 the trait, and AUX names it. Emitted before the IMPLEMENTS form because that one checks it.
    // Luwu Traits (rfcs/classes/traits.md): B is LBC_NEWCLASSMEMBER_QUALIFIEDFIELD for a class's value of a trait's scoped
    // field, `Animal.species = value`: C holds the field's object slot, C+1 the trait. B is LBC_NEWCLASSMEMBER_QUALIFIEDSHARED or
    // LBC_NEWCLASSMEMBER_QUALIFIEDSTATIC for one on the class: C holds the value.
    // Luwu Traits (rfcs/classes/traits.md): B is LBC_NEWCLASSMEMBER_FIELD for a field on the class value (`shared x = 1`):
    // C holds the value and AUX names the field. A trait's scoped function and scoped field on the class value take
    // LBC_NEWCLASSMEMBER_SCOPED and LBC_NEWCLASSMEMBER_SCOPEDFIELD instead because an unscoped member can have the same name.
    // Luwu Traits (rfcs/classes/traits.md): B is LBC_NEWCLASSMEMBER_TRAITCOPY for a class's compiled copy of a trait's
    // function. The compiler makes one when the trait is declared in the same file. C holds the copy, C+1 the trait,
    // and AUX names the trait's function as a constant string. Emitted before the IMPLEMENTS form so that it
    // can use the copy instead of making one (see luaR_classtraitfunction).
    LOP_NEWCLASSMEMBER,

    // CALLFB: call specified function with collecting runtime stats in a feedback slot
    // A: register where the function object lives, followed by arguments; results are placed starting from the same register
    // B: argument count + 1, or 0 to preserve all arguments up to top (MULTRET)
    // C: result count + 1, or 0 to preserve all values and adjust top (MULTRET)
    // AUX: feedback slot id. 0xFFFFFFFF - sealed
    LOP_CALLFB,

    // CMPPROTO: check if a register contains a closure with a specified Luau function proto id
    // A: closure register
    // D: jump offset if proto doesn't match
    // AUX: proto id
    LOP_CMPPROTO,

    // CHECKSELFCLASS: check that a register holds an object instance of a specific class, falling
    // through when it does and raising when it does not. Luwu Classes (rfcs/classes) emit it where code
    // after it relies on the value being an instance: a method's prologue (its own `self`), an O2 inline
    // site of a method (the receiver), and after a fused `assert(class.isinstance(x, C))` whose `assert`
    // returned. Raising here rather than through an inline `error(...)` call keeps the message out of
    // the constant table and lets it name the value's *actual* class or type, which is only known at runtime.
    // A: register holding the value to check
    // B: register holding the class, or LBC_SELFCLASS_OWNER to take the class from the executing closure's
    //    Proto::ownerclass instead (see LBC_SELFCLASS_OWNER). A register always holds a class (the VM asserts it).
    // C: 1 at an inline site of a `:` call, 0 everywhere else; only affects the error message. Luwu Traits
    //    (rfcs/classes/traits.md): LBC_SELFCLASS_CLASSMETHOD in a class method's prologue, where A holds the class itself.
    // AUX: string constant index of the method's name, for the error message
    LOP_CHECKSELFCLASS,

    // JUMPXISA: fused class.isinstance(value, class) test-and-branch (see rfcs/classes), emitted
    // for `class.isinstance(x, C)` used as a condition and for `assert(class.isinstance(x, C))`. Avoids
    // the builtin call and the boolean materialization. Like the builtin, it tests for an instance of
    // exactly that class.
    // A: value register
    // D: jump offset
    // AUX: the class register in bits 0..7, and two flags. Bits 8..29 are 0.
    //   bit 31, LBC_JUMPXISA_JUMPIFINSTANCE: when set, jump if the value IS an instance of the class. When
    //       clear, jump if it is NOT. JUMPXEQK* uses the same bit as its NOT flag (LUAU_INSN_AUX_NOT reads it),
    //       but with the opposite sense: there a set bit negates the comparison, here a set bit means "jump
    //       on a match".
    //   bit 30, LBC_JUMPXISA_CHECKCLASS: when set, the class register may hold any value, and a non-class
    //       raises the builtin's error. This covers a class from another module, or a class used where its
    //       declaration may not have run yet. When clear, the register holds a class and the VM only
    //       asserts it.
    LOP_JUMPXISA,

    // NEWOBJECT: allocate an instance of a class, initialized according to C (below).
    // Emitted for a call whose callee is a class declared in this module and certainly assigned at that
    // point, in place of the `__call` metamethod dispatch and C constructor frame a generic CALL would go
    // through. Operands the VM asserts rather than checks: B holds a class, C agrees with that class
    // (below), and the class has no `__defaults` closure unless C is LBC_NEWOBJECT_INIT or LBC_NEWOBJECT_ALLOC.
    // A: destination register, which holds the instance afterwards
    // B: register holding the class
    // C: how the instance is initialized, and what AUX counts:
    //   LBC_NEWOBJECT_DEFAULT - the class has no `__init`; AUX is the argument count (0 or 1), and the
    //       table of field values, if AUX is 1, is in A + 1. The instance is complete afterwards.
    //   LBC_NEWOBJECT_INIT - the class has a user-defined `__init` or a primary constructor; AUX is the
    //       argument count. Only the call frame is prepared -- A + 1 gets `__init`, A + 2 gets the
    //       instance again as `self`, and the arguments are already in A + 3 onwards -- and
    //       CALL A+1, AUX+2, 1 always follows, after which A holds the instance.
    //   LBC_NEWOBJECT_FIELDS - fields supplied positionally, so the instance is complete afterwards with no
    //       call at all: AUX is the class's instance member count, and A + 1 onwards hold one value per
    //       member in declaration order, with nil meaning "keep this member's default". Emitted for a
    //       primary constructor's `ClassName(a, b)`, and for `ClassName { field = value }` on a class with
    //       no `__init` when every key names a declared field, so no argument table is built at all.
    //   LBC_NEWOBJECT_ALLOC - Luwu Traits (rfcs/classes/traits.md): for a class that implements traits, whose
    //       fields are initialized after allocation but before the class's own: the instance gets its constant
    //       defaults and nothing else. The site finishes it with INITTRAITS (unless no trait has anything to
    //       initialize) and then SETOBJECTMEMBER stores of the class's own fields. The FIELDS form can't do this,
    //       since it takes the class's values before the instance exists. Only for a class with no `__init` other
    //       than a primary constructor's. AUX is 0. A class without `__init` whose field defaults aren't all constant
    //       is also allocated this way, and the site stores the defaults itself.
    //   LBC_NEWOBJECT_APPLY - finishes a POD instance (no `__init`) the ALLOC form started, once the site has stored
    //       its trait fields and defaults: A holds the instance and B its class. AUX is the argument count (0 or 1),
    //       and the table of field values, if AUX is 1, is in A + 1. Applying it can run `__index`.
    LOP_NEWOBJECT,

    // GETOBJECTMEMBER: read an instance member at a known offset, for a receiver whose class the
    // compiler has *proven* with a runtime check, and which nothing can reassign while the proof holds:
    //   - a method's own `self`, checked by the method's CHECKSELFCLASS prologue;
    //   - an inlined method's `self`. Either the inline site emitted a CHECKSELFCLASS for it, or no check was
    //     emitted because the receiver was already proven: this code constructed it (`local c = C()`), or it
    //     is covered by `class.isinstance(c, C)` in an `if` or an `assert`;
    //   - a local in the then-branch of `if class.isinstance(local, C)`, or in the statements after
    //     `assert(class.isinstance(local, C))` in the same block (JUMPXISA against a class declared in
    //     this module).
    // The member's offset is its index in declaration order, so none of GETTABLEKS's per-access work is
    // needed: no slot cache, no bounds check, no name compare and no private-access check. A private member
    // is only accessed this way through a proven `self`, whose method body is the class's own code, or from
    // inside one of the class's methods. The VM asserts, but does not check, that B holds an object with a
    // member at AUX.
    // A: target register
    // B: register holding the object
    // AUX: member offset
    LOP_GETOBJECTMEMBER,

    // SETOBJECTMEMBER: the write counterpart of GETOBJECTMEMBER, under the same proof. It writes a `const`
    // member only at a construction site initializing the object it just allocated (NEWOBJECT's ALLOC
    // form), which `const` allows. Every other `const` write keeps going through SETTABLEKS, where
    // luaR_checkconstassign decides whether this closure is allowed to write it.
    // A: register holding the value to store
    // B: register holding the object
    // AUX: member offset
    LOP_SETOBJECTMEMBER,

    // INITTRAITS: Luwu Traits (rfcs/classes/traits.md): starts initializing the fields an object gets from its class's
    // traits, which construction does after allocating the object and before the class's own fields. Emitted at the
    // top of a class's `__init`, in a class's synthesized `__implements`, and after NEWOBJECT's ALLOC form, as a loop:
    // `INITTRAITS A; CALL F, N + 2, 1; JUMPBACK` to the INITTRAITS. Each run lays out the CALL's frame for the class's
    // copy of the next trait's `__traitinit`, in dependency order: the function in F, the object in F + 1, and that
    // trait's `implements` arguments from F + 2, padded with nil to N values. Once every initializer has run, it puts
    // back the overridden constant fields (Class::constantoverrides) and jumps past the loop. The initializers are
    // ordinary calls, so they may yield.
    // A: how many initializers have run, 0 at first; A + 1 holds the object, and A + 2 onwards the N `implements`
    //    arguments (every entry's, in list order, one value each)
    // D: jump offset (-32768..32767) past the loop, taken once every initializer has run
    LOP_INITTRAITS,

    // PRESIZETABLE: Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): sizes the table a comprehension builds from
    // what its loop iterates, so filling it doesn't rehash, and trims it afterwards. Emitted after the loop's registers are
    // loaded and before its FORNPREP/FORGPREP, and once more after the loop. A size is a capacity hint, never a result:
    // the comprehension's contents don't depend on it.
    // A: register holding the table, new and empty for every form but TRIM
    // B: a register whose meaning depends on C
    // C: the form:
    //   LBC_PRESIZE_ITER_ARRAY - B and B + 1 are a generic for's generator and state. The first of the two that is a table
    //       sizes A's array part to that table's element capacity (its array part plus its hash part). Neither being a
    //       table leaves A as it is.
    //   LBC_PRESIZE_ITER_HASH - the same, sizing A's hash part.
    //   LBC_PRESIZE_RANGE_ARRAY - B, B + 1 and B + 2 are a numeric for's limit, step and index. A's array part gets the
    //       loop's trip count, up to LBC_PRESIZE_RANGE_LIMIT.
    //   LBC_PRESIZE_RANGE_HASH - the same, sizing A's hash part.
    //   LBC_PRESIZE_TRIM - B holds the number of elements in A's array part. When less than half of the array part is
    //       used, it shrinks to fit.
    LOP_PRESIZETABLE,

    // APPENDTABLE: Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): adds one element to the array a comprehension
    // builds: when B isn't nil, increments the count in C and stores B at that index. The table is one the comprehension
    // allocated, and nothing else can reach it while the comprehension runs, so the VM asserts rather than checks that it
    // has no metatable and isn't readonly, and that C holds a number (only this instruction writes it).
    // A: register holding the table
    // B: register holding the value
    // C: register holding the element count so far
    LOP_APPENDTABLE,

    // WRAPRESULT: Luwu try expressions: wraps a value in an `Ok` or an `Err`. A `try` expression ends with the `Ok` form,
    // and its protected range's handler starts with the `Err` form: when the VM resumes there, it has put the caught
    // error in A and the `Err` holding it in A + 1, or nil there when the range doesn't need the `Err`.
    // A: register holding the value, and receiving the result
    // The other forms are for the arms after a `try`. They read its result in A. The TAKE forms read the arm's source text in
    // A + 1. LBC_WRAPRESULT_RERAISE also writes A + 1.
    // B: LuauWrapResultForm
    LOP_WRAPRESULT,

    // RESULTGET: Luwu try expressions: `r:ok()` or `r:err()` of a `try` result the compiler keeps in registers instead of
    // an object: its value or error at B, and at B + LBC_TRYRESULT_OKFLAG whether it's an `ok`
    // A: target register
    // B: the result's first register
    // C: LBC_RESULTGET_OK (the value of an ok, else none) or LBC_RESULTGET_ERR (the error of an err, else none)
    LOP_RESULTGET,

    // GETQUALIFIED: Luwu Traits (rfcs/classes/traits.md): reads the class's version of a trait's member, for
    // `obj:Trait:name(...)` and `Class:Trait.name`: the class's qualified implementation, its copy of a scoped default, or
    // else the class's member of that name (luaR_getqualified). Raises when B's class doesn't implement the trait.
    // A: target register
    // B: register holding the object or class
    // C: register holding the trait
    // AUX: the member's name as a constant string
    LOP_GETQUALIFIED,

    // JUMPXTYPE: Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): jumps when R(A)'s type is the one `type()`
    // names in AUX, as `x is string` checks, without calling `type()`
    // A: value register
    // D: jump offset (-32768..32767)
    // AUX: the type as an LBC_TYPE_* in bits 0..7: BOOLEAN, NUMBER, INTEGER, STRING, TABLE, FUNCTION, THREAD, USERDATA
    //   (light userdata included, as `type()` says "userdata" for both), VECTOR, BUFFER, OBJECT or SYMNONE (`x is none`,
    //   since `none` is a primitive value whatever the global holds). Bit 31 is the NOT flag
    //   (LUAU_INSN_AUX_NOT): when set, the jump is taken when the type differs.
    LOP_JUMPXTYPE,

    // JUMPXMATCH: Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): jumps when R(A) matches a name in a
    // pattern (`x is Foo`) the compiler can't resolve. When the name holds a class, R(A) matches an instance of it as
    // JUMPXISA tests. When it holds an integer mode (`integer.u8`), R(A) matches an integer of that mode. Otherwise R(A)
    // matches a value equal to it as JUMPIFEQ compares.
    // A: value register
    // D: jump offset (-32768..32767)
    // AUX: the register holding the name's value in bits 0..7. Bit 31 is the NOT flag (LUAU_INSN_AUX_NOT): when set,
    //   the jump is taken when R(A) doesn't match.
    LOP_JUMPXMATCH,

    // GETTABLEBUNDLE: Luwu bundles: `t[.(a, b)]` without building the bundle. A table answers from its hash part, and
    // only a miss in a table with `__index`, or a value that isn't a table, gets a new bundle and an ordinary lookup.
    // A: target register
    // B: register holding the table
    // C: first of AUX registers holding the bundle's values
    // AUX: how many values (1 to the largest fixed-size bundle)
    LOP_GETTABLEBUNDLE,

    // SETTABLEBUNDLE: Luwu bundles: `t[.(a, b)] = v`, building the bundle only to insert a new key or for a table that
    // isn't plain
    // A: source register
    // B, C and AUX: as in GETTABLEBUNDLE
    LOP_SETTABLEBUNDLE,

    // SETQUALIFIED: Luwu Traits (rfcs/classes/traits.md): writes a trait's scoped field, for `obj:Trait.name = value` (the
    // object's value) and `Class:Trait.name = value` (a `scoped shared` or `scoped static` field) (luaR_setqualified)
    // A: source register
    // B: register holding the object or class
    // C: register holding the trait
    // AUX: the field's name as a constant string
    LOP_SETQUALIFIED,

    // GETPOSITIONAL: Luwu Destructuring (rfcs/destructuring.md): the element at position C + 1 of a positional pattern
    // `.(a, b)`. For an object, the member at that position of its class (Class::objectpositions), read with the
    // same private-access check as reading it by name; a class without a primary constructor, or a position past its
    // last parameter, raises. For any other value, B[C + 1], like GETTABLEN.
    // A: target register
    // B: register holding the value
    // C: position - 1 (0..254), or LBC_POSITION_ZERO for `.0`
    LOP_GETPOSITIONAL,

    // PUSH: Luwu Push and Pop Operators (rfcs/push-pop-operators.md): `A <+ values`. Calls A's `__push` once with every
    // non-nil value when it has one; otherwise A must be a table, and each non-nil value is stored raw at its length + 1,
    // like table.insert.
    // A: register holding the container
    // B: register holding the first value
    // C: value count + 1, or 0 for every value from B up to the stack top (a multret call or `...` last)
    LOP_PUSH,

    // POP: Luwu Push and Pop Operators (rfcs/push-pop-operators.md): `<-B`. Calls B's `__pop` when it has one, keeping
    // its first result; otherwise B must be a table, and its last element (at its raw length) is removed, like
    // table.remove. An empty table pops nil.
    // A: target register
    // B: register holding the container
    LOP_POP,

    // OKTEST: Luwu ok operators: whether a value is ok, for `?`, `?=` and the `?.`, `?:` and `?[` chain steps. `nil` and
    // `none` aren't. An object, a class value or a userdata is ok unless its `__ok` says otherwise: a boolean, or a
    // function called with the value that returns one. Any other value is ok.
    // A: target register (a boolean)
    // B: register holding the value
    LOP_OKTEST,

    // TAILCALL: perform tail call, reusing current stack frame
    // A: register where the function object lives, followed by arguments
    // B: argument count + 1, or 0 to preserve all arguments up to top (MULTRET)
    // C: unused (0)
    LOP_TAILCALL,

    // SETPOSITIONAL: Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): `x.1 = value`
    // writes the member at position C + 1 of an object's class (Class::objectpositions), like a write of its name:
    // a const or private member raises. Any other value raises.
    // A: source register
    // B: register holding the object
    // C: position - 1 (0..254)
    LOP_SETPOSITIONAL,

    // DECLARETAG: Luwu Tags (rfcs/tags.md): runs a tag statement whose tag isn't just a constant. Raises when too many
    // declarations are alive.
    // A: register that holds the tag
    // B: a combination of LBC_DECLARETAG_* flags
    // C: with LBC_DECLARETAG_DEFAULT, register holding the function that computes the field's default
    // AUX: with LBC_DECLARETAG_NEW, constant index of the tag whose name and field the new one gets
    LOP_DECLARETAG,

    // MAKETAG: Luwu Tags (rfcs/tags.md): builds a tag from the constructor of a `tag Some(value: T)`. A nil value stays nil:
    // the compiler emits it for a constructor it resolved statically, after the code that computes the field's default.
    // A: target register
    // B: register holding the constructor
    // C: register holding the value
    LOP_MAKETAG,

    // GETCLOSUREUPVAL: load an upvalue of the closure in a register. Runtime inlining replaces an inlined function's GETUPVAL with it.
    // The compiler never emits it. The VM asserts that B holds a closure with an upvalue at C. A CMPPROTO before it checked the closure.
    // A: target register
    // B: register holding the closure
    // C: upvalue index
    LOP_GETCLOSUREUPVAL,

    // GLOBDESTRUCTURE: Luwu Destructuring (rfcs/destructuring.md): `const .{ * } = value`. Always raises an error.
    // The error writes the pattern that binds what the value holds.
    // A: register holding the value
    // AUX: constant index of a string, an encoded GlobSource (see Luau/GlobDestructure.h)
    LOP_GLOBDESTRUCTURE,

    // Enum entry for number of opcodes, not a valid opcode by itself!
    LOP__COUNT
};

// Bytecode instruction header: it's always a 32-bit integer, with low byte (first byte in little endian) containing the opcode
// Some instruction types require more data and have more 32-bit integers following the header
#define LUAU_INSN_OP(insn) ((insn) & 0xff)

// ABC encoding: three 8-bit values, containing registers or small numbers
#define LUAU_INSN_A(insn) (((insn) >> 8) & 0xff)
#define LUAU_INSN_B(insn) (((insn) >> 16) & 0xff)
#define LUAU_INSN_C(insn) (((insn) >> 24) & 0xff)

// AD encoding: one 8-bit value, one signed 16-bit value
#define LUAU_INSN_D(insn) (int32_t(insn) >> 16)

// E encoding: one signed 24-bit value
#define LUAU_INSN_E(insn) (int32_t(insn) >> 8)

// Auxiliary AB: two 8-bit values, containing registers or small numbers
// Used in FASTCALL3
#define LUAU_INSN_AUX_A(aux) ((aux) & 0xff)
#define LUAU_INSN_AUX_B(aux) (((aux) >> 8) & 0xff)

// Auxiliary KV: unsigned 24-bit constant index
// Used in LOP_JUMPXEQK* instructions
#define LUAU_INSN_AUX_KV(aux) ((aux) & 0xffffff)

// Auxiliary KB: 1-bit constant value
// Used in LOP_JUMPXEQKB instruction
#define LUAU_INSN_AUX_KB(aux) ((aux) & 0x1)

// Auxiliary NOT: 1-bit negation flag
// Used in LOP_JUMPXEQK* instructions
#define LUAU_INSN_AUX_NOT(aux) ((aux) >> 31)

// Luwu try expressions: operand B of LOP_WRAPRESULT
enum LuauWrapResultForm
{
    LBC_WRAPRESULT_OK = 0,
    // The error in A and its `Err` in A + 1. The result is that `Err`. When A + 1 is nil, it's a new `Err` that doesn't
    // know where the error was raised.
    LBC_WRAPRESULT_ERR = 1,
    // Whether an arm whose pattern doesn't test the error takes it, as a boolean: only a failure. An error that implements
    // `Error.Uncatchable` never is one. An `Ok` gives `true` because it has no error.
    // A + 1 has the source text of the arm as a string, for the traceback of an error that the arm skips.
    LBC_WRAPRESULT_TAKEFAILURE = 2,
    // The same for an arm that tests the error, once the error passed the test. An error that implements
    // `Error.Uncatchable` is raised again instead.
    LBC_WRAPRESULT_TAKETESTED = 3,
    // The same for an arm that names the error's class, the only kind of arm that takes an interrupt.
    LBC_WRAPRESULT_TAKENAMED = 4,
    // No arm took the result. For an `Err` this lays out the call that raises the error again: `Err.raise` in A and the
    // `Err` in A + 1. For an `Ok` it puts `false` in A.
    LBC_WRAPRESULT_RERAISE = 5,
};

// Luwu try expressions: the flags of a protected range
enum LuauTryRangeFlags
{
    // The handler needs the `Err` object
    LBC_TRYRANGE_NEEDSERR = 1 << 0,
    // A `try` without arms: it catches failures, and the other errors pass it
    LBC_TRYRANGE_FAILURESONLY = 1 << 1,
};

// Luwu try expressions: operand C of LOP_RESULTGET
enum LuauResultGetForm
{
    LBC_RESULTGET_OK = 0,
    LBC_RESULTGET_ERR = 1,
};

// Luwu try expressions: a result kept in registers holds its value or error, the `Err` or nil that LOP_WRAPRESULT's `err`
// form reads, then whether it's an `ok`
#define LBC_TRYRESULT_OKFLAG 2

// Luwu Classes (rfcs/classes): JUMPXISA aux flags (see LOP_JUMPXISA)
// Jump when the value is an instance of the class, rather than when it is not
#define LBC_JUMPXISA_JUMPIFINSTANCE (1u << 31)
// The class operand must be checked at runtime
#define LBC_JUMPXISA_CHECKCLASS (1u << 30)

// Luwu Classes (rfcs/classes): operand C of LOP_NEWOBJECT, how the instance is initialized (see LOP_NEWOBJECT)
#define LBC_NEWOBJECT_DEFAULT 0
#define LBC_NEWOBJECT_INIT 1
#define LBC_NEWOBJECT_FIELDS 2
#define LBC_NEWOBJECT_ALLOC 3
#define LBC_NEWOBJECT_APPLY 4

// Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): operand C of LOP_PRESIZETABLE (see LOP_PRESIZETABLE)
#define LBC_PRESIZE_ITER_ARRAY 0
#define LBC_PRESIZE_ITER_HASH 1
#define LBC_PRESIZE_RANGE_ARRAY 2
#define LBC_PRESIZE_RANGE_HASH 3
#define LBC_PRESIZE_TRIM 4
// The largest size a numeric range presizes to. A range's trip count is only an upper bound when the comprehension
// filters or breaks, so `{ for i = 1, 1e9 when ... }` mustn't allocate for a billion elements up front.
#define LBC_PRESIZE_RANGE_LIMIT (1 << 16)

// Auxilary 16-bit constant index and 16-bit cachedslot
// Used in LOP_GETUDATAKS, LOP_SETUDATAKS and LOP_NAMECALLUDATA
#define LUAU_INSN_AUX_KV16(aux) ((aux) & 0xffffu)
#define LUAU_INSN_AUX_SLOT(aux) ((aux) >> 16)

#define LUAU_INSN_FBSLOT_SEALED 0xFFFFFFFF

// Bytecode tags, used internally for bytecode encoded as a string
enum LuauBytecodeTag
{
    // Legacy Luau bytecode version; runtime loads [MIN, MAX]. The Luwu compiler never emits it (see LuwuBytecodeTag).
    LBC_VERSION_MIN = 3,
    LBC_VERSION_MAX = 12,
    // Type encoding version
    LBC_TYPE_VERSION_MIN = 1,
    LBC_TYPE_VERSION_MAX = 3,
    LBC_TYPE_VERSION_TARGET = 3,
    // Types of constant table entries
    LBC_CONSTANT_NIL = 0,
    LBC_CONSTANT_BOOLEAN,
    LBC_CONSTANT_NUMBER,
    LBC_CONSTANT_STRING,
    LBC_CONSTANT_IMPORT,
    LBC_CONSTANT_TABLE,
    LBC_CONSTANT_CLOSURE,
    LBC_CONSTANT_VECTOR,
    LBC_CONSTANT_TABLE_WITH_CONSTANTS,
    LBC_CONSTANT_INTEGER,
    LBC_CONSTANT_CLASS_SHAPE,
    LBC_CONSTANT_VECTORD,
    LBC_CONSTANT_INTEGER_HEAP,
    // Luwu Tags (rfcs/tags.md): a tag without a class: its name, then the name of the field it holds or 0, both as string
    // table indices, then its LBC_TAG_* flags. Loading the constant declares the tag, and its value is the tag or its
    // constructor. WIP bytecode only.
    LBC_CONSTANT_TAG,

    /** WARNING: This must always be last. */
    LBC_CONSTANT__COUNT
};

// Luwu bytecode versioning: the header of Luwu bytecode, which the compiler always emits (see "Luwu bytecode version history").
enum LuwuBytecodeTag
{
    // First byte of a Luwu blob. Upstream versions are counted up from 1 and 0 marks a compile error.
    LWBC_MAGIC = 0xff,
    // Released Luwu versions the runtime loads; the compiler emits TARGET
    LWBC_VERSION_MIN = 1,
    LWBC_VERSION_MAX = 1,
    LWBC_VERSION_TARGET = 1,
    // In-progress format changes, emitted while their feature flags are on
    LWBC_VERSION_WIP = 200,
    // LWBC_MAGIC, the Luwu version and the type encoding version
    LWBC_HEADER_SIZE = 3,
};

// Luwu bytecode versioning: the last opcode, builtin id and type tag legacy (upstream-numbered) bytecode may use; anything past
// them comes from a newer upstream Luau or from Luwu's own additions, which only Luwu bytecode carries.
#define LBC_LEGACY_LAST_OPCODE LOP_CMPPROTO
#define LBC_LEGACY_LAST_BUILTIN LBF_BUFFER_ISFROZEN
#define LBC_LEGACY_LAST_TYPE LBC_TYPE_SYMNONE

// Luwu Classes (rfcs/classes): per-member attribute bits serialized as part of
// LBC_CONSTANT_CLASS_SHAPE, as a varint. The single source of truth for these bits; both the compiler
// (Compiler/src/Compiler.cpp) and the VM (VM/src/lclass.h/.cpp) use these directly. The VM keeps them in
// 32 bits; native code only tests bits in the low byte (PRIVATE, CONST, FINAL and UNREADABLE).
#define LBC_CLASSMEMBER_PRIVATE (1 << 0)
#define LBC_CLASSMEMBER_CONST (1 << 1)
// Luwu Traits (rfcs/classes/traits.md): set on a trait's `final` members, which implementing classes can't define.
#define LBC_CLASSMEMBER_FINAL (1 << 2)
// Never serialized: the VM sets this on a member that nothing may read by name. Every class's `__init` has it, since
// calling `__init` on a constructed object would re-run construction, which may reassign its `const` fields.
// Construction finds `__init` through Class::initoffset, so it is unaffected. A trait's members other than its
// functions have it too (luaR_sealclassshape). So do the fields of an `Err` that are written when they're first read
// (luaR_writeerrorigin). Lives here so no compiler-emitted bit can collide with it.
#define LBC_CLASSMEMBER_UNREADABLE (1 << 3)

// Bits 4 and 5 mean one thing on a field and another on a function (LBC_CLASSMEMBER_FIELD tells them apart).
//
// A field's default: set on properties that get a value when constructed, from a default value expression (see
// AstClassProperty::defaultValue) or a primary constructor or trait parameter of the same name. Luwu Traits
// (rfcs/classes/traits.md): a field that overrides a trait's needs it (see luaR_implementtraits).
#define LBC_CLASSMEMBER_HASDEFAULT (1 << 4)
// A field's default that is a compile-time constant: the value is serialized inline in LBC_CONSTANT_CLASS_SHAPE (a
// constant table index follows the flags) and copied straight into each new instance, instead of being produced by
// the synthesized `__defaults` closure. Only object fields carry it, always with LBC_CLASSMEMBER_HASDEFAULT.
#define LBC_CLASSMEMBER_CONSTDEFAULT (1 << 5)
// Luwu Traits (rfcs/classes/traits.md): a trait's function that takes `self`. Reading it through the trait dispatches
// to the receiver's class (luaR_traitmethod).
#define LBC_CLASSMEMBER_TAKESSELF (1 << 4)
// Luwu Traits (rfcs/classes/traits.md): a trait's class method, a function whose first parameter is `Self`. Like a
// method, it's read through the trait as a dispatcher to the receiver's class, here the class value itself.
#define LBC_CLASSMEMBER_TAKESCLASS (1 << 5)

// Luwu Traits (rfcs/classes/traits.md): a trait's expected members (`expect name: T`, `expect function name(self)`),
// which implementing classes must declare themselves. An expected function's static member is nil. Who may provide
// one (`expect class to implement`) is in the shape's expect targets (LBC_CLASSSHAPE_EXPECTTARGETS).
#define LBC_CLASSMEMBER_EXPECTED (1 << 6)
// Luwu Traits (rfcs/classes/traits.md): a trait's scoped member (`scoped function name`, `scoped name = value`), which
// implementing classes don't get as a member: they read it through the trait (luaR_getqualified). On a class's object
// field, it marks the unnamed slot that holds the class's value of a trait's per-object scoped field
// (`Animal.species = value`), and LBC_NEWCLASSMEMBER_QUALIFIEDFIELD says which trait's field it is.
#define LBC_CLASSMEMBER_SCOPED (1 << 7)

// Luwu Traits (rfcs/classes/traits.md): the member's placement, as the four words of an `inherit(...)` pattern. Each
// says who reads the member, relative to the value that declares it.
// - OWN: the declaring class or trait value (`Animal.x`).
// - CLASSES: implementing classes' values (`Cat.x`). In a class, OWN and CLASSES both mean the class value.
// - OBJECTS: objects (`cat.x`).
// - TRAITS: each trait that needs the declaring one gets a copy.
// - TAGS (Luwu Tags, rfcs/tags.md, bit 17 below): tags implementing the trait.
// The placements map to these bits: `static` is OWN | CLASSES, `shared` is OWN | CLASSES | OBJECTS | TAGS, `own` is OWN,
// and an object field is OBJECTS. A method is placed like `shared`. Members with OWN or CLASSES and no OBJECTS are read
// through the class value only. An object's slot check stops at Class::objectmembercount, before the static
// slots these members take. A member with none of the four (`__init`, `__defaults`) is the VM's.
#define LBC_CLASSMEMBER_OWN (1 << 8)
#define LBC_CLASSMEMBER_CLASSES (1 << 9)
#define LBC_CLASSMEMBER_OBJECTS (1 << 10)
#define LBC_CLASSMEMBER_TRAITS (1 << 11)
// The pattern bits together, and the two that mean the class or trait value. Luau/Placement.h answers what a placement means.
#define LBC_CLASSMEMBER_PLACEMENT \
    (LBC_CLASSMEMBER_OWN | LBC_CLASSMEMBER_CLASSES | LBC_CLASSMEMBER_OBJECTS | LBC_CLASSMEMBER_TRAITS | LBC_CLASSMEMBER_TAGS)
#define LBC_CLASSMEMBER_ONVALUE (LBC_CLASSMEMBER_OWN | LBC_CLASSMEMBER_CLASSES)

// Set on the `__init` a primary constructor implies (`class Cat(name: string)`). Such an `__init`
// only assigns fields from its parameters, which is what lets a construction site initialize the
// instance positionally (LOP_NEWOBJECT's FIELDS form) instead of calling it: the VM checks this bit
// before honoring that form on a class that has a custom `__init`.
#define LBC_CLASSMEMBER_PRIMARYINIT (1 << 12)
// Luwu Traits (rfcs/classes/traits.md): set on a trait's expected function that implementing classes may leave out
// (`expect function name?(self)`). Shares its bit with LBC_CLASSMEMBER_PRIMARYINIT, which is only ever set on a class's
// `__init`: a trait has no `__init`, and a class no expected members.
#define LBC_CLASSMEMBER_OPTIONAL (1 << 12)
// Luwu Traits (rfcs/classes/traits.md): the member is a field, of each object or on the class value. A static slot
// holds either a field (`static count = 0`) or a function, and their placements can be the same.
#define LBC_CLASSMEMBER_FIELD (1 << 13)
// Luwu Destructuring (rfcs/destructuring.md): set on an instance member that a primary constructor parameter declares.
// Its position, 0 for the first parameter, follows the flags (after the constant default's index, when it has one). A
// positional pattern `.(a, b)` reads members in that order (LOP_GETPOSITIONAL).
#define LBC_CLASSMEMBER_POSITIONAL (1 << 14)
// Luwu Tags (rfcs/tags.md): operand C of LOP_GETPOSITIONAL for `x.0`, which reads a tag's field
#define LBC_POSITION_ZERO 255
// Luwu Traits (rfcs/classes/traits.md): a metamethod that the values its OWN and CLASSES bits name use as their own too:
// the trait value for OWN, and each implementing class's value for CLASSES (`static function __lt(a, b)` in a trait). A
// metamethod without it is only its objects'.
#define LBC_CLASSMEMBER_VALUEMETAMETHOD (1 << 16)
// Luwu Tags (rfcs/tags.md): the `tags` word of a placement. Only a trait's member has it.
#define LBC_CLASSMEMBER_TAGS (1 << 17)
// Luwu Nested Declarations (rfcs/nested-declarations.md): a const field in a static slot, placed as written, that holds a class or trait
// declared in the class's body. Giving it its value (LBC_NEWCLASSMEMBER_FIELD) makes the class the nested one's outer
// class (`class.parent`). Only with LBC_CLASSMEMBER_FIELD, LBC_CLASSMEMBER_CONST and LBC_CLASSMEMBER_HASDEFAULT.
#define LBC_CLASSMEMBER_NESTED (1 << 15)

// Luwu Traits (rfcs/classes/traits.md): who may provide an expected member, in the shape's expect targets
// (LBC_CLASSSHAPE_EXPECTTARGETS). An expected member that isn't listed may be provided by anyone.
enum LuauClassExpectTarget
{
    // `expect class to implement`: only an implementing class
    LBC_EXPECTTARGET_CLASS = 1,
    // `expect trait to implement`: only a trait that needs this one
    LBC_EXPECTTARGET_TRAIT = 2,
};

// Luwu Classes (rfcs/classes): the most members a class can have. The slot for `__init` and
// the members a trait gives the class count too. The VM keeps some member offsets in 16 bits.
#define LBC_CLASS_MEMBER_LIMIT 65534

// Luwu Traits (rfcs/classes/traits.md): operand B of LOP_NEWCLASSMEMBER for a class's `implements` list
#define LBC_NEWCLASSMEMBER_IMPLEMENTS 1
// The AUX of that instruction has the number of listed traits. LBC_IMPLEMENTS_TAGVARIANT is set for a tag that is a variant
// of the first one. A class has LBC_CLASSSHAPE_VARIANT for the same fact. LBC_IMPLEMENTS_TAGBODY says that the last trait
// listed is the `with` body of the tag. LBC_IMPLEMENTS_TAGDECLARATION says that the register after the arguments' counts has
// the constant the tag was copied from. The VM keeps the checked traits of the first run there for the next runs.
#define LBC_IMPLEMENTS_COUNT(aux) ((aux) & 0xff)
#define LBC_IMPLEMENTS_TAGVARIANT (1u << 8)
#define LBC_IMPLEMENTS_TAGBODY (1u << 9)
#define LBC_IMPLEMENTS_TAGDECLARATION (1u << 10)
// How many registers the instruction reads
#define LBC_IMPLEMENTS_REGISTERS(aux) (LBC_IMPLEMENTS_COUNT(aux) * 2 + (((aux) & LBC_IMPLEMENTS_TAGDECLARATION) != 0))
// Luwu Traits (rfcs/classes/traits.md): operand B of LOP_NEWCLASSMEMBER for a class's compiled copy of a trait's function
#define LBC_NEWCLASSMEMBER_TRAITCOPY 2
// Luwu Traits (rfcs/classes/traits.md): operand B of LOP_NEWCLASSMEMBER for a class's qualified implementation of a trait's
// function, `function Json.name`: C holds the function, C+1 the trait, and AUX names the function as a constant string
#define LBC_NEWCLASSMEMBER_QUALIFIED 3
// Luwu Traits (rfcs/classes/traits.md): operand B of LOP_NEWCLASSMEMBER for the value of a field on the class value
// (LBC_CLASSMEMBER_FIELD on a static slot): C holds the value and AUX names the field
#define LBC_NEWCLASSMEMBER_FIELD 4
// Luwu Classes (rfcs/classes): operand B of LOP_NEWCLASSMEMBER for the class's constructor, the function a call on the
// class runs (Class::constructor). C holds the function; AUX is unused.
#define LBC_NEWCLASSMEMBER_CONSTRUCTOR 9
// Luwu Traits (rfcs/classes/traits.md): operand B of LOP_NEWCLASSMEMBER for a class's value of a trait's per-object scoped
// field, `Animal.species = value`. C holds the number of the class's object slot that holds each object's value
// (LBC_CLASSMEMBER_SCOPED), C+1 the trait, and AUX names the field as a constant string. The class's
// constructors compute the value like a field default.
#define LBC_NEWCLASSMEMBER_QUALIFIEDFIELD 5
// Luwu Traits (rfcs/classes/traits.md): operands B of LOP_NEWCLASSMEMBER for a class's value of a trait's scoped field on
// the class, `shared Animal.species = value` (`scoped shared`) and `static Animal.species = value` (`scoped static`). C
// holds the value, C+1 the trait, and AUX names the field as a constant string. A class's C holds `true` instead: its value
// comes later in an LBC_NEWCLASSMEMBER_QUALIFIEDVALUE form.
#define LBC_NEWCLASSMEMBER_QUALIFIEDSHARED 6
#define LBC_NEWCLASSMEMBER_QUALIFIEDSTATIC 7
// Luwu Traits (rfcs/classes/traits.md): operand B of LOP_NEWCLASSMEMBER for a metamethod of the class or trait value itself
// (`function __tostring(Self)`, a trait's `own function __tostring(trait)`): C holds the function and AUX names it
#define LBC_NEWCLASSMEMBER_VALUEMETAMETHOD 8
// Luwu Classes (rfcs/classes): LBC_NEWCLASSMEMBER_VALUEMETAMETHOD for one declared `private`
#define LBC_NEWCLASSMEMBER_PRIVATEVALUEMETAMETHOD 10
// Luwu Traits (rfcs/classes/traits.md): whether operand B of LOP_NEWCLASSMEMBER adds a metamethod of the class or trait value
// Luwu Traits (rfcs/classes/traits.md): a trait's scoped function (form 0 otherwise), and a scoped field on the class value
// (LBC_NEWCLASSMEMBER_FIELD otherwise). They tell a scoped member from an unscoped one of the same name.
#define LBC_NEWCLASSMEMBER_SCOPED 11
#define LBC_NEWCLASSMEMBER_SCOPEDFIELD 12
// Luwu Traits (rfcs/classes/traits.md): LBC_NEWCLASSMEMBER_TRAITCOPY for a copy of a trait's scoped function
#define LBC_NEWCLASSMEMBER_SCOPEDTRAITCOPY 13
// Luwu Traits (rfcs/classes/traits.md): operand B of LOP_NEWCLASSMEMBER that resolves the trait in A's copies of the
// `inherit(traits)` members of the traits it needs (luaR_resolvetraitcopies). The compiler emits it once every trait the
// trait needs is declared. C and AUX are unused.
#define LBC_NEWCLASSMEMBER_RESOLVETRAITCOPIES 14
// Luwu Traits (rfcs/classes/traits.md): operand B of LOP_NEWCLASSMEMBER that runs the `__implemented` hooks of the traits
// the class in A implements (luaR_runimplementedhooks). The compiler emits it after the IMPLEMENTS form and the values
// of the fields on the class value, so a hook sees the finished class. C and AUX are unused.
#define LBC_NEWCLASSMEMBER_IMPLEMENTED 15
// Luwu Traits (rfcs/classes/traits.md): operand B of LOP_NEWCLASSMEMBER for the value of a class's `shared Animal.kind =
// value` or `static Animal.kind = value`, computed with the class value's other fields after the IMPLEMENTS form. C holds the
// value, C+1 the trait, and AUX names the field as a constant string.
#define LBC_NEWCLASSMEMBER_QUALIFIEDVALUE 16
// Luwu Traits (rfcs/classes/traits.md): form 0 and LBC_NEWCLASSMEMBER_TRAITCOPY for a function only objects read
// (`inherit(objects) function f(self)`). A function only the class value reads may share its name, so the VM finds the
// slot through the name objects read.
#define LBC_NEWCLASSMEMBER_OBJECTS 17
#define LBC_NEWCLASSMEMBER_OBJECTSTRAITCOPY 18
// Luwu Nested Declarations (rfcs/nested-declarations.md): LBC_NEWCLASSMEMBER_FIELD for a nested class only objects read
// (`inherit(objects) class Inner end`). A field only the class value reads may share its name, so the VM finds the slot
// through the name objects read.
#define LBC_NEWCLASSMEMBER_OBJECTSFIELD 19
// Luwu Tags (rfcs/tags.md): form 0 and LBC_NEWCLASSMEMBER_FIELD for a member that tags read and the class or trait value
// doesn't. A trait can have another member of that name for objects.
#define LBC_NEWCLASSMEMBER_TAGS 20
#define LBC_NEWCLASSMEMBER_TAGSFIELD 21
// Luwu Classes (rfcs/classes): operand B of LOP_NEWCLASSMEMBER for a class statement that can run more than once. It comes
// right after the class constant is loaded into C and puts a new class of the same shape in A. AUX is unused.
#define LBC_NEWCLASSMEMBER_NEWCLASS 22
#define LBC_NEWCLASSMEMBER_ISFIELD(b) \
    ((b) == LBC_NEWCLASSMEMBER_FIELD || (b) == LBC_NEWCLASSMEMBER_SCOPEDFIELD || (b) == LBC_NEWCLASSMEMBER_OBJECTSFIELD || \
     (b) == LBC_NEWCLASSMEMBER_TAGSFIELD)
// Whether operand B of LOP_NEWCLASSMEMBER gives a function to the class or trait
#define LBC_NEWCLASSMEMBER_ISFUNCTION(b) \
    ((b) == 0 || (b) == LBC_NEWCLASSMEMBER_SCOPED || (b) == LBC_NEWCLASSMEMBER_OBJECTS || (b) == LBC_NEWCLASSMEMBER_TAGS)
#define LBC_NEWCLASSMEMBER_ISTRAITCOPY(b) \
    ((b) == LBC_NEWCLASSMEMBER_TRAITCOPY || (b) == LBC_NEWCLASSMEMBER_SCOPEDTRAITCOPY || (b) == LBC_NEWCLASSMEMBER_OBJECTSTRAITCOPY)
#define LBC_NEWCLASSMEMBER_ISVALUEMETAMETHOD(b) ((b) == LBC_NEWCLASSMEMBER_VALUEMETAMETHOD || (b) == LBC_NEWCLASSMEMBER_PRIVATEVALUEMETAMETHOD)
// Luwu Classes (rfcs/classes): the LBC_CLASSMEMBER_* flags of the metamethod that operand B adds to the class or trait value
#define LBC_NEWCLASSMEMBER_VALUEMETAMETHODFLAGS(b) ((b) == LBC_NEWCLASSMEMBER_PRIVATEVALUEMETAMETHOD ? LBC_CLASSMEMBER_PRIVATE : 0)
// Luwu Traits (rfcs/classes/traits.md): whether operand B of LOP_NEWCLASSMEMBER gives a trait's member a value for the class,
// with the trait in C+1
#define LBC_NEWCLASSMEMBER_ISQUALIFIED(b) \
    ((b) == LBC_NEWCLASSMEMBER_QUALIFIED || (b) == LBC_NEWCLASSMEMBER_QUALIFIEDFIELD || (b) == LBC_NEWCLASSMEMBER_QUALIFIEDSHARED || \
     (b) == LBC_NEWCLASSMEMBER_QUALIFIEDSTATIC || (b) == LBC_NEWCLASSMEMBER_QUALIFIEDVALUE)

// Luwu Traits (rfcs/classes/traits.md): bits of the shape flags varint of LBC_CONSTANT_CLASS_SHAPE, written after the member
// counts.
// - TRAIT: the shape is a trait's rather than a class's.
// - IMPLEMENTS: the class has an `implements` list. It can't be constructed until its class statement has implemented
//   its traits, which grows its layout (see luaR_implementtraits), and code the statement runs before then may already
//   reach the class.
// - EXPECTTARGETS: after the members, the trait lists who may provide its expected members: a count, then a member
//   index (counting properties, then methods) and a LuauClassExpectTarget for each.
// - Luwu Enums (rfcs/nested-declarations.md): ENUM: the trait is an enum. Only its variants can implement or need it.
// - VARIANT: the class is a variant of the trait or enum it's declared in. That trait is the first entry of its
//   `implements` list, or of its `needs` for a variant trait, and the only enum it may implement or need.
#define LBC_CLASSSHAPE_TRAIT (1 << 0)
#define LBC_CLASSSHAPE_IMPLEMENTS (1 << 1)
#define LBC_CLASSSHAPE_EXPECTTARGETS (1 << 2)
#define LBC_CLASSSHAPE_ENUM (1 << 3)
#define LBC_CLASSSHAPE_VARIANT (1 << 5)
// Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): the class has a primary
// constructor. After the expected members' targets, a count of its parameters, then the property index of the field each
// one fills, in parameter order.
#define LBC_CLASSSHAPE_PARAMETERS (1 << 6)
// Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): members in static slots have
// positions. After the parameters, a count, then a member index (counting properties, then methods) and its position - 1
// for each. Which values read a member's position follows its placement.
#define LBC_CLASSSHAPE_STATICPOSITIONS (1 << 7)
// Luwu Classes (rfcs/classes): the class statement is in a loop of the function it's in. Error messages say so.
#define LBC_CLASSSHAPE_INLOOP (1 << 11)
// Luwu Tags (rfcs/tags.md): the trait is the `with` body of a tag. No code can name the trait.
#define LBC_CLASSSHAPE_TAGBODY (1 << 12)

// Luwu Tags (rfcs/tags.md): flags of LBC_CONSTANT_TAG. Only the tag's `with` body may read its field, or make its values.
#define LBC_TAG_PRIVATEFIELD (1 << 0)
#define LBC_TAG_PRIVATECONSTRUCTOR (1 << 1)
// The tag has no field or traits and isn't nested in a class, trait, or enum. The VM keeps such a declaration in 16 bytes.
// No other flag is set with it.
#define LBC_TAG_PLAIN (1 << 2)

// Luwu Tags (rfcs/tags.md): operand B of LOP_DECLARETAG
// - NEW: declares a new tag for a statement in a function or block. Without it the register already holds the tag.
// - DEFAULT: gives the tag its field's default
#define LBC_DECLARETAG_NEW (1 << 0)
#define LBC_DECLARETAG_DEFAULT (1 << 1)

// Luwu Classes (rfcs/classes): operand B of LOP_CHECKSELFCLASS. Instead of naming a register
// holding the class, take the class from the executing closure's `Proto::ownerclass`.
//
// A method's prologue check uses this form. The class it validates against is a constant of the
// proto, stamped there by luaR_addclassmember and GC-marked with it, so reading it from a register
// would cost a GETUPVAL on every call and force every method to capture its class as an upvalue --
// which in turn denies DUPCLOSURE sharing to methods that have no other upvalue.
//
// An *inlined* copy of a method body must NOT use this form: it executes inside the caller's proto,
// whose ownerclass is a different class or none, so it passes the class in a register. See
// Compiler.cpp's emitSelfClassCheck call sites.
//
// 255 is safe as a sentinel because the compiler never allocates it: kMaxRegisterCount is 255 and
// allocation is bounded by `top + count > kMaxRegisterCount`, so valid registers are 0..254.
#define LBC_SELFCLASS_OWNER 255
// Luwu Traits (rfcs/classes/traits.md): operand C of LOP_CHECKSELFCLASS in a class method's prologue (`function f(Self)`),
// which checks that A holds the class itself rather than one of its objects
#define LBC_SELFCLASS_CLASSMETHOD 2
// Type table tags
enum LuauBytecodeType
{
    LBC_TYPE_NIL = 0,
    LBC_TYPE_BOOLEAN,
    LBC_TYPE_NUMBER,
    LBC_TYPE_STRING,
    LBC_TYPE_TABLE,
    LBC_TYPE_FUNCTION,
    LBC_TYPE_THREAD,
    LBC_TYPE_USERDATA,
    LBC_TYPE_VECTOR,
    LBC_TYPE_BUFFER,
    LBC_TYPE_INTEGER,
    LBC_TYPE_SYMNONE,
    // Luwu Classes (rfcs/classes): a class value (the factory/namespace) and an object
    // (instance). Kept in the 12..14 gap below LBC_TYPE_ANY so existing values don't shift.
    LBC_TYPE_CLASS = 12,
    LBC_TYPE_OBJECT = 13,
    LBC_TYPE_BIGINT = 14,

    LBC_TYPE_ANY = 15,

    LBC_TYPE_TAGGED_USERDATA_BASE = 64,
    LBC_TYPE_TAGGED_USERDATA_END = 64 + 32,

    LBC_TYPE_OPTIONAL_BIT = 1 << 7,

    LBC_TYPE_INVALID = 256,
};

// Builtin function ids, used in LOP_FASTCALL
enum LuauBuiltinFunction
{
    LBF_NONE = 0,

    // assert()
    LBF_ASSERT,

    // math.
    LBF_MATH_ABS,
    LBF_MATH_ACOS,
    LBF_MATH_ASIN,
    LBF_MATH_ATAN2,
    LBF_MATH_ATAN,
    LBF_MATH_CEIL,
    LBF_MATH_COSH,
    LBF_MATH_COS,
    LBF_MATH_DEG,
    LBF_MATH_EXP,
    LBF_MATH_FLOOR,
    LBF_MATH_FMOD,
    LBF_MATH_FREXP,
    LBF_MATH_LDEXP,
    LBF_MATH_LOG10,
    LBF_MATH_LOG,
    LBF_MATH_MAX,
    LBF_MATH_MIN,
    LBF_MATH_MODF,
    LBF_MATH_POW,
    LBF_MATH_RAD,
    LBF_MATH_SINH,
    LBF_MATH_SIN,
    LBF_MATH_SQRT,
    LBF_MATH_TANH,
    LBF_MATH_TAN,

    // bit32.
    LBF_BIT32_ARSHIFT,
    LBF_BIT32_BAND,
    LBF_BIT32_BNOT,
    LBF_BIT32_BOR,
    LBF_BIT32_BXOR,
    LBF_BIT32_BTEST,
    LBF_BIT32_EXTRACT,
    LBF_BIT32_LROTATE,
    LBF_BIT32_LSHIFT,
    LBF_BIT32_REPLACE,
    LBF_BIT32_RROTATE,
    LBF_BIT32_RSHIFT,

    // type()
    LBF_TYPE,

    // string.
    LBF_STRING_BYTE,
    LBF_STRING_CHAR,
    LBF_STRING_LEN,

    // typeof()
    LBF_TYPEOF,

    // string.
    LBF_STRING_SUB,

    // math.
    LBF_MATH_CLAMP,
    LBF_MATH_SIGN,
    LBF_MATH_ROUND,

    // raw*
    LBF_RAWSET,
    LBF_RAWGET,
    LBF_RAWEQUAL,

    // table.
    LBF_TABLE_INSERT,
    LBF_TABLE_UNPACK,

    // vector ctor
    LBF_VECTOR,

    // bit32.count
    LBF_BIT32_COUNTLZ,
    LBF_BIT32_COUNTRZ,

    // select(_, ...)
    LBF_SELECT_VARARG,

    // rawlen
    LBF_RAWLEN,

    // bit32.extract(_, k, k)
    LBF_BIT32_EXTRACTK,

    // get/setmetatable
    LBF_GETMETATABLE,
    LBF_SETMETATABLE,

    // tonumber/tostring
    LBF_TONUMBER,
    LBF_TOSTRING,

    // bit32.byteswap(n)
    LBF_BIT32_BYTESWAP,

    // buffer.
    LBF_BUFFER_READI8,
    LBF_BUFFER_READU8,
    LBF_BUFFER_WRITEU8,
    LBF_BUFFER_READI16,
    LBF_BUFFER_READU16,
    LBF_BUFFER_WRITEU16,
    LBF_BUFFER_READI32,
    LBF_BUFFER_READU32,
    LBF_BUFFER_WRITEU32,
    LBF_BUFFER_READF32,
    LBF_BUFFER_WRITEF32,
    LBF_BUFFER_READF64,
    LBF_BUFFER_WRITEF64,

    // vector.
    LBF_VECTOR_MAGNITUDE,
    LBF_VECTOR_NORMALIZE,
    LBF_VECTOR_CROSS,
    LBF_VECTOR_DOT,
    LBF_VECTOR_FLOOR,
    LBF_VECTOR_CEIL,
    LBF_VECTOR_ABS,
    LBF_VECTOR_SIGN,
    LBF_VECTOR_CLAMP,
    LBF_VECTOR_MIN,
    LBF_VECTOR_MAX,

    // math.lerp
    LBF_MATH_LERP,

    // vector.lerp
    LBF_VECTOR_LERP,

    // math.
    LBF_MATH_ISNAN,
    LBF_MATH_ISINF,
    LBF_MATH_ISFINITE,

    // Luwu Integers (rfcs/integers.md): the 39 ids after LBF_MATH_ISFINITE were upstream Luau's `integer` library and
    // `buffer.readinteger`/`writeinteger`. Luwu's integers are a different design, so the ids stay unused (legacy
    // bytecode that names one calls the function instead), and the ids after them keep their numbers.
    LBF_BUFFER_ISFROZEN = LBF_MATH_ISFINITE + 40,

    // Luwu Classes (rfcs/classes): class.isinstance(value, class) -> boolean
    LBF_CLASS_ISINSTANCE,

    // Luwu Traits (rfcs/classes/traits.md): class.of(value) -> class?, which `Self` in a trait method calls
    LBF_CLASS_OF,

    // Luwu String Extensions (rfcs/string-extensions.md): string.startswith/endswith/contains(s, needle, ...) -> boolean
    LBF_STRING_STARTSWITH,
    LBF_STRING_ENDSWITH,
    LBF_STRING_CONTAINS,

    // Luwu try expressions: constructing a `Some`, `Ok` or `Err` without a call frame
    LBF_OPTION_SOME,
    LBF_RESULT_OK,
    LBF_RESULT_ERR,

    // Luwu bundles: `bundle.pack` and `bundle.unpack` without a call frame
    LBF_BUNDLE_PACK,
    LBF_BUNDLE_UNPACK,

    // Luwu: string.format(format, ...) -> string, which interpolated strings compile to
    LBF_STRING_FORMAT,

    // Luwu collections: `Vec` and `VecDeque` methods (Luau/CollectionMethods.h). FASTCALL names the receiver's
    // register, and the builtin runs only for a receiver of the builtin class; anything else falls back to the method
    // call.
    LBF_VEC_PUSH,
    LBF_VEC_POP,
    LBF_COLLECTION_AT,
    LBF_COLLECTION_GET,
    LBF_COLLECTION_SET,
    LBF_VECDEQUE_PUSHBACK,
    LBF_VECDEQUE_PUSHFRONT,
    LBF_VECDEQUE_POPBACK,
    LBF_VECDEQUE_POPFRONT,
    LBF_COLLECTION_FRONT,
    LBF_COLLECTION_BACK,

    // Luwu Integers (rfcs/integers.md): `integer.mode(i)` and `integer.cast(from, mode)` without a call frame
    LBF_INTEGER_MODE,
    LBF_INTEGER_CAST,

    // Luwu Integers (rfcs/integers.md): the bit functions of the `integer` library and the same methods of integers
    // (`integer.bxor(a, b)` and `a:bxor(b)`). A method call names the receiver's register, and anything but an integer
    // falls back to the method call.
    LBF_INTEGER_BAND,
    LBF_INTEGER_BOR,
    LBF_INTEGER_BXOR,
    LBF_INTEGER_BNOT,
    LBF_INTEGER_LSHIFT,
    LBF_INTEGER_RSHIFT,
    LBF_INTEGER_LROTATE,
    LBF_INTEGER_RROTATE,
    LBF_INTEGER_BTEST,
    LBF_INTEGER_EXTRACT,
    LBF_INTEGER_COUNTLZ,
    LBF_INTEGER_COUNTRZ,
    LBF_INTEGER_POPCOUNT,
    LBF_INTEGER_BSWAP,
};

// Capture type, used in LOP_CAPTURE
enum LuauCaptureType
{
    LCT_VAL = 0,
    LCT_REF,
    LCT_UPVAL,
};

// Proto flag bitmask, stored in Proto::flags
enum LuauProtoFlag
{
    // used to tag main proto for modules with --!native
    LPF_NATIVE_MODULE = 1 << 0,
    // used to tag individual protos as not profitable to compile natively
    LPF_NATIVE_COLD = 1 << 1,
    // used to tag main proto for modules that have at least one function with native attribute
    LPF_NATIVE_FUNCTION = 1 << 2,
    // function can be inlined
    LPF_INLINABLE = 1 << 3,
    // Luwu Classes (rfcs/classes): code of a class whose statement makes a new class each run. Upvalue 0 is the class of the
    // run that the closure was created in (luaR_ownerof). Set by the VM when the class registers it; never serialized.
    LPF_CLASS_UPVALUE = 1 << 4,
    // Luwu Classes (rfcs/classes): a function only the VM calls, such as a class's `__defaults` or `__implements`. The
    // debug library never hands it out (lua_getinfo), since its code trusts what construction passes it. Set by the
    // VM when the class registers it; never serialized.
    LPF_VM_INTERNAL = 1 << 7,
    // function that reads upvalues and can be inlined only by runtime inlining
    LPF_INLINABLE_WITH_UPVALUES = 1 << 5,
    // inlinable function marked `@[inline(reason)]`: runtime inlining allows it a larger size
    LPF_INLINE_ENCOURAGED = 1 << 6,
};

enum LuauFeedbackType
{
    LFT_CALLTARGET = 0
};
