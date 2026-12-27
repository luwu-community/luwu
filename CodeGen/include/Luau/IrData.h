// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Bytecode.h"
#include "Luau/DenseHash.h"
#include "Luau/IrAnalysis.h"
#include "Luau/Label.h"
#include "Luau/RegisterX64.h"
#include "Luau/RegisterA64.h"
#include "Luau/SmallVector.h"

#include <optional>
#include <vector>

#include <stdint.h>
#include <string.h>

#define OP_A(inst) getOp(inst, 0)
#define OP_B(inst) getOp(inst, 1)
#define OP_C(inst) getOp(inst, 2)
#define OP_D(inst) getOp(inst, 3)
#define OP_E(inst) getOp(inst, 4)
#define OP_F(inst) getOp(inst, 5)
#define OP_G(inst) getOp(inst, 6)

struct Proto;

namespace Luau
{
namespace CodeGen
{

struct LoweringStats;

constexpr uint8_t kUnknownTag = 0xff;

// IR extensions to LuauBuiltinFunction enum (these only exist inside IR, and start from 256 to avoid collisions)
enum
{
    LBF_IR_MATH_LOG2 = 256,
};

// IR instruction command.
// In the command description, following abbreviations are used:
// * Rn - VM stack register slot, n in 0..254
// * Kn - VM proto constant slot, n in 0..2^23-1
// * UPn - VM function upvalue slot, n in 0..199
// * A, B, C, D, E, F, G are instruction arguments
enum class IrCmd : uint8_t
{
    NOP,

    // Load a tag from TValue
    // A: Rn or Kn
    LOAD_TAG,

    // Load extra from TValue
    // A: Rn or Kn
    LOAD_EXTRA,

    // Load a pointer (*) from TValue
    // A: Rn or Kn
    LOAD_POINTER,

    // Load buffer data (buffer->data) from a Buffer TValue
    // A: pointer (Buffer from LOAD_POINTER)
    LOAD_BUFFER_DATA,

    // Load a double number from TValue
    // A: Rn or Kn
    LOAD_DOUBLE,

    // Load an int from TValue
    // A: Rn
    LOAD_INT,

    // Load an int64 from TValue
    // A: Rn
    LOAD_INT64,

    // Load a float field from vector (use FLOAT_TO_NUM to convert to double)
    // A: Rn or Kn
    // B: int (offset from the start of TValue)
    LOAD_FLOAT,

    // Load a TValue from memory
    // A: Rn or Kn or pointer (TValue)
    // B: int/none (optional 'A' pointer offset)
    // C: tag/none (tag of the value being loaded)
    LOAD_TVALUE,

    // Load current environment table
    LOAD_ENV,

    // Get pointer (TValue) to table array at index
    // A: pointer (LuaTable)
    // B: int
    GET_ARR_ADDR,

    // Get pointer (LuaNode) to table node element at the active cached slot index
    // A: pointer (LuaTable)
    // B: unsigned int (pcpos)
    // C: Kn
    GET_SLOT_NODE_ADDR,

    // Get pointer (LuaNode) to table node element at the main position of the specified key hash
    // A: pointer (LuaTable)
    // B: unsigned int (hash)
    GET_HASH_NODE_ADDR,

    // Get pointer (TValue) to Closure upvalue.
    // A: pointer or undef (Closure)
    // B: UPn
    // When undef is specified, uses current function Closure.
    GET_CLOSURE_UPVAL_ADDR,

    // Luwu Classes (rfcs/classes): load the class the currently executing closure's proto belongs
    // to (`Closure::l.p->ownerclass`), or NULL when it belongs to none. Backs the
    // LBC_SELFCLASS_OWNER form of CHECKSELFCLASS, where a method validates `self` against its own
    // class without that class occupying a register or forcing an upvalue capture. Loop-invariant
    // within a frame.
    // No operands.
    LOAD_OWNER_CLASS,

    // Store a tag into TValue
    // A: Rn
    // B: tag
    STORE_TAG,

    // Store an integer into the extra field of the TValue
    // A: Rn
    // B: int
    STORE_EXTRA,

    // Store a pointer (*) into TValue
    // A: Rn
    // B: pointer
    STORE_POINTER,

    // Store a double number into TValue
    // A: Rn
    // B: double
    STORE_DOUBLE,

    // Store an int into TValue
    // A: Rn
    // B: int
    STORE_INT,

    // Store an int64 into TValue
    // A: Rn
    // B: int64
    STORE_INT64,

    // Luwu Integers (rfcs/integers.md): store an inline integer of an IntegerMode. Const prop forwards its value and mode
    // to later loads, and turns a MOVE of it into another STORE_INTEGER, so nothing loads the whole TValue back while
    // its separate stores are pending.
    // A: Rn
    // B: int64
    // C: int (IntegerMode)
    STORE_INTEGER,

    // Store a vector into TValue
    // When optional 'E' tag is present, it is written out to the TValue as well
    // A: Rn
    // B: float (x)
    // C: float (y)
    // D: float (z)
    // E: tag (optional)
    STORE_VECTOR,

    // Store a TValue into memory
    // A: Rn or pointer (TValue)
    // B: TValue
    // C: int (optional 'A' pointer offset)
    STORE_TVALUE,

    // Store a pair of tag and value into memory
    // A: Rn or pointer (TValue)
    // B: tag (must be a constant)
    // C: int/double/pointer
    // D: int (optional 'A' pointer offset)
    STORE_SPLIT_TVALUE,

    // Add/Sub two integers together
    // A, B: int
    ADD_INT,
    SUB_INT,

    // Add two int64s
    // A, B: int64
    ADD_INT64,
    // Subtract two int64s
    // A, B: int64
    SUB_INT64,
    // Multiply two int64s
    // A, B: int64
    MUL_INT64,
    // Signed truncating division
    // A, B: int64
    DIV_INT64,
    // Signed floored division
    // A, B: int64
    IDIV_INT64,

    // Signed truncating remainder
    // Unsigned remainder
    // Signed floored modulus
    // A, B: int64
    MOD_INT64,

    // Guard against int64 RFC behavior
    // If b is 0, throws a division by zero error.
    // If a is -2^63 and b is -1, throws an overflow error.
    // A, B: int64
    // C: block/vmexit/undef
    CHECK_DIV_INT64,

    // Luwu Integers (rfcs/integers.md): add, subtract or multiply two int64s, taking C when the result overflows, which
    // an `int` handles by growing into a bigint
    // A, B: int64
    // C: block/vmexit/undef
    ADD_INT64_CHECKED,
    SUB_INT64_CHECKED,
    MUL_INT64_CHECKED,

    // Luwu Integers (rfcs/integers.md): bitwise AND, OR and XOR of two int64s
    // A, B: int64
    // C: int (optional: the IntegerMode to wrap the result to)
    BITAND_INT64,
    BITOR_INT64,
    BITXOR_INT64,

    // Luwu Integers (rfcs/integers.md): shift an int64 left. The result is wrapped to the IntegerMode in C when given.
    // A: int64
    // B: int64 (the count, from 0 to 63)
    // C: int (optional)
    BITLSHIFT_INT64,

    // Luwu Integers (rfcs/integers.md): shift an int64 right, filling with zeroes. Given the IntegerMode in C, only a
    // `u64` fills with zeroes and every other mode copies the sign bit: the other unsigned modes' values are never negative.
    // A: int64
    // B: int64 (the count, from 0 to 63)
    // C: int (optional)
    BITRSHIFT_INT64,

    // Luwu Integers (rfcs/integers.md): rotate a sized integer's bits within the width of its IntegerMode, by the count
    // modulo the width, and wrap the result to the mode
    // A: int64
    // B: int64 (the count, not negative)
    // C: int (IntegerMode, not `int`)
    // D: int (0 rotates left, 1 right)
    BITROTATE_INT64,

    // Sign extend an 8-bit value
    // A: int
    SEXTI8_INT,

    // Sign extend a 16-bit value
    // A: int
    SEXTI16_INT,

    // Add/Sub/Mul/Div/Idiv/Mod two double numbers
    // A, B: double
    // In final x64 lowering, B can also be Rn or Kn
    ADD_NUM,
    SUB_NUM,
    MUL_NUM,
    DIV_NUM,
    IDIV_NUM,
    MOD_NUM,
    // A * B + C
    // A, B, C: double
    MULADD_NUM,

    // Get the minimum/maximum of two numbers
    // If one of the values is NaN, 'B' is returned as the result
    // A, B: double
    // In final x64 lowering, B can also be Rn or Kn
    MIN_NUM,
    MAX_NUM,

    // Negate a double number
    // A: double
    UNM_NUM,

    // Round number to negative infinity (math.floor)
    // A: double
    FLOOR_NUM,

    // Round number to positive infinity (math.ceil)
    // A: double
    CEIL_NUM,

    // Round number to nearest integer number, rounding half-way cases away from zero (math.round)
    // A: double
    ROUND_NUM,

    // Get square root of the argument (math.sqrt)
    // A: double
    SQRT_NUM,

    // Get absolute value of the argument (math.abs)
    // A: double
    ABS_NUM,

    // Get the sign of the argument (math.sign)
    // A: double
    SIGN_NUM,

    // Add/Sub/Mul/Div/Idiv/Mod two float numbers
    // A, B: float
    // In final x64 lowering, B can also be Rn or Kn
    ADD_FLOAT,
    SUB_FLOAT,
    MUL_FLOAT,
    DIV_FLOAT,

    // Get the minimum/maximum of two numbers
    // If one of the values is NaN, 'B' is returned as the result
    // A, B: float
    MIN_FLOAT,
    MAX_FLOAT,

    // Negate a float number
    // A: float
    UNM_FLOAT,

    // Round number to negative infinity
    // A: float
    FLOOR_FLOAT,

    // Round number to positive infinity
    // A: float
    CEIL_FLOAT,

    // Get square root of the argument
    // A: float
    SQRT_FLOAT,

    // Get absolute value of the argument
    // A: float
    ABS_FLOAT,

    // Get the sign of the argument
    // A: float
    SIGN_FLOAT,

    // Select B if C == D, otherwise select A
    // A, B: double (endpoints)
    // C, D: double (condition arguments)
    SELECT_NUM,

    // For each lane in the vector, select B if C == D, otherwise select A
    // A, B: TValue (endpoints)
    // C, D: TValue (condition arguments)
    SELECT_VEC,

    // Select one of the TValues based on the truthyness of A
    // A: TValue
    // B: TValue (if true)
    // C: TValue (if false)
    SELECT_IF_TRUTHY,

    // Add/Sub/Mul/Div/Idiv two vectors
    // A, B: TValue (vector)
    ADD_VEC,
    SUB_VEC,
    MUL_VEC,
    DIV_VEC,
    IDIV_VEC,
    // Lanewise A * B + C
    // A, B, C: TValue (vector)
    MULADD_VEC,

    // Negate a vector
    // A: TValue (vector)
    UNM_VEC,

    // Get the minimum/maximum of two vector elements
    // If one of the element values is NaN, 'B' is returned as the result
    // A, B: TValue (vector)
    MIN_VEC,
    MAX_VEC,

    // Round vector elements to negative infinity
    // A: TValue (vector)
    FLOOR_VEC,

    // Round vector elements to positive infinity
    // A: TValue (vector)
    CEIL_VEC,

    // Get absolute value of vector elements
    // A: TValue (vector)
    ABS_VEC,

    // Compute dot product between two vectors as a float number (use FLOAT_TO_NUM to convert to double)
    // A, B: TValue (vector)
    DOT_VEC,

    // Extract a component of a vector (use FLOAT_TO_NUM to convert to double)
    // A: TValue (vector)
    // B: int (0-3 index)
    EXTRACT_VEC,

    // Compute Luau 'not' operation on destructured TValue
    // A: tag
    // B: int (value)
    NOT_ANY,

    // Perform a TValue comparison, supported conditions are LessEqual, Less and Equal
    // A, B: Rn
    // C: condition
    CMP_ANY,

    // Luwu ok operators: whether an object, class value, userdata or table is ok (luaV_isok), as 0 or 1. Can call its `__ok`.
    // A: Rn
    OK_TEST,

    // Perform a comparison of two integer numbers. Result is an integer register containing 0 or 1
    // A, B: int
    // C: condition
    CMP_INT,

    // Perform a comparison of two int64 numbers. Result is an integer register containing 0 or 1
    // A, B: int64
    // C: condition
    CMP_INT64,

    // Perform a comparison of two tags. Result is an integer register containing 0 or 1
    CMP_TAG,
    // A, B: tag
    // C: condition (eq/not_eq)

    // Perform tag and value comparison. Result is an integer register containing 0 or 1
    CMP_SPLIT_TVALUE,
    // A: tag
    // B: tag (constant: boolean/number/string)
    // C, D: value
    // E: condition (eq/not_eq)

    // Unconditional jump
    // A: block/vmexit/undef
    JUMP,

    // Jump if TValue is truthy
    // A: Rn
    // B: block (if true)
    // C: block (if false)
    JUMP_IF_TRUTHY,

    // Jump if TValue is falsy
    // A: Rn
    // B: block (if true)
    // C: block (if false)
    JUMP_IF_FALSY,

    // Jump if tags are equal
    // A, B: tag
    // C: block (if true)
    // D: block (if false)
    JUMP_EQ_TAG,

    // Perform a conditional jump based on the result of integer comparison
    // A, B: int
    // C: condition
    // D: block (if true)
    // E: block (if false)
    JUMP_CMP_INT,

    // Jump if pointers are equal
    // A, B: pointer (*)
    // C: block (if true)
    // D: block (if false)
    JUMP_EQ_POINTER,

    // Perform a conditional jump based on the result of double comparison
    // A, B: double
    // C: condition
    // D: block (if true)
    // E: block (if false)
    JUMP_CMP_NUM,

    // Perform a conditional jump based on the result of float comparison
    // A, B: float
    // C: condition
    // D: block (if true)
    // E: block (if false)
    JUMP_CMP_FLOAT,

    // Perform jump based on a numerical loop condition (step > 0 ? idx <= limit : limit <= idx)
    // A: double (index)
    // B: double (limit)
    // C: double (step)
    // D: block (if true)
    // E: block (if false)
    JUMP_FORN_LOOP_COND,

    // Perform a conditional jump based on cached table node slot matching the actual table node slot for a key
    // A: pointer (LuaNode)
    // B: Kn
    // C: block (if matches)
    // D: block (if it doesn't)
    JUMP_SLOT_MATCH,

    // Get table length
    // A: pointer (LuaTable)
    TABLE_LEN,

    // Get string length
    // A: pointer (string)
    STRING_LEN,

    // Check if buffer is frozen
    // A: pointer (Buffer)
    BUFFER_ISFROZEN,

    // Luwu Classes (rfcs/classes): compute class.isinstance(value, class) as an int 0/1 --
    // true iff the value is an object whose class is exactly the given class.
    // A: tag (of the value)
    // B: pointer (the value's gc pointer, LuauObject; only dereferenced when A == LUA_TOBJECT)
    // C: pointer (the expected LuauClass)
    CLASS_ISINSTANCE,

    // Allocate new table
    // A: unsigned int (array element count)
    // B: unsigned int (node element count)
    NEW_TABLE,

    // Duplicate a table
    // A: pointer (LuaTable)
    DUP_TABLE,

    // Insert an integer key into a table and return the pointer to inserted value (TValue)
    // A: pointer (LuaTable)
    // B: int (key)
    TABLE_SETNUM,

    // Try to convert a double number into a table index (int) or jump if it's not an integer
    // A: double
    // B: block
    TRY_NUM_TO_INDEX,

    // Try to get pointer to tag method TValue inside the table's metatable or jump if there is no such value or metatable
    // A: table
    // B: int (TMS enum)
    // C: block
    TRY_CALL_FASTGETTM,

    // Create new tagged userdata
    // A: int (size)
    // B: int (tag)
    NEW_USERDATA,

    // Create new heap-allocated vector
    // A: double (x)
    // B: double (y)
    // C: double (z)
    NEW_VECTOR,

    // Convert integer into a double number
    // A: int
    INT_TO_NUM,

    // Convert int64 into a double number
    // A: int64
    INT64_TO_NUM,

    // Convert unsigned integer into a double number
    // A: uint
    UINT_TO_NUM,

    // Convert unsigned integer into a float number
    // A: uint
    UINT_TO_FLOAT,

    // Converts a double number to an integer. 'A' may be any representable integer in a double.
    // A: double
    NUM_TO_INT,

    // Converts a double number to a 64 bit integer. 'A' may be any representable integer in a double.
    // A: double
    NUM_TO_INT64,

    // Converts a double number to an unsigned integer. For out-of-range values of 'A', the result is arch-specific.
    // A: double
    NUM_TO_UINT,

    // Converts a float number to a double
    // A: float
    FLOAT_TO_NUM,

    // Converts a double number to a float
    // A: double
    NUM_TO_FLOAT,

    // Converts a float number to a vector with the value in X/Y/Z (use NUM_TO_FLOAT to convert from double)
    // A: float
    FLOAT_TO_VEC,

    // Adds VECTOR type tag to a vector, preserving X/Y/Z components
    // A: TValue
    TAG_VECTOR,

    // Clear high register bits of an unsigned integer register. Used to sanitize value of 'producesDirtyHighRegisterBits' instructions.
    // A: uint
    TRUNCATE_UINT,

    // Adjust stack top (L->top) to point at 'B' TValues *after* the specified register
    // This is used to return multiple values
    // A: Rn
    // B: int (offset)
    ADJUST_STACK_TO_REG,

    // Restore stack top (L->top) to point to the function stack top (L->ci->top)
    // This is used to recover after calling a variadic function
    ADJUST_STACK_TO_TOP,

    // Execute fastcall builtin function with 1 argument in-place
    // This is used for a few builtins that can have more than 1 result and cannot be represented as a regular instruction
    // A: unsigned int (builtin id)
    // B: Rn (result start)
    // C: Rn (first argument)
    // D: int (result count)
    FASTCALL,

    // Call the fastcall builtin function
    // A: unsigned int (builtin id)
    // B: Rn (result start)
    // C: Rn (argument start)
    // D: Rn or Kn or undef (optional second argument)
    // E: Rn or Kn or undef (optional third argument)
    // F: int (argument count or -1 to use all arguments up to stack top)
    // G: int (result count or -1 to preserve all results and adjust stack top)
    INVOKE_FASTCALL,

    // Check that fastcall builtin function invocation was successful (negative result count jumps to fallback)
    // A: int (result count)
    // B: block (fallback)
    CHECK_FASTCALL_RES,

    // Fallback functions

    // Perform an arithmetic operation on TValues of any type
    // A: Rn (where to store the result)
    // B: Rn (lhs)
    // C: Rn or Kn (rhs)
    // D: int (TMS enum with arithmetic type)
    DO_ARITH,

    // Get length of a TValue of any type
    // A: Rn (where to store the result)
    // B: Rn
    DO_LEN,

    // Lookup a value in TValue of any type using a key of any type
    // A: Rn (where to store the result)
    // B: Rn
    // C: Rn or unsigned int (key)
    GET_TABLE,

    // Store a value into TValue of any type using a key of any type
    // A: Rn (value to store)
    // B: Rn
    // C: Rn or unsigned int (key)
    SET_TABLE,

    // Store an import from constant or the import path
    // A: Rn (where to store the result)
    // B: Kn
    // C: unsigned int (import path)
    // D: unsigned int (pcpos)
    GET_CACHED_IMPORT,

    // Concatenate multiple TValues into a string
    // A: Rn (value start)
    // B: unsigned int (number of registers to go over)
    // Note: result is stored in the register specified in 'A'
    // Note: all referenced registers might be modified in the operation
    CONCAT,

    // Load function upvalue
    // A: UPn
    GET_UPVALUE,

    // Load an upvalue of another function
    // A: pointer (Closure)
    // B: unsigned int (upvalue index)
    GET_CLOSURE_UPVALUE,

    // Store TValue into a function upvalue
    // A: UPn
    // B: TValue
    // C: tag/undef (tag of the value that was written)
    SET_UPVALUE,

    // Guards and checks (these instructions are not block terminators even though they jump to fallback)

    // Guard against tag mismatch
    // A, B: tag
    // C: block/vmexit/undef
    // In final x64 lowering, A can also be Rn
    // When DebugLuauAbortingChecks flag is enabled, A can also be Rn
    // When undef is specified instead of a block, execution is aborted on check failure
    CHECK_TAG,

    // Guard against a falsy tag+value
    // A: tag
    // B: value
    // C: block/vmexit/undef
    CHECK_TRUTHY,

    // Guard against readonly table
    // A: pointer (LuaTable)
    // B: block/vmexit/undef
    // When undef is specified instead of a block, execution is aborted on check failure
    CHECK_READONLY,

    // Guard against table having a metatable
    // A: pointer (LuaTable)
    // B: block/vmexit/undef
    // When undef is specified instead of a block, execution is aborted on check failure
    CHECK_NO_METATABLE,

    // Guard against executing in unsafe environment, exits to VM on check failure
    // A: block/vmexit/undef
    // When undef is specified, execution is aborted on check failure
    CHECK_SAFE_ENV,

    // Guard against index overflowing the table array size
    // A: pointer (LuaTable)
    // B: int (index)
    // C: block/vmexit/undef
    // When undef is specified instead of a block, execution is aborted on check failure
    CHECK_ARRAY_SIZE,

    // Guard against cached table node slot not matching the actual table node slot for a key
    // A: pointer (LuaNode)
    // B: Kn
    // C: block/undef
    // When undef is specified instead of a block, execution is aborted on check failure
    CHECK_SLOT_MATCH,

    // Guard against table node with a linked next node to ensure that our lookup hits the main position of the key
    // A: pointer (LuaNode)
    // B: block/vmexit/undef
    // When undef is specified instead of a block, execution is aborted on check failure
    CHECK_NODE_NO_NEXT,

    // Guard against table node with 'nil' value
    // A: pointer (LuaNode)
    // B: block/vmexit/undef
    // When undef is specified instead of a block, execution is aborted on check failure
    CHECK_NODE_VALUE,

    // Guard against a Luwu Classes object not being an instance of a specific class (see rfcs/classes)
    // A: pointer (LuauObject)
    // B: pointer (LuauClass, the expected class)
    // C: block/vmexit/undef
    // When undef is specified instead of a block, execution is aborted on check failure
    CHECK_OBJECT_CLASS,

    // Luwu Tags (rfcs/tags.md): guard against a tag not being a value of a specific tag class
    // A: int (the tag's `extra`, which holds its declaration's id)
    // B: pointer (LuauClass, the expected class)
    // C: block/vmexit/undef
    // When undef is specified instead of a block, execution is aborted on check failure
    CHECK_TAG_CLASS,

    // Try to get the address of an instance member (field) on a Luwu Classes object using the cached
    // member slot at the given bytecode position, or jump if the slot is stale (out of range for
    // instance members, or doesn't name the expected member) -- see rfcs/classes. Also jumps if
    // the member is private/const and this access isn't authorized from inside the owning class's
    // own methods (see emitClassMemberAuthX64); the interpreter fallback then raises the error.
    // A: pointer (LuauObject)
    // B: unsigned int (pcpos, used to read the live cached slot from bytecode)
    // C: Kn (expected member name)
    // D: block/undef
    // E: unsigned int (optional; 1 = write/SETTABLEKS, enforcing const in addition to private;
    //    absent or 0 = read/GETTABLEKS, where const doesn't restrict access)
    // When undef is specified instead of a block, execution is aborted on check failure
    TRY_OBJECT_MEMBER_ADDR,

    // Address of an instance member at a *known* offset on a Luwu Classes object, for a receiver whose
    // class the compiler has proven (a method's or inlined method's `self`, or a local in a `class.isinstance`
    // branch; see LOP_GETOBJECTMEMBER).
    // Nothing is re-checked here -- no slot cache, no name compare, no private/const authorization, and
    // no bounds check either: the offset is inside the instance for any bytecode the compiler produced,
    // and invalid bytecode is the embedder's contract to keep. Not a guard, so it never branches.
    // A: pointer (LuauObject)
    // B: unsigned int (member offset)
    OBJECT_MEMBER_ADDR,

    // Luwu collections: guard against an object not being a `Vec` or `VecDeque` with a storage block (LuauStorage)
    // A: pointer (LuauObject)
    // B: int (LuwuStorageKind, or LUAR_STORAGE_CONTAINER for either)
    // C: block/vmexit/undef
    // When undef is specified instead of a block, execution is aborted on check failure
    CHECK_STORAGE,

    // Luwu collections: load the storage block of an object CHECK_STORAGE accepted
    // A: pointer (LuauObject)
    LOAD_STORAGE,

    // Luwu collections: load or store a uint32 field of a storage block
    // A: pointer (LuauStorage)
    // B: int (offset of the field)
    // C: int (STORE_STORAGE_INT: the value)
    LOAD_STORAGE_INT,
    STORE_STORAGE_INT,

    // Luwu collections: the address of the slot `B` places from the front of a storage block,
    // items[(head + B) & (capacity - 1)]
    // A: pointer (LuauStorage)
    // B: int
    GET_STORAGE_ENTRY_ADDR,

    // Luwu collections: copy the entry `C` places from the front of a storage block to a VM register. A payload slot
    // (LuauStorage::slotshift) gets the block's element tag. Luwu Integers (rfcs/integers.md): an unboxed integer
    // becomes an inline integer of the element mode.
    // A: Rn
    // B: pointer (LuauStorage)
    // C: int
    COPY_STORAGE_ENTRY,

    // Luwu collections: store the value part of a TValue `B` places from the front of a storage block whose slots are
    // payloads (LUAR_SLOT_PAYLOAD)
    // A: pointer (LuauStorage)
    // B: int
    // C: TValue (the value, of the element type)
    STORE_STORAGE_PAYLOAD,

    // Luwu Integers (rfcs/integers.md): store the low bytes of an integer `B` places from the front of a storage block
    // whose slots are integers
    // A: pointer (LuauStorage)
    // B: int
    // C: int64 (the value, already of the element mode)
    STORE_STORAGE_INTEGER,

    // Luwu collections: run a builtin class's fast method for a NAMECALL and its CALL (invokeFastMethod). Gives the number of
    // results, or -1 when there is none to run and the call has to be made.
    // A: pointer (LuauObject, the receiver)
    // B: unsigned int (pcpos of the NAMECALL)
    // C: Rn (result start; the arguments start two registers later)
    // D: int (argument count, `self` not included)
    // E: int (result count or -1 to leave the stack top to ADJUST_STACK_TO_REG)
    INVOKE_FAST_METHOD,

    // Luwu collections: guard against a value not having the element type of a storage block
    // A: pointer (LuauStorage)
    // B: tag (the value's)
    // C: pointer (the value's GC object, read when the tag is LUA_TOBJECT)
    // D: block/vmexit/undef
    // When undef is specified instead of a block, execution is aborted on check failure
    CHECK_STORAGE_ELEMENT,

    // Luwu Classes (rfcs/classes): guard that NEWOBJECT's FIELDS form can construct this class
    // natively, as a plain member-by-member copy. The compiler guarantees the class's shape (see
    // VM_CASE(LOP_NEWOBJECT)). Two things are left to check at runtime:
    //  - the class isn't a tag class (Luwu Tags, rfcs/tags.md), whose values aren't objects,
    //  - the class has no constant defaults to preserve, and
    //  - if its `__init` is private, the construction happens inside the class
    //    (luaR_checkprivateconstructor's rule).
    // Jumps if either check fails. For a private constructor used from outside the class, the fallback
    // then raises the error.
    // A: pointer (LuauClass)
    // B: block/vmexit/undef
    // When undef is specified instead of a block, execution is aborted on check failure
    CHECK_CLASS_FIELDS_CONSTRUCTIBLE,

    // Luwu Classes (rfcs/classes): allocate an object of a class with its members uninitialized
    // (luaR_newobjectuninit). Every member must be stored before anything can collect or observe it.
    // A: pointer (LuauClass)
    NEW_OBJECT,

    // Luwu Traits (rfcs/classes/traits.md): guard that NEWOBJECT's ALLOC form can construct this class natively. The
    // private constructor rule is CHECK_CLASS_FIELDS_CONSTRUCTIBLE's. Constant defaults are fine, since
    // NEW_OBJECT_DEFAULTS copies them, but the class's statement has to have implemented its traits
    // (LuauClass::traitspending). Jumps if a check fails; the fallback then raises the error.
    // A: pointer (LuauClass)
    // B: block/vmexit/undef
    CHECK_CLASS_ALLOCATABLE,

    // Luwu Traits (rfcs/classes/traits.md): allocate an object of a class with its members set to their constant
    // defaults (luaR_newobject), for NEWOBJECT's ALLOC form.
    // A: pointer (LuauClass)
    NEW_OBJECT_DEFAULTS,

    // Luwu Tags (rfcs/tags.md): guard that NEWTAG can build a tag of this class natively: the class is a tag class whose
    // statement has implemented its traits (LuauClass::traitspending), and a private constructor is the running
    // closure's class's (CHECK_CLASS_FIELDS_CONSTRUCTIBLE's rule). Jumps if a check fails; the VM then raises the error.
    // A: pointer (LuauClass)
    // B: block/vmexit/undef
    CHECK_CLASS_TAG_CONSTRUCTIBLE,

    // Luwu Tags (rfcs/tags.md): the `extra` word of a tag of a tag class holding one payload (luaY_settag): the class's
    // declaration id, the payload's integer mode and the payload's tag. Jumps when the payload is nil, which takes the
    // field's default, or one that's boxed.
    // A: pointer (LuauClass)
    // B: tag (the payload's)
    // C: int (the payload's extra)
    // D: block/vmexit
    NEW_TAG_EXTRA,

    // Luwu Tags (rfcs/tags.md): NEW_TAG_EXTRA for a tag made by a constructor (`Some` of `tag Some(value: T)`), whose
    // `extra` holds the declaration id. Jumps when the payload is one that's boxed. A nil payload is stored.
    // A: int (the constructor's extra)
    // B: tag (the payload's)
    // C: int (the payload's extra)
    // D: block/vmexit
    MAKE_TAG_EXTRA,

    // Luwu Tags (rfcs/tags.md): the TValue of a tag holding the unboxed payload A: its value, the `extra` word B
    // (NEW_TAG_EXTRA) and LUA_TGCTAG when the payload is a GC object, LUA_TTAG otherwise. It's stored whole, so a
    // later load of the register isn't stalled by narrower stores.
    // A: TValue (the payload)
    // B: int (extra)
    // C: tag (the payload's)
    TAG_TVALUE,

    // Try to get the address of a static member on a Luwu Classes class object using the cached
    // member slot at the given bytecode position, or jump if the slot is stale (out of range for
    // static members, or doesn't name the expected member) -- see rfcs/classes
    // A: pointer (LuauClass)
    // B: unsigned int (pcpos, used to read the live cached slot from bytecode)
    // C: Kn (expected member name)
    // D: block/undef
    // When undef is specified instead of a block, execution is aborted on check failure
    TRY_CLASS_MEMBER_ADDR,

    // Try to get the address of any member (instance field or static method) on a Luwu Classes
    // object using the cached member slot at the given bytecode position, or jump if the slot is
    // stale -- used for method resolution on NAMECALL, see rfcs/classes
    // A: pointer (LuauObject)
    // B: unsigned int (pcpos, used to read the live cached slot from bytecode)
    // C: Kn (expected member name)
    // D: block/undef
    // When undef is specified instead of a block, execution is aborted on check failure
    TRY_OBJECT_NAMECALL_ADDR,

    // Guard against access at specified offset with [min, max) range of bytes overflowing the buffer length
    // When guard value is provided, instruction will additionally validate that it holds an exact integer value
    // A: pointer (buffer)
    // B: int (base offset)
    // C: int (access range min inclusive)
    // D: int (access range max exclusive)
    // E: double/undef (optional guard value)
    // F: block/vmexit/undef
    // When undef is specified instead of a block, execution is aborted on check failure
    CHECK_BUFFER_LEN,
    CHECK_BUFFER_MUTABLE,

    // Guard against userdata tag mismatch
    // A: pointer (userdata)
    // B: int (tag)
    // C: block/vmexit/undef
    // When undef is specified instead of a block, execution is aborted on check failure
    CHECK_USERDATA_TAG,

    // Guard against the result of number comparison being false
    // A, B: number
    // C: condition
    // D: block/vmexit/undef
    // When undef is specified instead of a block, execution is aborted on check failure
    CHECK_CMP_NUM,

    // Guard against the result of integer comparison being false
    // A, B: int
    // C: condition
    // D: block/vmexit/undef
    // When undef is specified instead of a block, execution is aborted on check failure
    CHECK_CMP_INT,

    // Guard against the result of int64 comparison being false
    // A, B: int64
    // C: condition
    // D: block/vmexit/undef
    // When undef is specified instead of a block, execution is aborted on check failure
    CHECK_CMP_INT64,

    // Special operations

    // Check interrupt handler
    // A: unsigned int (pcpos)
    INTERRUPT,

    // Check and run GC assist if necessary
    CHECK_GC,

    // Handle GC write barrier (forward)
    // A: pointer (GCObject)
    // B: Rn (TValue that was written to the object)
    // C: tag/undef (tag of the value that was written)
    BARRIER_OBJ,

    // Handle GC write barrier (backwards) for a write into a table
    // A: pointer (LuaTable)
    BARRIER_TABLE_BACK,

    // Handle GC write barrier (forward) for a write into a table
    // A: pointer (LuaTable)
    // B: Rn (TValue that was written to the object)
    // C: tag/undef (tag of the value that was written)
    BARRIER_TABLE_FORWARD,

    // Update savedpc value
    // A: unsigned int (pcpos)
    SET_SAVEDPC,

    // Close open upvalues for registers at specified index or higher
    // A: Rn (starting register index)
    CLOSE_UPVALS,

    // While capture is a no-op right now, it might be useful to track register/upvalue lifetimes
    // A: Rn or UPn
    // B: unsigned int (1 for reference capture, 0 for value capture)
    CAPTURE,

    // Operations that don't have an IR representation yet

    // Set a list of values to table in target register
    // A: unsigned int (bytecode instruction index)
    // B: Rn (target)
    // C: Rn (source start)
    // D: int (count or -1 to assign values up to stack top)
    // E: unsigned int (table index to start from)
    // F: undef/unsigned int (target table known size)
    SETLIST,

    // Call specified function
    // A: Rn (function, followed by arguments)
    // B: int (argument count or -1 to use all arguments up to stack top)
    // C: int (result count or -1 to preserve all results and adjust stack top)
    // D: int (optional, 1 when the call counts towards runtime inlining)
    // Note: return values are placed starting from Rn specified in 'A'
    CALL,

    // Tail-call specified function
    // A: Rn (function, followed by arguments)
    // B: int (argument count or -1 to use all arguments up to stack top)
    TAILCALL,

    // Return specified values from the function
    // A: Rn (value start)
    // B: int (result count or -1 to return all values up to stack top)
    RETURN,

    // Adjust loop variables for one iteration of a generic for loop, jump back to the loop header if loop needs to continue
    // A: Rn (loop variable start, updates Rn+2 and 'B' number of registers starting from Rn+3)
    // B: int (loop variable count, if more than 2, registers starting from Rn+5 are set to nil)
    // C: block (repeat)
    // D: block (exit)
    FORGLOOP,

    // Handle LOP_FORGLOOP fallback when variable being iterated is not a table
    // A: Rn (loop state start, updates Rn+2 and 'B' number of registers starting from Rn+3)
    // B: int (loop variable count and a MSB set when it's an ipairs-like iteration loop)
    // C: block (repeat)
    // D: block (exit)
    FORGLOOP_FALLBACK,

    // Fallback for generic for loop preparation when iterating over builtin pairs/ipairs
    // It raises an error if 'B' register is not a function
    // A: unsigned int (bytecode instruction index)
    // B: Rn
    // C: block (forgloop location)
    FORGPREP_XNEXT_FALLBACK,

    // Increment coverage data (saturating 24 bit add)
    // A: unsigned int (bytecode instruction index)
    COVERAGE,

    // Operations that have a translation, but use a full instruction fallback

    // Load a value from global table at specified key
    // A: unsigned int (bytecode instruction index)
    // B: Rn (dest)
    // C: Kn (key)
    FALLBACK_GETGLOBAL,

    // Store a value into global table at specified key
    // A: unsigned int (bytecode instruction index)
    // B: Rn (value)
    // C: Kn (key)
    FALLBACK_SETGLOBAL,

    // Load a value from table at specified key
    // A: unsigned int (bytecode instruction index)
    // B: Rn (dest)
    // C: Rn (table)
    // D: Kn (key)
    FALLBACK_GETTABLEKS,

    // Store a value into a table at specified key
    // A: unsigned int (bytecode instruction index)
    // B: Rn (value)
    // C: Rn (table)
    // D: Kn (key)
    FALLBACK_SETTABLEKS,

    // Load function from source register using name into target register and copying source register into target register + 1
    // A: unsigned int (bytecode instruction index)
    // B: Rn (target)
    // C: Rn (source)
    // D: Kn (name)
    FALLBACK_NAMECALL,

    // Operations that don't have assembly lowering at all

    // Prepare stack for variadic functions so that GETVARARGS works correctly
    // A: unsigned int (bytecode instruction index)
    // B: int (numparams)
    FALLBACK_PREPVARARGS,

    // Copy variables into the target registers from vararg storage for current function
    // A: unsigned int (bytecode instruction index)
    // B: Rn (dest start)
    // C: int (count)
    FALLBACK_GETVARARGS,

    // Create closure from a child proto
    // A: unsigned int (nups)
    // B: pointer (table)
    // C: unsigned int (protoid)
    NEWCLOSURE,

    // Create closure from a pre-created function object (reusing it unless environments diverge)
    // A: unsigned int (bytecode instruction index)
    // B: Rn (dest)
    // C: Kn (prototype)
    FALLBACK_DUPCLOSURE,

    // Prepare loop variables for a generic for loop, jump to the loop back edge unconditionally
    // A: unsigned int (bytecode instruction index)
    // B: Rn (loop state start, updates Rn Rn+1 Rn+2)
    // C: block
    FALLBACK_FORGPREP,

    // Luwu Classes (rfcs/classes): construct an instance of a statically resolved class, using the
    // same C implementation the interpreter uses. It covers the forms the native lowering doesn't
    // handle, and the cases where the native lowering's guard misses. Unlike a bare exit, native
    // execution continues after it instead of leaving the rest of the function to the interpreter, and
    // register liveness stays honest.
    // A: unsigned int (bytecode instruction index)
    // B: Rn (instance destination, also the base of the constructor's register window)
    // C: Rn (class)
    // D: int (form: LBC_NEWOBJECT_DEFAULT, LBC_NEWOBJECT_INIT or LBC_NEWOBJECT_FIELDS)
    // E: int (AUX: argument count for DEFAULT and INIT, field count for FIELDS)
    FALLBACK_NEWOBJECT,

    // Luwu Classes (rfcs/classes): add a member (a method, a primary constructor's synthesized
    // __init, or a __defaults closure) to a class under construction. Runs as a C fallback for the
    // same reason as FALLBACK_NEWOBJECT.
    // A: unsigned int (bytecode instruction index)
    // B: Rn (class)
    // C: Rn (member value)
    // D: int (registers read from C on: 1, or twice the entry count of Luwu Traits' IMPLEMENTS form, see
    //    LBC_NEWCLASSMEMBER_IMPLEMENTS)
    FALLBACK_NEWCLASSMEMBER,

    // Luwu Traits (rfcs/classes/traits.md): LOP_INITTRAITS: lays out the next trait initializer's call frame at C, or
    // writes nil there once every initializer has run (a jump on C's tag follows). Runs no Luau code.
    // A: unsigned int (bytecode instruction index)
    // B: Rn (how many initializers have run, read and written; the object and the arguments follow it)
    // C: Rn (the call frame, written)
    // D: int (how many `implements` arguments there are)
    FALLBACK_INITTRAITS,

    // Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): LOP_PRESIZETABLE, through the same C implementation the
    // interpreter uses. It runs once per comprehension (twice with TRIM), and resizing a table allocates anyway.
    // A: unsigned int (bytecode instruction index)
    // B: Rn (the table)
    // C: Rn (the first register the form reads)
    // D: int (form, LBC_PRESIZE_*)
    FALLBACK_PRESIZETABLE,

    // Luwu bundles: LOP_GETTABLEBUNDLE or LOP_SETTABLEBUNDLE, a table read or write at a bundle key given by its values.
    // May run `__index` or `__newindex`.
    // A: unsigned int (bytecode instruction index)
    // B: Rn (target, written, or source)
    // C: Rn (table)
    // D: Rn (first of E registers holding the bundle's values)
    // E: int (how many values)
    // F: int (1 for a write)
    FALLBACK_TABLEBUNDLE,

    // Luwu Traits (rfcs/classes/traits.md): LOP_GETQUALIFIED, the class's version of a trait's member. Runs no Luau code,
    // but raises when the class doesn't implement the trait.
    // A: unsigned int (bytecode instruction index)
    // B: Rn (target, written)
    // C: Rn (object or class)
    // D: Rn (trait)
    FALLBACK_GETQUALIFIED,

    // Luwu Traits (rfcs/classes/traits.md): LOP_SETQUALIFIED, a write to a trait's scoped field. Runs no Luau code, but
    // raises when the field can't be written there.
    // A: unsigned int (bytecode instruction index)
    // B: Rn (value)
    // C: Rn (object or class)
    // D: Rn (trait)
    FALLBACK_SETQUALIFIED,

    // Luwu Destructuring (rfcs/destructuring.md): LOP_GETPOSITIONAL, through the interpreter's implementation. It can call
    // an __index metamethod. LOP_GLOBDESTRUCTURE uses it too, to raise its error.
    // A: unsigned int (bytecode instruction index)
    // B: Rn (dest)
    // C: Rn (value)
    FALLBACK_GETPOSITIONAL,

    // Luwu Push and Pop Operators (rfcs/push-pop-operators.md): LOP_PUSH, through the interpreter's implementation. It can
    // call a __push metamethod.
    // A: unsigned int (bytecode instruction index)
    // B: Rn (the container)
    // C: Rn (the first value)
    // D: int (value count, or -1 for every value from C up to L->top)
    FALLBACK_PUSH,

    // Luwu Push and Pop Operators (rfcs/push-pop-operators.md): LOP_POP, through the interpreter's implementation. It can
    // call a __pop metamethod.
    // A: unsigned int (bytecode instruction index)
    // B: Rn (the target, written)
    // C: Rn (the container)
    FALLBACK_POP,

    // Luwu try expressions: LOP_WRAPRESULT. Wraps B in an `Ok`, or in the ERR form wraps the caught error in B and where
    // it was raised (B + 1 to B + 3) in an `Err`. Allocates and runs the collector, but runs no Luau code.
    // A: unsigned int (bytecode instruction index)
    // B: Rn (the value, and the result)
    // C: int (LBC_WRAPRESULT_OK or LBC_WRAPRESULT_ERR)
    FALLBACK_WRAPRESULT,

    // Luwu bundles: LOP_GETTABLEBUNDLE or LOP_SETTABLEBUNDLE, a table read or write at a bundle key given by its values.
    // May run `__index` or `__newindex`.
    // A: unsigned int (bytecode instruction index)
    // B: Rn (target, written, or source)
    // C: Rn (table)
    // D: Rn (first of E registers holding the bundle's values)
    // E: int (how many values)
    // F: int (1 for a write)
    FALLBACK_TABLEBUNDLE,

    // Luwu Traits (rfcs/classes/traits.md): LOP_GETQUALIFIED, the class's version of a trait's member. Runs no Luau code,
    // but raises when the class doesn't implement the trait.
    // A: unsigned int (bytecode instruction index)
    // B: Rn (target, written)
    // C: Rn (object or class)
    // D: Rn (trait)
    FALLBACK_GETQUALIFIED,

    // Luwu Destructuring (rfcs/destructuring.md): LOP_GETPOSITIONAL, through the interpreter's implementation. It can call
    // an __index metamethod. LOP_GLOBDESTRUCTURE uses it too, to raise its error.
    // A: unsigned int (bytecode instruction index)
    // B: Rn (dest)
    // C: Rn (value)
    FALLBACK_GETPOSITIONAL,

    // Luwu Traits (rfcs/classes/traits.md): LOP_SETQUALIFIED, a write to a trait's scoped field. Runs no Luau code, but
    // raises when the field can't be written there.
    // A: unsigned int (bytecode instruction index)
    // B: Rn (value)
    // C: Rn (object or class)
    // D: Rn (trait)
    FALLBACK_SETQUALIFIED,


    // Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): LOP_SETPOSITIONAL, through
    // the interpreter's implementation. Runs no Luau code, but raises when the position can't be written.
    // A: unsigned int (bytecode instruction index)
    // B: Rn (value)
    // C: Rn (object)
    FALLBACK_SETPOSITIONAL,

    // Luwu Tags (rfcs/tags.md): LOP_DECLARETAG. Runs no Luau code, but can run the collector.
    // A: unsigned int (bytecode instruction index)
    // B: Rn (the tag: written, and read without LBC_DECLARETAG_NEW)
    // C: Rn (the function computing the field's default) or undef
    // D: int (LBC_DECLARETAG_* flags)
    FALLBACK_DECLARETAG,

    // Instruction that passes value through, it is produced by constant folding and users substitute it with the value
    // A: operand of any type
    SUBSTITUTE,

    // Pseudo instruction to mark VM registers as implicitly used at the location
    // A: Rn (start)
    // B: int (count, -1 to mark all registers after start)
    MARK_USED,

    // Pseudo instruction to mark VM registers as dead at the location
    // A: Rn (start)
    // B: int (count, -1 to mark all registers after start)
    MARK_DEAD,

    // Luwu try expressions: pseudo instruction to mark the VM registers a protected range's handler reads, before an
    // instruction in the range that can raise. Dead store elimination keeps the stores to them that come before it.
    // Liveness doesn't count it as a use: only the VM enters a handler, and some of the registers may be unwritten.
    // A: Rn (start)
    // B: int (count)
    MARK_TRY_READS,

    // Performs bitwise and/xor/or on two unsigned integers
    // A, B: int
    BITAND_UINT,
    BITXOR_UINT,
    BITOR_UINT,

    // Performs bitwise not on an unsigned integer
    // A: int
    BITNOT_UINT,

    // Performs bitwise shift/rotate on an unsigned integer
    // A: int (source)
    // B: int (shift amount)
    BITLSHIFT_UINT,
    BITRSHIFT_UINT,
    BITARSHIFT_UINT,
    BITLROTATE_UINT,
    BITRROTATE_UINT,

    // Returns the number of consecutive zero bits in A starting from the left-most (most significant) bit.
    // A: int
    BITCOUNTLZ_UINT,
    BITCOUNTRZ_UINT,

    // Swap byte order in A
    // A: int
    BYTESWAP_UINT,

    // Calls native libm function with 1 or 2 arguments
    // A: builtin function ID
    // B: double
    // C: double/int (optional, 2nd argument)
    INVOKE_LIBM,

    // Returns the string name of a type based on tag, alternative for type(x)
    // A: tag
    // B: Rn (optional; Luwu Traits (rfcs/classes/traits.md): the value itself, read only when A is the class tag, since a trait is a class
    //    value whose type is "trait")
    GET_TYPE,

    // Returns the string name of a type either from a __type metatable field or just based on the tag, alternative for typeof(x)
    // A: Rn
    GET_TYPEOF,

    // Find or create an upval at the given level
    // A: Rn (level)
    FINDUPVAL,

    // Read i8 (sign-extended to int) from buffer storage at specified offset
    // A: pointer (buffer)
    // B: int (offset)
    BUFFER_READI8,

    // Read u8 (zero-extended to int) from buffer storage at specified offset
    // A: pointer (buffer)
    // B: int (offset)
    BUFFER_READU8,

    // Write i8/u8 value (int argument is truncated) to buffer storage at specified offset
    // A: pointer (buffer)
    // B: int (offset)
    // C: int (value)
    BUFFER_WRITEI8,

    // Read i16 (sign-extended to int) from buffer storage at specified offset
    // A: pointer (buffer)
    // B: int (offset)
    BUFFER_READI16,

    // Read u16 (zero-extended to int) from buffer storage at specified offset
    // A: pointer (buffer)
    // B: int (offset)
    BUFFER_READU16,

    // Write i16/u16 value (int argument is truncated) to buffer storage at specified offset
    // A: pointer (buffer)
    // B: int (offset)
    // C: int (value)
    BUFFER_WRITEI16,

    // Read i32 value from buffer storage at specified offset
    // A: pointer (buffer)
    // B: int (offset)
    BUFFER_READI32,

    // Write i32/u32 value to buffer storage at specified offset
    // A: pointer (buffer)
    // B: int (offset)
    // C: int (value)
    BUFFER_WRITEI32,

    // Read float value (use FLOAT_TO_NUM to convert to double) from buffer storage at specified offset
    // A: pointer (buffer)
    // B: int (offset)
    BUFFER_READF32,

    // Write float value (use NUM_TO_FLOAT to convert from double) to buffer storage at specified offset
    // A: pointer (buffer)
    // B: int (offset)
    // C: float (value)
    BUFFER_WRITEF32,

    // Read double value from buffer storage at specified offset
    // A: pointer (buffer)
    // B: int (offset)
    BUFFER_READF64,

    // Write double value to buffer storage at specified offset
    // A: pointer (buffer)
    // B: int (offset)
    // C: double (value)
    BUFFER_WRITEF64,

    // Perform a conditional jump based on the result of Proto ID comparison
    // A: closure pointer
    // B: protoid
    // C: block (if true)
    // D: block (if false)
    JUMP_CMP_PROTOID,
};

enum class IrConstKind : uint8_t
{
    Int,
    Int64,
    Uint,
    Double,
    Tag,
    Import,
};

struct IrConst
{
    IrConstKind kind;

    union
    {
        int valueInt;
        int64_t valueInt64;
        unsigned valueUint;
        double valueDouble;
        uint8_t valueTag;
    };
};

enum class IrCondition : uint8_t
{
    Equal,
    NotEqual,
    Less,
    NotLess,
    LessEqual,
    NotLessEqual,
    Greater,
    NotGreater,
    GreaterEqual,
    NotGreaterEqual,

    UnsignedLess,
    UnsignedLessEqual,
    UnsignedGreater,
    UnsignedGreaterEqual,

    Count
};

enum class IrOpKind : uint32_t
{
    None,

    Undef,

    // To reference a constant value
    Constant,

    // To specify a condition code
    Condition,

    // To reference a result of a previous instruction
    Inst,

    // To reference a basic block in control flow
    Block,

    // To reference a VM register
    VmReg,

    // To reference a VM constant
    VmConst,

    // To reference a VM upvalue
    VmUpvalue,

    // To reference an exit to VM at specific PC pos
    VmExit,
};

// VmExit uses a special value to indicate that pcpos update should be skipped
// This is only used during type checking at function entry
inline constexpr uint32_t kVmExitEntryGuardPc = (1u << 28) - 1;

struct IrOp
{
    IrOpKind kind : 4;
    uint32_t index : 28;

    IrOp()
        : kind(IrOpKind::None)
        , index(0)
    {
    }

    IrOp(IrOpKind kind, uint32_t index)
        : kind(kind)
        , index(index)
    {
    }

    bool operator==(const IrOp& rhs) const
    {
        return kind == rhs.kind && index == rhs.index;
    }

    bool operator!=(const IrOp& rhs) const
    {
        return !(*this == rhs);
    }
};

static_assert(sizeof(IrOp) == 4);

enum class IrValueKind : uint8_t
{
    Unknown, // Used by SUBSTITUTE, argument has to be checked to get type
    None,
    Tag,
    Int,
    Int64,
    Pointer,
    Float,
    Double,
    Tvalue,

    Count
};

using IrOps = SmallVector<IrOp, 6>;

struct IrInst
{
    IrCmd cmd;

    // Operands
    // All frequently used instructions use only A-F slots.
    IrOps ops;

    uint32_t lastUse = 0;
    uint16_t useCount = 0;

    // Location of the result (optional)
    X64::RegisterX64 regX64 = X64::noreg;
    A64::RegisterA64 regA64 = A64::noreg;
    bool reusedReg = false;
    bool spilled = false;
    bool needsReload = false;
};

inline IrOp& getOp(IrInst& inst, uint32_t idx)
{
    if (LUAU_UNLIKELY(idx >= inst.ops.size()))
    {
        inst.ops.resize(idx + 1);
    }
    return inst.ops[idx];
}

inline IrOp& getOp(IrInst* inst, uint32_t idx)
{
    return getOp(*inst, idx);
}

inline bool hasOp(IrInst& inst, uint32_t idx)
{
    return idx < inst.ops.size();
}

// TODO: once we update kind checks to not use getOp, it will no longer cause a resize and second part can be removed
#define HAS_OP_A(inst) (0 < (inst).ops.size() && (inst).ops[0].kind != IrOpKind::None)
#define HAS_OP_B(inst) (1 < (inst).ops.size() && (inst).ops[1].kind != IrOpKind::None)
#define HAS_OP_C(inst) (2 < (inst).ops.size() && (inst).ops[2].kind != IrOpKind::None)
#define HAS_OP_D(inst) (3 < (inst).ops.size() && (inst).ops[3].kind != IrOpKind::None)
#define HAS_OP_E(inst) (4 < (inst).ops.size() && (inst).ops[4].kind != IrOpKind::None)
#define HAS_OP_F(inst) (5 < (inst).ops.size() && (inst).ops[5].kind != IrOpKind::None)
#define HAS_OP_G(inst) (6 < (inst).ops.size() && (inst).ops[6].kind != IrOpKind::None)

#define OPT_OP_A(inst) (0 < (inst).ops.size() && (inst).ops[0].kind != IrOpKind::None ? (inst).ops[0] : IrOp{})
#define OPT_OP_B(inst) (1 < (inst).ops.size() && (inst).ops[1].kind != IrOpKind::None ? (inst).ops[1] : IrOp{})
#define OPT_OP_C(inst) (2 < (inst).ops.size() && (inst).ops[2].kind != IrOpKind::None ? (inst).ops[2] : IrOp{})
#define OPT_OP_D(inst) (3 < (inst).ops.size() && (inst).ops[3].kind != IrOpKind::None ? (inst).ops[3] : IrOp{})
#define OPT_OP_E(inst) (4 < (inst).ops.size() && (inst).ops[4].kind != IrOpKind::None ? (inst).ops[4] : IrOp{})
#define OPT_OP_F(inst) (5 < (inst).ops.size() && (inst).ops[5].kind != IrOpKind::None ? (inst).ops[5] : IrOp{})
#define OPT_OP_G(inst) (6 < (inst).ops.size() && (inst).ops[6].kind != IrOpKind::None ? (inst).ops[6] : IrOp{})

// When IrInst operands are used, current instruction index is often required to track lifetime
inline constexpr uint32_t kInvalidInstIdx = ~0u;

struct IrInstHash
{
    static const uint32_t m = 0x5bd1e995;
    static const int r = 24;

    static uint32_t mix(uint32_t h, uint32_t k)
    {
        // MurmurHash2 step
        k *= m;
        k ^= k >> r;
        k *= m;

        h *= m;
        h ^= k;

        return h;
    }

    static uint32_t mix(uint32_t h, IrOp op)
    {
        static_assert(sizeof(op) == sizeof(uint32_t));
        uint32_t k;
        memcpy(&k, &op, sizeof(op));

        return mix(h, k);
    }

    size_t operator()(const IrInst& key) const
    {
        // MurmurHash2 unrolled
        uint32_t h = 25;

        h = mix(h, uint32_t(key.cmd));
        for (size_t i = 0; i < 7; i++)
            h = mix(h, i < uint32_t(key.ops.size()) ? key.ops[i] : IrOp{});

        // MurmurHash2 tail
        h ^= h >> 13;
        h *= m;
        h ^= h >> 15;

        return h;
    }
};

struct IrInstEq
{
    bool operator()(const IrInst& a, const IrInst& b) const
    {
        if (a.cmd != b.cmd)
            return false;
        if (a.ops.size() == b.ops.size())
        {
            for (size_t i = 0; i < a.ops.size(); i++)
                if (a.ops[i] != b.ops[i])
                    return false;
        }
        else if (a.ops.size() < b.ops.size())
        {
            size_t i = 0;
            for (; i < a.ops.size(); i++)
                if (a.ops[i] != b.ops[i])
                    return false;
            for (; i < b.ops.size(); i++)
                if (b.ops[i].kind != IrOpKind::None)
                    return false;
        }
        else
        {
            size_t i = 0;
            for (; i < b.ops.size(); i++)
                if (a.ops[i] != b.ops[i])
                    return false;
            for (; i < a.ops.size(); i++)
                if (a.ops[i].kind != IrOpKind::None)
                    return false;
        }
        return true;
    }
};

enum class IrBlockKind : uint8_t
{
    Bytecode,
    Fallback,
    Internal,
    Linearized,
    ExitSync,
    Dead,
};

inline constexpr uint32_t kBlockNoStartPc = ~0u;

inline constexpr uint8_t kBlockFlagSafeEnvCheck = 1 << 0;
inline constexpr uint8_t kBlockFlagSafeEnvClear = 1 << 1;
inline constexpr uint8_t kBlockFlagEntryArgCheck = 1 << 2;
// Luwu try expressions: the block starts a protected range's handler. Only the VM enters it, when it catches an error,
// so it has no predecessors in the IR and is never removed.
inline constexpr uint8_t kBlockFlagTryHandler = 1 << 3;

struct IrBlock
{
    IrBlockKind kind;
    uint8_t flags = 0;
    uint16_t useCount = 0;

    // 'start' and 'finish' define an inclusive range of instructions which belong to this block inside the function
    // When block has been constructed, 'finish' always points to the first and only terminating instruction
    uint32_t start = ~0u;
    uint32_t finish = ~0u;

    uint32_t sortkey = ~0u;
    uint32_t chainkey = 0;
    uint32_t expectedNextBlock = ~0u;

    // Bytecode PC position at which the block was generated
    uint32_t startpc = kBlockNoStartPc;

    Label label;
};

struct BytecodeMapping
{
    uint32_t irLocation;
    uint32_t asmLocation;
};

struct BytecodeBlock
{
    // 'start' and 'finish' define an inclusive range of instructions which belong to the block
    int startpc = -1;
    int finishpc = -1;
};

struct BytecodeTypes
{
    uint8_t result = LBC_TYPE_ANY;
    uint8_t a = LBC_TYPE_ANY;
    uint8_t b = LBC_TYPE_ANY;
    uint8_t c = LBC_TYPE_ANY;
};

struct BytecodeRegTypeInfo
{
    uint8_t type = LBC_TYPE_ANY;
    uint8_t reg = 0; // Register slot where variable is stored
    int startpc = 0; // First point where variable is alive (could be before variable has been assigned a value)
    int endpc = 0;   // First point where variable is dead
};

struct BytecodeTypeInfo
{
    std::vector<uint8_t> argumentTypes;
    std::vector<BytecodeRegTypeInfo> regTypes;
    std::vector<uint8_t> upvalueTypes;

    // Offsets into regTypes for each individual register
    // One extra element at the end contains the vector size for easier arr[Rn], arr[Rn + 1] range access
    std::vector<uint32_t> regTypeOffsets;
};

struct ValueRestoreLocation
{
    IrOp op;                                  // Operand representing the location (Rn/Kn)
    IrValueKind kind;                         // The kind of value at the restore location
    IrCmd conversionCmd;                      // Type conversion instruction that was used to store the value at the restore location
    bool lazy;                                // This location comes from a DSE hint and is emitted on demand (see StoreLocationHint)
    uint32_t sourceInstIdx = kInvalidInstIdx; // Instruction that is the source of the conversion
};

struct StoreLocationHint
{
    IrOp op;          // Operand representing available location (Rn)
    uint32_t instIdx; // Value that was supposed to be stored there
    IrValueKind kind; // Value kind
};

struct VmExitStoreRecord
{
    uint32_t instIdx = kInvalidInstIdx;
    IrInst backup;
};

struct VmExitStoreInfo
{
    uint8_t reg = 0;
    // The register's tag when only its value is stored: the tag store was removed because the tag was already known
    uint8_t expectedTag = kUnknownTag;
    SmallVector<VmExitStoreRecord, 2> stores;
};

struct VmExitSyncInfo
{
    std::vector<VmExitStoreInfo> regStores;

    IrOp block;
    IrOp vmExit;
    SmallVector<IrOp, 2> argOps;
};

struct IrFunction
{
    std::vector<IrBlock> blocks;
    std::vector<IrInst> instructions;
    std::vector<IrConst> constants;

    std::vector<BytecodeBlock> bcBlocks;
    std::vector<BytecodeTypes> bcTypes;

    std::vector<BytecodeMapping> bcMapping;
    uint32_t entryBlock = 0;
    uint32_t entryLocation = 0;
    uint32_t endLocation = 0;

    std::vector<uint32_t> extraNativeData;

    // For each instruction, an operand that can be used to recompute the value
    std::vector<ValueRestoreLocation> valueRestoreOps;
    std::vector<uint32_t> validRestoreOpBlocks;
    DenseHashMap<uint32_t, StoreLocationHint> storeLocationHints{kInvalidInstIdx};

    DenseHashMap<uint32_t, VmExitSyncInfo> vmExitInfo{kInvalidInstIdx};
    DenseHashMap<uint32_t, uint32_t> blockToVmExitMap{~0u};

    BytecodeTypeInfo bcOriginalTypeInfo; // Bytecode type information as loaded
    BytecodeTypeInfo bcTypeInfo;         // Bytecode type information with additional inferences

    Proto* proto = nullptr;
    bool variadic = false;

    CfgInfo cfg;

    LoweringStats* stats = nullptr;

    bool recordCounters = false; // Taken from CompilationOptions for easy access
    bool recordCallHits = false; // Calls with a feedback slot count towards runtime inlining

    uint64_t jitRngState = 0; // PCG32 state for NOP padding; seeded per-function in lowerFunction

    // Stores register tags that are known after constant propagating through a block, indexed by that block's index
    std::vector<std::vector<uint8_t>> blockExitTags; // blockIdx → tag array

    // Known VM register tag values on fallback entry (intersection of data from each individual jump point)
    std::vector<std::vector<uint8_t>> fallbackEntryTags;

    IrBlock& blockOp(IrOp op)
    {
        CODEGEN_ASSERT(op.kind == IrOpKind::Block);
        return blocks[op.index];
    }

    IrInst& instOp(IrOp op)
    {
        CODEGEN_ASSERT(op.kind == IrOpKind::Inst);
        return instructions[op.index];
    }

    IrInst* asInstOp(IrOp op)
    {
        if (op.kind == IrOpKind::Inst)
            return &instructions[op.index];

        return nullptr;
    }

    IrConst& constOp(IrOp op)
    {
        CODEGEN_ASSERT(op.kind == IrOpKind::Constant);
        return constants[op.index];
    }

    uint8_t tagOp(IrOp op)
    {
        IrConst& value = constOp(op);

        CODEGEN_ASSERT(value.kind == IrConstKind::Tag);
        return value.valueTag;
    }

    std::optional<uint8_t> asTagOp(IrOp op)
    {
        if (op.kind != IrOpKind::Constant)
            return std::nullopt;

        IrConst& value = constOp(op);

        if (value.kind != IrConstKind::Tag)
            return std::nullopt;

        return value.valueTag;
    }

    int intOp(IrOp op)
    {
        IrConst& value = constOp(op);

        CODEGEN_ASSERT(value.kind == IrConstKind::Int);
        return value.valueInt;
    }

    int64_t int64Op(IrOp op)
    {
        IrConst& value = constOp(op);

        CODEGEN_ASSERT(value.kind == IrConstKind::Int64);
        return value.valueInt64;
    }

    std::optional<int> asIntOp(IrOp op)
    {
        if (op.kind != IrOpKind::Constant)
            return std::nullopt;

        IrConst& value = constOp(op);

        if (value.kind != IrConstKind::Int)
            return std::nullopt;

        return value.valueInt;
    }

    std::optional<int64_t> asInt64Op(IrOp op)
    {
        if (op.kind != IrOpKind::Constant)
            return std::nullopt;

        IrConst& value = constOp(op);

        if (value.kind != IrConstKind::Int64)
            return std::nullopt;

        return value.valueInt64;
    }

    unsigned uintOp(IrOp op)
    {
        IrConst& value = constOp(op);

        CODEGEN_ASSERT(value.kind == IrConstKind::Uint);
        return value.valueUint;
    }

    unsigned importOp(IrOp op)
    {
        IrConst& value = constOp(op);

        CODEGEN_ASSERT(value.kind == IrConstKind::Import);
        return value.valueUint;
    }

    std::optional<unsigned> asUintOp(IrOp op)
    {
        if (op.kind != IrOpKind::Constant)
            return std::nullopt;

        IrConst& value = constOp(op);

        if (value.kind != IrConstKind::Uint)
            return std::nullopt;

        return value.valueUint;
    }

    double doubleOp(IrOp op)
    {
        IrConst& value = constOp(op);

        CODEGEN_ASSERT(value.kind == IrConstKind::Double);
        return value.valueDouble;
    }

    std::optional<double> asDoubleOp(IrOp op)
    {
        if (op.kind != IrOpKind::Constant)
            return std::nullopt;

        IrConst& value = constOp(op);

        if (value.kind != IrConstKind::Double)
            return std::nullopt;

        return value.valueDouble;
    }

    uint32_t getBlockIndex(const IrBlock& block) const
    {
        // Can only be called with blocks from our vector
        CODEGEN_ASSERT(&block >= blocks.data() && &block <= blocks.data() + blocks.size());
        return uint32_t(&block - blocks.data());
    }

    uint32_t getInstIndex(const IrInst& inst) const
    {
        // Can only be called with instructions from our vector
        CODEGEN_ASSERT(&inst >= instructions.data() && &inst <= instructions.data() + instructions.size());
        return uint32_t(&inst - instructions.data());
    }

    void recordRestoreLocation(uint32_t instIdx, ValueRestoreLocation location)
    {
        CODEGEN_ASSERT(location.op.kind == IrOpKind::None || location.op.kind == IrOpKind::VmReg || location.op.kind == IrOpKind::VmConst);

        if (instIdx >= valueRestoreOps.size())
            valueRestoreOps.resize(instIdx + 1);

        valueRestoreOps[instIdx] = location;
    }

    void materializeRestoreLocation(uint32_t instIdx)
    {
        CODEGEN_ASSERT(instIdx < valueRestoreOps.size());
        CODEGEN_ASSERT(valueRestoreOps[instIdx].lazy);

        valueRestoreOps[instIdx].lazy = false;
    }

    ValueRestoreLocation findRestoreLocation(uint32_t instIdx, bool limitToCurrentBlock) const
    {
        if (instIdx >= valueRestoreOps.size())
            return {};

        // When spilled, values can only reference restore operands in the current block chain
        if (limitToCurrentBlock)
        {
            for (uint32_t blockIdx : validRestoreOpBlocks)
            {
                const IrBlock& block = blocks[blockIdx];

                if (instIdx >= block.start && instIdx <= block.finish)
                    return valueRestoreOps[instIdx];
            }

            return {};
        }

        return valueRestoreOps[instIdx];
    }

    ValueRestoreLocation findRestoreLocation(const IrInst& inst, bool limitToCurrentBlock) const
    {
        return findRestoreLocation(getInstIndex(inst), limitToCurrentBlock);
    }

    bool hasRestoreLocation(const IrInst& inst, bool limitToCurrentBlock) const
    {
        return findRestoreLocation(getInstIndex(inst), limitToCurrentBlock).op.kind != IrOpKind::None;
    }

    void recordStoreLocationHint(uint32_t instIdx, StoreLocationHint hint)
    {
        storeLocationHints[instIdx] = hint;
    }

    const StoreLocationHint* findStoreLocationHint(uint32_t instIdx) const
    {
        return storeLocationHints.find(instIdx);
    }

    BytecodeTypes getBytecodeTypesAt(int pcpos) const
    {
        CODEGEN_ASSERT(pcpos >= 0);

        if (size_t(pcpos) < bcTypes.size())
            return bcTypes[pcpos];

        return BytecodeTypes();
    }
};

inline IrCondition conditionOp(IrOp op)
{
    CODEGEN_ASSERT(op.kind == IrOpKind::Condition);
    return IrCondition(op.index);
}

inline int vmRegOp(IrOp op)
{
    CODEGEN_ASSERT(op.kind == IrOpKind::VmReg);
    return op.index;
}

inline int vmConstOp(IrOp op)
{
    CODEGEN_ASSERT(op.kind == IrOpKind::VmConst);
    return op.index;
}

inline int vmUpvalueOp(IrOp op)
{
    CODEGEN_ASSERT(op.kind == IrOpKind::VmUpvalue);
    return op.index;
}

inline uint32_t vmExitOp(IrOp op)
{
    CODEGEN_ASSERT(op.kind == IrOpKind::VmExit);
    return op.index;
}

} // namespace CodeGen
} // namespace Luau
