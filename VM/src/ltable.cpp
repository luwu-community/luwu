// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
// This code is based on Lua 5.x implementation licensed under MIT License; see lua_LICENSE.txt for details

/*
 * Implementation of tables (aka arrays, objects, or hash tables).
 *
 * Tables keep the elements in two parts: an array part and a hash part.
 * Integer keys >=1 are all candidates to be kept in the array part. The actual size of the array is the
 * largest n such that at least half the slots between 0 and n are in use.
 * Hash uses a mix of chained scatter table with Brent's variation.
 *
 * A main invariant of these tables is that, if an element is not in its main position (i.e. the original
 * position that its hash gives to it), then the colliding element is in its own main position.
 * Hence even when the load factor reaches 100%, performance remains good.
 *
 * Table keys can be arbitrary values unless they contain NaN. Keys are hashed and compared using raw equality,
 * so even if the key is a userdata with an overridden __eq, it's not used during hash lookups.
 *
 * Each table has a "boundary", defined as the index k where t[k] ~= nil and t[k+1] == nil. The boundary can be
 * computed using a binary search and can be adjusted when the table is modified; crucially, Luau enforces an
 * invariant where the boundary must be in the array part - this enforces a consistent iteration order through the
 * prefix of the table when using pairs(), and allows to implement algorithms that access elements in 1..#t range
 * more efficiently.
 */

#include "ltable.h"
#include "linteger.h"

#include "lstate.h"
#include "ltag.h"
#include "ldebug.h"
#include "lgc.h"
#include "lclass.h"
#include "lmem.h"
#include "lnumutils.h"

#include "Luau/Bytecode.h"

#include <string.h>

// max size of both array and hash part is 2^MAXBITS
#define MAXBITS 26
#define MAXSIZE (1 << MAXBITS)

static_assert(offsetof(LuaNode, val) == 0, "Unexpected Node memory layout, pointer cast in gval2slot is incorrect");

// TKey is bitpacked for memory efficiency so we need to validate bit counts for worst case
static_assert(TKey{{NULL}, {0}, LUA_TDEADKEY, 0}.tt == LUA_TDEADKEY, "not enough bits for tt");
static_assert(TKey{{NULL}, {0}, LUA_TNIL, MAXSIZE - 1}.next == MAXSIZE - 1, "not enough bits for next");
static_assert(TKey{{NULL}, {0}, LUA_TNIL, -(MAXSIZE - 1)}.next == -(MAXSIZE - 1), "not enough bits for next");

// empty hash data points to dummynode so that we can always dereference it
const LuaNode luaH_dummynode = {
    {{NULL}, {0}, LUA_TNIL},   // value
    {{NULL}, {0}, LUA_TNIL, 0} // key
};

#define dummynode (&luaH_dummynode)

// hash is always reduced mod 2^k
#define hashpow2(t, n) (gnode(t, lmod((n), sizenode(t))))

#define hashstr(t, str) hashpow2(t, (str)->hash)

static unsigned int pointerhash(const void* p)
{
    // we discard the high 32-bit portion of the pointer on 64-bit platforms as it doesn't carry much entropy anyway
    unsigned int h = unsigned(uintptr_t(p));

    // MurmurHash3 32-bit finalizer
    h ^= h >> 16;
    h *= 0x85ebca6bu;
    h ^= h >> 13;
    h *= 0xc2b2ae35u;
    h ^= h >> 16;

    return h;
}

static unsigned int numhash(double n)
{
    static_assert(sizeof(double) == sizeof(unsigned int) * 2, "expected a 8-byte double");
    unsigned int i[2];
    memcpy(i, &n, sizeof(i));

    // mask out sign bit to make sure -0 and 0 hash to the same value
    uint32_t h1 = i[0];
    uint32_t h2 = i[1] & 0x7fffffff;

    // finalizer from MurmurHash64B
    const uint32_t m = 0x5bd1e995;

    h1 ^= h2 >> 18;
    h1 *= m;
    h2 ^= h1 >> 22;
    h2 *= m;
    h1 ^= h2 >> 17;
    h1 *= m;
    h2 ^= h1 >> 19;
    h2 *= m;

    // ... truncated to 32-bit output (normally hash is equal to (uint64_t(h1) << 32) | h2, but we only really need the lower 32-bit half)
    return h2;
}

LUAU_MAYBE_UNUSED static unsigned int vechash(const float* v)
{
    unsigned int i[LUA_VECTOR_SIZE];
    memcpy(i, v, sizeof(i));

    // convert -0 to 0 to make sure they hash to the same value
    i[0] = (i[0] == 0x80000000) ? 0 : i[0];
    i[1] = (i[1] == 0x80000000) ? 0 : i[1];
    i[2] = (i[2] == 0x80000000) ? 0 : i[2];

    // scramble bits to make sure that integer coordinates have entropy in lower bits
    i[0] ^= i[0] >> 17;
    i[1] ^= i[1] >> 17;
    i[2] ^= i[2] >> 17;

    // Optimized Spatial Hashing for Collision Detection of Deformable Objects
    unsigned int h = (i[0] * 73856093) ^ (i[1] * 19349663) ^ (i[2] * 83492791);

#if LUA_VECTOR_SIZE == 4
    i[3] = (i[3] == 0x80000000) ? 0 : i[3];
    i[3] ^= i[3] >> 17;
    h ^= i[3] * 39916801;
#endif

    return h;
}

static LUAU_MAYBE_UNUSED unsigned int vechash(const double* v)
{
    uint64_t i[LUA_VECTOR_SIZE];
    memcpy(i, v, sizeof(i));

    // convert -0 to 0 to make sure they hash to the same value
    i[0] = (i[0] == 0x8000000000000000ull) ? 0 : i[0];
    i[1] = (i[1] == 0x8000000000000000ull) ? 0 : i[1];
    i[2] = (i[2] == 0x8000000000000000ull) ? 0 : i[2];

    // scramble bits to make sure that integer coordinates have entropy in lower bits
    i[0] ^= i[0] >> 32;
    i[1] ^= i[1] >> 32;
    i[2] ^= i[2] >> 32;

    // Optimized Spatial Hashing for Collision Detection of Deformable Objects
    unsigned int h = uint32_t(i[0] * 73856093) ^ uint32_t(i[1] * 19349663) ^ uint32_t(i[2] * 83492791);

#if LUA_VECTOR_SIZE == 4
    i[3] = (i[3] == 0x8000000000000000ull) ? 0 : i[3];
    i[3] ^= i[3] >> 32;
    h ^= uint32_t(i[3] * 39916801);
#endif

    return h;
}

#define hashpointer(t, p) hashpow2(t, pointerhash(p))
#define hashnum(t, n) hashpow2(t, numhash(n))

// allow(similar-code): luaO_rawequalObj and the others compare two keys, and this hashes one
LUAU_FORCEINLINE static unsigned int keyhash(const TValue* key)
{
    // The default case hashes a pointer to a GC object. A new type needs a case here and in luaR_valuehash
    // (lclass.cpp) when the TValue holds the whole value or when two GC objects can be the same key.
    static_assert(LUA_T_COUNT == 18, "add the new type to keyhash and luaR_valuehash");

    switch (ttype(key))
    {
    case LUA_TNUMBER:
        return numhash(nvalue(key));
    case LUA_TINTEGER:
    case LUA_THEAPINTEGER:
        // two objects can hold the same bigint, and equal keys need the same hash
        return luaZ_hash(key);
    case LUA_TTAG:
    case LUA_TGCTAG:
        return luaY_hash(key);
    case LUA_TVECTOR:
        return vechash(vvalue(key));
    case LUA_TSTRING:
        return tsvalue(key)->hash;
    case LUA_TBOOLEAN:
        return bvalue(key);
    case LUA_TSYMNONE:
        return 2;
    case LUA_TLIGHTUSERDATA:
        return pointerhash(pvalue(key));
    case LUA_TOBJECT:
        // Luwu bundles: a bundle hashes by its values, so an equal bundle finds its entry
        if (luaR_isbundle(objectvalue(key)))
            return luaR_keyhash(objectvalue(key));
        return pointerhash(gcvalue(key));
    default:
        LUAU_ASSERT(iscollectable(key));
        return pointerhash(gcvalue(key));
    }
}

unsigned int luaH_hashkey(const TValue* key)
{
    return keyhash(key);
}

/*
** returns the `main' position of an element in a table (that is, the index
** of its hash value)
*/
static LuaNode* mainposition(const LuaTable* t, const TValue* key)
{
    return hashpow2(t, keyhash(key));
}

/*
** returns the index for `key' if `key' is an appropriate key to live in
** the array part of the table, -1 otherwise.
*/
static int arrayindex(double key)
{
    // NaN and anything outside int's range can't be an array index, and converting it with luai_num2int is
    // undefined behavior
    if (!(key >= -2147483648.0 && key < 2147483648.0))
        return -1;

    int i;
    luai_num2int(i, key);

    return luai_numeq(cast_num(i), key) ? i : -1;
}

// Luwu structured runtime errors: `next` was called with a `key` that isn't in `t`
static l_noret invalidnextkey(lua_State* L, LuaTable* t, const TValue* key)
{
    TValue fields[2];
    sethvalue(L, &fields[0], t);
    setobj(L, &fields[1], key);
    luaG_raisewithvalues(L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_INVALIDKEY, 0, fields, 2, luaG_errortext(L, "invalid key to 'next'"));
}

/*
** returns the index of a `key' for table traversals. First goes all
** elements in the array part, then elements in the hash part. The
** beginning of a traversal is signalled by -1.
*/
static int findindex(lua_State* L, LuaTable* t, StkId key)
{
    int i;
    if (ttisnil(key))
        return -1; // first iteration
    i = ttisnumber(key) ? arrayindex(nvalue(key)) : -1;
    if (0 < i && i <= t->sizearray) // is `key' inside array part?
        return i - 1;               // yes; that's the index (corrected to C)
    else
    {
        LuaNode* n = mainposition(t, key);
        for (;;)
        { // check whether `key' is somewhere in the chain
            // key may be dead already, but it is ok to use it in `next'
            // Luwu Tags (rfcs/tags.md): `Wins(t)` and `Losses(t)` point at the same `t`, and a dead key keeps its
            // `extra`, which tells them apart
            bool deadmatch = ttype(gkey(n)) == LUA_TDEADKEY && iscollectable(key) && gcvalue(gkey(n)) == gcvalue(key) &&
                             (!ttistag(key) || gkey(n)->extra[0] == key->extra[0]);
            if (luaO_rawequalKey(gkey(n), key) || deadmatch)
            {
                i = cast_int(n - gnode(t, 0)); // key index in hash table
                // hash elements are numbered after array ones
                return i + t->sizearray;
            }
            if (gnext(n) == 0)
                break;
            n += gnext(n);
        }
        invalidnextkey(L, t, key);
    }
}

int luaH_next(lua_State* L, LuaTable* t, StkId key)
{
    int i = findindex(L, t, key); // find original element
    for (i++; i < t->sizearray; i++)
    { // try first array part
        if (!ttisnil(&t->array[i]))
        { // a non-nil value?
            setnvalue(key, cast_num(i + 1));
            setobj2s(L, key + 1, &t->array[i]);
            return 1;
        }
    }
    for (i -= t->sizearray; i < sizenode(t); i++)
    { // then hash part
        if (!ttisnil(gval(gnode(t, i))))
        { // a non-nil value?
            getnodekey(L, key, gnode(t, i));
            setobj2s(L, key + 1, gval(gnode(t, i)));
            return 1;
        }
    }
    return 0; // no more elements
}

// Searches the array part from `startpos` up to the first nil for an element of type `valuetag` that `equals` accepts.
template<typename Equals>
static LUAU_FORCEINLINE int rawfindarray(
    const LuaTable* t,
    int startpos,
    int valuetag,
    Equals equals
)
{
    for (int i = startpos - 1; i < t->sizearray; ++i)
    {
        const TValue* e = &t->array[i];

        if (ttisnil(e))
            break;

        if (ttype(e) == valuetag && equals(e))
            return i + 1;
    }

    return 0;
}

static LUAU_NOINLINE int rawfindnode(LuaTable* t, int startpos, const TValue* value)
{
    // cast to unsigned to avoid a signed integer overflow
    for (unsigned i = unsigned(startpos); int(i) > 0; ++i)
    {
        const TValue* e = luaH_getnum(t, int(i));

        if (ttisnil(e))
            break;

        if (luaO_rawequalObj(e, value))
            return int(i);
    }

    return 0;
}

/*
** returns the first index from `startpos' on whose element is raw-equal to
** `value', or 0 when a nil element comes first.
*/
int luaH_rawfind(LuaTable* t, int startpos, const TValue* value)
{
    LUAU_ASSERT(startpos >= 1);

    // Only a search that starts past the array part has to look at the hash part. When the array part is full, the table
    // never stores the next index in the hash part (the boundary invariant), and a search inside the array part ends there.
    if (startpos > t->sizearray)
        return t->node == dummynode ? 0 : rawfindnode(t, startpos, value);

    switch (ttype(value))
    {
    case LUA_TNIL:
        return 0;
    case LUA_TBOOLEAN:
    {
        int b = bvalue(value);
        return rawfindarray(t, startpos, LUA_TBOOLEAN, [b](const TValue* e) { return bvalue(e) == b; });
    }
    case LUA_TNUMBER:
    {
        double n = nvalue(value);
        return rawfindarray(t, startpos, LUA_TNUMBER, [n](const TValue* e) { return luai_numeq(nvalue(e), n); });
    }
    case LUA_TSTRING:
    case LUA_TTABLE:
    case LUA_TFUNCTION:
    case LUA_TUSERDATA:
    {
        const GCObject* o = gcvalue(value);
        return rawfindarray(t, startpos, ttype(value), [o](const TValue* e) { return gcvalue(e) == o; });
    }
    default:
        return rawfindarray(t, startpos, ttype(value), [value](const TValue* e) { return luaO_rawequalObj(e, value) != 0; });
    }
}

/*
** {=============================================================
** Rehash
** ==============================================================
*/

#define maybesetaboundary(t, boundary) \
    { \
        if (t->aboundary <= 0) \
            t->aboundary = -int(boundary); \
    }

#define getaboundary(t) (t->aboundary < 0 ? -t->aboundary : t->sizearray)

static int computesizes(int nums[], int* narray)
{
    int i;
    int twotoi; // 2^i
    int a = 0;  // number of elements smaller than 2^i
    int na = 0; // number of elements to go to array part
    int n = 0;  // optimal size for array part
    for (i = 0, twotoi = 1; twotoi / 2 < *narray; i++, twotoi *= 2)
    {
        if (nums[i] > 0)
        {
            a += nums[i];
            if (a > twotoi / 2)
            {               // more than half elements present?
                n = twotoi; // optimal size (till now)
                na = a;     // all elements smaller than n will go to array part
            }
        }
        if (a == *narray)
            break; // all elements already counted
    }
    *narray = n;
    LUAU_ASSERT(*narray / 2 <= na && na <= *narray);
    return na;
}

static int countint(double key, int* nums)
{
    int k = arrayindex(key);
    if (0 < k && k <= MAXSIZE)
    {                        // is `key' an appropriate array index?
        nums[ceillog2(k)]++; // count as such
        return 1;
    }
    else
        return 0;
}

static int numusearray(const LuaTable* t, int* nums)
{
    int lg;
    int ttlg;     // 2^lg
    int ause = 0; // summation of `nums'
    int i = 1;    // count to traverse all array keys
    for (lg = 0, ttlg = 1; lg <= MAXBITS; lg++, ttlg *= 2)
    {               // for each slice
        int lc = 0; // counter
        int lim = ttlg;
        if (lim > t->sizearray)
        {
            lim = t->sizearray; // adjust upper limit
            if (i > lim)
                break; // no more elements to count
        }
        // count elements in range (2^(lg-1), 2^lg]
        for (; i <= lim; i++)
        {
            if (!ttisnil(&t->array[i - 1]))
                lc++;
        }
        nums[lg] += lc;
        ause += lc;
    }
    return ause;
}

static int numusehash(const LuaTable* t, int* nums, int* pnasize)
{
    int totaluse = 0; // total number of elements
    int ause = 0;     // summation of `nums'
    int i = sizenode(t);
    while (i--)
    {
        LuaNode* n = &t->node[i];
        if (!ttisnil(gval(n)))
        {
            if (ttisnumber(gkey(n)))
                ause += countint(nvalue(gkey(n)), nums);
            totaluse++;
        }
    }
    *pnasize += ause;
    return totaluse;
}

// Luwu structured runtime errors: a table would have more slots than it can. The error leaves the table out because it may be one
// that only C code can reach, like the registry.
static l_noret tableoverflow(lua_State* L)
{
    luaG_raiseabout(L, LUWU_ERRORAT_RUNNING, LUWU_BUILTIN_ERR_OVERFLOW, NULL, luaG_errortext(L, "table overflow"));
}

static void setarrayvector(lua_State* L, LuaTable* t, int size)
{
    if (size > MAXSIZE)
        tableoverflow(L);
    luaM_reallocarray(L, t->array, t->sizearray, size, TValue, t->memcat);
    TValue* array = t->array;
    for (int i = t->sizearray; i < size; i++)
        setnilvalue(&array[i]);
    t->sizearray = size;
}

static void setnodevector(lua_State* L, LuaTable* t, int size)
{
    int lsize;
    if (size == 0)
    {                                           // no elements to hash part?
        t->node = cast_to(LuaNode*, dummynode); // use common `dummynode'
        lsize = 0;
    }
    else
    {
        int i;
        lsize = ceillog2(size);
        if (lsize > MAXBITS)
            tableoverflow(L);
        size = twoto(lsize);
        t->node = luaM_newarray(L, size, LuaNode, t->memcat);
        for (i = 0; i < size; i++)
        {
            LuaNode* n = gnode(t, i);
            gnext(n) = 0;
            setnilvalue(gkey(n));
            setnilvalue(gval(n));
        }
    }
    t->lsizenode = cast_byte(lsize);
    t->nodemask8 = cast_byte((1 << lsize) - 1);
    t->lastfree = size; // all positions are free
}

static TValue* newkey(lua_State* L, LuaTable* t, const TValue* key);

static TValue* arrayornewkey(lua_State* L, LuaTable* t, const TValue* key)
{
    if (ttisnumber(key))
    {
        double n = nvalue(key);

        // NaN and anything outside int's range can't be an array index, and converting it with luai_num2int is
        // undefined behavior
        if (n >= -2147483648.0 && n < 2147483648.0)
        {
            int k;
            luai_num2int(k, n);
            if (luai_numeq(cast_num(k), n) && unsigned(k) - 1 < unsigned(t->sizearray))
                return &t->array[k - 1];
        }
    }

    return newkey(L, t, key);
}

static void resize(lua_State* L, LuaTable* t, int nasize, int nhsize)
{
    if (nasize > MAXSIZE || nhsize > MAXSIZE)
        tableoverflow(L);

    // check for node size bit mask overflow and round up requested hash size
    int lsizenode = 0;

    LUAU_ASSERT(nhsize >= 0);
    if (nhsize != 0)
    {
        lsizenode = ceillog2(nhsize);
        if (lsizenode > MAXBITS)
            tableoverflow(L);

        nhsize = twoto(lsizenode);
    }

    // Upstream 0.740 (LuauTableRobustOom): both parts are allocated before the table changes, so running out of memory
    // leaves the table as it was
    int oldsizearray = t->sizearray;
    int oldsizenode = twoto(t->lsizenode);
    TValue* oldarray = t->array;
    LuaNode* oldnode = t->node;

    TValue* newarray = t->array;

    if (nasize != oldsizearray)
    {
        newarray = luaM_newarray(L, nasize, TValue, t->memcat);

        if (nasize < oldsizearray)
        {
            // copy elements from remaining slice
            if (nasize != 0)
                memcpy(newarray, oldarray, nasize * sizeof(TValue));
        }
        else
        {
            // copy old elements
            if (oldsizearray != 0)
                memcpy(newarray, oldarray, oldsizearray * sizeof(TValue));

            // clear new elements
            for (int i = oldsizearray; i < nasize; i++)
                setnilvalue(&newarray[i]);
        }
    }

    LuaNode* newnode = cast_to(LuaNode*, dummynode);

    if (nhsize != 0)
    {
        // if we allocated a new array part, we have to be careful to with hash part allocation failure
        if (oldarray != newarray)
        {
            newnode = luaM_trynewarray(L, nhsize, LuaNode, t->memcat);

            if (newnode == nullptr)
            {
                luaM_freearray(L, newarray, nasize, TValue, t->memcat);
                luaD_throw(L, LUA_ERRMEM);
            }
        }
        else
        {
            newnode = luaM_newarray(L, nhsize, LuaNode, t->memcat);
        }

        for (int i = 0; i < nhsize; i++)
        {
            LuaNode* n = &newnode[i];
            gnext(n) = 0;
            setnilvalue(gkey(n));
            setnilvalue(gval(n));
        }
    }

    // update table structure now that both allocations succeeded
    t->array = newarray;
    t->sizearray = nasize;

    t->node = newnode;
    t->lsizenode = cast_byte(lsizenode);
    t->nodemask8 = cast_byte((1 << lsizenode) - 1);
    t->lastfree = nhsize; // all positions are free

    // re-insert elements from vanishing array slice
    for (int i = nasize; i < oldsizearray; i++)
    {
        if (!ttisnil(&oldarray[i]))
        {
            TValue ok;
            setnvalue(&ok, cast_num(i + 1));
            // integer number keys from a shrinking slice cannot get into the new array part
            setobjt2t(L, newkey(L, t, &ok), &oldarray[i]);
        }
    }

    // re-insert elements from hash part
    for (int i = oldsizenode - 1; i >= 0; i--)
    {
        LuaNode* old = oldnode + i;
        if (!ttisnil(gval(old)))
        {
            TValue ok;
            getnodekey(L, &ok, old);
            setobjt2t(L, arrayornewkey(L, t, &ok), gval(old));
        }
    }

    // make sure we haven't recursively rehashed during element migration
    LUAU_ASSERT(newnode == t->node);
    LUAU_ASSERT(newarray == t->array);

    // free old array
    if (nasize != oldsizearray)
        luaM_freearray(L, oldarray, oldsizearray, TValue, t->memcat);

    // free old node
    if (oldnode != dummynode)
        luaM_freearray(L, oldnode, oldsizenode, LuaNode, t->memcat);
}

static int adjustasize(LuaTable* t, int size, const TValue* ek)
{
    bool tbound = t->node != dummynode || size < t->sizearray;
    int ekindex = ek && ttisnumber(ek) ? arrayindex(nvalue(ek)) : -1;
    // move the array size up until the boundary is guaranteed to be inside the array part
    while (size + 1 == ekindex || (tbound && !ttisnil(luaH_getnum(t, size + 1))))
        size++;
    return size;
}

void luaH_resizearray(lua_State* L, LuaTable* t, int nasize)
{
    // Luwu: from upstream's LuauTableArrayAdjustCheck (0.739). An array past MAXSIZE overflows the size computations below, as
    // `table.move({}, 1, maxinteger, 1)` asked for.
    if (nasize > MAXSIZE)
        tableoverflow(L);

    int nsize = (t->node == dummynode) ? 0 : sizenode(t);
    int asize = adjustasize(t, nasize, NULL);
    resize(L, t, asize, nsize);
}

void luaH_resizehash(lua_State* L, LuaTable* t, int nhsize)
{
    resize(L, t, t->sizearray, nhsize);
}

static void rehash(lua_State* L, LuaTable* t, const TValue* ek)
{
    int nums[MAXBITS + 1]; // nums[i] = number of keys between 2^(i-1) and 2^i
    for (int i = 0; i <= MAXBITS; i++)
        nums[i] = 0;                          // reset counts
    int nasize = numusearray(t, nums);        // count keys in array part
    int totaluse = nasize;                    // all those keys are integer keys
    totaluse += numusehash(t, nums, &nasize); // count keys in hash part

    // count extra key
    if (ttisnumber(ek))
        nasize += countint(nvalue(ek), nums);
    totaluse++;

    // compute new size for array part
    int na = computesizes(nums, &nasize);
    int nh = totaluse - na;

    // enforce the boundary invariant; for performance, only do hash lookups if we must
    int nadjusted = adjustasize(t, nasize, ek);

    // count how many extra elements belong to array part instead of hash part
    int aextra = nadjusted - nasize;

    if (aextra != 0)
    {
        // we no longer need to store those extra array elements in hash part
        nh -= aextra;

        // because hash nodes are twice as large as array nodes, the memory we saved for hash parts can be used by array part
        // this follows the general sparse array part optimization where array is allocated when 50% occupation is reached
        nasize = nadjusted + aextra;

        // since the size was changed, it's again important to enforce the boundary invariant at the new size
        nasize = adjustasize(t, nasize, ek);
    }

    // resize the table to new computed sizes
    resize(L, t, nasize, nh);
}

/*
** }=============================================================
*/

LuaTable* luaH_new(lua_State* L, int narray, int nhash)
{
    LuaTable* t = luaM_newgco(L, LuaTable, sizeof(LuaTable), L->activememcat);
    luaC_init(L, t, LUA_TTABLE);
    t->metatable = NULL;
    t->tmcache = cast_byte(~0);
    t->array = NULL;
    t->sizearray = 0;
    t->lastfree = 0;
    t->lsizenode = 0;
    t->readonly = 0;
    t->safeenv = 0;
    t->nodemask8 = 0;
    t->node = cast_to(LuaNode*, dummynode);
    if (narray > 0)
        setarrayvector(L, t, narray);
    if (nhash > 0)
        setnodevector(L, t, nhash);
    return t;
}

// Luwu table presizing: the largest array part a site starts its tables with
static const int kMaxSiteArrayHint = 1 << 16;

static TableSite* findtablesite(Proto* p, uint32_t pc)
{
    // sites are in code order
    int low = 0;
    int high = p->sizetablesites - 1;
    while (low <= high)
    {
        int mid = (low + high) / 2;
        uint32_t midpc = p->tablesites[mid].pc;
        if (midpc == pc)
            return &p->tablesites[mid];
        if (midpc < pc)
            low = mid + 1;
        else
            high = mid - 1;
    }
    return NULL;
}

LuaTable* luaH_newatsite(lua_State* L, Proto* p, uint32_t pc, int narray, int nhash)
{
    TableSite* site = findtablesite(p, pc);
    if (!site || site->arrayhint == kTableSiteNeverPresized)
        return luaH_new(L, narray, nhash);

    // How long the last table made here got, if it's still alive, is how long this one starts. Its filled length rather
    // than its capacity, so a site that stops filling its tables sizes back down.
    if (LuaTable* last = site->last)
    {
        int used = luaH_getn(last);
        site->arrayhint = used < kMaxSiteArrayHint ? used : kMaxSiteArrayHint;
    }

    LuaTable* t = luaH_new(L, narray > site->arrayhint ? narray : site->arrayhint, nhash);
    site->last = t;
    return t;
}

LuaTable* luaH_newatsavedpc(lua_State* L, int narray, int nhash)
{
    // Native code saves the pc after a NEWTABLE before allocating its table (translateInstNewTable). Any other caller
    // gets a plain table.
    Closure* cl = clvalue(L->ci->func);
    if (!cl->isC && L->ci->savedpc)
    {
        Proto* p = cl->l.p;
        uint32_t pc = uint32_t(L->ci->savedpc - p->code) - 1;
        if (pc < uint32_t(p->sizecode) && LUAU_INSN_OP(p->code[pc]) == LOP_NEWTABLE)
            return luaH_newatsite(L, p, pc, narray, nhash);
    }
    return luaH_new(L, narray, nhash);
}

void luaH_free(lua_State* L, LuaTable* t, lua_Page* page)
{
    if (t->node != dummynode)
        luaM_freearray(L, t->node, sizenode(t), LuaNode, t->memcat);
    if (t->array)
        luaM_freearray(L, t->array, t->sizearray, TValue, t->memcat);
    luaM_freegco(L, t, sizeof(LuaTable), t->memcat, page);
}

static LuaNode* getfreepos(LuaTable* t)
{
    while (t->lastfree > 0)
    {
        t->lastfree--;

        LuaNode* n = gnode(t, t->lastfree);
        if (ttisnil(gkey(n)))
            return n;
    }
    return NULL; // could not find a free place
}

/*
** inserts a new key into a hash table; first, check whether key's main
** position is free. If not, check whether colliding node is in its main
** position or not: if it is not, move colliding node to an empty place and
** put new key in its main position; otherwise (colliding node is in its main
** position), new key goes to an empty position.
*/
static TValue* newkey(lua_State* L, LuaTable* t, const TValue* key)
{
    // enforce boundary invariant
    if (ttisnumber(key) && nvalue(key) == t->sizearray + 1)
    {
        rehash(L, t, key); // grow table

        // after rehash, numeric keys might be located in the new array part, but won't be found in the node part
        return arrayornewkey(L, t, key);
    }

    LuaNode* mp = mainposition(t, key);
    if (!ttisnil(gval(mp)) || mp == dummynode)
    {
        LuaNode* n = getfreepos(t); // get a free place
        if (n == NULL)
        {                      // cannot find a free place?
            rehash(L, t, key); // grow table

            // after rehash, numeric keys might be located in the new array part, but won't be found in the node part
            return arrayornewkey(L, t, key);
        }
        LUAU_ASSERT(n != dummynode);
        TValue mk;
        getnodekey(L, &mk, mp);
        LuaNode* othern = mainposition(t, &mk);
        if (othern != mp)
        { // is colliding node out of its main position?
            // yes; move colliding node into free position
            while (othern + gnext(othern) != mp)
                othern += gnext(othern);          // find previous
            gnext(othern) = cast_int(n - othern); // redo the chain with `n' in place of `mp'
            *n = *mp;                             // copy colliding node into free pos. (mp->next also goes)
            if (gnext(mp) != 0)
            {
                gnext(n) += cast_int(mp - n); // correct 'next'
                gnext(mp) = 0;                // now 'mp' is free
            }
            setnilvalue(gval(mp));
        }
        else
        { // colliding node is in its own main position
            // new node will go into free position
            if (gnext(mp) != 0)
                gnext(n) = cast_int((mp + gnext(mp)) - n); // chain new position
            else
                LUAU_ASSERT(gnext(n) == 0);
            gnext(mp) = cast_int(n - mp);
            mp = n;
        }
    }
    setnodekey(L, mp, key);
    luaC_barriert(L, t, key);
    LUAU_ASSERT(ttisnil(gval(mp)));
    return gval(mp);
}

/*
** search function for integers
*/
const TValue* luaH_getnum(LuaTable* t, int key)
{
    // (1 <= key && key <= t->sizearray)
    if (unsigned(key) - 1 < unsigned(t->sizearray))
        return &t->array[key - 1];
    else if (t->node != dummynode)
    {
        double nk = cast_num(key);
        LuaNode* n = hashnum(t, nk);
        for (;;)
        { // check whether `key' is somewhere in the chain
            if (ttisnumber(gkey(n)) && luai_numeq(nvalue(gkey(n)), nk))
                return gval(n); // that's it
            if (gnext(n) == 0)
                break;
            n += gnext(n);
        }
        return luaO_nilobject;
    }
    else
        return luaO_nilobject;
}

/*
** search function for strings
*/
const TValue* luaH_getstr(LuaTable* t, TString* key)
{
    LuaNode* n = hashstr(t, key);
    for (;;)
    { // check whether `key' is somewhere in the chain
        if (ttisstring(gkey(n)) && tsvalue(gkey(n)) == key)
            return gval(n); // that's it
        if (gnext(n) == 0)
            break;
        n += gnext(n);
    }
    return luaO_nilobject;
}

/*
** search function for lightuserdata
*/
const TValue* luaH_getp(LuaTable* t, void* key, int tag)
{
    LuaNode* n = hashpointer(t, key);
    for (;;)
    { // check whether `key' is somewhere in the chain
        const TKey* nk = gkey(n);
        if (ttislightuserdata(nk) && pvalue(nk) == key && lightuserdatatag(nk) == tag)
            return gval(n); // that's it
        if (gnext(n) == 0)
            break;
        n += gnext(n);
    }
    return luaO_nilobject;
}

/*
** main search function
*/
const TValue* luaH_get(LuaTable* t, const TValue* key)
{
    switch (ttype(key))
    {
    case LUA_TNIL:
        return luaO_nilobject;
    case LUA_TSTRING:
        return luaH_getstr(t, tsvalue(key));
    case LUA_TNUMBER:
    {
        double n = nvalue(key);
        // NaN and anything outside int's range can't be an array index, and converting it with luai_num2int is
        // undefined behavior
        if (n >= -2147483648.0 && n < 2147483648.0)
        {
            int k;
            luai_num2int(k, n);
            if (luai_numeq(cast_num(k), nvalue(key))) // index is int?
                return luaH_getnum(t, k);             // use specialized version
        }
        LUAU_FALLTHROUGH; // else go through
    }
    default:
    {
        LuaNode* n = mainposition(t, key);
        for (;;)
        { // check whether `key' is somewhere in the chain
            if (luaO_rawequalKey(gkey(n), key))
                return gval(n); // that's it
            if (gnext(n) == 0)
                break;
            n += gnext(n);
        }
        return luaO_nilobject;
    }
    }
}

const TValue* luaH_getbundle(LuaTable* t, const TValue* values, int n)
{
    unsigned int hash;
    if (!luaR_bundlekeyprobe(values, uint32_t(n), &hash))
        return luaO_nilobject;

    LuaNode* node = hashpow2(t, hash);
    for (;;)
    {
        const TKey* key = gkey(node);
        if (ttisobject(key) && luaR_bundlekeyequals(objectvalue(key), hash, values, uint32_t(n)))
            return gval(node);
        if (gnext(node) == 0)
            return luaO_nilobject;
        node += gnext(node);
    }
}

TValue* luaH_set(lua_State* L, LuaTable* t, const TValue* key)
{
    const TValue* p = luaH_get(t, key);
    invalidateTMcache(t);
    if (p != luaO_nilobject)
        return cast_to(TValue*, p);
    else
        return luaH_newkey(L, t, key);
}

TValue* luaH_newkey(lua_State* L, LuaTable* t, const TValue* key)
{
    bool isnan = (ttisnumber(key) && luai_numisnan(nvalue(key))) || (ttisvector(key) && luai_vecisnan(vvalue(key)));
    bool invalid = ttisnil(key) || isnan || (ttistag(key) && luaY_hasnan(key));
    if (invalid)
    {
        TValue indexed;
        sethvalue(L, &indexed, t);
        luaG_invalidkeyerror(L, &indexed, key);
    }
    return newkey(L, t, key);
}

TValue* luaH_setnum(lua_State* L, LuaTable* t, int key)
{
    // (1 <= key && key <= t->sizearray)
    if (unsigned(key) - 1 < unsigned(t->sizearray))
        return &t->array[key - 1];
    // hash fallback
    const TValue* p = luaH_getnum(t, key);
    if (p != luaO_nilobject)
        return cast_to(TValue*, p);
    else
    {
        TValue k;
        setnvalue(&k, cast_num(key));
        return newkey(L, t, &k);
    }
}

TValue* luaH_setstr(lua_State* L, LuaTable* t, TString* key)
{
    const TValue* p = luaH_getstr(t, key);
    invalidateTMcache(t);
    if (p != luaO_nilobject)
        return cast_to(TValue*, p);
    else
    {
        TValue k;
        setsvalue(L, &k, key);
        return newkey(L, t, &k);
    }
}

TValue* luaH_setp(lua_State* L, LuaTable* t, void* key, int tag)
{
    const TValue* p = luaH_getp(t, key, tag);
    if (p != luaO_nilobject)
        return cast_to(TValue*, p);
    else
    {
        TValue k;
        setpvalue(&k, key, tag);
        return newkey(L, t, &k);
    }
}

static int updateaboundary(LuaTable* t, int boundary)
{
    if (boundary < t->sizearray && ttisnil(&t->array[boundary - 1]))
    {
        if (boundary >= 2 && !ttisnil(&t->array[boundary - 2]))
        {
            maybesetaboundary(t, boundary - 1);
            return boundary - 1;
        }
    }
    else if (boundary + 1 < t->sizearray && !ttisnil(&t->array[boundary]) && ttisnil(&t->array[boundary + 1]))
    {
        maybesetaboundary(t, boundary + 1);
        return boundary + 1;
    }

    return 0;
}

/*
** Try to find a boundary in table `t'. A `boundary' is an integer index
** such that t[i] is non-nil and t[i+1] is nil (and 0 if t[1] is nil).
*/
int luaH_getn(LuaTable* t)
{
    int boundary = getaboundary(t);

    if (boundary > 0)
    {
        if (!ttisnil(&t->array[t->sizearray - 1]) && t->node == dummynode)
            return t->sizearray; // fast-path: the end of the array in `t' already refers to a boundary
        if (boundary < t->sizearray && !ttisnil(&t->array[boundary - 1]) && ttisnil(&t->array[boundary]))
            return boundary; // fast-path: boundary already refers to a boundary in `t'

        int foundboundary = updateaboundary(t, boundary);
        if (foundboundary > 0)
            return foundboundary;
    }

    int j = t->sizearray;

    if (j > 0 && ttisnil(&t->array[j - 1]))
    {
        // "branchless" binary search from Array Layouts for Comparison-Based Searching, Paul Khuong, Pat Morin, 2017.
        // note that clang is cmov-shy on cmovs around memory operands, so it will compile this to a branchy loop.
        TValue* base = t->array;
        int rest = j;
        while (int half = rest >> 1)
        {
            base = ttisnil(&base[half]) ? base : base + half;
            rest -= half;
        }
        int boundary = !ttisnil(base) + int(base - t->array);
        maybesetaboundary(t, boundary);
        return boundary;
    }
    else
    {
        // validate boundary invariant
        LUAU_ASSERT(t->node == dummynode || ttisnil(luaH_getnum(t, j + 1)));
        return j;
    }
}

LuaTable* luaH_clone(lua_State* L, LuaTable* tt)
{
    LuaTable* t = luaM_newgco(L, LuaTable, sizeof(LuaTable), L->activememcat);
    luaC_init(L, t, LUA_TTABLE);
    t->metatable = tt->metatable;
    t->tmcache = tt->tmcache;
    t->array = NULL;
    t->sizearray = 0;
    t->lsizenode = 0;
    t->nodemask8 = 0;
    t->readonly = 0;
    t->safeenv = 0;
    t->node = cast_to(LuaNode*, dummynode);
    t->lastfree = 0;

    if (tt->sizearray)
    {
        t->array = luaM_newarray(L, tt->sizearray, TValue, t->memcat);
        maybesetaboundary(t, getaboundary(tt));
        t->sizearray = tt->sizearray;

        memcpy(t->array, tt->array, t->sizearray * sizeof(TValue));
    }

    if (tt->node != dummynode)
    {
        int size = 1 << tt->lsizenode;
        t->node = luaM_newarray(L, size, LuaNode, t->memcat);
        t->lsizenode = tt->lsizenode;
        t->nodemask8 = tt->nodemask8;
        memcpy(t->node, tt->node, size * sizeof(LuaNode));
        t->lastfree = tt->lastfree;
    }

    return t;
}

void luaH_clear(LuaTable* tt)
{
    // clear array part
    for (int i = 0; i < tt->sizearray; ++i)
    {
        setnilvalue(&tt->array[i]);
    }

    maybesetaboundary(tt, 0);

    // clear hash part
    if (tt->node != dummynode)
    {
        int size = sizenode(tt);
        tt->lastfree = size;
        for (int i = 0; i < size; ++i)
        {
            LuaNode* n = gnode(tt, i);
            setnilvalue(gkey(n));
            setnilvalue(gval(n));
            gnext(n) = 0;
        }
    }

    // back to empty -> no tag methods present
    tt->tmcache = cast_byte(~0);
}
