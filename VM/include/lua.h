// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
// This code is based on Lua 5.x implementation licensed under MIT License; see lua_LICENSE.txt for details
#pragma once

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#include "luaconf.h"



// option for multiple returns in `lua_pcall' and `lua_call'
#define LUA_MULTRET (-1)

/*
** pseudo-indices
*/
#define LUA_REGISTRYINDEX (-LUAI_MAXCSTACK - 2000)
#define LUA_ENVIRONINDEX (-LUAI_MAXCSTACK - 2001)
#define LUA_GLOBALSINDEX (-LUAI_MAXCSTACK - 2002)
#define lua_upvalueindex(i) (LUA_GLOBALSINDEX - (i))
#define lua_ispseudo(i) ((i) <= LUA_REGISTRYINDEX)

// thread status; 0 is OK
enum lua_Status
{
    LUA_OK = 0,
    LUA_YIELD,
    LUA_ERRRUN,
    LUA_ERRSYNTAX, // legacy error code, preserved for compatibility
    LUA_ERRMEM,
    LUA_ERRERR,
    LUA_BREAK, // yielded for a debug breakpoint
};

enum lua_CoStatus
{
    LUA_CORUN = 0, // running
    LUA_COSUS,     // suspended
    LUA_CONOR,     // 'normal' (it resumed another coroutine)
    LUA_COFIN,     // finished
    LUA_COERR,     // finished with error
};

typedef struct lua_State lua_State;

typedef int (*lua_CFunction)(lua_State* L);
typedef int (*lua_Continuation)(lua_State* L, int status);
typedef void (*lua_ThreadStateChangeCb)(lua_State* L, int status);

/*
** prototype for memory-allocation functions
*/

typedef void* (*lua_Alloc)(void* ud, void* ptr, size_t osize, size_t nsize);

/*
** prototype for userdata destructor
*/

typedef void (*lua_Destructor)(lua_State* L, void* userdata);

// non-return type
#define l_noret void LUA_NORETURN

/*
** basic types
*/
#define LUA_TNONE (-1)

/*
 * WARNING: if you change the order of this enumeration,
 * grep "ORDER TYPE"
 */
// clang-format off
enum lua_Type
{
    LUA_TNIL = 0,     // must be 0 due to lua_isnoneornil
    LUA_TBOOLEAN = 1, // must be 1 due to l_isfalse

    LUA_TLIGHTUSERDATA,
    LUA_TNUMBER,
    LUA_TINTEGER,

    // When vector components are 'float', vector fits into the TValue
#if LUA_VECTOR_DOUBLE == 0
    LUA_TVECTOR,
#endif
    LUA_TSYMNONE,
    LUA_TTAG, // Luwu Tags: a tag whose payload isn't a GC object, or that has none

    LUA_TSTRING, // all types above this must be value types, all types below this must be GC types - see iscollectable

    LUA_TTABLE,
    LUA_TFUNCTION,
    LUA_TUSERDATA,
    LUA_TTHREAD,
    LUA_TBUFFER,
    LUA_TCLASS,
    LUA_TOBJECT,
    LUA_THEAPINTEGER,
    LUA_TGCTAG, // Luwu Tags: a tag whose payload is a GC object, which `value` points at

    // When vector components are 'double', it is a GCObject with heap-allocated data
#if LUA_VECTOR_DOUBLE == 1
    LUA_TVECTOR,
#endif

    // values below this line are used in GCObject tags but may never show up in TValue type tags

    // LUA_TDEADKEY is used in TKey to identify Luau table entries that have the value set to nil,
    // so that we can remove the strong reference to the key.
    LUA_TDEADKEY,

    // These values should never show up in TValue tag types.
    LUA_TPROTO,
    LUA_TUPVAL,

    // the count of TValue type tags
    LUA_T_COUNT = LUA_TDEADKEY
};
// clang-format on

// type of numbers in Luau
typedef double lua_Number;

// type for integer functions
typedef int lua_Integer;

// unsigned integer type
typedef unsigned lua_Unsigned;

/*
** state manipulation
*/
LUA_API lua_State* lua_newstate(lua_Alloc f, void* ud);
LUA_API void lua_close(lua_State* L);
LUA_API lua_State* lua_newthread(lua_State* L);
LUA_API lua_State* lua_mainthread(lua_State* L);
LUA_API void lua_resetthread(lua_State* L);
LUA_API int lua_isthreadreset(lua_State* L);

/*
** basic stack manipulation
*/
LUA_API int lua_absindex(lua_State* L, int idx);
LUA_API int lua_gettop(lua_State* L);
LUA_API void lua_settop(lua_State* L, int idx);
LUA_API void lua_pushvalue(lua_State* L, int idx);
LUA_API void lua_remove(lua_State* L, int idx);
LUA_API void lua_insert(lua_State* L, int idx);
LUA_API void lua_replace(lua_State* L, int idx);
LUA_API int lua_checkstack(lua_State* L, int sz);
LUA_API void lua_rawcheckstack(lua_State* L, int sz); // allows for unlimited stack frames

LUA_API void lua_xmove(lua_State* from, lua_State* to, int n);
LUA_API void lua_xpush(lua_State* from, lua_State* to, int idx);

/*
** access functions (stack -> C)
*/

LUA_API int lua_isnumber(lua_State* L, int idx);
LUA_API int lua_isstring(lua_State* L, int idx);
LUA_API int lua_isinteger64(lua_State* L, int idx);
LUA_API int lua_isheapinteger(lua_State* L, int idx);
LUA_API int lua_iscfunction(lua_State* L, int idx);
LUA_API int lua_isLfunction(lua_State* L, int idx);
LUA_API int lua_isuserdata(lua_State* L, int idx);
LUA_API int lua_type(lua_State* L, int idx);
LUA_API const char* lua_typename(lua_State* L, int tp);

LUA_API int lua_equal(lua_State* L, int idx1, int idx2);
LUA_API int lua_rawequal(lua_State* L, int idx1, int idx2);
LUA_API int lua_lessthan(lua_State* L, int idx1, int idx2);

LUA_API double lua_tonumberx(lua_State* L, int idx, int* isnum);
LUA_API int lua_tointegerx(lua_State* L, int idx, int* isnum);
LUA_API unsigned lua_tounsignedx(lua_State* L, int idx, int* isnum);
LUA_API const LUA_VECTOR_TYPE* lua_tovector(lua_State* L, int idx);
LUA_API int lua_toboolean(lua_State* L, int idx);
LUA_API int64_t lua_tointeger64(lua_State* L, int idx, int* isinteger);
LUA_API const char* lua_tolstring(lua_State* L, int idx, size_t* len);
LUA_API const char* lua_tostringatom(lua_State* L, int idx, int* atom);
LUA_API const char* lua_tolstringatom(lua_State* L, int idx, size_t* len, int* atom);
LUA_API const char* lua_namecallatom(lua_State* L, int* atom);
LUA_API int lua_objlen(lua_State* L, int idx);
LUA_API lua_CFunction lua_tocfunction(lua_State* L, int idx);
LUA_API void* lua_tolightuserdata(lua_State* L, int idx);
LUA_API void* lua_tolightuserdatatagged(lua_State* L, int idx, int tag);
LUA_API void* lua_touserdata(lua_State* L, int idx);
LUA_API void* lua_touserdatatagged(lua_State* L, int idx, int tag);
LUA_API int lua_userdatatag(lua_State* L, int idx);
LUA_API int lua_lightuserdatatag(lua_State* L, int idx);
LUA_API lua_State* lua_tothread(lua_State* L, int idx);
LUA_API void* lua_tobuffer(lua_State* L, int idx, size_t* len);
LUA_API const void* lua_topointer(lua_State* L, int idx);

/*
** push functions (C -> stack)
*/
LUA_API void lua_pushnil(lua_State* L);
LUA_API void lua_pushsymnone(lua_State* L);
LUA_API void lua_pushnumber(lua_State* L, double n);
LUA_API void lua_pushinteger(lua_State* L, int n);
LUA_API void lua_pushinteger64(lua_State* L, int64_t n);
// Luwu Integers (rfcs/integers.md): integers of every mode as source text, for serializers. lua_pushintegerliteral
// pushes the literal that reads back as the integer at `idx`, which `string.format("%q")` writes: `300u16`, `-5int`, or
// `integer.dynamic.max` for a limit. It returns 0 and pushes nothing for any other value.
LUA_API int lua_pushintegerliteral(lua_State* L, int idx);
// Pushes the integer the `len` bytes at `s` write: a literal lua_pushintegerliteral writes, or any string
// `integer.cast(s)` reads. Raises what `integer.cast` raises for any other text.
LUA_API void lua_pushparsedinteger(lua_State* L, const char* s, size_t len);
LUA_API void lua_pushunsigned(lua_State* L, unsigned n);
#if LUA_VECTOR_SIZE == 4
LUA_API void lua_pushvector(lua_State* L, LUA_VECTOR_TYPE x, LUA_VECTOR_TYPE y, LUA_VECTOR_TYPE z, LUA_VECTOR_TYPE w);
#else
LUA_API void lua_pushvector(lua_State* L, LUA_VECTOR_TYPE x, LUA_VECTOR_TYPE y, LUA_VECTOR_TYPE z);
#endif
LUA_API void lua_pushlstring(lua_State* L, const char* s, size_t l);
LUA_API void lua_pushstring(lua_State* L, const char* s);
typedef void (*lua_StringFree)(lua_State* L, const char* data, size_t sz, void* userdata);
LUA_API const char* lua_pushexternalstring(lua_State* L, const char* data, size_t len, void* userdata, lua_StringFree free_cb);
LUA_API const char* lua_pushvfstring(lua_State* L, const char* fmt, va_list argp);
LUA_API LUA_PRINTF_ATTR(2, 3) const char* lua_pushfstringL(lua_State* L, const char* fmt, ...);
LUA_API void lua_pushcclosurek(lua_State* L, lua_CFunction fn, const char* debugname, int nup, lua_Continuation cont);

typedef void (*lua_ClosureWithDataFree)(lua_State* L, void* data, size_t sz);
LUA_API void* lua_pushcclosurewithdatak(
    lua_State* L,
    lua_CFunction fn,
    const char* debugname,
    lua_Continuation cont,
    size_t size,
    lua_ClosureWithDataFree dtor
);
// Luwu: a C function that gets its closure's data and its argument count passed in, so it needs no
// lua_getcclosuredata or lua_gettop call to find them
typedef int (*lua_DataCFunction)(lua_State* L, void* data, int nargs);
// Luwu: lua_pushcclosurewithdatak with a lua_DataCFunction. The closure is an ordinary C function everywhere else.
LUA_API void* lua_pushdatacfunctionk(
    lua_State* L,
    lua_DataCFunction fn,
    const char* debugname,
    lua_Continuation cont,
    size_t size,
    lua_ClosureWithDataFree dtor
);
LUA_API void* lua_getcclosuredata(lua_State* L);
LUA_API void lua_pushboolean(lua_State* L, int b);
LUA_API int lua_pushthread(lua_State* L);

LUA_API void lua_pushlightuserdatatagged(lua_State* L, void* p, int tag);
LUA_API void* lua_newuserdatatagged(lua_State* L, size_t sz, int tag);
LUA_API void* lua_newuserdatataggedwithmetatable(lua_State* L, size_t sz, int tag); // metatable fetched with lua_getuserdatametatable
LUA_API void* lua_newuserdatadtor(lua_State* L, size_t sz, lua_Destructor dtor);

LUA_API void* lua_newbuffer(lua_State* L, size_t sz);

#define LUA_BLUAU 0
#define LUA_BHOST_IMMUTABLE 1
#define LUA_BHOST_MUTABLE 2

typedef void (*lua_BufferFree)(lua_State* L, void* data, size_t sz, void* userdata);
LUA_API void* lua_newexternalbuffer(lua_State* L, size_t sz, void* data, void* userdata, lua_BufferFree free_cb, int mode);

/*
** get functions (Lua -> stack)
*/
LUA_API int lua_gettable(lua_State* L, int idx);
LUA_API int lua_getfield(lua_State* L, int idx, const char* k);
LUA_API int lua_rawgetfield(lua_State* L, int idx, const char* k);
LUA_API int lua_rawget(lua_State* L, int idx);
LUA_API int lua_rawgeti(lua_State* L, int idx, int n);
LUA_API int lua_rawgetptagged(lua_State* L, int idx, void* p, int tag);
LUA_API void lua_createtable(lua_State* L, int narr, int nrec);
// Luwu: pushes a new table whose array part holds the `n` strings of `lens[i]` bytes from `data[i]`, in order. It's the
// same as lua_createtable and then lua_pushlstring and lua_rawseti for each string, but makes the strings in batches
// that overlap their string-table lookups, and writes the table directly.
LUA_API void lua_createstringarray(lua_State* L, const char* const* data, const size_t* lens, int n);

LUA_API void lua_setreadonly(lua_State* L, int idx, int enabled);
LUA_API int lua_getreadonly(lua_State* L, int idx);
LUA_API void lua_setsafeenv(lua_State* L, int idx, int enabled);

LUA_API int lua_getmetatable(lua_State* L, int objindex);
LUA_API void lua_getfenv(lua_State* L, int idx);

/*
** set functions (stack -> Lua)
*/
LUA_API void lua_settable(lua_State* L, int idx);
LUA_API void lua_setfield(lua_State* L, int idx, const char* k);
LUA_API void lua_rawsetfield(lua_State* L, int idx, const char* k);
LUA_API void lua_rawset(lua_State* L, int idx);
LUA_API void lua_rawseti(lua_State* L, int idx, int n);
LUA_API void lua_rawsetptagged(lua_State* L, int idx, void* p, int tag);
LUA_API int lua_setmetatable(lua_State* L, int objindex);
LUA_API int lua_setfenv(lua_State* L, int idx);

/*
** `load' and `call' functions (load and run Luau bytecode)
*/
LUA_API int luau_load(lua_State* L, const char* chunkname, const char* data, size_t size, int env);
LUA_API void lua_call(lua_State* L, int nargs, int nresults);
LUA_API int lua_pcall(lua_State* L, int nargs, int nresults, int errfunc);
LUA_API int lua_pcallmulti(lua_State* L, int nargs, int nresults, int errfunc);
LUA_API int lua_cpcall(lua_State* L, lua_CFunction func, void* ud);
// Luwu: runs `func(L, ud)` on the current stack and catches any error, without a call frame. On an error it removes the
// `nargs` values below the top that `func` was given, pushes the error object and returns the status, as lua_pcall would.
// `func` works on the caller's stack: positive indices and lua_gettop count from the caller's frame.
LUA_API int lua_rawpcall(lua_State* L, int nargs, void (*func)(lua_State* L, void* ud), void* ud);

/*
** coroutine functions
*/
LUA_API int lua_yield(lua_State* L, int nresults);
LUA_API int lua_break(lua_State* L);
LUA_API int lua_resume(lua_State* L, lua_State* from, int narg);
LUA_API int lua_resumeerror(lua_State* L, lua_State* from);
LUA_API int lua_status(lua_State* L);
LUA_API int lua_isyieldable(lua_State* L);
LUA_API void* lua_getthreaddata(lua_State* L);
LUA_API void lua_setthreaddata(lua_State* L, void* data);
LUA_API lua_ThreadStateChangeCb lua_getthreadstatechangecb(lua_State* L); // gets called when L returns from lua_resume)
LUA_API void lua_setthreadstatechangecb(lua_State* L, lua_ThreadStateChangeCb cb); // gets called when L returns from lua_resume)
LUA_API int lua_costatus(lua_State* L, lua_State* co);
// A host that resumes a thread itself also runs the thread's coroutine.finally callbacks once it ends.
// lua_pushfinalizerfunction pushes the function that calls the callbacks. A nonzero `toclose` cancels a suspended thread.
LUA_API int lua_hasfinalizers(lua_State* L);
LUA_API void lua_pushfinalizerfunction(lua_State* L, lua_State* co, int toclose);
LUA_API void lua_addfinalizer(lua_State* L, lua_State* co, int idx);

/*
** garbage-collection function and options
*/

enum lua_GCOp
{
    // stop and resume incremental garbage collection
    LUA_GCSTOP,
    LUA_GCRESTART,

    // run a full GC cycle; not recommended for latency sensitive applications
    LUA_GCCOLLECT,

    // return the heap size in KB and the remainder in bytes
    LUA_GCCOUNT,
    LUA_GCCOUNTB,

    // return 1 if GC is active (not stopped); note that GC may not be actively collecting even if it's running
    LUA_GCISRUNNING,

    /*
    ** perform an explicit GC step, with the step size specified in KB
    **
    ** garbage collection is handled by 'assists' that perform some amount of GC work matching pace of allocation
    ** explicit GC steps allow to perform some amount of work at custom points to offset the need for GC assists
    ** note that GC might also be paused for some duration (until bytes allocated meet the threshold)
    ** if an explicit step is performed during this pause, it will trigger the start of the next collection cycle
    */
    LUA_GCSTEP,

    /*
    ** tune GC parameters G (goal), S (step multiplier) and step size (usually best left ignored)
    **
    ** garbage collection is incremental and tries to maintain the heap size to balance memory and performance overhead
    ** this overhead is determined by G (goal) which is the ratio between total heap size and the amount of live data in it
    ** G is specified in percentages; by default G=200% which means that the heap is allowed to grow to ~2x the size of live data.
    **
    ** collector tries to collect S% of allocated bytes by interrupting the application after step size bytes were allocated.
    ** when S is too small, collector may not be able to catch up and the effective goal that can be reached will be larger.
    ** S is specified in percentages; by default S=200% which means that collector will run at ~2x the pace of allocations.
    **
    ** it is recommended to set S in the interval [100 / (G - 100), 100 + 100 / (G - 100))] with a minimum value of 150%; for example:
    ** - for G=200%, S should be in the interval [150%, 200%]
    ** - for G=150%, S should be in the interval [200%, 300%]
    ** - for G=125%, S should be in the interval [400%, 500%]
    */
    LUA_GCSETGOAL,
    LUA_GCSETSTEPMUL,
    LUA_GCSETSTEPSIZE,

    // return 1 if GC is in a paused state; making a GC step in a paused state will unpause the GC
    LUA_GCISPAUSED,
};

LUA_API int lua_gc(lua_State* L, int what, int data);

typedef const char* (*lua_CategoryName)(lua_State* L, uint8_t memcat);

// write a Luau memory dump to a FILE in JSON format
// categoryName callback, when provided, will be called to record a name associated with the category
LUA_API void lua_memorydump(lua_State* L, void* file, lua_CategoryName categoryName);

/*
** memory statistics
** all allocated bytes are attributed to the memory category of the running thread (0..LUA_MEMORY_CATEGORIES-1)
*/

LUA_API void lua_setmemcat(lua_State* L, int category);
LUA_API size_t lua_totalbytes(lua_State* L, int category);

// measure the allocation rate in bytes/sec
// returns -1 if allocation rate cannot be measured
LUA_API int64_t lua_allocationrate(lua_State* L);

/*
** miscellaneous functions
*/

LUA_API l_noret lua_error(lua_State* L);

// Raises the value on top of the stack from a C function or a continuation. Return the result right away:
// `return lua_raise(L);`. Builds with LUA_USE_RAISE_BY_RETURN raise it without a C++ exception.
LUA_API int lua_raise(lua_State* L) LUA_NODISCARD;

// Luwu structured runtime errors: the variants of `Error` that lua_pusherror builds. `LUA_ERROR_OUTOFRANGE` is
// `Error.OutOfRange`. The numbers don't change between versions: a new variant goes last.
typedef enum lua_ErrorVariant
{
    LUA_ERROR_NOTINDEXABLE = 0,
    LUA_ERROR_INVALIDKEY,
    LUA_ERROR_NOTCALLABLE,
    LUA_ERROR_INVALIDOPERATION,
    LUA_ERROR_MISSINGMEMBER,
    LUA_ERROR_READONLY,
    LUA_ERROR_DIVISIONBYZERO,
    LUA_ERROR_NOTYIELDABLE,
    LUA_ERROR_STACKOVERFLOW,
    LUA_ERROR_INVALIDVALUE,
    LUA_ERROR_INVALIDTYPE,
    LUA_ERROR_ASSERTIONFAILED,
    LUA_ERROR_OVERFLOW,
    LUA_ERROR_UNDERFLOW,
    LUA_ERROR_CANNOTBEPARSED,
    LUA_ERROR_FRACTIONAL,
    LUA_ERROR_NAN,
    LUA_ERROR_INFINITE,
    LUA_ERROR_NEGATIVE,
    LUA_ERROR_POSITIVE,
    LUA_ERROR_UNREACHABLE,
    LUA_ERROR_UNIMPLEMENTED,
    LUA_ERROR_UNSUPPORTED,
    LUA_ERROR_NOTFOUND,
    LUA_ERROR_ALREADYEXISTS,
    LUA_ERROR_PERMISSIONDENIED,
    LUA_ERROR_OUTOFRANGE,
    LUA_ERROR_INVALIDSTATE,
    LUA_ERROR_INTERRUPT,
    LUA_ERROR_TIMEDOUT,
    LUA_ERROR_CONTRACTBROKEN,
    LUA_ERROR_DISCONNECTED,
    LUA_ERROR_FULL,
    LUA_ERROR_EMPTY,
    LUA_ERROR_UNAVAILABLE,

    LUA_ERROR_COUNT, // the number of variants
} lua_ErrorVariant;

// Luwu structured runtime errors: the fields of an `Error.Context`, for lua_seterrorcontext. A new field goes last.
typedef enum lua_ErrorContext
{
    LUA_ERRORCONTEXT_OPERATION = 0, // what failed, usually a function's name: a string
    LUA_ERRORCONTEXT_SUBJECT,       // the part that was wrong: a name, a position, or a bundle of both (lua_packbundle)
    LUA_ERRORCONTEXT_KIND,          // what the subject is: "argument", "field", or "value"
    LUA_ERRORCONTEXT_VALUE,         // the value that caused the error: any value
    LUA_ERRORCONTEXT_LABEL,         // text printed after the value, like "bytes"

    LUA_ERRORCONTEXT_COUNT, // the number of fields
} lua_ErrorContext;

// Luwu structured runtime errors: whose fault an error is, `Error.Blame`, for lua_seterrorblame. A new blame goes last.
typedef enum lua_ErrorBlame
{
    LUA_BLAME_FAILURE = 0, // nobody's: an expected failure
    LUA_BLAME_MISUSE,      // the caller's bug
    LUA_BLAME_DEFECT,      // a bug in the code that raises the error
    LUA_BLAME_INTERRUPT,   // nobody's: something outside the program asked it to stop

    LUA_BLAME_COUNT, // the number of blames
} lua_ErrorBlame;

// Luwu structured runtime errors: pops the `nargs` arguments of the variant's constructor and pushes the error that it
// builds. LUA_ERROR_OUTOFRANGE with 4 arguments pushes `Error.OutOfRange(value, min, max, reason)`. An argument left out at
// the end is nil. To raise the error, `return lua_raise(L);`.
LUA_API void lua_pusherror(lua_State* L, lua_ErrorVariant variant, int nargs);
// Luwu structured runtime errors: pops a value into `field` of the context of the error at `idx`. The error has to be an
// object of a builtin variant like `Error.NotFound`. Nil clears the field. For LUA_ERRORCONTEXT_VALUE, pass the plain
// value: the function wraps it in `Some`. The wrong value of an InvalidValue or InvalidType can be nil, and those two
// store `Some(nil)`. When the variant's constructor also takes the subject or the value, the function writes that field
// of the error too: the value of an InvalidValue is also its `got`.
LUA_API void lua_seterrorcontext(lua_State* L, int idx, lua_ErrorContext field);
// Luwu structured runtime errors: sets the blame of the error at `idx`, as `err:failure()`, `err:misuse()`, `err:defect()`,
// and `err:interrupt()` do. The error can be an object of any class that implements `Error`.
LUA_API void lua_seterrorblame(lua_State* L, int idx, lua_ErrorBlame blame);

LUA_API int lua_next(lua_State* L, int idx);
LUA_API int lua_rawiter(lua_State* L, int idx, int iter);
// Luwu: a value read from a table without pushing it, for walking big tables without a stack push per entry. `type` is its
// LUA_T* type, and a boolean, number, integer or string also gives its value. A string's bytes stay valid while the table
// holds it.
typedef struct lua_Scalar
{
    int type;
    int boolean;
    double number;
    int64_t integer;
    const char* string;
    size_t length;
} lua_Scalar;
// Luwu: lua_rawiter that reads the key and the value into `key` and `value` instead of pushing them. `lua_rawiter(L, idx,
// iter - 1)` pushes the entry it returned `iter` for, when a value needs the stack.
LUA_API int lua_rawiterscalars(lua_State* L, int idx, int iter, lua_Scalar* key, lua_Scalar* value);
// Luwu: reads `t[n]` of the table at `idx` into `value` without pushing it, and returns its type. Raw: metatables aren't
// consulted.
LUA_API int lua_rawgetiscalar(lua_State* L, int idx, int n, lua_Scalar* value);
// Luwu: `n` when the keys of the table at `idx` are exactly 1 to `n`, so it's an array with no holes, and -1 otherwise. An
// empty table gives 0. Raw: metatables aren't consulted.
LUA_API int lua_arraylength(lua_State* L, int idx);

LUA_API void lua_concat(lua_State* L, int n);

// Luwu: Lua 5.3's lua_arith, which upstream Luau doesn't have. Replaces the two values on top (one for LUA_OPUNM) with
// `a op b`, computed as the VM computes it: integers, vectors and metamethods included. Raises what the VM raises.
enum lua_ArithOp
{
    LUA_OPADD,
    LUA_OPSUB,
    LUA_OPMUL,
    LUA_OPDIV,
    LUA_OPIDIV,
    LUA_OPMOD,
    LUA_OPPOW,
    LUA_OPUNM,
};
LUA_API void lua_arith(lua_State* L, int op);

LUA_API void lua_setpointerencodekey(lua_State* L, uint64_t a, uint64_t b, uint64_t c, uint64_t d);
LUA_API uintptr_t lua_encodepointer(lua_State* L, uintptr_t p);

LUA_API double lua_clock();

LUA_API void lua_setuserdatatag(lua_State* L, int idx, int tag);

typedef void (*lua_Destructor)(lua_State* L, void* userdata);

LUA_API void lua_setuserdatadtor(lua_State* L, int tag, lua_Destructor dtor);
LUA_API lua_Destructor lua_getuserdatadtor(lua_State* L, int tag);

// Embedder GC integration APIs
//
// Luau -> embedder (lua_setuserdatamark): when the GC marks a tagged userdata,
// the registered callback fires so the embedder can mark the corresponding
// native object as reachable.
//
// Embedder -> Luau (lua_setembeddergc): the GC calls this each cycle.
// Two cases:
// 1. Cycle reset (markref == NULL): clear accumulated information about marked
//      native objects.
// 2. Mark phase (markref != NULL): embedder must call markref for each new ref
//      that is reachable from a marked native object.
//
// Together, these are used to implement a fixed-point reachability algorithm
// across both heaps.
//
// Note: because these functions are called during garbage collection, they
// must not perform any reentrant operations on the lua_State. Only truly
// read-only APIs like lua_getthreaddata are safe to call from here.
typedef void (*lua_UserdataMark)(lua_State* L, void* ud);
LUA_API void lua_setuserdatamark(lua_State* L, int tag, lua_UserdataMark markfn);
typedef void (*lua_EmbedderMark)(lua_State* L, int ref);
typedef void (*lua_EmbedderGc)(lua_State* L, lua_EmbedderMark markref);
LUA_API void lua_setembeddergc(lua_State* L, lua_EmbedderGc fn);

// APIs for interacting with embedder-managed weak references.
//
// Unlike lua_ref, these do not prevent collection on their own; the embedder
// must call markref(L, ref) inside lua_EmbedderGc to keep them alive. If the
// lua_getweakref API returns nil when the embedder expects the object to be
// alive, it indicates a bug in the embedder's logic.
//
// Bugs in the embedder's marking logic can manifest in two ways:
// - the native object owning a ref was not marked (Luau -> embedder), or
// - if the native object was marked, the ref was not marked (embedder -> Luau).
//
// Otherwise, a non-marking-related bug could simply be that the embedder is
// trying to access a ref that was correctly collected. Specifically, if a
// native object that logically owns a ref is destroyed, then the embedder
// should not be trying to access that ref anymore.
//
// In any case, asserting on the return value of lua_getweakref is a good way
// for embedders to catch bugs in their own marking logic.
LUA_API int lua_weakref(lua_State* L, int idx);
LUA_API int lua_weakunref(lua_State* L, int ref);
LUA_API int lua_getweakref(lua_State* L, int ref); // returns the type of the value pushed onto the stack

// alternative access for metatables already registered with luaL_newmetatable (remove this restriction with FFlagLuauUdataMetatablePinned)
// used by lua_newuserdatataggedwithmetatable to create tagged userdata with the associated metatable assigned
LUA_API void lua_setuserdatametatable(lua_State* L, int tag);
LUA_API void lua_getuserdatametatable(lua_State* L, int tag);

// Returns the name of a userdata tag - `__type` from the metatable or "userdata" if it is not set
LUA_API const char* lua_getuserdataname(lua_State* L, int tag);

// NOTE: experimental API and is subject to breaking changes
// registration of callbacks for direct userdata __index, __newindex and __namecall access with string keys assigned with an atom
// cachedslot is initially 0 and can be set to a custom value to help with data lookup inside the userdata
// IMPORTANT: cachedslot values are shared between all userdata, callbacks function of one userdata tag has to correctly handle values set by another
typedef void (*lua_UserdataDirectAccess)(lua_State* L, void* data, int atom, uint16_t* cachedslot, int utag);
typedef int (*lua_UserdataDirectNamecall)(lua_State* L, void* data, int atom, uint16_t* cachedslot, int utag);

LUA_API int lua_registeruserdatadirectaccess(
    lua_State* L,
    int tag,
    lua_UserdataDirectAccess get,
    lua_UserdataDirectAccess set,
    lua_UserdataDirectNamecall namecall
);

/*
** Direct field API
**
** lua_registeruserdatadirectfieldget registers a per-field, per-userdata-type
** handler that is invoked directly without allocating a Luau call frame.
**
** tag:   userdata tag (0..LUA_UTAG_LIMIT-1)
** field: field name string (will be interned and pinned)
** fn:    handler — receives raw userdata data pointer and result TValue slot
*/
typedef void (*lua_UserdataDirectFieldGet)(lua_State* L, void* ud, void* result);
LUA_API void lua_registeruserdatadirectfieldget(lua_State* L, int tag, const char* field, lua_UserdataDirectFieldGet fn);

// Helpers for writing result values from a direct field handler.
LUA_API void lua_userdatadirectfield_setnumber(void* result, double n);
#if LUA_VECTOR_SIZE == 4
LUA_API void lua_userdatadirectfield_setvector(void* result, LUA_VECTOR_TYPE x, LUA_VECTOR_TYPE y, LUA_VECTOR_TYPE z, LUA_VECTOR_TYPE w);
#else
LUA_API void lua_userdatadirectfield_setvector(void* result, LUA_VECTOR_TYPE x, LUA_VECTOR_TYPE y, LUA_VECTOR_TYPE z);
#endif
LUA_API void lua_userdatadirectfield_setboolean(void* result, int b);
LUA_API void lua_userdatadirectfield_setinteger64(void* result, int64_t n);
LUA_API void lua_userdatadirectfield_setnil(void* result);

LUA_API void lua_setlightuserdataname(lua_State* L, int tag, const char* name);
LUA_API const char* lua_getlightuserdataname(lua_State* L, int tag);

LUA_API void lua_clonefunction(lua_State* L, int idx);

LUA_API void lua_cleartable(lua_State* L, int idx);
LUA_API void lua_clonetable(lua_State* L, int idx);

LUA_API lua_Alloc lua_getallocf(lua_State* L, void** ud);

/*
** reference system, can be used to pin objects
*/
#define LUA_NOREF (-2)
#define LUA_REFNIL (-1)

LUA_API int lua_ref(lua_State* L, int idx);
LUA_API int lua_unref(lua_State* L, int ref);
#define lua_getref(L, ref) lua_rawgeti(L, LUA_REGISTRYINDEX, (ref))

LUA_API int lua_refpool(lua_State* L, int idx);
LUA_API void lua_unrefpool(lua_State* L, int ref);
LUA_API int lua_getrefpool(lua_State* L, int ref);

LUA_API int lua_cstackdepth(lua_State* L);
LUA_API int lua_cstacklimit(lua_State* L);
LUA_API void lua_cstackreserve(lua_State* L, int n);
LUA_API void lua_cstackrelease(lua_State* L, int n);

/*
** ===============================================================
** some useful macros
** ===============================================================
*/
#define lua_tonumber(L, i) lua_tonumberx(L, i, NULL)
#define lua_tointeger(L, i) lua_tointegerx(L, i, NULL)
#define lua_tounsigned(L, i) lua_tounsignedx(L, i, NULL)

#define lua_pop(L, n) lua_settop(L, -(n)-1)

#define lua_newtable(L) lua_createtable(L, 0, 0)
#define lua_newuserdata(L, s) lua_newuserdatatagged(L, s, 0)

#define lua_strlen(L, i) lua_objlen(L, (i))

#define lua_isfunction(L, n) (lua_type(L, (n)) == LUA_TFUNCTION)
#define lua_istable(L, n) (lua_type(L, (n)) == LUA_TTABLE)
#define lua_islightuserdata(L, n) (lua_type(L, (n)) == LUA_TLIGHTUSERDATA)
#define lua_isnil(L, n) (lua_type(L, (n)) == LUA_TNIL)
#define lua_isboolean(L, n) (lua_type(L, (n)) == LUA_TBOOLEAN)
#define lua_isinteger64(L, n) (lua_type(L, (n)) == LUA_TINTEGER)
#define lua_isheapinteger(L, n) (lua_type(L, (n)) == LUA_THEAPINTEGER)
#define lua_isvector(L, n) (lua_type(L, (n)) == LUA_TVECTOR)
#define lua_isthread(L, n) (lua_type(L, (n)) == LUA_TTHREAD)
#define lua_isbuffer(L, n) (lua_type(L, (n)) == LUA_TBUFFER)
#define lua_isnone(L, n) (lua_type(L, (n)) == LUA_TNONE)
#define lua_issymnone(L, n) (lua_type(L, (n)) == LUA_TSYMNONE)
#define lua_isnoneornil(L, n) (lua_type(L, (n)) <= LUA_TNIL)
#define lua_isclass(L, n) (lua_type(L, (n)) == LUA_TCLASS)
#define lua_isobject(L, n) (lua_type(L, (n)) == LUA_TOBJECT)

// Luwu Classes (rfcs/classes)
enum lua_MemberAccess
{
    LUA_MEMBERMISSING = 0,
    LUA_MEMBERPUBLIC,
    LUA_MEMBERPRIVATE,
};

LUA_API void lua_newobject(lua_State* L, int idx);
// Luwu Traits (rfcs/classes/traits.md): whether the value at `idx` is a trait. A trait's lua_type is LUA_TCLASS.
LUA_API int lua_istrait(lua_State* L, int idx);
// Luwu Traits (rfcs/classes/traits.md): `class.implements` for embedders. Returns 1 if the value at `idx` is an object whose
// class implements the trait at `traitidx`, directly or through `needs`, or a class or trait value that has everything the
// trait gives (see `class.implements`), and 0 otherwise. Raises if the value at `traitidx` isn't a trait.
LUA_API int lua_classimplements(lua_State* L, int idx, int traitidx);
LUA_API int lua_getmemberaccess(lua_State* L, int idx, const char* membername);
LUA_API int lua_ismemberconst(lua_State* L, int idx, const char* membername);
// Luwu Traits (rfcs/classes/traits.md): whether `membername` of the trait, class or object at `idx` is `final`. Returns 0
// if the member doesn't exist. Raises if the value at `idx` isn't a trait, class or object.
LUA_API int lua_ismemberfinal(lua_State* L, int idx, const char* membername);
LUA_API const char* lua_getclassname(lua_State* L, int idx);
// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): what `typeof` gives for objects of the class at `idx`, or of the object
// at `idx`, when it isn't the class's name: a builtin class's (`vec`) or a native class's (`seal.FileSize`). NULL for
// a class written in Luwu, whose objects' `typeof` is `object`, and for any other value.
LUA_API const char* lua_getclasstypeof(lua_State* L, int idx);
// Luwu Classes (rfcs/classes): `class.of` for embedders. Pushes the class of the object at `idx` and returns 1.
// Returns 0 and pushes nothing for any other value, including a class or a tag.
LUA_API int lua_classof(lua_State* L, int idx);
// Luwu Classes (rfcs/classes): `class.is` for embedders. Returns 1 if the value at `idx` is an object of exactly the class
// at `classidx`, 0 otherwise. Raises if the value at `classidx` isn't a class.
LUA_API int lua_classis(lua_State* L, int idx, int classidx);
// Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): the number of positions of
// the object, class or trait at `idx`, which `.(a, b)` destructures: an object's are its class's object positions, and a
// class or trait value's are its own (`static position(1) x`). 0 for a class or object without positions, -1 for any other
// value. This function and the four after it raise for builtin classes, like lua_getfieldcount.
LUA_API int lua_getpositionalcount(lua_State* L, int idx);
// Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): pushes the name of the field
// at position `position` (from 1) of the object, class or trait at `idx` ("1" for a numerical field) and returns 1, or pushes
// nothing and returns 0 when it has no such position
LUA_API int lua_getpositionalname(lua_State* L, int idx, int position);
// Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): pushes the value at position
// `position` (from 1) of the object, class or trait at `idx`, like `obj.1`, and returns its type, or pushes nothing and
// returns LUA_TNONE when it has no such position. Like every C read, it ignores `private`.
LUA_API int lua_getposition(lua_State* L, int idx, int position);
// Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): the number of parameters of
// the primary constructor of the class or object at `idx`; -1 without a primary constructor or for any other value
LUA_API int lua_getconstructorcount(lua_State* L, int idx);
// Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): pushes the name of the field
// that parameter `param` (from 1) of the primary constructor fills and returns 1, or pushes nothing and returns 0 when
// there's no such parameter
LUA_API int lua_getconstructorname(lua_State* L, int idx, int param);
// Luwu opaque values: marks the class at `idx`, or the class of the object at `idx`, opaque. Its objects then never
// appear in error records, `class.fields` raises on it, and reading a private member from outside raises the error a
// missing member gives. A mark can't be removed. Raises if the value isn't a class or object.
LUA_API void lua_setclassopaque(lua_State* L, int idx);

// Luwu try expressions: options and results for embedders. Building one raises if the result library (luaopen_result)
// isn't open. lua_pushsome pushes `Some(v)` for the value at `idx`, which can be nil or none. An empty option is
// lua_pushsymnone.
LUA_API void lua_pushsome(lua_State* L, int idx);
LUA_API void lua_pushresultok(lua_State* L, int idx);
LUA_API void lua_pushresulterr(lua_State* L, int idx);
LUA_API int lua_issome(lua_State* L, int idx);
LUA_API int lua_isresultok(lua_State* L, int idx);
LUA_API int lua_isresulterr(lua_State* L, int idx);
// Pushes the value a `Some`, `Ok` or `Err` at `idx` holds and returns its type. Pushes nothing and returns LUA_TNONE for
// any other value.
LUA_API int lua_getpayload(lua_State* L, int idx);

// Luwu Tags (rfcs/tags.md): tags for embedders. A declaration is named by the id these return. lua_newtag
// declares a tag that holds nothing, `tag Continue`, and pushes it. lua_newtagtype declares a tag with a field named
// `field`, `tag Some(value)`, and pushes its constructor. Scripts call the constructor to make a tag. lua_pushtag makes one
// from C.
// The GC never frees these ids: declare each tag once per state.
LUA_API int lua_newtag(lua_State* L, const char* name);
LUA_API int lua_newtagtype(lua_State* L, const char* name, const char* field);
// Pushes the tag of declaration `id` holding the value at `idx`. Raises if the declaration has no field.
LUA_API void lua_pushtag(lua_State* L, int id, int idx);
LUA_API int lua_istag(lua_State* L, int idx);
// The declaration id of the tag at `idx`, or -1 for any other value. The GC frees a script's declaration once no
// value or constant of it is left, and a later declaration can then get the same id.
LUA_API int lua_tagid(lua_State* L, int idx);
// Pushes the value the tag at `idx` holds and returns its type. Pushes nothing and returns LUA_TNONE for a tag
// without one (`Continue`, or the constructor `Some`) and for any other value.
LUA_API int lua_gettagpayload(lua_State* L, int idx);
// The name of the tag's declaration, or NULL for any other value
LUA_API const char* lua_gettagname(lua_State* L, int idx);
// The name of the field that tags of the declaration at `idx` hold. `idx` is a tag or a constructor. NULL for a
// declaration without a field and for any other value.
LUA_API const char* lua_gettagfield(lua_State* L, int idx);
// Declares a tag like lua_newtag, or like lua_newtagtype when `field` isn't NULL, and pushes the same value. The GC
// frees the declaration once no value of it is left.
LUA_API void lua_pushnewtag(lua_State* L, const char* name, const char* field);

// Luwu collections: element types the host reads and writes directly in a `Vec` or `VecDeque`. Each entry is a C value
// of the type in the comment, with no tag.
#define LUA_VECNUMBER 0 // double

// Luwu collections: a host's read of a container's entries that stays valid while Luwu code runs (lua_vecview)
typedef struct lua_VecView
{
    const void* data;
    int count;
    void* block; // private: released by lua_releasevecview
} lua_VecView;

// Luwu collections: pushes an empty `Vec` of `kind` (LUA_VEC*) with room for `capacity` entries, and returns its entries.
// The host writes up to `capacity` entries there and then sets how many it wrote with lua_setveccount. Returns NULL
// and pushes nothing when the collections library isn't open, `kind` isn't one of LUA_VEC*, or `capacity` is more
// than a container holds.
LUA_API void* lua_newvec(lua_State* L, int kind, int capacity);
// Luwu collections: the entries of the `Vec` or `VecDeque` at `idx` as one writable run, with room for `capacity`
// entries, growing the container when needed. `*count` gets its count. An empty container without an element type gets
// `kind`. Returns NULL when the value isn't a container of `kind` or `capacity` is more than a container holds. The
// entries stay where they are until Luwu code or another call changes the container: the host writes past the count
// and then calls lua_setveccount.
LUA_API void* lua_vecdata(lua_State* L, int idx, int kind, int capacity, int* count);
// Luwu collections: sets the count of the container at `idx` after the host wrote its entries through lua_newvec or
// lua_vecdata, with no Luwu code run since. `count` is at most the capacity the host asked for.
LUA_API void lua_setveccount(lua_State* L, int idx, int count);
// Luwu collections: reads the entries of the `Vec` or `VecDeque` at `idx` without copying them. The view's data stays
// as it is while Luwu code runs: a change to the container copies its entries first, like the buffers `v:buffer()`
// gives. An empty container without an element type gives a view of no entries. Returns 0 when the value isn't a
// container of `kind`. Each view is released with lua_releasevecview on a thread of the same VM.
LUA_API int lua_vecview(lua_State* L, int idx, int kind, lua_VecView* view);
LUA_API void lua_releasevecview(lua_State* L, lua_VecView* view);

// Luwu collections: pushes a new `Text` holding a copy of the `len` bytes at `s`, which must be valid UTF-8. Returns 0
// and pushes nothing when the collections library isn't open, the bytes aren't valid UTF-8 or there are more than a Text
// holds.
LUA_API int lua_newtext(lua_State* L, const char* s, size_t len);
// Luwu collections: appends a copy of the `len` bytes at `s` to the `Text` at `idx`, like `text:push(s)`. Returns 0 and
// leaves the Text as it was when the value isn't a Text, the bytes aren't valid UTF-8 or the Text would hold more than it
// can.
LUA_API int lua_textpush(lua_State* L, int idx, const char* s, size_t len);

// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): a member of a class or trait an embedder builds. A member with
// LUA_CLASSMEMBER_METHOD, LUA_CLASSMEMBER_FUNCTION or LUA_CLASSMEMBER_CLASSMETHOD is a function, and any other member is
// a field.
typedef struct lua_ClassMember
{
    const char* name;
    int flags; // LUA_CLASSMEMBER_*
    // Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): the field's position, 1 to
    // 254, read only when `flags` has LUA_CLASSMEMBER_POSITIONAL. Which values read it follows the field's placement, as
    // in a class body.
    int position;
} lua_ClassMember;

// What a member is. A member with none of these is a field.
#define LUA_CLASSMEMBER_FIELD 0
// a function its objects call with themselves as `self` (`function f(self)`)
#define LUA_CLASSMEMBER_METHOD (1 << 0)
// a function without `self` (`function f()`)
#define LUA_CLASSMEMBER_FUNCTION (1 << 1)
// a function called with the class value as `Self` (`function f(Self)`), as `Cls:f()`
#define LUA_CLASSMEMBER_CLASSMETHOD (1 << 8)

// How a member behaves
#define LUA_CLASSMEMBER_CONST (1 << 2)
#define LUA_CLASSMEMBER_PRIVATE (1 << 3)
// traits only: implementing classes can't override it
#define LUA_CLASSMEMBER_FINAL (1 << 4)
// traits only: implementing classes define it, so no function is passed for it
#define LUA_CLASSMEMBER_EXPECTED (1 << 5)
// traits only, with LUA_CLASSMEMBER_EXPECTED: implementing classes may leave it out
#define LUA_CLASSMEMBER_OPTIONAL (1 << 6)
// traits only, on a function: implementing classes don't get it as a member, and code reaches it through the trait, as
// `obj:Trait:name()` or `Cls:Trait:name()` (`scoped function name`)
#define LUA_CLASSMEMBER_SCOPED (1 << 9)

// Which values have a member: the words of `inherit(...)`, joined with `|` instead of `&`. A member with none of them gets
// the language's default for its kind: a field is OBJECTS, a METHOD is SHARED, and any other function is STATIC.
// the class or trait value that declares it
#define LUA_CLASSMEMBER_OWN (1 << 7)
// the class values of the classes that implement the trait; in a class, the same as OWN
#define LUA_CLASSMEMBER_CLASSES (1 << 10)
// the objects of those classes, or of the class
#define LUA_CLASSMEMBER_OBJECTS (1 << 11)
// traits only: each trait that needs this one, which gets the member as OWN
#define LUA_CLASSMEMBER_TRAITS (1 << 12)
// a field with a position (`position(n) name`), in lua_ClassMember::position
#define LUA_CLASSMEMBER_POSITIONAL (1 << 13)
// the placements the language spells with a keyword
#define LUA_CLASSMEMBER_STATIC (LUA_CLASSMEMBER_OWN | LUA_CLASSMEMBER_CLASSES)
#define LUA_CLASSMEMBER_SHARED (LUA_CLASSMEMBER_OWN | LUA_CLASSMEMBER_CLASSES | LUA_CLASSMEMBER_OBJECTS)

// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): builds a class and pushes it. The functions of its function members are
// on the stack in member order, one for each member that isn't expected, and are popped. `__init`, a METHOD, is the
// constructor; without one, the class constructs like a class without `__init`. Each object gets `nativesize` bytes of
// zeroed native data (lua_tonativeobject). `typeof` of its objects is `namespacename .. "." .. name`, which a VM
// registers once. The namespace is a require-by-string path (`@std/fs/path`, `zune.fs`) and the name an identifier.
// Raises for a bad name, namespace or member.
LUA_API void lua_newclass(lua_State* L, const char* namespacename, const char* name, const lua_ClassMember* members, int count, size_t nativesize);
// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): lua_newclass for a trait, which classes written in Luwu or C implement.
// The members' placements say which values get them, as in a trait body. `__implemented`, an OWN FUNCTION, is called with
// each implementing class once it's built. lua_traitneeds says which traits it needs.
LUA_API void lua_newtrait(lua_State* L, const char* namespacename, const char* name, const lua_ClassMember* members, int count);
// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): pops `n` traits, written in Luwu or C, and makes the trait at `idx`, which
// lua_newtrait built, need them, as a trait's `needs` list does. Call it once, before anything implements or needs the
// trait.
LUA_API void lua_traitneeds(lua_State* L, int idx, int n);
// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): pops a value into the field `name` of the class or trait at `idx`. A field
// each object holds gets it as its default, copied into each object as it's constructed. A field with OWN or CLASSES gets
// it as its one value. Call it before anything constructs or implements the class or trait.
LUA_API void lua_setmemberdefault(lua_State* L, int idx, const char* name);
// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): pops `n` traits and makes the class at `idx` implement them, as a class
// statement's `implements` list does. The class comes from lua_newclass. Call it once, before constructing any object. Raises
// for a class that has constructed an object, and for a trait that takes parameters or computes a field's value.
// Luwu Tags (rfcs/tags.md): `idx` can also hold a tag from lua_newtag or lua_newtagtype, as `tag Name implements Trait` declares. Raises
// for a trait that adds a field to each value.
LUA_API void lua_implementtraits(lua_State* L, int idx, int n);
// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): pops a function and makes it the class at `idx`'s implementation of the
// function `name` of the trait at `traitidx`, like `function Trait.name` in a class body. Call it before
// lua_implementtraits, which the class then needs before it constructs anything. Raises for a class that has constructed an
// object.
LUA_API void lua_setqualified(lua_State* L, int idx, int traitidx, const char* name);
// Luwu Traits (rfcs/classes/traits.md): pushes the object or class at `idx`'s version of the member `name` of the trait at
// `traitidx`, which `obj:Trait:name()` calls. Raises when it doesn't implement the trait, or the trait has no such member.
LUA_API void lua_getqualified(lua_State* L, int idx, int traitidx, const char* name);
// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): the number of field slots of the class or object at `idx`, private fields
// and the fields its traits give it included, or 0 for any other value. Slots are numbered from 1 in the class's layout,
// its own fields first in the order it declares them. This function and the three after it work on classes written in
// Luwu and native classes, and raise for builtin classes (bundles, collections, `Some`, ...), whose layout is the VM's.
LUA_API int lua_getfieldcount(lua_State* L, int idx);
// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): pushes the name of field slot `slot` of the class or object at `idx` and
// returns its LUA_CLASSMEMBER_* flags (CONST, PRIVATE, FINAL). Returns -1 and pushes nothing for a slot without a name
// (where a class keeps a trait's scoped field) or out of range.
LUA_API int lua_getfieldinfo(lua_State* L, int idx, int slot);
// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): pushes the value in field slot `slot` of the object at `idx` and returns
// its type. Like every C read, it ignores `private`.
LUA_API int lua_getfieldslot(lua_State* L, int idx, int slot);
// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): pops a value into field slot `slot` of the object at `idx`. Like every C
// write, it ignores `private` and `const`.
LUA_API void lua_setfieldslot(lua_State* L, int idx, int slot);
// Luwu class reflection (rfcs/classes/reflection.md): the number of members of the class, trait, or object at `idx`, or 0 for
// any other value. It counts private members and the ones that traits give the class. lua_getmemberinfo returns -1 for the numbers
// that the VM uses itself. This function and the five after it ignore `private` and work on opaque and builtin classes
// too.
LUA_API int lua_getmembercount(lua_State* L, int idx);
// Luwu class reflection (rfcs/classes/reflection.md): pushes the name of member `member` of the class, trait, or object at `idx`, and
// returns the member's LUA_CLASSMEMBER_* flags. lua_newclass takes the flags of a class's member, and lua_newtrait those of a
// trait's. Members are numbered from 1, and the number of a field of each object is its field slot too. A class's
// constructor is its member `__init`. Returns -1 and pushes nothing for a number without a member or out of range.
// Implementing traits changes the numbers of a class's members. An expected function of a Luwu trait is always a
// LUA_CLASSMEMBER_FUNCTION because the trait doesn't store whether it takes `self`.
LUA_API int lua_getmemberinfo(lua_State* L, int idx, int member);
// Luwu class reflection (rfcs/classes/reflection.md): pushes the function or value of member `member` (lua_getmemberinfo) and returns
// 1. Returns 0 and pushes nothing for an expected member, a field of each object read through its class, or a number
// without a member. lua_newclass and lua_newtrait take the C functions it pushes, and refuse the ones that Luwu classes
// and traits declare.
LUA_API int lua_getmembervalue(lua_State* L, int idx, int member);
// Luwu class reflection (rfcs/classes/reflection.md): pushes the value that lua_setmemberdefault gives field `member` (lua_getmemberinfo)
// and returns 1. For a field of each object that's its constant default, and for a field on the class value its current
// value. Returns 0 and pushes nothing for a function, a field without a default, or a number without a member. When a
// Luwu class computes any field's default for each object, such as `items = {}`, it returns 0 for all of its object
// fields.
LUA_API int lua_getmemberdefault(lua_State* L, int idx, int member);
// Luwu class reflection (rfcs/classes/reflection.md): the number of traits that the class at `idx` or the class of the object at
// `idx` implements, or that the trait at `idx` needs. 0 for any other value. The first call on a trait reads what it needs.
// Call lua_traitneeds before that.
LUA_API int lua_gettraitcount(lua_State* L, int idx);
// Luwu class reflection (rfcs/classes/reflection.md): pushes trait `trait` of the ones that lua_gettraitcount counts, from 1, and
// returns 1. The traits written in the declaration come first, followed by the traits they need. Returns 0 and pushes
// nothing for a number out of range.
LUA_API int lua_gettrait(lua_State* L, int idx, int trait);
// Luwu opaque values: whether the value at `idx` is opaque (`class.Opaque`, lua_setclassopaque, or a metatable's
// `__opaque`), which formats and other reflection refuse
LUA_API int lua_isopaque(lua_State* L, int idx);
// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): the destructor of the objects of the class at `idx` constructed from now
// on, called with their native data once, when each is freed. Like a userdata destructor, it must not call back into Luwu.
LUA_API void lua_setnativeobjectdtor(lua_State* L, int idx, lua_Destructor dtor);
// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): the native data of the object at `idx`, or NULL for any other value. An
// object of a builtin class or of a class written in Luwu has none.
LUA_API void* lua_tonativeobject(lua_State* L, int idx);
// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): whether the value at `idx` is an object of a class lua_newclass built,
// and, for each one that isn't NULL, of that namespace and that class name
LUA_API int lua_isnativeobject(lua_State* L, int idx, const char* namespacename, const char* name);

// Luwu bundles: lua_packbundle pops `n` values and pushes a bundle of them, as `bundle.pack` does; it raises past 1024
// values or when the bundle library (luaopen_bundle) isn't open. lua_unpackbundle pushes the values of the bundle at
// `idx` and returns how many, or pushes nothing and returns -1 for any other value. lua_isbundle says whether the value
// at `idx` is a bundle.
LUA_API void lua_packbundle(lua_State* L, int n);
LUA_API int lua_unpackbundle(lua_State* L, int idx);
LUA_API int lua_isbundle(lua_State* L, int idx);

// Luwu object notation: how objects of the class (or the object's class) at `idx` can be written as data. Returns the
// form the constructor takes, and for LUA_CLASSDATA_POSITIONAL and LUA_CLASSDATA_TABLE pushes an array of the field names
// in constructor order (nothing for LUA_CLASSDATA_NONE). Sets `hasmethods` when the class has methods or metamethods.
enum lua_ClassDataShape
{
    LUA_CLASSDATA_NONE = 0,   // a constructor that runs code of its own, or a primary constructor that doesn't set every field
    LUA_CLASSDATA_POSITIONAL, // a primary constructor whose parameters are all the fields: `Point(1, 2)`
    LUA_CLASSDATA_TABLE,      // the default constructor, which takes a table of fields: `Point { x = 1, y = 2 }`
};
LUA_API int lua_getclassdatashape(lua_State* L, int idx, int* hasmethods);

LUA_API int lua_getbuffermode(lua_State* L, int idx);
LUA_API void* lua_getbufferuserdata(lua_State* L, int idx);

LUA_API int lua_isstringexternal(lua_State* L, int idx);
LUA_API void* lua_getstringexternaluserdata(lua_State* L, int idx);

#define lua_pushliteral(L, s) lua_pushlstring(L, "" s, (sizeof(s) / sizeof(char)) - 1)
#define lua_pushcfunction(L, fn, debugname) lua_pushcclosurek(L, fn, debugname, 0, NULL)
#define lua_pushcclosure(L, fn, debugname, nup) lua_pushcclosurek(L, fn, debugname, nup, NULL)
#define lua_pushcclosurewithdata(L, fn, debugname, size, dtor) lua_pushcclosurewithdatak(L, fn, debugname, NULL, size, dtor)
#define lua_pushlightuserdata(L, p) lua_pushlightuserdatatagged(L, p, 0)

#define lua_rawgetp(L, idx, p) lua_rawgetptagged(L, idx, p, 0)
#define lua_rawsetp(L, idx, p) lua_rawsetptagged(L, idx, p, 0)

#define lua_setglobal(L, s) lua_setfield(L, LUA_GLOBALSINDEX, (s))
#define lua_getglobal(L, s) lua_getfield(L, LUA_GLOBALSINDEX, (s))

#define lua_tostring(L, i) lua_tolstring(L, (i), NULL)

#define lua_pushfstring(L, fmt, ...) lua_pushfstringL(L, fmt, ##__VA_ARGS__)

/*
** {======================================================================
** Debug API
** =======================================================================
*/

typedef struct lua_Debug lua_Debug; // activation record

// Functions to be called by the debugger in specific events
typedef void (*lua_Hook)(lua_State* L, lua_Debug* ar);

// invoke a debug hook on a thread in break/yield state
// userdata is passed to hook through lua_Debug::userdata field
LUA_API void lua_callhook(lua_State* L, lua_Hook hook, void* userdata);

LUA_API int lua_stackdepth(lua_State* L);
LUA_API int lua_getinfo(lua_State* L, int level, const char* what, lua_Debug* ar);
LUA_API int lua_getargument(lua_State* L, int level, int n);
LUA_API const char* lua_getlocal(lua_State* L, int level, int n);
LUA_API const char* lua_setlocal(lua_State* L, int level, int n);
LUA_API const char* lua_getupvalue(lua_State* L, int funcindex, int n);
LUA_API const char* lua_setupvalue(lua_State* L, int funcindex, int n);

LUA_API int lua_hascustomexecution(lua_State* L, int level); // function has custom execution data set
LUA_API int lua_incustomexecution(lua_State* L, int level); // function is running using custom execution

LUA_API void lua_singlestep(lua_State* L, int enabled);
LUA_API int lua_breakpoint(lua_State* L, int funcindex, int line, int enabled);

// returns 1 if execution is currently at a breakpoint; should only be called from debug callbacks
LUA_API int lua_atbreakpoint(lua_State* L);

// Warning: this function is not thread-safe since it stores the result in a shared global array! Only use for debugging.
LUA_API const char* lua_debugtrace(lua_State* L);

struct lua_Debug
{
    const char* name;      // (n)
    const char* what;      // (s) `Lua', `C', `main', `tail'
    const char* source;    // (s)
    const char* short_src; // (s)
    int linedefined;       // (s)
    int currentline;       // (l)
    unsigned char nupvals; // (u) number of upvalues
    unsigned char nparams; // (a) number of parameters
    char isvararg;         // (a)
    char istailcall;       // (t) this function was reached through a tail call
    char iselided;         // (e) a tail call replaced this function
    void* userdata; // only valid in lua_callhook

    char ssbuf[LUA_IDSIZE];
};

typedef void (*lua_Coverage)(void* context, const char* function, int linedefined, int depth, const int* hits, size_t size);

LUA_API void lua_getcoverage(lua_State* L, int funcindex, void* context, lua_Coverage callback);

typedef void (*lua_CounterFunction)(void* context, const char* function, int linedefined);
typedef void (*lua_CounterValue)(void* context, int kind, int line, uint64_t hits);

// Unlike 'lua_getcoverage', counters are customizable in ways which prevent merging them together
// 'lua_getcounters' will visit the specified function and all nested functions
// 'functionvisit' is called first to establish a function, then multiple calls of 'countervisit' are made for each counter in that function
LUA_API void lua_getcounters(lua_State* L, int funcindex, void* context, lua_CounterFunction functionvisit, lua_CounterValue countervisit);

// }======================================================================

/* Callbacks that can be used to reconfigure behavior of the VM dynamically.
 * These are shared between all coroutines.
 *
 * Note: interrupt is safe to set from an arbitrary thread but all other callbacks
 * can only be changed when the VM is not running any code */
struct lua_Callbacks
{
    void* userdata; // arbitrary userdata pointer that is never overwritten by Luau

    void (*interrupt)(lua_State* L, int gc);  // gets called at safepoints (loop back edges, call/ret, gc) if set
    void (*panic)(lua_State* L, int errcode); // gets called when an unprotected error is raised (if longjmp is used)

    void (*userthread)(lua_State* LP, lua_State* L); // gets called when L is created (LP == parent) or destroyed (LP == NULL)
    int16_t (*useratom)(lua_State* L, const char* s, size_t l); // gets called when a string is created to assign an atom id

    void (*debugbreak)(lua_State* L, lua_Debug* ar);     // gets called when BREAK instruction is encountered
    void (*debugstep)(lua_State* L, lua_Debug* ar);      // gets called after each instruction in single step mode
    void (*debuginterrupt)(lua_State* L, lua_Debug* ar); // gets called when thread execution is interrupted by break in another thread
    void (*debugprotectederror)(lua_State* L);           // gets called when protected call results in an error

    void (*onallocate)(lua_State* L, size_t osize, size_t nsize); // gets called when memory is allocated

    void (*userfinalizer)(lua_State* L, lua_State* co); // gets called before L registers a coroutine.finally callback on co
};
typedef struct lua_Callbacks lua_Callbacks;

LUA_API lua_Callbacks* lua_callbacks(lua_State* L);

/******************************************************************************
 * Copyright (c) 2026 Luwu contributors
 * Copyright (c) 2019-2023 Roblox Corporation
 * Copyright (C) 1994-2008 Lua.org, PUC-Rio.  All rights reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining
 * a copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sublicense, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * The above copyright notice and this permission notice shall be
 * included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
 * CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
 * TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
 * SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 ******************************************************************************/
