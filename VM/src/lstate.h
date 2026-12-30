// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
// This code is based on Lua 5.x implementation licensed under MIT License; see lua_LICENSE.txt for details
#pragma once

#include "lobject.h"
#include "ltm.h"
#include "ludata.h"

// registry
#define registry(L) (&L->global->registry)

// extra stack space to handle TM calls and some other extras
#define EXTRA_STACK 5

#define BASIC_CI_SIZE 8

#define BASIC_STACK_SIZE (2 * LUA_MINSTACK)

// clang-format off
typedef struct stringtable
{
    TString** hash;
    uint32_t nuse; // number of elements
    int size;
    // a string's bucket is the top bits of hash * saltmult + saltadd
    uint32_t saltmult;
    uint32_t saltadd;
    uint8_t hashshift; // 32 - log2(size)
} stringtable;
// clang-format on

/*
** informations about a call
**
** the general Lua stack frame structure is as follows:
** - each function gets a stack frame, with function "registers" being stack slots on the frame
** - function arguments are associated with registers 0+
** - function locals and temporaries follow after; usually locals are a consecutive block per scope, and temporaries are allocated after this, but
*this is up to the compiler
**
** when function doesn't have varargs, the stack layout is as follows:
** ^ (func) ^^ [fixed args] [locals + temporaries]
** where ^ is the 'func' pointer in CallInfo struct, and ^^ is the 'base' pointer (which is what registers are relative to)
**
** when function *does* have varargs, the stack layout is more complex - the runtime has to copy the fixed arguments so that the 0+ addressing still
*works as follows:
** ^ (func) [fixed args] [varargs] ^^ [fixed args] [locals + temporaries]
**
** computing the sizes of these individual blocks works as follows:
** - the number of fixed args is always matching the `numparams` in a function's Proto object; runtime adds `nil` during the call execution as
*necessary
** - the number of variadic args can be computed by evaluating (ci->base - ci->func - 1 - numparams)
**
** the CallInfo structures are allocated as an array, with each subsequent call being *appended* to this array (so if f calls g, CallInfo for g
*immediately follows CallInfo for f)
** the `nresults` field in CallInfo is set by the caller to tell the function how many arguments the caller is expecting on the stack after the
*function returns
** the `flags` field in CallInfo contains internal execution flags that are important for pcall/etc, see LUA_CALLINFO_*
*/
// clang-format off
typedef struct CallInfo
{
    StkId base;    // base for this function
    StkId func;    // function index in the stack
    StkId top;     // top for this function
    Proto* p;

    union
    {
        const Instruction* savedpc;
        int errfunc; // For C functions, the error function index in the stack
    };

    Proto* tailp;                   // Proto of the last tail-called frame (valid when LUA_CALLINFO_TAIL is set)
    const Instruction* tailsavedpc; // savedpc of the last tail-called frame (valid when LUA_CALLINFO_TAIL is set)

    int nresults;       // expected number of results from this function
    unsigned int flags; // call frame flags, see LUA_CALLINFO_*
} CallInfo;
// clang-format on

#define LUA_CALLINFO_RETURN (1 << 0) // should the interpreter return after returning from this callinfo? first frame must have this set
#define LUA_CALLINFO_HANDLE (1 << 1) // should the error thrown during execution get handled by continuation from this callinfo? func must be C
#define LUA_CALLINFO_NATIVE (1 << 2) // should this function be executed using execution callback for native code
#define LUA_CALLINFO_OPYIELD (1 << 3) // call frame has yielded on a non-call opcode and requires luaV_finishop
// Luwu try expressions: the first frame of a luau_execute run that hasn't rethrown the error being raised
#define LUA_CALLINFO_TRYRUN (1 << 4)
#define LUA_CALLINFO_TAIL (1 << 5) // frame was reached via a tail call
// Luwu try expressions: a C function that raises an error for the call level in its second stack slot (luaG_raiseatlevel)
#define LUA_CALLINFO_RAISELEVEL (1 << 6)
// Luwu try expressions: a C function that raises the error of the `Err` in its first stack slot again (raiseerr)
#define LUA_CALLINFO_RAISEERR (1 << 7)
// Luwu try expressions: where the flags have the LuwuCatcher that a protected call belongs to
#define LUA_CALLINFO_CATCHERSHIFT 8

// Luwu try expressions: the functions that catch every error. The traceback of an error raised again names the one that
// caught it.
enum LuwuCatcher
{
    LUWU_CATCHER_NONE,
    LUWU_CATCHER_PCALL,
    LUWU_CATCHER_XPCALL,
    LUWU_CATCHER_RESUME,
    LUWU_CATCHER_RESCUE,
    LUWU_CATCHER_RAWPCALL,
    LUWU_CATCHER__COUNT,
};

// Luwu try expressions: what the `Err` that luaD_savedeath made has
enum LuwuDeathTrace
{
    LUWU_DEATHTRACE_NONE,
    // the first raise of the error, inside the coroutine
    LUWU_DEATHTRACE_FIRST,
    // an earlier raise, then the coroutine's frames
    LUWU_DEATHTRACE_AGAIN,
};

inline LuwuCatcher luaE_catcher(const CallInfo* ci)
{
    return LuwuCatcher((ci->flags >> LUA_CALLINFO_CATCHERSHIFT) & 7);
}

// Marks the running C function as `catcher`, before its protected call
inline void luaE_setcatcher(CallInfo* ci, LuwuCatcher catcher)
{
    ci->flags |= unsigned(catcher) << LUA_CALLINFO_CATCHERSHIFT;
}

#define curr_func(L) (clvalue(L->ci->func))
#define ci_func(ci) (clvalue((ci)->func))
#define f_isLua(ci) (!ci_func(ci)->isC)
#define isLua(ci) (ttisfunction((ci)->func) && f_isLua(ci))

struct GCStats
{
    // data for proportional-integral controller of heap trigger value
    int32_t triggerterms[32] = {0};
    uint32_t triggertermpos = 0;
    int32_t triggerintegral = 0;

    size_t atomicstarttotalsizebytes = 0;
    size_t endtotalsizebytes = 0;
    size_t heapgoalsizebytes = 0;

    double starttimestamp = 0;
    double atomicstarttimestamp = 0;
    double endtimestamp = 0;
};

#ifdef LUAI_GCMETRICS
struct GCCycleMetrics
{
    size_t starttotalsizebytes = 0;
    size_t heaptriggersizebytes = 0;

    double pausetime = 0.0; // time from end of the last cycle to the start of a new one

    double starttimestamp = 0.0;
    double endtimestamp = 0.0;

    double marktime = 0.0;
    double markassisttime = 0.0;
    double markmaxexplicittime = 0.0;
    size_t markexplicitsteps = 0;
    size_t markwork = 0;

    double atomicstarttimestamp = 0.0;
    size_t atomicstarttotalsizebytes = 0;
    double atomictime = 0.0;

    // specific atomic stage parts
    double atomictimeupval = 0.0;
    double atomictimeweak = 0.0;
    double atomictimegray = 0.0;
    double atomictimeembedder = 0.0;
    double atomictimeclear = 0.0;

    double sweeptime = 0.0;
    double sweepassisttime = 0.0;
    double sweepmaxexplicittime = 0.0;
    size_t sweepexplicitsteps = 0;
    size_t sweepwork = 0;

    size_t assistwork = 0;
    size_t explicitwork = 0;

    size_t propagatework = 0;
    size_t propagateagainwork = 0;

    size_t endtotalsizebytes = 0;
};

struct GCMetrics
{
    double stepexplicittimeacc = 0.0;
    double stepassisttimeacc = 0.0;

    // when cycle is completed, last cycle values are updated
    uint64_t completedcycles = 0;

    GCCycleMetrics lastcycle;
    GCCycleMetrics currcycle;
};
#endif

// Callbacks that can be used to to redirect code execution from Luau bytecode VM to a custom implementation (AoT/JiT/sandboxing/...)
struct lua_ExecutionCallbacks
{
    void* context;
    void (*close)(lua_State* L);                 // called when global VM state is closed
    void (*destroy)(lua_State* L, Proto* proto); // called when function is destroyed
    int (*enter)(lua_State* L, Proto* proto);    // called when function is about to start/resume (when execdata is present), return 0 to exit VM
    void (*disable)(lua_State* L, Proto* proto); // called when function has to be switched from native to bytecode in the debugger
    size_t (*getmemorysize)(lua_State* L, Proto* proto); // called to request the size of memory associated with native part of the Proto
    uint8_t (*gettypemapping)(lua_State* L, const char* str, size_t len); // called to get the userdata type index
    char* (*getcounterdata)(
        lua_State* L,
        Proto* proto,
        size_t* count
    ); // called to get the execution counter data and count {uint32_t, uint32_t, uint64_t}
    Proto* (*inlinefunction)(lua_State* L, Closure* caller, Closure* target, uint32_t pc); // called when inlining threshold is reached

    // Luwu Traits (rfcs/classes/traits.md): called when the VM copies a function, so the copy can run the original's native
    // code. A class gets its own copy of each function of a trait from another module (luaR_copytraitfunction), which
    // nothing compiled ahead of time. `copy` is a deep copy of `original`: their nested protos match one to one.
    void (*functioncopied)(lua_State* L, Proto* original, Proto* copy);
    // called to compile the inlined version of a function that has native code, before it replaces the function; returns false on failure
    bool (*compileinlined)(lua_State* L, Proto* inlined);
};

struct lua_UdataDirectAccessData
{
    TValue indextm;
    TValue newindextm;
    TValue namecalltm;
    lua_UserdataDirectAccess index;
    lua_UserdataDirectAccess newindex;
    lua_UserdataDirectNamecall namecall;
};

/*
** `global state', shared by all threads of this state
*/
// clang-format off
// Luwu bundles: the largest bundle with a class of its own size; larger ones are `BigBundle`s
#define LUWU_BUNDLE_FIXED_MAX 6
// Luwu bundles: the most values a bundle holds. Comparing and hashing a bundle walks its values.
#define LUWU_BUNDLE_LIMIT 1024

// Luwu builtin classes: the classes the VM builds in C++ (luaR_newbuiltinclass), one slot each in global_State
enum LuwuBuiltinClass
{
    // Luwu bundles: one class per size up to LUWU_BUNDLE_FIXED_MAX, LUWU_BUILTIN_BUNDLE0 + n holding n values, then
    // `BigBundle` for every larger size
    LUWU_BUILTIN_BUNDLE0,
    LUWU_BUILTIN_BIGBUNDLE = LUWU_BUILTIN_BUNDLE0 + LUWU_BUNDLE_FIXED_MAX + 1,
    LUWU_BUILTIN_ORDEREDMAP,
    LUWU_BUILTIN_VEC,
    LUWU_BUILTIN_VECDEQUE,
    // Luwu collections: what `v:groups(n)` gives
    LUWU_BUILTIN_GROUPS,
    // Luwu try expressions: the enums `Option` and `Result`, then their variants
    LUWU_BUILTIN_OPTION,
    LUWU_BUILTIN_RESULT,
    LUWU_BUILTIN_SOME,
    LUWU_BUILTIN_OK,
    LUWU_BUILTIN_ERR,
    // Luwu class reflection: `class.Member`
    LUWU_BUILTIN_CLASSMEMBER,
    // Luwu Nested Declarations: `class.Path`
    LUWU_BUILTIN_CLASSPATH,
    // Luwu structured runtime errors: `Error.Context`, what an error is about, which isn't a variant
    LUWU_BUILTIN_ERRORCONTEXT,
    // Luwu structured runtime errors: the variants of the global `Error`, in the order of kErrorVariants in
    // lresultlib.cpp. The VM raises the ones up to LUWU_BUILTIN_ERR_STACKOVERFLOW, the libraries the ones up to
    // LUWU_BUILTIN_ERR_POSITIVE, and the rest are for user code.
    LUWU_BUILTIN_ERR_RUNTIME,
    LUWU_BUILTIN_ERR_NOTINDEXABLE,
    LUWU_BUILTIN_ERR_INVALIDKEY,
    LUWU_BUILTIN_ERR_NOTCALLABLE,
    LUWU_BUILTIN_ERR_INVALIDOPERATION,
    LUWU_BUILTIN_ERR_MISSINGMEMBER,
    LUWU_BUILTIN_ERR_READONLY,
    LUWU_BUILTIN_ERR_DIVISIONBYZERO,
    LUWU_BUILTIN_ERR_NOTYIELDABLE,
    LUWU_BUILTIN_ERR_STACKOVERFLOW,
    LUWU_BUILTIN_ERR_INVALIDVALUE,
    LUWU_BUILTIN_ERR_INVALIDTYPE,
    LUWU_BUILTIN_ERR_ASSERTIONFAILED,
    LUWU_BUILTIN_ERR_OVERFLOW,
    LUWU_BUILTIN_ERR_UNDERFLOW,
    LUWU_BUILTIN_ERR_CANNOTBEPARSED,
    LUWU_BUILTIN_ERR_FRACTIONAL,
    LUWU_BUILTIN_ERR_NAN,
    LUWU_BUILTIN_ERR_INFINITE,
    LUWU_BUILTIN_ERR_NEGATIVE,
    LUWU_BUILTIN_ERR_POSITIVE,
    LUWU_BUILTIN_ERR_UNREACHABLE,
    LUWU_BUILTIN_ERR_UNIMPLEMENTED,
    LUWU_BUILTIN_ERR_UNSUPPORTED,
    LUWU_BUILTIN_ERR_NOTFOUND,
    LUWU_BUILTIN_ERR_ALREADYEXISTS,
    LUWU_BUILTIN_ERR_PERMISSIONDENIED,
    LUWU_BUILTIN_ERR_OUTOFRANGE,
    LUWU_BUILTIN_ERR_INVALIDSTATE,
    LUWU_BUILTIN_ERR_INTERRUPT,
    LUWU_BUILTIN_ERR_TIMEDOUT,
    LUWU_BUILTIN_ERR_CONTRACTBROKEN,
    LUWU_BUILTIN_ERR_DISCONNECTED,
    LUWU_BUILTIN_ERR_FULL,
    LUWU_BUILTIN_ERR_EMPTY,
    LUWU_BUILTIN_ERR_UNAVAILABLE,
    // Luwu Integers (rfcs/integers.md): `integer.Mode`
    LUWU_BUILTIN_INTEGERMODE,
    // Luwu Text: `collections.Text`
    LUWU_BUILTIN_TEXT,

    LUWU_BUILTIN__COUNT
};

// Luwu structured runtime errors: whose fault an error is, `Error.Blame`. The numbers are lua_ErrorBlame's.
enum LuwuErrorBlame
{
    // an expected failure
    LUWU_BLAME_FAILURE = LUA_BLAME_FAILURE,
    // the caller's bug
    LUWU_BLAME_MISUSE = LUA_BLAME_MISUSE,
    // a bug in the code that raises the error
    LUWU_BLAME_DEFECT = LUA_BLAME_DEFECT,
    // nobody's: something outside the program asked it to stop
    LUWU_BLAME_INTERRUPT = LUA_BLAME_INTERRUPT,

    LUWU_BLAME__COUNT
};

static_assert(int(LUWU_BLAME__COUNT) == int(LUA_BLAME_COUNT), "lua_ErrorBlame has every blame");

#define LUWU_BUILTIN_ERR_FIRST LUWU_BUILTIN_ERR_RUNTIME
#define LUWU_BUILTIN_ERR_LAST LUWU_BUILTIN_ERR_UNAVAILABLE

// Luwu structured runtime errors: how the value a NotIndexable or NotCallable error is about was reached, read from the
// bytecode that loaded it. Their names are kNameKindNames in lresultlib.cpp.
enum LuwuNameKind
{
    LUWU_NAME_NONE,
    LUWU_NAME_LOCAL,
    LUWU_NAME_GLOBAL,
    LUWU_NAME_FIELD,
    LUWU_NAME_UPVALUE,
    LUWU_NAME_METHOD,
    // a function's name: the value is what a call to it returned
    LUWU_NAME_RESULT,
};

// Luwu structured runtime errors: the fields of an `Error.Context`, in order. The numbers are lua_ErrorContext's.
enum LuwuContextField
{
    LUWU_CONTEXT_OPERATION = LUA_ERRORCONTEXT_OPERATION,
    LUWU_CONTEXT_SUBJECT = LUA_ERRORCONTEXT_SUBJECT,
    LUWU_CONTEXT_KIND = LUA_ERRORCONTEXT_KIND,
    LUWU_CONTEXT_VALUE = LUA_ERRORCONTEXT_VALUE,
    LUWU_CONTEXT_LABEL = LUA_ERRORCONTEXT_LABEL,

    LUWU_CONTEXT__COUNT
};

static_assert(int(LUWU_CONTEXT__COUNT) == int(LUA_ERRORCONTEXT_COUNT), "lua_ErrorContext has every field of a context");

// Luwu structured runtime errors: marks the value of an error's context as not given. The marker is a light userdata with
// an address that no program can get. It never equals a value that caused an error.
inline void luaR_setnovalue(TValue* o)
{
    setpvalue(o, const_cast<TValue*>(luaO_nilobject), 0);
}

inline bool luaR_isnovalue(const TValue* o)
{
    return ttislightuserdata(o) && pvalue(o) == luaO_nilobject;
}

// Luwu structured runtime errors: the most values an error record holds: a context's fields, then up to four of the
// variant's own (NotIndexable's name, kind, indexed and index)
#define LUWU_ERROR_MAXFIELDS (LUWU_CONTEXT__COUNT + 4)

// Luwu structured runtime errors: an error the VM or a library raised, recorded instead of formatted. The raise site
// fills it and throws a sentinel (luaG_iserrorrecord). The catch decides what the error becomes: `try` builds the
// variant (luaR_newerrorvariant), and `pcall` and the other protected calls get its message, unless `onpurpose` is set. There's
// one per global state: at most one recorded error is in flight, from its raise to the first catch, and no Luwu code
// runs in between. Its values are GC roots.
struct LuwuErrorRecord
{
    // whether an error is recorded
    bool active;
    // the variant, a LUWU_BUILTIN_ERR_* class
    uint8_t variant;
    // what the variant's positions don't say (see luaR_fillerrorsubkind): the LuwuNameKind
    // of a NotIndexable or a NotCallable, an InvalidOperation's TMS, and which message a few others give
    uint8_t subkind;
    // whether code asked for the error by calling a function like `unreachable`. `pcall` and the other protected calls get
    // the variant then, like any value that code raises. They get the message of an error that the language raises.
    bool onpurpose;
    // whose fault the error is, a LuwuErrorBlame
    uint8_t blame;
    // the number of values in `fields`
    uint8_t count;
    // The fields of the error's context, then the values the variant holds besides them: a NotFound's `subject` is the
    // context's value and only its reason follows. A context field that isn't set is nil. An unset value is
    // luaR_setnovalue's marker instead: nil and `none` can both be the value that caused the error. The values that
    // `subkind` gives are written from it once the error is caught.
    TValue fields[LUWU_ERROR_MAXFIELDS];
    // the type names of fields that hold opaque values, NULL for the others
    TString* opaquetypes[LUWU_ERROR_MAXFIELDS];
    // the chunk the error was raised in, NULL when it wasn't raised by Luwu code
    TString* source;
    int line;
    // what `coroutine.wrap` adds in front of the message, NULL for nothing
    TString* prefix;
    // the message, when it was written at the raise. NULL is the variant's usual message.
    TString* message;
};

// Luwu Tags (rfcs/tags.md): the tag declarations of one kind. A freed entry has no name.
template<typename Info>
struct LuwuTagArray
{
    Info* infos;
    uint32_t* marks; // one bit per entry, set once this cycle's marking reached it
    int markwords;   // how many words `marks` has
    int count;
    int capacity;
    int firstfree; // the first freed entry, or -1

    bool has(int index) const
    {
        return unsigned(index) < unsigned(count) && infos[index].name;
    }

    bool ismarked(int index) const
    {
        return (marks[index >> 5] >> (index & 31)) & 1;
    }

    // Returns false when the entry was marked already
    bool mark(int index)
    {
        LUAU_ASSERT(has(index));
        if (ismarked(index))
            return false;

        marks[index >> 5] |= 1u << (index & 31);
        return true;
    }
};

// Luwu Tags (rfcs/tags.md): the tag declarations of a state. The id in a tag's `extra` says which array its declaration is in
// (LUAY_PLAIN_ID). A tag value doesn't reference its declaration. The GC marks the tag's id instead (luaC_marktag), and the
// atomic phase frees the ids it didn't reach.
struct LuwuTagRegistry
{
    LuwuTagArray<struct LuwuPlainTagInfo> plain;
    LuwuTagArray<struct LuwuTagInfo> full;
    // The ids of the builtin tags `Some` and `Ok`, -1 while they're classes. The traits with their methods are in
    // global_State::builtinclasses.
    int some;
    int ok;
    TValue construct; // the function a call on any constructor (`Some` of `tag Some(value: T)`) runs, nil until the first
};

typedef struct global_State
{
    stringtable strt; // hash table for strings

    lua_Alloc frealloc;   // function to reallocate memory
    void* ud;             // auxiliary data to `frealloc'

    uint8_t currentwhite;
    uint8_t gcstate; // state of garbage collector
    uint8_t gcdisabled; // nonzero while nothing may collect, even lua_gc: objects under construction are rooted only from C

    // Luwu: whether this VM's strings are hashed with Luau::fastStringHash (LuwuFastStringHash when it was created).
    // Every string of one VM must use the same hash, or a lookup misses an equal string.
    uint8_t faststringhash;

    GCObject* gray;      // list of gray objects
    GCObject* grayagain; // list of objects to be traversed atomically
    GCObject* weak;      // list of weak tables (to be cleared)
    struct Proto* sitedprotos; // Luwu table presizing: protos with table sites marked this cycle, whose dead sites to clear

    size_t GCthreshold;                       // when totalbytes >= GCthreshold, run GC step
    size_t totalbytes;                        // number of bytes currently allocated

    int gcgoal;                               // see LUAI_GCGOAL
    int gcstepmul;                            // see LUAI_GCSTEPMUL
    int gcstepsize;                           // see LUAI_GCSTEPSIZE

    struct lua_Page* freepages[LUA_SIZECLASSES]; // free page linked list for each size class for non-collectable objects
    struct lua_Page* freegcopages[LUA_SIZECLASSES]; // free page linked list for each size class for collectable objects
    struct lua_Page* allpages; // page linked list with all pages for all non-collectable object classes (available with LUAU_ASSERTENABLED)
    struct lua_Page* allgcopages; // page linked list with all pages for all collectable object classes
    struct lua_Page* sweepgcopage; // position of the sweep in `allgcopages'

    struct lua_State* mainthread;
    UpVal uvhead; // head of double-linked list of all open upvalues
    struct LuaTable* mt[LUA_T_COUNT]; // metatables for basic types
    TString* ttname[LUA_T_COUNT]; // names for basic types, as returned by tostring()/error messages
    TString* ttypename[LUA_T_COUNT]; // names for basic types, as returned by type() (matches luaT_typenames verbatim)
    TString* traittypename;          // Luwu Traits (rfcs/classes/traits.md): "trait", which type() and typeof() give for a trait
    TString* integermodename[IntegerMode_U64 + 1]; // Luwu Integers (rfcs/integers.md): "int", "u8", ..., which typeof() gives
    // Luwu builtin classes: each builtin class once its library has built it, NULL until then. A GC root, so a class
    // lives as long as the state even when no library table holds it. Native methods check `self` against these.
    struct Class* builtinclasses[LUWU_BUILTIN__COUNT];
    // Luwu Integers (rfcs/integers.md): the `integer.Mode` object of each mode once the integer library has built them,
    // NULL until then. A GC root, like builtinclasses.
    struct Object* integermodes[IntegerMode_U64 + 1];
    LuwuTagRegistry tags; // Luwu Tags (rfcs/tags.md)
    LuwuErrorRecord errorrecord; // Luwu structured runtime errors: the error in flight, see LuwuErrorRecord
    // Luwu structured runtime errors: the value of each `Error.Blame`, nil until the result library is open. GC roots.
    TValue errorblames[LUWU_BLAME__COUNT];
    Class* errortrait; // Luwu structured runtime errors: the trait `Error`, NULL until the result library is open. GC root.
    Class* uncatchabletrait; // Luwu try expressions: the trait `Error.Uncatchable`, NULL until the result library is open. GC root.
    LuaTable* opaqueplaceholder; // Luwu opaque values: what an error record holds in place of an opaque value
    TString* tmname[TM_N]; // array with tag-method names

    TValue pseudotemp; // storage for temporary values used in pseudo2addr

    TValue registry; // registry table, used by lua_ref and LUA_REGISTRYINDEX
    int registryfree; // next free slot in registry
    TValue* ref_array; // dynamic array of references
    int ref_capacity;
    int ref_size;
    int ref_free; // next free slot in ref_array
    uint8_t gc_ref_gray; // true if ref_array was modified in a meaningful way (GC object add) during incremental marking (call to lua_ref), this lets us avoid the overhead of remarking the same values if the gc goes to the atomic phase when the ref pool has not changed

#if LUA_USE_LONGJMP
    struct lua_jmpbuf* errorjmp; // jump buffer data for longjmp-style error handling
#endif

    uint64_t rngstate; // PCG random number generator state
    uint64_t ptrenckey[8]; // pointer encoding key for display
    bool ptrencactive;     // false until lua_setpointerencodekey sets a key, while pointers are shown as they are

    lua_Callbacks cb;

    lua_ExecutionCallbacks ecb;

    alignas(16) uint8_t ecbdata[LUA_EXECUTION_CALLBACK_STORAGE];

    // Set of userdata __index/__newindex/__namecall metamethods for a direct access
    lua_UdataDirectAccessData udatadirect[UTAG_INTERNAL_LIMIT];

    size_t memcatbytes[LUA_MEMORY_CATEGORIES]; // total amount of memory used by each memory category

    void (*udatagc[LUA_UTAG_LIMIT])(lua_State*, void*); // for each userdata tag, a gc callback to be called immediately before freeing memory
    lua_UserdataMark udatamark[LUA_UTAG_LIMIT]; // gc callbacks allowing the embedder to mark underlying native objects for the given userdata
    LuaTable* udatamt[LUA_UTAG_LIMIT]; // metatables for tagged userdata

    // Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): every native class's `typeof` id, which a VM registers once
    // (lua_newclass). NULL until the first native class.
    LuaTable* nativeclassids;

    TValue weakregistry; // backing table for lua_weakref/lua_weakunref/lua_getweakref
    int weakregistryfree; // next free slot in weakregistry
    int weakregistrytop;  // highest slot lua_weakref ever handed out
    lua_EmbedderGc embeddergc; // embedder GC callback for keeping weak references alive

    TString* lightuserdataname[LUA_LUTAG_LIMIT]; // names for tagged lightuserdata

    // per-tag direct field dispatch tables; NULL until first field is registered for that tag
    struct LuaTable* udatadirectfields[UTAG_INTERNAL_LIMIT];

    GCStats gcstats;
    uint32_t lastprotoid;
    bool hasinlinedcode; // set once a proto has inlined calls: a breakpoint then also goes in the inlined copies

    // Luwu Classes (rfcs/classes): above 0 while a standard library opens, so the C functions it makes are builtins
    int openingbuiltins;

#ifdef LUAI_GCMETRICS
    GCMetrics gcmetrics;
#endif
} global_State;
// clang-format on

/*
** `per thread' state
*/
// clang-format off
struct lua_State
{
    CommonHeader;
    uint8_t status;

    uint8_t activememcat; // memory category that is used for new GC object allocations

    bool isactive;   // thread is currently executing, stack may be mutated without barriers
    bool singlestep; // call debugstep hook after each instruction

    StkId top;                                        // first free slot in the stack
    StkId base;                                       // base of current function
    global_State* global;
    CallInfo* ci;                                     // call info for current function
    StkId stack_last;                                 // last free slot in the stack
    StkId stack;                                      // stack base

    CallInfo* end_ci;                          // points after end of ci array
    CallInfo* base_ci;                         // array of CallInfo's

    int stacksize;
    int size_ci;                               // size of array `base_ci'

    unsigned short nCcalls;     // number of nested C calls
    unsigned short baseCcalls;  // nested C calls when resuming coroutine

    int cachedslot;    // when table operations or INDEX/NEWINDEX is invoked from Luau, what is the expected slot for lookup?

    int sandboxboundary; // index of the highest CallInfo hidden from level walks (luaG_levelci); 0 hides only base_ci

    LuaTable* gt;           // table of globals
    UpVal* openupval;       // list of open upvalues in this stack
    GCObject* gclist;

    TString* namecall; // when invoked from Luau using NAMECALL, what method do we need to invoke?

    void* userdata;
    lua_ThreadStateChangeCb statechangecb; // when lua_resume finishes, this cb will be called if defined

    uint8_t deathtrace;  // Luwu try expressions: a LuwuDeathTrace
    uint8_t recordblame; // Luwu try expressions: the LuwuErrorBlame of the last error record that became a string in this thread

    // Luwu Classes (rfcs/classes): the thread whose lua_resume is running this coroutine, or NULL when it isn't running
    // or native code resumed it with no thread. Member access in a coroutine has the rights of its resumer (luaR_accessor).
    struct lua_State* resumer;

    LuaTable* finalizers; // optional table of the callbacks to run when this thread completes (see coroutine.finally)
};
// clang-format on

/*
** Union of all collectible objects
*/
union GCObject
{
    GCheader gch;
    struct TString ts;
    struct Udata u;
    struct Closure cl;
    struct LuaTable h;
    struct Proto p;
    struct UpVal uv;
    struct lua_State th; // thread
    struct LuauBuffer buf;
    struct Class lclass;
    struct Object lobject;
    struct HeapInteger integer;
    struct LuauVector vec;
};

// macros to convert a GCObject into a specific value
#define gco2ts(o) check_exp((o)->gch.tt == LUA_TSTRING, &((o)->ts))
#define gco2u(o) check_exp((o)->gch.tt == LUA_TUSERDATA, &((o)->u))
#define gco2cl(o) check_exp((o)->gch.tt == LUA_TFUNCTION, &((o)->cl))
#define gco2h(o) check_exp((o)->gch.tt == LUA_TTABLE, &((o)->h))
#define gco2p(o) check_exp((o)->gch.tt == LUA_TPROTO, &((o)->p))
#define gco2uv(o) check_exp((o)->gch.tt == LUA_TUPVAL, &((o)->uv))
#define gco2th(o) check_exp((o)->gch.tt == LUA_TTHREAD, &((o)->th))
#define gco2buf(o) check_exp((o)->gch.tt == LUA_TBUFFER, &((o)->buf))
#define gco2class(o) check_exp((o)->gch.tt == LUA_TCLASS, &((o)->lclass))
#define gco2object(o) check_exp((o)->gch.tt == LUA_TOBJECT, &((o)->lobject))
#define gco2integer(o) check_exp((o)->gch.tt == LUA_THEAPINTEGER, &((o)->integer))
#define gco2vec(o) check_exp((o)->gch.tt == LUA_TVECTOR, &((o)->vec))

// macro to convert any Lua object into a GCObject
#define obj2gco(v) check_exp(iscollectable(v), cast_to(GCObject*, (v) + 0))

LUAI_FUNC lua_State* luaE_newthread(lua_State* L);

// Luwu Classes (rfcs/classes): the first statement of every standard library's luaopen_ function, so the C functions
// it makes are builtins (Closure::isbuiltin)
struct LuaOpeningBuiltins
{
    global_State* g;

    explicit LuaOpeningBuiltins(lua_State* L)
        : g(L->global)
    {
        g->openingbuiltins++;
    }

    ~LuaOpeningBuiltins()
    {
        g->openingbuiltins--;
    }
};
LUAI_FUNC void luaE_freethread(lua_State* L, lua_State* L1, struct lua_Page* page);
