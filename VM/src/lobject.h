// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
// This code is based on Lua 5.x implementation licensed under MIT License; see lua_LICENSE.txt for details
#pragma once

#include "lua.h"
#include "lcommon.h"

/*
** Union of all collectible objects
*/
typedef union GCObject GCObject;

/*
** Common Header for all collectible objects (in macro form, to be included in other objects)
*/
// clang-format off
#define CommonHeader \
     uint8_t tt; uint8_t marked; uint8_t memcat
// clang-format on

/*
** Common header in struct form
*/
typedef struct GCheader
{
    CommonHeader;
} GCheader;

/*
** Union of all Lua values
*/
typedef union
{
    GCObject* gc;
    void* p;
    double n;
    int b;
    int64_t l;
    float v[2]; // v[0], v[1] live here; v[2] lives in TValue::extra
} Value;

/*
** Tagged Values
*/

typedef struct lua_TValue
{
    Value value;
    int extra[LUA_EXTRA_SIZE];
    int tt;
} TValue;

#if LUA_VECTOR_SIZE == 4
#define condvector4(vec4expr, vec3expr) vec4expr
#else
#define condvector4(vec4expr, vec3expr) vec3expr
#endif

#if LUA_VECTOR_DOUBLE == 1
#define condvectordouble(vecdoubleexpr, vecfloatexpr) vecdoubleexpr
#else
#define condvectordouble(vecdoubleexpr, vecfloatexpr) vecfloatexpr
#endif

// Macros to test type
#define ttisnil(o) (ttype(o) == LUA_TNIL)
#define ttissymnone(o) (ttype(o) == LUA_TSYMNONE)
#define ttisnumber(o) (ttype(o) == LUA_TNUMBER)
#define ttisinteger(o) (ttype(o) == LUA_TINTEGER || ttype(o) == LUA_THEAPINTEGER)
#define ttisstring(o) (ttype(o) == LUA_TSTRING)
#define ttistable(o) (ttype(o) == LUA_TTABLE)
#define ttisfunction(o) (ttype(o) == LUA_TFUNCTION)
#define ttisboolean(o) (ttype(o) == LUA_TBOOLEAN)
#define ttisuserdata(o) (ttype(o) == LUA_TUSERDATA)
#define ttisthread(o) (ttype(o) == LUA_TTHREAD)
#define ttisbuffer(o) (ttype(o) == LUA_TBUFFER)
#define ttislightuserdata(o) (ttype(o) == LUA_TLIGHTUSERDATA)
#define ttisvector(o) (ttype(o) == LUA_TVECTOR)
#define ttisupval(o) (ttype(o) == LUA_TUPVAL)
#define ttisclass(o) (ttype(o) == LUA_TCLASS)
#define ttisobject(o) (ttype(o) == LUA_TOBJECT)

// Luwu Tags (rfcs/tags.md): a tag's `extra[0]`, from the lowest bit:
// - bits 0-4: the payload's type tag, or one of the LUAY_PAYLOAD_* codes
// - bits 5-8: the payload's integer mode, when the payload is an integer
// - bits 9-31: the declaration's id, an index into LuwuTagRegistry::infos
//
// A payload that needs `extra` itself (a float vector, a light userdata, another tag) is boxed: the tag is a
// LUA_TGCTAG pointing at a one-slot table that holds the payload. Whether a payload is boxed depends only on its
// tag, so a tag value has one representation and equality never has to compare a boxed form with an unboxed one.
//
// `Some` of `tag Some(value: T)` is a tag too: the declaration's constructor. Calling it makes a tag that holds a value.

#define LUAY_PAYLOAD_ABSENT 31      // `Continue` of `tag Continue`
#define LUAY_PAYLOAD_CONSTRUCTOR 30 // `Some` of `tag Some(value: T)`
#define LUAY_PAYLOAD_BOXED 29

#define LUAY_TAG_BITS 5
#define LUAY_MODE_BITS 4
#define LUAY_ID_SHIFT (LUAY_TAG_BITS + LUAY_MODE_BITS)
// Set in the id of a plain tag: a tag singleton that has no field and no traits and is declared outside every body. The other
// bits are an index into LuwuTagRegistry::plain. Without this bit, the id is an index into LuwuTagRegistry::full.
#define LUAY_PLAIN_ID (1 << (32 - LUAY_ID_SHIFT - 1))

static_assert(LUA_T_COUNT < LUAY_PAYLOAD_BOXED, "payload type tags must fit below the reserved codes");
static_assert(IntegerMode_U64 < (1 << LUAY_MODE_BITS), "integer modes must fit in a tag's mode bits");

#define ttistag(o) (ttype(o) == LUA_TTAG || ttype(o) == LUA_TGCTAG)

#define tagid(o) check_exp(ttistag(o), int(unsigned((o)->extra[0]) >> LUAY_ID_SHIFT))
#define tagpayloadtt(o) check_exp(ttistag(o), int(unsigned((o)->extra[0]) & ((1 << LUAY_TAG_BITS) - 1)))
#define taghaspayload(o) (tagpayloadtt(o) < LUAY_PAYLOAD_CONSTRUCTOR)
#define ttistagconstructor(o) (ttype(o) == LUA_TTAG && tagpayloadtt(o) == LUAY_PAYLOAD_CONSTRUCTOR)

// Macros to access values
#define ttype(o) ((o)->tt)
#define gcvalue(o) check_exp(iscollectable(o), (o)->value.gc)
#define pvalue(o) check_exp(ttislightuserdata(o), (o)->value.p)
#define nvalue(o) check_exp(ttisnumber(o), (o)->value.n)
#define lvalue(o) check_exp(ttisinteger(o), (o)->value.l)
#define vvalue(o) check_exp(ttisvector(o), condvectordouble((o)->value.gc->vec.v, (o)->value.v))
#define tsvalue(o) check_exp(ttisstring(o), &(o)->value.gc->ts)
#define uvalue(o) check_exp(ttisuserdata(o), &(o)->value.gc->u)
#define clvalue(o) check_exp(ttisfunction(o), &(o)->value.gc->cl)
#define hvalue(o) check_exp(ttistable(o), &(o)->value.gc->h)
#define bvalue(o) check_exp(ttisboolean(o), (o)->value.b)
#define thvalue(o) check_exp(ttisthread(o), &(o)->value.gc->th)
#define bufvalue(o) check_exp(ttisbuffer(o), &(o)->value.gc->buf)
#define upvalue(o) check_exp(ttisupval(o), &(o)->value.gc->uv)
#define classvalue(o) check_exp(ttisclass(o), &(o)->value.gc->lclass)
#define objectvalue(o) check_exp(ttisobject(o), &(o)->value.gc->lobject)

#define l_isfalse(o) (ttisnil(o) || (ttisboolean(o) && bvalue(o) == 0) || ttissymnone(o))

#define lightuserdatatag(o) check_exp(ttislightuserdata(o), (o)->extra[0])

// Internal tags used by the VM
#define LU_TAG_ITERATOR LUA_UTAG_LIMIT

// The header tag of the GC object a collectable value or key points at. Only a LUA_TGCTAG value's differs from its TValue tag.
template<typename T>
inline int gcheadertag(const T* o)
{
    if (ttype(o) != LUA_TGCTAG)
        return ttype(o);

    int tag = int(unsigned(o->extra[0]) & ((1 << LUAY_TAG_BITS) - 1));
    return tag == LUAY_PAYLOAD_BOXED ? int(LUA_TTABLE) : tag;
}

/*
** for internal debug only
*/
#define checkconsistency(obj) LUAU_ASSERT(!iscollectable(obj) || (gcheadertag(obj) == (obj)->value.gc->gch.tt))

#define checkliveness(g, obj) LUAU_ASSERT(!iscollectable(obj) || ((gcheadertag(obj) == (obj)->value.gc->gch.tt) && !isdead(g, (obj)->value.gc)))

// Macros to set values
#define setnilvalue(obj) ((obj)->tt = LUA_TNIL)
#define setsymnonevalue(obj) ((obj)->tt = LUA_TSYMNONE)

#define setnvalue(obj, x) \
    { \
        TValue* i_o = (obj); \
        i_o->value.n = (x); \
        i_o->tt = LUA_TNUMBER; \
    }

#define setlvalue(obj, x) \
    { \
        TValue* i_o = (obj); \
        i_o->value.l = (x); \
        i_o->tt = LUA_TINTEGER; \
        i_o->extra[0] = 0; \
    }

#if LUA_VECTOR_DOUBLE == 1
#define setvvalue(L, obj, x, y, z, w) \
    { \
        TValue* i_o = (obj); \
        LuauVector* i_vec = luaVec_newvector((L), double(x), double(y), double(z), condvector4(double(w), 0)); \
        i_o->value.gc = cast_to(GCObject*, i_vec); \
        i_o->tt = LUA_TVECTOR; \
        checkliveness((L)->global, i_o); \
    }
#else
#define setvvalue(L, obj, x, y, z, w) \
    { \
        TValue* i_o = (obj); \
        float* i_v = i_o->value.v; \
        i_v[0] = float(x); \
        i_v[1] = float(y); \
        i_v[2] = float(z); \
        condvector4(i_v[3] = float(w), (void)(w)); \
        i_o->tt = LUA_TVECTOR; \
    }
#endif

#define setpvalue(obj, x, tag) \
    { \
        TValue* i_o = (obj); \
        i_o->value.p = (x); \
        i_o->extra[0] = (tag); \
        i_o->tt = LUA_TLIGHTUSERDATA; \
    }

#define setbvalue(obj, x) \
    { \
        TValue* i_o = (obj); \
        i_o->value.b = (x); \
        i_o->tt = LUA_TBOOLEAN; \
    }

#define setsvalue(L, obj, x) \
    { \
        TValue* i_o = (obj); \
        i_o->value.gc = cast_to(GCObject*, (x)); \
        i_o->tt = LUA_TSTRING; \
        checkliveness(L->global, i_o); \
    }

#define setuvalue(L, obj, x) \
    { \
        TValue* i_o = (obj); \
        i_o->value.gc = cast_to(GCObject*, (x)); \
        i_o->tt = LUA_TUSERDATA; \
        checkliveness(L->global, i_o); \
    }

#define setthvalue(L, obj, x) \
    { \
        TValue* i_o = (obj); \
        i_o->value.gc = cast_to(GCObject*, (x)); \
        i_o->tt = LUA_TTHREAD; \
        checkliveness(L->global, i_o); \
    }

#define setbufvalue(L, obj, x) \
    { \
        TValue* i_o = (obj); \
        i_o->value.gc = cast_to(GCObject*, (x)); \
        i_o->tt = LUA_TBUFFER; \
        checkliveness(L->global, i_o); \
    }

#define setclvalue(L, obj, x) \
    { \
        TValue* i_o = (obj); \
        i_o->value.gc = cast_to(GCObject*, (x)); \
        i_o->tt = LUA_TFUNCTION; \
        checkliveness(L->global, i_o); \
    }

#define sethvalue(L, obj, x) \
    { \
        TValue* i_o = (obj); \
        i_o->value.gc = cast_to(GCObject*, (x)); \
        i_o->tt = LUA_TTABLE; \
        checkliveness(L->global, i_o); \
    }

#define setptvalue(L, obj, x) \
    { \
        TValue* i_o = (obj); \
        i_o->value.gc = cast_to(GCObject*, (x)); \
        i_o->tt = LUA_TPROTO; \
        checkliveness(L->global, i_o); \
    }

#define setupvalue(L, obj, x) \
    { \
        TValue* i_o = (obj); \
        i_o->value.gc = cast_to(GCObject*, (x)); \
        i_o->tt = LUA_TUPVAL; \
        checkliveness(L->global, i_o); \
    }

#define setobj(L, obj1, obj2) \
    { \
        const TValue* o2 = (obj2); \
        TValue* o1 = (obj1); \
        *o1 = *o2; \
        checkliveness(L->global, o1); \
    }

#define setclassvalue(L, obj, x) \
    { \
        TValue* i_o = (obj); \
        i_o->value.gc = cast_to(GCObject*, (x)); \
        i_o->tt = LUA_TCLASS; \
        checkliveness(L->global, i_o); \
    }


#define setobjectvalue(L, obj, x) \
    { \
        TValue* i_o = (obj); \
        i_o->value.gc = cast_to(GCObject*, (x)); \
        i_o->tt = LUA_TOBJECT; \
        checkliveness(L->global, i_o); \
    }

/*
** different types of sets, according to destination
*/

// to stack
#define setobj2s setobj
// from table to same table (no barrier)
#define setobjt2t setobj
// to table (needs barrier)
#define setobj2t setobj
// to new object (no barrier)
#define setobj2n setobj
// to object or static member (needs barrier)
#define setobj2class setobj

#define setttype(obj, tt) (ttype(obj) = (tt))

#define iscollectable(o) (ttype(o) >= LUA_TSTRING)

// wrapper for returning userdata properties directly
struct DirectFieldResult
{
    lua_State* L;
    TValue* slot;
};

typedef TValue* StkId; // index to stack elements

/*
** String headers for string table
*/
// Luwu Unicode text handling: what a string's bytes are, worked out the first time a Unicode function reads it.
#define LUAU_TEXT_UNKNOWN 0
#define LUAU_TEXT_ASCII 1
// valid UTF-8 with at least one non-ASCII codepoint
#define LUAU_TEXT_UTF8 2
#define LUAU_TEXT_INVALID 3

// Luwu Text: whether a string has a carriage return (TString::carriagereturn), worked out the first time Text reads it
#define LUAU_CR_UNKNOWN 0
#define LUAU_CR_NONE 1
#define LUAU_CR_SOME 2

typedef struct TString
{
    CommonHeader;
    // Luwu Unicode text handling: one of LUAU_TEXT_*, in what was padding. Strings are immutable, so it never goes
    // stale.
    uint8_t textstate;

    int16_t atom;
    uint8_t is_external;

    // Luwu Text: one of LUAU_CR_*, in what was padding
    uint8_t carriagereturn;

    TString* next; // next string in the hash table bucket

    unsigned int hash;
    unsigned int len;

    union
    {
        char data[1]; // string data is allocated right after the header
        struct
        {
            char* dataptr; // points to external memory
            lua_StringFree free_cb;
            void* userdata;
        } ext;
    };
} TString;

#define getstr(ts) ((ts)->is_external ? (ts)->ext.dataptr : (ts)->data)
#define tsisinline(ts) (!((ts)->is_external))
#define getexternalmeta(ts) (&(ts)->ext)

#define svalue(o) getstr(tsvalue(o))

typedef struct Udata
{
    CommonHeader;

    uint8_t tag;

    int len;

    struct LuaTable* metatable;

    // userdata is allocated right after the header
    // while the alignment is only 8 here, for sizes starting at 16 bytes, 16 byte alignment is provided
    alignas(8) char data[1];
} Udata;

typedef struct LuauBuffer
{
    CommonHeader;
    // mode 0: standard internal buffer, memory in inline_data
    // mode 1: external buffer, immutable (cannot be written from Lua)
    // mode 2: external buffer, mutable (can be written from Lua)
    uint8_t mode;

    unsigned int len;
    char* data;
    void* userdata;
    lua_BufferFree free_cb;

    alignas(8) char inline_data[1];
} Buffer;

// Luwu Integers (rfcs/integers.md): a dynamically-sized integer that doesn't fit in 64 bits, as a sign and the 64-bit
// digits of its absolute value, lowest first, without zero digits at the top. A limit (`integer.dynamic.min` or `max`)
// has no digits: it's below or above every other `int` by its sign.
typedef struct HeapInteger
{
    CommonHeader;
    bool isNegative;
    bool isLimit;
    uint32_t size;
    uint32_t capacity;
    uint64_t* digits;
} HeapInteger;

// Luwu Integers (rfcs/integers.md): an inline integer, `value` already in the range of `mode`
inline void setintegersmi(TValue* obj, int64_t value, IntegerMode mode)
{
    obj->value.l = value;
    obj->tt = LUA_TINTEGER;
    obj->extra[0] = mode;
}

inline void setintegerheap(TValue* obj, HeapInteger* heap, IntegerMode mode)
{
    obj->value.gc = (GCObject*)heap;
    obj->tt = LUA_THEAPINTEGER;
    obj->extra[0] = mode;
}

typedef struct LuauVector
{
    CommonHeader;
    // 1 byte padding

    LUA_VECTOR_TYPE v[LUA_VECTOR_SIZE];
} LuauVector;

enum FeedbackVectorSlotKind
{
    CALL_TARGET
};

struct FeedbackVectorSlot
{
    FeedbackVectorSlotKind kind;

    union
    {
        struct
        {
            uint32_t pc;
            uint32_t proto;
            uint32_t hits;
        } call_target;
    };
};

// Luwu try expressions: when the function raises an error while it runs [startpc, endpc), the VM resumes it at handlerpc.
// Register target holds the error. The register after it holds the `Err` if flags has LBC_TRYRANGE_NEEDSERR, and nil
// otherwise (see LOP_WRAPRESULT).
struct LuauTryRange
{
    uint32_t startpc;
    uint32_t endpc;
    uint32_t handlerpc;
    uint8_t target;
    uint8_t flags; // LuauTryRangeFlags
};

/*
** Function Prototypes
*/
// Luwu shadow frames: a function whose body was put in place of a call
typedef struct InlineSite
{
    struct Proto* p; // the inlined function
    int callline;    // line of the call
    int parent;      // the site that function was itself inlined at, or -1
} InlineSite;

// The instructions from startpc up to the next range came from one function
typedef struct InlineRange
{
    int startpc;
    int site; // -1 when they weren't inlined
    // Runtime inlining copied them from consecutive instructions that start at originpc. Those are in the original code of the
    // function inlined at originsite, or of this function for -1. The compiler puts the code it inlines in the caller's code.
    int originsite;
    int originpc;
} InlineRange;

// clang-format off
// Luwu table presizing: the arrayhint of a site whose tables get their size from a list, like `{ ... }`
#define kTableSiteNeverPresized (-1)

// Luwu table presizing: what one NEWTABLE instruction learned about the tables it makes
typedef struct TableSite
{
    uint32_t pc;           // the NEWTABLE instruction's index in its proto's code
    int arrayhint;         // the array size the next table here starts with, or kTableSiteNeverPresized
    struct LuaTable* last; // the last table made here, weak: the GC clears it when that table dies (cleartablesites)
} TableSite;

typedef struct Proto
{
    CommonHeader;

    uint8_t nups; // number of upvalues
    uint8_t numparams;
    uint8_t is_vararg;
    uint8_t maxstacksize;
    uint8_t flags;

    TValue* k;              // constants used by the function
    Instruction* code;      // function bytecode
    struct Proto** p;       // functions defined inside the function
    const Instruction* codeentry;

    void* execdata;
    uintptr_t exectarget;

    uint8_t* lineinfo;      // for each instruction, line number as a delta from baseline
    int* abslineinfo;       // baseline line info, one entry for each 1<<linegaplog2 instructions; allocated after lineinfo
    struct LocVar* locvars; // information about local variables
    TString** upvalues;     // upvalue names
    TString* source;

    TString* debugname;
    uint8_t* debuginsn; // a copy of code[] array with just opcodes

    uint8_t* typeinfo;

    void* userdata;

    // Luwu Classes (rfcs/classes): the class this proto belongs to, or NULL. A proto belongs to a
    // class if it is one of the class's own methods (including `__init` and `__defaults`), or if it is
    // lexically nested anywhere inside one.
    //
    // It is set on the whole tree of nested protos when the method closure is registered
    // (luaR_addclassmember, luaR_stampownerclass). It is GC-marked in traverseproto.
    //
    // The interpreter (luaR_closureownsprivateaccess) and native codegen both use it to authorize
    // private and const member access without scanning the class's static members. Method protos and
    // the protos nested in them are unique per class, so `object->lclass ==
    // currentClosure->l.p->ownerclass` is exactly the "closure owns private access" test. A const write
    // additionally requires the closure to be the class's `__init`.
    struct Class* ownerclass;

    // Luwu Traits (rfcs/classes/traits.md): the trait function's proto that this proto is a class's copy of, or NULL for
    // any other proto. Copies of one trait function count as one metamethod when two values are compared
    // (samemetamethod in lvmutils.cpp). It is GC-marked in traverseproto.
    struct Proto* traitorigin;

    // Luwu Traits (rfcs/classes/traits.md): the trait this function was written in, or NULL. A class's copy of a trait's function has
    // the class in `ownerclass` and the trait here. It may use the trait's private members on any value implementing the trait.
    // Functions nested in a trait's function have it too. It is GC-marked in traverseproto.
    struct Class* trait;

    GCObject* gclist;

    int sizecode;
    int sizep;
    int sizelocvars;
    int sizeupvalues;
    int sizek;
    int sizelineinfo;
    int linegaplog2;
    int linedefined;
    int bytecodeid;
    int sizetypeinfo;

    // Luwu table presizing: one TableSite per NEWTABLE that makes an empty table, in code order. Made when the proto is loaded.
    int sizetablesites;
    uint8_t tablesiteslisted; // whether this proto is on global_State::sitedprotos this GC cycle
    TableSite* tablesites;
    struct Proto* nextsited; // next proto on global_State::sitedprotos

    FeedbackVectorSlot* feedbackvec;
    uint32_t feedbackvecsize;
    uint32_t funid;
    Proto* optimized;
    Proto* deoptimized;
    uint64_t cost;

    // Luwu try expressions: the protected ranges, innermost first where they nest; NULL when there are none
    LuauTryRange* tryranges;
    int sizetryranges;

    InlineSite* inlinesites;
    InlineRange* inlineranges; // sorted by startpc
    int sizeinlinesites;
    int sizeinlineranges;
} Proto;
// clang-format on

typedef struct LocVar
{
    TString* varname;
    int startpc; // first point where variable is active
    int endpc;   // first point where variable is dead
    uint8_t reg; // register slot, relative to base, where variable is stored
} LocVar;

/*
** Upvalues
*/

typedef struct UpVal
{
    CommonHeader;
    uint8_t markedopen; // set if reachable from an alive thread (only valid during atomic)

    // 4 byte padding (x64)

    TValue* v; // points to stack or to its own value
    union
    {
        TValue value; // the value (when closed)
        struct
        {
            // global double linked list (when open)
            struct UpVal* prev;
            struct UpVal* next;

            // thread linked list (when open)
            struct UpVal* threadnext;
        } open;
    } u;
} UpVal;

#define upisopen(up) ((up)->v != &(up)->u.value)

/*
** Closures
*/

typedef struct Closure
{
    CommonHeader;

    uint8_t isC;
    // Luwu Classes (rfcs/classes): a native class's `__init` that only the VM may call (see luaR_isvminternalfunction)
    uint8_t isnativeinit;
    uint8_t nupvalues;
    uint8_t stacksize;
    uint8_t preload;
    // Luwu Classes (rfcs/classes): a C function the VM or a standard library made, which has no member access rights of
    // its own (see luaR_accessor)
    uint8_t isbuiltin;

    GCObject* gclist;
    struct LuaTable* env;

    union
    {
        struct
        {
            lua_CFunction f;
            lua_Continuation cont;
            const char* debugname;
            TValue upvals[1];
        } c;

        struct
        {
            lua_CFunction f;
            lua_Continuation cont;
            const char* debugname;
            void (*dtor)(struct lua_State* L, void* data, size_t sz);
            size_t size;
            // Luwu: the function lua_pushdatacfunctionk was given, which `f` (luaF_calldatacfunction) calls; NULL for other
            // fat closures
            int (*df)(struct lua_State* L, void* data, int nargs);
            alignas(8) char data[1];
        } fatc;

        struct
        {
            struct Proto* p;
            TValue uprefs[1];
        } l;
    };
} Closure;

#define iscfunction(o) (ttype(o) == LUA_TFUNCTION && clvalue(o)->isC)
#define isLfunction(o) (ttype(o) == LUA_TFUNCTION && !clvalue(o)->isC)

/*
** Tables
*/

typedef struct TKey
{
    ::Value value;
    int extra[LUA_EXTRA_SIZE];
    unsigned tt : 5;
    int next : 27; // for chaining
} TKey;

typedef struct LuaNode
{
    TValue val;
    TKey key;
} LuaNode;

// copy a value into a key
#define setnodekey(L, node, obj) \
    { \
        LuaNode* n_ = (node); \
        const TValue* i_o = (obj); \
        n_->key.value = i_o->value; \
        memcpy(n_->key.extra, i_o->extra, sizeof(n_->key.extra)); \
        n_->key.tt = i_o->tt; \
        checkliveness(L->global, i_o); \
    }

// copy a value from a key
#define getnodekey(L, obj, node) \
    { \
        TValue* i_o = (obj); \
        const LuaNode* n_ = (node); \
        i_o->value = n_->key.value; \
        memcpy(i_o->extra, n_->key.extra, sizeof(i_o->extra)); \
        i_o->tt = n_->key.tt; \
        checkliveness(L->global, i_o); \
    }

// clang-format off
typedef struct LuaTable
{
    CommonHeader;

    uint8_t tmcache;    // 1<<p means tagmethod(p) is not present
    uint8_t readonly;   // sandboxing feature to prohibit writes to table
    uint8_t safeenv;    // environment doesn't share globals with other scripts
    uint8_t lsizenode;  // log2 of size of `node' array
    uint8_t nodemask8;  // (1<<lsizenode)-1, truncated to 8 bits

    int sizearray; // size of `array' array
    union
    {
        int lastfree;  // any free position is before this position
        int aboundary; // negated 'boundary' of `array' array; iff aboundary < 0
    };

    struct LuaTable* metatable;
    TValue* array;  // array part
    LuaNode* node;
    GCObject* gclist;
} LuaTable;
// clang-format on

// Luwu collections: a frameless version of a builtin class's method, which the interpreter runs at the NAMECALL
// instead of calling the C method. It reads `self` and the `nargs` arguments at `args`, writes its results from `res`
// and returns how many, or returns -1 to leave the call to the C method. It never allocates, raises or calls Lua, so
// every error still comes from the C method.
typedef int (*luaR_FastMethod)(lua_State* L, struct Object* self, StkId res, StkId args, int nargs);

// Luwu collections: builds the entries of a container whose class builds them on first use (Class::fill). It runs
// with the container's storage kind still LUAR_STORAGE_NONE and gives it its storage (luaR_dequeinit).
typedef void (*luaR_ContainerFill)(lua_State* L, struct Object* container);

// Luwu Classes (rfcs/classes): the class statement a class comes from
typedef struct ClassOrigin
{
    // The class constant the class was copied from, when its statement can run more than once (luaR_newclassfor).
    // Proto::ownerclass of its functions is that constant because every run has the same protos.
    struct Class* declaration;
    TString* source; // NULL for a class made in C
    int line;
    bool isinloop; // LBC_CLASSSHAPE_INLOOP
    bool istagbody; // LBC_CLASSSHAPE_TAGBODY
} ClassOrigin;

// No member has this offset
#define LUAR_NOMEMBER UINT32_MAX

// What a class knows about one of its members, apart from the value. A cached member access reads the name and the flags.
typedef struct Member
{
    // No read by name finds a member whose name is NULL: an `__init` (luaR_sealclassshape), or the class's value of a
    // trait's per-object scoped field
    TString* name;
    // LBC_CLASSMEMBER_* bits (see Luau/Bytecode.h)
    uint32_t flags;
    // Luwu Traits (rfcs/classes/traits.md): one more than the offset of a member with the same name that objects don't
    // read, or 0. A static member may share its name with a member only objects read: `offsetsbyname` has the objects'
    // member, and reads through the class value continue to this one (luaR_classvalueoffset).
    uint16_t nextnamesake;
    // Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): the member's position,
    // from 1, or 0 for none. The member's placement says which values read it.
    // Objects read the positions of their fields and of members with LBC_CLASSMEMBER_OBJECTS. A class or trait value reads
    // the positions of the members it can read.
    // luaR_buildpositions makes `objectpositions` and `valuepositions` from it.
    uint8_t position;
    // Luwu Traits (rfcs/classes/traits.md): who may provide a trait's expected member, a LuauClassExpectTarget, or 0 when
    // anyone may
    uint8_t expectedfrom;
} Member;

// The name and flags of each metamethod a class value uses. The functions are in the class's `classmetatable`. A
// metamethod of objects can have the same name: that one is in the class's `members`. Read when something must know a
// metamethod's flags (luaR_hidesvaluemetamethod). Calling a metamethod reads only `classmetatable`.
struct ValueMetamethods
{
    // Owned by the class. NULL when `count` is 0.
    Member* records;
    uint32_t count;
};

// How far a class is in its class statement. Native code compares against zero to find a class it can't construct.
enum class ClassStage : uint8_t
{
    // Luwu Traits (rfcs/classes/traits.md): the class has an `implements` list that luaR_implementtraits hasn't finished.
    // Implementing adds fields to the class. An object made earlier would be too small. Code can reach the class
    // this early because its statement runs user code first, like an `__index` in an `implements` expression. A class
    // whose implementing failed stays in this stage and never makes an object.
    AwaitingTraits = 0,
    // The layout is final: the class can be constructed
    Ready,
    // Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): the class has constructed an object, even one collected
    // since. Set by luaR_newobjectuninit. lua_implementtraits and lua_setqualified refuse the class from then on because an
    // allocated object has no room for the fields a trait adds.
    Constructed,
};

// Who built a class
enum class MadeBy : uint8_t
{
    // a class or trait statement
    User,
    // the VM, in C++ (luaR_newbuiltinclass, luaR_newbuiltintrait): bundles, collections, and the other builtin classes. C code can't
    // reach the fields of their objects by slot because the VM chooses the layout.
    Builtin,
    // the host, through lua_newclass or lua_newtrait
    Host,
};

/**
 * Luwu Traits (rfcs/classes/traits.md): one entry per trait that a class implements. The
 * VM scans a class's array to test whether it implements a trait (luaR_implements), and every construction with trait
 * fields to compute reads it (LOP_INITTRAITS).
 */
typedef struct ImplementedTrait
{
    struct Trait* trait;
    // The class's copy of the trait's `__traitinit`. It computes the trait's fields for a new object. Nil when every
    // field of the trait is a constant.
    TValue initializer;
    // The arguments `initializer` takes, as an offset into the arguments of the whole `implements` list and a count. The
    // count is 0 for a trait the class didn't list.
    uint32_t firstarg;
    uint32_t argcount;
    // The index in the class's `traits` of the trait whose initializer and `__implemented` hook run in this entry's place.
    // The traits a trait needs run before it: the value left in a field is the overriding trait's.
    uint32_t initorder;
    // The trait's `__implemented` hook is still to run (luaR_runimplementedhooks)
    bool hookpending;
} ImplementedTrait;

typedef struct Class
{
    CommonHeader;

    GCObject* gclist;

    TString* name;

    // The values of the members from offset `fieldcount` on: functions, and fields on the class value.
    TValue* slots;

    // The offset of each member, by name. Read by every member access that misses the slot cached in the instruction, and by the
    // C API: a hot table.
    LuaTable* offsetsbyname;

    // The class's members by offset: its fields, then the static members in `slots`. Owned by the class.
    Member* members;

    // The metatable of the class value: `__call` and the metamethods declared for the class value itself. Read by every
    // operator on the class value and by a call on a class without a `constructor`.
    LuaTable* classmetatable;

    // Empty when the class value has no metamethod besides `__call`
    ValueMetamethods valuemetamethods;

    // The metatable of the class's objects. Read by every operator on an object. NULL until luaR_addclassmember adds the
    // first metamethod.
    LuaTable* objectmetatable;

    // The function calling the class runs: the compiler builds it from the class declaration, and a call on the class
    // value runs it in place of the `__call` metamethod (luaV_tryfuncTM). NULL for a class built from C and for a
    // trait, which construct through `__call`.
    Closure* constructor;

    // Number of instance members that we expect instances of this class object
    // to have.
    uint32_t fieldcount;

    // Total number of members that we expect this class object to have between
    // instance and static members.
    //
    // We store this number as an optimization. It's pretty rare that we need
    // to reference the specific number of static members, but it's very common
    // to reference the total number of members (for validating hot paths in
    // the interpreter) and the number of instance members (branching on
    // instance or static members, creating objects).
    uint32_t membercount;

    // Luwu Traits (rfcs/classes/traits.md): the members an object of this class can read, from offset 0 up to this one.
    // The static slots past it hold the members only the class value can read (Placement::isValueOnly). An object's slot
    // check against this count leaves them out at no extra cost.
    uint32_t objectmembercount;

    // The member offset of the `__init` that the class's constructor calls (index `slots` with it minus `fieldcount`).
    // LUAR_NOMEMBER when the class declares none: it's constructed from a table of its fields.
    uint32_t initoffset;

    // True if any member has LBC_CLASSMEMBER_PRIVATE set, or the class has a static member the class value
    // doesn't read (`inherit(objects)`). Lets a member access whose slot is already cached skip the access check entirely
    // for classes without one.
    bool hasprivatemembers;

    // True if any member has LBC_CLASSMEMBER_CONST set. Same idea as
    // `hasprivatemembers`, but for skipping the const-write check on SETTABLEKS.
    bool hasconstmembers;

    // The member offset of `__defaults`, the function the compiler adds to a class without an `__init` when a field's
    // default has to be computed. It returns the default of every field in declaration order. LUAR_NOMEMBER without one.
    uint32_t poddefaultsoffset;

    // Luwu Traits (rfcs/classes/traits.md): the member offset of `__implements(self)`, the function the compiler adds to a
    // class without an `__init` whose traits have fields. It evaluates the `implements` arguments and initializes the
    // trait fields (LOP_INITTRAITS) before the defaults of the class's fields. LUAR_NOMEMBER without one: a class with an `__init`
    // does this work at the top of `__init`.
    uint32_t podimplementsoffset;

    // Compile-time-constant field defaults: one TValue per instance member, in the same offset order
    // as `members`, nil for a member with no default. The POD constructor copies them
    // straight into a new instance without calling a `__defaults` closure. NULL when
    // the class has no defaults, or when any default is a non-constant expression (that one has to be
    // re-evaluated per construction, so the whole class falls back to `__defaults`). Owned by this
    // class object; freed in luaR_freeclass and marked in traverseclass.
    TValue* fielddefaults;

    // Luwu Traits (rfcs/classes/traits.md): this class value is a Trait (luaR_astrait). A trait is never constructed, and only its
    // functions can be read through it (the VM sets LBC_CLASSMEMBER_UNREADABLE on the others): implementing classes get copies.
    bool istrait;
    // Luwu Enums (rfcs/nested-declarations.md): the class or trait is a variant of the first entry of its `implements` or
    // `needs` list (LBC_CLASSSHAPE_VARIANT). luaR_collecttraits lets it implement or need that trait when it's an enum
    bool isvariant;

    ClassStage stage;

    // Luwu Traits (rfcs/classes/traits.md): every trait this class implements, listed or implied through `needs`, in the
    // order luaR_implementtraits attached them. NULL when there are none. Owned by this class; marked in traverseclass.
    ImplementedTrait* traits;
    uint32_t traitcount;

    // Luwu Traits (rfcs/classes/traits.md): the offsets of the overridden fields whose overriding value is a constant
    // default. The overridden trait's initializer writes the field by name after allocation copied the constant in, so
    // INITTRAITS copies these constants in again once the initializers have run. NULL when there are none. Owned by
    // this class.
    uint32_t* constantoverrides;
    uint32_t constantoverridecount;

    // Luwu Traits (rfcs/classes/traits.md): the class's copy of each trait default it overrides, by the trait's closure. NULL
    // when the class overrides none. `Trait.method(obj)` runs the trait's default and looks here on every call
    // (luaR_traitmethod); `obj:method()` never does. Marked in traverseclass.
    struct LuaTable* overriddendefaults;

    // Luwu Traits (rfcs/classes/traits.md): the copies of trait functions the compiler made for this class
    // (LBC_NEWCLASSMEMBER_TRAITCOPY), by the trait's closure. luaR_implementtraits uses them instead of copying those
    // functions, then drops the table: only the class statement reads it. Marked in traverseclass.
    struct LuaTable* compiledcopies;

    // Luwu collections: a builtin class's fast methods by member offset, with NULL for the members that have none. NULL
    // for every other class. Owned by this class.
    luaR_FastMethod* fastmethods;

    // Luwu Traits (rfcs/classes/traits.md): the class's versions of trait members, by trait. Each value is a table from a
    // member's name to the class's qualified implementation of it (`function Json.name`), or to the class's copy of a
    // scoped member's default (`scoped function name`). Qualified reads and writes (`obj:Trait.name`)
    // look here through luaR_getqualified and luaR_setqualified. Calls through the trait look here through
    // luaR_traitmethod. Until the class implements its traits, the table holds only qualified implementations that nothing has checked. NULL when there are none.
    // Marked in traverseclass.
    struct LuaTable* versionsbytrait;

    // Luwu class reflection (rfcs/classes): what `class.member` and `class.fields` give through the class, made the first
    // time: the class.Member of each member at its offset + 1, and the field lists under "public" and "all". NULL until
    // then. Marked in traverseclass.
    struct LuaTable* reflectioncache;

    // Luwu Destructuring (rfcs/destructuring.md): what a positional pattern `.(a, b)` reads from an object of this class.
    // `objectpositions[i]` is the offset of the member at position i: a primary constructor's parameters in order,
    // unless the class gives positions itself (rfcs/classes/positional-fields-pattern-matching-destructuring.md).
    // `objectpositioncount` is -1 for a class whose objects can't be destructured positionally (no primary constructor
    // and no positions), and `objectpositions` is NULL while it's 0 or less. A trait's positions are the ones it expects
    // of its classes, which may skip: a skipped one is UINT32_MAX. Owned by this class object; freed in luaR_freeclass.
    uint32_t* objectpositions;
    int objectpositioncount;

    // Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): what `Cls.1` and `.(a) = Cls`
    // read from the class or trait value, like `objectpositions` for objects: the offset of the member at each
    // position. -1 without any, and NULL while 0 or less.
    uint32_t* valuepositions;
    int valuepositioncount;

    // Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): the offset of the field
    // each primary constructor parameter fills, in parameter order, which a class's positions needn't follow.
    // `parametercount` is -1 for a class without a primary constructor, and `parameterfields` is NULL while it's 0
    // or less. Owned by this class object; freed in luaR_freeclass.
    uint32_t* parameterfields;
    int parametercount;

    // Luwu builtin classes: what `typeof` gives an object of this builtin class ("bundle", "vec", ...), or NULL for
    // "object". Marked in traverseclass.
    TString* typeofname;

    // Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): the number of bytes of native data each new object gets after its
    // members, zeroed, and the destructor each new object copies. 0 bytes for a class without native data.
    uint32_t nativedatasize;
    lua_Destructor nativedestructor;

    // Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): the namespace of a class an embedder built (lua_newclass), or NULL for
    // a builtin class and a class written in Luwu. Marked in traverseclass.
    TString* hostnamespace;

    MadeBy madeby;

    // Luwu opaque values: the class and its objects are opaque (luaR_isopaque). `class.fields` raises on them, and a
    // private member read from outside raises the error a missing member gives.
    bool isopaque;

    // Luwu collections: set for a class luaR_newdequeclass built, whose objects are VecDeques that can be built empty
    // with their entries left for later. Such a container's storage kind is LUAR_STORAGE_NONE until a method, a loop or
    // `#` first reads it, which calls this to build the entries. NULL for every other class.
    luaR_ContainerFill fill;

    // Luwu Nested Declarations (rfcs/nested-declarations.md): the class or trait this one is declared in, set when the
    // outer class gets it as a member (LBC_CLASSMEMBER_NESTED), for `class.parent`. NULL for a class declared at the top
    // level. Nesting gives no private access either way.
    struct Class* outerclass;
    // Luwu Nested Declarations (rfcs/nested-declarations.md): the member of `outerclass` that holds this class, for
    // `class.path`. It differs from the class's name when `as` renames it (`class InvalidArgument as Argument`). NULL
    // with `outerclass`.
    TString* nameinouter;

    ClassOrigin origin;
} Class;


/**
 * Luwu Traits (rfcs/classes/traits.md): what a trait has beyond the fields of a class. luaR_astrait gives the Trait of a
 * class value whose `istrait` is set. Every table is marked in traverseclass and NULL until it has an entry.
 */
struct Trait : Class
{
    // The offsets of the trait's scoped members (LBC_CLASSMEMBER_SCOPED), by name. They belong to implementing classes:
    // `offsetsbyname` doesn't have them, and an unscoped member may have the same name. Qualified reads and writes
    // (`obj:Trait.name`) look here on every run (luaR_qualifiedoffset).
    LuaTable* scopedoffsetsbyname;

    // The traits this one needs directly or through others, as keys. Each value is the position of the needed trait in the
    // list class.traits gives. Set when the trait is resolved. Testing whether a trait value implements a trait reads the
    // keys (luaR_valueimplements), and class.traits reads the positions.
    LuaTable* neededtraits;

    // The trait's copies of the `inherit(traits)` members of the traits it needs, by name. Each function is copied for
    // this trait, and any other value is the same value. Set when the trait is resolved, and read by every read of such a
    // member through the trait value (luaR_traitcopy).
    LuaTable* copiesfromneeded;

    // The trait that declared each member of `copiesfromneeded`, by name. On every read,
    // luaR_traitcopy checks the declaring trait's flags for who may read the member.
    LuaTable* copyowners;

    // Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): the traits a native trait needs, in order, from
    // lua_traitneeds. Read when the trait is resolved, in place of the `__needs` function a trait statement compiles its
    // `needs` list to. NULL for a trait that needs none.
    LuaTable* nativeneeds;

    // Luwu Enums (rfcs/nested-declarations.md): the trait is an enum (LBC_CLASSSHAPE_ENUM). Only its variants can
    // implement or need it.
    bool isenum;

    // How far luaR_resolvetraitcopies is with the trait: one of the LUAR_TRAITCOPIES_* constants
    uint8_t resolvestate;

    // Set when the trait is resolved: the trait or one it needs has a member that needs an object. That's a field of each
    // object, a function only objects read, or a method taking `self`. A class value that implements a trait without one
    // implements it as a value too (luaR_valueimplements). Always set for an enum.
    bool needsobject;

    // Set when the trait is resolved: the trait or one it needs has a member that a trait needing it doesn't get on its
    // value. That's any member but `inherit(traits)` and `own` ones, or a method taking `self`. A trait value that needs a
    // trait without one implements it as a value too (luaR_valueimplements). Always set for an enum.
    bool hasnontraitmembers;
};

// Luwu Classes (rfcs/classes): the header is 24 bytes on 64-bit platforms, where upstream's is 40. Upstream also
// stores a `members` pointer, which always points just past the header. Luwu computes it instead (luaR_members) and
// keeps `numberofmembers` in the padding after CommonHeader, which saves 16 bytes per object.
typedef struct Object
{
    CommonHeader;

    // Luwu collections: what the object's storage block holds (LuwuStorageKind), LUAR_STORAGE_BUNDLE for a bundle, or
    // LUAR_STORAGE_NONE. The object keeps it because a sweep can free the class first. It sits in the padding after
    // CommonHeader.
    uint8_t storagekind;

    // The number of members that this instance contains. We need this in order
    // to free ourselves if we got swept in the same GC cycle as our class
    // pointer.
    uint32_t numberofmembers;

    GCObject* gclist;

    // The class object that this value is an instance of.
    Class* lclass;

} Object;

// Luwu collections: the kinds of storage block a builtin container owns (Object::storagekind), and bundles. Each kind
// is a separate bit, so native code tests for either container with one instruction.
enum LuwuStorageKind
{
    LUAR_STORAGE_NONE = 0,
    // `Vec`: entries 1 to count in items[0] to items[count - 1]
    LUAR_STORAGE_VEC = 1,
    // `VecDeque`: a ring. The entry i places from the front is in items[(head + i) & (capacity - 1)].
    LUAR_STORAGE_RING = 2,
    // Luwu bundles: no storage block. The values are the object's members, and a LuauBundleKey follows them in the same
    // allocation (luaR_bundlekey).
    LUAR_STORAGE_BUNDLE = 4,
    // Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): no storage block. A LuauNativeData header follows the members in the
    // same allocation, and the embedder's bytes follow it (luaR_objectdata).
    LUAR_STORAGE_NATIVE = 8,
    // Luwu try expressions: no storage block. An `Err` whose saved frames aren't text yet (luaR_writeerrorigin). The mark is
    // on the object because opening the result library again replaces the `Err` class.
    LUAR_STORAGE_SAVEDFRAMES = 16,
    // Luwu Text: a block of UTF-8 bytes like a `Vec<u8>`'s. It isn't in LUAR_STORAGE_CONTAINER: Vec's fast paths must
    // not write bytes that break the UTF-8.
    LUAR_STORAGE_TEXT = 32,
    // `OrderedMap`: a LuauMapStorage
    LUAR_STORAGE_MAP = 64,
};

// Luwu collections: the kinds that Vec and VecDeque methods and their fast paths take
#define LUAR_STORAGE_CONTAINER (LUAR_STORAGE_VEC | LUAR_STORAGE_RING)

// Luwu collections: the kinds that own a LuauStorage
#define LUAR_STORAGE_BLOCK (LUAR_STORAGE_CONTAINER | LUAR_STORAGE_TEXT)

// Luwu bundles: what a bundle's key compares by, computed once when the bundle is built. Its values can't change, and
// each one hashes by identity or by a value that can't change either.
typedef struct LuauBundleKey
{
    // The hash of every value, nested bundles by their hashes (luaR_keyhash)
    uint32_t hash;
    // The number of values and bundles in the tree it unfolds to, itself included. Saturates at UINT32_MAX.
    uint32_t weight;
} LuauBundleKey;

// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): the header of an object's native data. The object stores the size and
// the destructor itself because a sweep can free the class first.
typedef struct LuauNativeData
{
    uint32_t size;
    lua_Destructor dtor;
} LuauNativeData;

// Luwu collections: the entries of a `Vec` or `VecDeque`, in a block the object owns from its first value on. The
// object's first member points to it as light userdata, and is nil before the first value. It's allocated with luaM_
// in the object's memory category and freed with the object (luaR_freeobject). traverseobject marks the element type and the live entries; the slots
// after them are never read.
typedef struct LuauStorage
{
    uint32_t count;
    // The number of slots in `items`, always a power of two
    uint32_t capacity;
    // A ring's front slot; always 0 for a `Vec`, so the ring's formula finds a `Vec`'s entries too
    uint32_t head;
    // The log2 of a slot's size in bytes: LUAR_SLOT_TVALUE when each entry is a TValue, LUAR_SLOT_PAYLOAD when each is
    // the `value` of a TValue whose tag is `elementtag` (luaR_slotshiftfor), or the width of an unboxed integer
    // (luaR_slotshiftof). Native code reads it with `elementtag` and `elementenum` as one uint32.
    uint8_t slotshift;
    // The type the first value fixed (see lcollectionslib.cpp): the tag every entry has, LUAR_STORAGE_ENUM when the
    // entries are the values of a builtin enum, LUAR_STORAGE_INTEGER for integers, or LUAR_STORAGE_TAG for tags of
    // the declaration `elementtagid`. Entries tagged LUA_TOBJECT are objects of `elementclass`.
    uint8_t elementtag;
    // The builtin enum when `elementtag` is LUAR_STORAGE_ENUM, the IntegerMode when it is LUAR_STORAGE_INTEGER, and 0
    // otherwise
    uint8_t elementenum;
    // Always 0: native code reads it with `elementenum`
    uint8_t padding;
    // The buffers `buffer` made that share these bytes. While there are any, the container copies the block before
    // changing it (ownstorage in lcollectionslib.cpp).
    uint32_t views;
    // Whether the container let go of the block while views still shared it: the last view frees it
    uint8_t abandoned;
    // The memory category the block was allocated in, for the view that frees it
    uint8_t memcat;
    // Luwu Tags (rfcs/tags.md): the declaration id (luaY_register) of every entry when `elementtag` is
    // LUAR_STORAGE_TAG, and -1 otherwise
    int elementtagid;
    struct Class* elementclass;
    // `capacity` TValues, or `capacity` payloads or integers of 1 << slotshift bytes each
    TValue items[1];
} LuauStorage;

// Luwu collections: one entry of an `OrderedMap`
typedef struct LuauMapEntry
{
    // nil in a slot no entry has
    TValue key;
    TValue value;
} LuauMapEntry;

// Luwu collections: the entries of an `OrderedMap`. The map has no block before the first entry. The block is allocated
// and freed like a LuauStorage. An entry's id is one more than the entry's index in `entries` and never changes.
typedef struct LuauMapStorage
{
    uint32_t count;
    // The number of slots in `entries`
    uint32_t capacity;
    // The number of slots that have held an entry. traverseobject marks these.
    uint32_t used;
    // The id of the slot `remove` emptied last, or 0. New keys take these slots first.
    uint32_t free : 31;
    // Whether the order is cut into chunks. It is one run of ids otherwise.
    uint32_t chunked : 1;
    // `capacity` entries. The uint32 arrays after them are the index that finds a key's id (luaR_mapindexcells), the
    // ids in order (luaR_maporderslots), and the slot each id has in that order (`capacity`). A block with more than
    // LUAR_MAP_CHUNK slots also has the number of chunks in use and four arrays with an item for each chunk
    // (luaR_mapchunks).
    LuauMapEntry entries[1];
} LuauMapStorage;

// Luwu collections: an `OrderedMap` with at most this many slots has no index because comparing a few keys is as fast as a
// hash lookup.
#define LUAR_MAP_SCANNED 8

// Luwu collections: the number of ids in one chunk of an `OrderedMap`'s order. The order stays in one run while the map
// has at most this many slots.
#define LUAR_MAP_CHUNK 128

// Luwu collections: LuauStorage::slotshift when every slot is a TValue
#define LUAR_SLOT_TVALUE 4

// Luwu collections: LuauStorage::slotshift for numbers and strings. A slot holds the 8 bytes of a TValue's `value`, and
// the block's `elementtag` is the tag of every entry.
#define LUAR_SLOT_PAYLOAD 3

// Luwu Integers (rfcs/integers.md): LuauStorage::slotshift for integers of `mode`. Every sized mode is stored unboxed
// at its width. An `int` can grow into a bigint, so its slots are TValues.
inline uint8_t luaR_slotshiftof(IntegerMode mode)
{
    switch (mode)
    {
    case IntegerMode_I8:
    case IntegerMode_U8:
        return 0;
    case IntegerMode_I16:
    case IntegerMode_U16:
        return 1;
    case IntegerMode_I32:
    case IntegerMode_U32:
        return 2;
    case IntegerMode_I64:
    case IntegerMode_U64:
        return 3;
    default:
        return LUAR_SLOT_TVALUE;
    }
}

// Luwu try expressions: LuauStorage::elementtag for a builtin enum, which no value's tag matches
#define LUAR_STORAGE_ENUM 0xff

// Luwu Tags (rfcs/tags.md): LuauStorage::elementtag for the tags of one declaration, which no value's tag
// matches. A tag is a LUA_TTAG or a LUA_TGCTAG depending on its payload, so `elementtag` can't hold their type tag.
#define LUAR_STORAGE_TAG 0xfd

// Luwu collections: the slotshift of a block whose entries have the tag `tag`
inline uint8_t luaR_slotshiftfortag(uint8_t tag)
{
    return tag == LUA_TNUMBER || tag == LUA_TSTRING ? LUAR_SLOT_PAYLOAD : LUAR_SLOT_TVALUE;
}

// Luwu collections: the slotshift of a block whose first value is `value`. Luwu Integers (rfcs/integers.md): an
// integer's mode, kept in `extra`, gives the width (luaR_slotshiftof).
inline uint8_t luaR_slotshiftfor(const TValue* value)
{
    if (ttisinteger(value))
        return luaR_slotshiftof(IntegerMode(value->extra[0]));
    return luaR_slotshiftfortag(uint8_t(ttype(value)));
}

// Luwu Integers (rfcs/integers.md): LuauStorage::elementtag for integers of one mode, which no value's tag matches, so
// native code's tag check sends every integer to the C method, which checks the mode too
#define LUAR_STORAGE_INTEGER 0xfe

// Luwu collections: the member of a builtin container that points to its LuauStorage
#define LUAR_STORAGE_MEMBER 0

// Luwu Text: the members after a Text's storage. `simple` is true while every byte is ASCII without a carriage return,
// and `clusters` is the number of grapheme clusters, or -1 when it isn't known.
#define LUAR_TEXT_SIMPLE_MEMBER 1
#define LUAR_TEXT_CLUSTERS_MEMBER 4

// Luwu Classes (rfcs/classes): an object's members are allocated inline, immediately after its
// header (luaR_objectsize, luaR_newobject, luaR_newobjectuninit). Native code addresses them from the
// object pointer with this offset; anything that ever allocates members out of line must change it
// and luaR_members.
#define LUAR_OBJECT_MEMBERS_OFFSET sizeof(Object)

// Luwu Classes (rfcs/classes): the fields of `object`, which follow its header
LUAU_FORCEINLINE TValue* luaR_members(Object* object)
{
    return reinterpret_cast<TValue*>(object + 1);
}

LUAU_FORCEINLINE const TValue* luaR_members(const Object* object)
{
    return reinterpret_cast<const TValue*>(object + 1);
}

/*
** `module' operation for hashing (size is always a power of 2)
*/
#define lmod(s, size) (check_exp((size & (size - 1)) == 0, (cast_to(int, (s) & ((size) - 1)))))

#define twoto(x) ((int)(1 << (x)))
#define sizenode(t) (twoto((t)->lsizenode))

#define luaO_nilobject (&luaO_nilobject_)

LUAI_DATA const TValue luaO_nilobject_;

#define ceillog2(x) (luaO_log2((x) - 1) + 1)

LUAI_FUNC int luaO_log2(unsigned int x);
LUAI_FUNC int luaO_rawequalObj(const TValue* t1, const TValue* t2);
LUAI_FUNC int luaO_rawequalKey(const TKey* t1, const TValue* t2);
LUAI_FUNC int luaO_str2d(const char* s, double* result);
LUAI_FUNC int luaO_str2l(const char* s, int64_t* result, int base = 10);
LUAI_FUNC const char* luaO_pushvfstring(lua_State* L, const char* fmt, va_list argp);
LUAI_FUNC const char* luaO_pushfstring(lua_State* L, const char* fmt, ...);
LUAI_FUNC const char* luaO_chunkid(char* buf, size_t buflen, const char* source, size_t srclen);
