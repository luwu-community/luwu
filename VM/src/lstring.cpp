// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
// This code is based on Lua 5.x implementation licensed under MIT License; see lua_LICENSE.txt for details
#include "lstring.h"

#include "ldo.h"
#include "lgc.h"
#include "lmem.h"

#include "Luau/StringHash.h"

#include <string.h>

LUAU_FASTFLAG(LuwuExternalString)

unsigned int luaS_hash(const char* str, size_t len)
{
    // Note that this hashing algorithm is replicated in BytecodeBuilder.cpp, BytecodeBuilder::getStringHash
    unsigned int a = 0, b = 0;
    unsigned int h = unsigned(len);

    // hash prefix in 12b chunks (using aligned reads) with ARX based hash (LuaJIT v2.1, lookup3)
    // note that we stop at length<32 to maintain compatibility with Lua 5.1
    while (len >= 32)
    {
#define rol(x, s) ((x >> s) | (x << (32 - s)))
#define mix(u, v, w) a ^= h, a -= rol(h, u), b ^= a, b -= rol(a, v), h ^= b, h -= rol(b, w)

        // should compile into fast unaligned reads
        uint32_t block[3];
        memcpy(block, str, 12);

        a += block[0];
        b += block[1];
        h += block[2];
        mix(14, 11, 25);
        str += 12;
        len -= 12;

#undef mix
#undef rol
    }

    // original Lua 5.1 hash for compatibility (exact match when len<32)
    for (size_t i = len; i > 0; --i)
        h ^= (h << 5) + (h >> 2) + (uint8_t)str[i - 1];

    return h;
}

// Luwu: the hash `g` gives a string: Luau::fastStringHash under LuwuFastStringHash, which the VM reads when it's created,
// or luaS_hash. Upstream calls luaS_hash everywhere.
static unsigned int hashstring(global_State* g, const char* str, size_t len)
{
    return g->faststringhash ? Luau::fastStringHash(str, len) : luaS_hash(str, len);
}

static int stringbucket(unsigned int h, uint32_t saltmult, uint32_t saltadd, uint8_t hashshift)
{
    return int(uint32_t(saltmult * h + saltadd) >> hashshift);
}

static int stringbucket(const stringtable* tb, unsigned int h)
{
    return stringbucket(h, tb->saltmult, tb->saltadd, tb->hashshift);
}

static void rehashstrings(
    lua_State* L,
    int newsize,
    uint32_t saltmult,
    uint32_t saltadd
)
{
    TString** newhash = luaM_newarray(L, newsize, TString*, 0);
    stringtable* tb = &L->global->strt;
    uint8_t hashshift = uint8_t(32 - luaO_log2(unsigned(newsize)));
    for (int i = 0; i < newsize; i++)
        newhash[i] = NULL;
    // rehash
    for (int i = 0; i < tb->size; i++)
    {
        TString* p = tb->hash[i];
        while (p)
        {                            // for each node in the list
            TString* next = p->next; // save next
            unsigned int h = p->hash;
            int h1 = stringbucket(h, saltmult, saltadd, hashshift); // new position
            LUAU_ASSERT(unsigned(h1) < unsigned(newsize));
            p->next = newhash[h1]; // chain it
            newhash[h1] = p;
            p = next;
        }
    }
    luaM_freearray(L, tb->hash, tb->size, TString*, 0);
    tb->size = newsize;
    tb->hash = newhash;
    tb->saltmult = saltmult;
    tb->saltadd = saltadd;
    tb->hashshift = hashshift;
}

void luaS_resize(lua_State* L, int newsize)
{
    rehashstrings(L, newsize, L->global->strt.saltmult, L->global->strt.saltadd);
}

void luaS_sethashsalt(lua_State* L, uint32_t saltmult, uint32_t saltadd)
{
    saltmult |= 1; // the multiplier has to be odd

    stringtable* tb = &L->global->strt;

    if (tb->saltmult != saltmult || tb->saltadd != saltadd)
        rehashstrings(L, tb->size, saltmult, saltadd);
}

static TString* newlstr(lua_State* L, const char* str, size_t l, unsigned int h)
{
    if (l > MAXSSIZE)
        luaM_toobig(L, "string too big", MAXSSIZE);

    TString* ts = luaM_newgco(L, TString, sizestring(l), L->activememcat);
    luaC_init(L, ts, LUA_TSTRING);
    ts->atom = ATOM_UNDEF;
    ts->textstate = LUAU_TEXT_UNKNOWN;
    ts->carriagereturn = LUAU_CR_UNKNOWN;
    ts->hash = h;
    ts->len = unsigned(l);
    ts->is_external = 0;

    memcpy(ts->data, str, l);
    ts->data[l] = '\0'; // ending 0

    stringtable* tb = &L->global->strt;
    int bucket = stringbucket(tb, h);
    ts->next = tb->hash[bucket]; // chain new entry
    tb->hash[bucket] = ts;

    tb->nuse++;
    if (tb->nuse > cast_to(uint32_t, tb->size) && tb->size <= INT_MAX / 2)
        luaS_resize(L, tb->size * 2); // too crowded

    return ts;
}

TString* luaS_bufstart(lua_State* L, size_t size)
{
    if (size > MAXSSIZE)
        luaM_toobig(L, "string too big", MAXSSIZE);

    TString* ts = luaM_newgco(L, TString, sizestring(size), L->activememcat);
    luaC_init(L, ts, LUA_TSTRING);
    ts->atom = ATOM_UNDEF;
    ts->textstate = LUAU_TEXT_UNKNOWN;
    ts->carriagereturn = LUAU_CR_UNKNOWN;
    ts->hash = 0; // computed in luaS_buffinish
    ts->len = unsigned(size);
    ts->is_external = 0;

    ts->next = NULL;

    return ts;
}

TString* luaS_buffinish(lua_State* L, TString* ts)
{
    unsigned int h = hashstring(L->global, ts->data, ts->len);
    stringtable* tb = &L->global->strt;
    int bucket = stringbucket(tb, h);

    // search if we already have this string in the hash table
    for (TString* el = tb->hash[bucket]; el != NULL; el = el->next)
    {
        if (el->len == ts->len && memcmp(getstr(el), ts->data, ts->len) == 0)
        {
            // string may be dead
            if (isdead(L->global, obj2gco(el)))
                changewhite(obj2gco(el));

            return el;
        }
    }

    LUAU_ASSERT(ts->next == NULL);

    ts->hash = h;
    ts->data[ts->len] = '\0'; // ending 0
    ts->atom = ATOM_UNDEF;
    ts->next = tb->hash[bucket]; // chain new entry
    tb->hash[bucket] = ts;

    tb->nuse++;
    if (tb->nuse > cast_to(uint32_t, tb->size) && tb->size <= INT_MAX / 2)
        luaS_resize(L, tb->size * 2); // too crowded

    return ts;
}

// Luwu: the interned string holding `l` bytes from `str`, whose hash is `h`, or NULL when there's none. A string the GC
// found dead is revived. Upstream compares the length and then the bytes of each string in the bucket; this compares
// the hash first, so other strings in the bucket are passed over without a memcmp call.
static TString* findstr(global_State* g, const char* str, size_t l, unsigned int h)
{
    for (TString* el = g->strt.hash[stringbucket(&g->strt, h)]; el != NULL; el = el->next)
    {
        if (el->hash == h && el->len == l && memcmp(str, getstr(el), l) == 0)
        {
            // string may be dead
            if (isdead(g, obj2gco(el)))
                changewhite(obj2gco(el));
            return el;
        }
    }
    return NULL;
}

TString* luaS_newlstr(lua_State* L, const char* str, size_t l)
{
    unsigned int h = hashstring(L->global, str, l);
    TString* el = findstr(L->global, str, l, h);
    return el ? el : newlstr(L, str, l, h);
}

// Luwu: a hint to load the cache line at `p`, which does nothing where the compiler has no such builtin
#if defined(__GNUC__) || defined(__clang__)
#define prefetchline(p) __builtin_prefetch(p)
#else
#define prefetchline(p) ((void)(p))
#endif

// Luwu: luaS_newlstr for each of the `n` strings (at most LUAS_BATCH) of `lens[i]` bytes from `data[i]`, written to
// `out[i]`. The caller stores them somewhere the GC sees before anything can run a GC step.
//
// Looking a string up misses the cache twice: once on its bucket and once on the first string there. Prefetching every
// bucket and then every first string before any lookup lets those misses overlap instead of following one another. The
// prefetches are hints only. The lookups read the string table as it is then, after the strings created earlier in
// the batch and any resize they caused.
void luaS_newlstrbatch(lua_State* L, const char* const* data, const size_t* lens, int n, TString** out)
{
    LUAU_ASSERT(n >= 0 && n <= LUAS_BATCH);
    stringtable* tb = &L->global->strt;
    unsigned int hashes[LUAS_BATCH];
    for (int i = 0; i < n; i++)
    {
        hashes[i] = hashstring(L->global, data[i], lens[i]);
        prefetchline(&tb->hash[stringbucket(tb, hashes[i])]);
    }

    for (int i = 0; i < n; i++)
    {
        TString* first = tb->hash[stringbucket(tb, hashes[i])];
        if (first)
            prefetchline(first);
    }

    for (int i = 0; i < n; i++)
    {
        TString* el = findstr(L->global, data[i], lens[i], hashes[i]);
        out[i] = el ? el : newlstr(L, data[i], lens[i], hashes[i]);
    }
}

TString* luaS_newexternallstr(lua_State* L, const char* str, size_t l, void* userdata, lua_StringFree free_cb)
{
    LUAU_ASSERT(FFlag::LuwuExternalString);
    if (l > MAXSSIZE)
    {
        if (free_cb)
            free_cb(L, str, l, userdata);
        luaM_toobig(L, "external string too big", MAXSSIZE);
    }

    unsigned int h = hashstring(L->global, str, l);
    for (TString* el = L->global->strt.hash[stringbucket(&L->global->strt, h)]; el != NULL; el = el->next)
    {
        if (el->len == l && (memcmp(str, getstr(el), l) == 0))
        {
            // string may be dead
            if (isdead(L->global, obj2gco(el)))
                changewhite(obj2gco(el));
            
            // Duplicate found, we don't need the new external allocation
            if (free_cb)
                free_cb(L, str, l, userdata);
                
            return el;
        }
    }

    // Allocate just enough for the header and the ExternalStringMeta fields (using sizeof(TString)).
    // This allocation can fail with an OOM error (thrown via luaD_throw); run it protected so we can
    // still hand the external buffer back to the caller via free_cb instead of leaking it.
    struct AllocContext
    {
        TString* ts = nullptr;

        static void run(lua_State* L, void* ud)
        {
            AllocContext* ctx = static_cast<AllocContext*>(ud);
            ctx->ts = luaM_newgco(L, TString, sizeof(TString), L->activememcat);
        }
    } ctx;

    int status = luaD_rawrunprotected(L, &AllocContext::run, &ctx);
    if (status != 0)
    {
        if (free_cb)
            free_cb(L, str, l, userdata);
        luaD_throw(L, status);
    }

    TString* ts = ctx.ts;
    luaC_init(L, ts, LUA_TSTRING);
    ts->atom = ATOM_UNDEF;
    ts->textstate = LUAU_TEXT_UNKNOWN;
    ts->carriagereturn = LUAU_CR_UNKNOWN;
    ts->is_external = 1;
    ts->hash = h;
    ts->len = unsigned(l);
    
    // Set ext metadata
    ts->ext.dataptr = (char*)str;
    ts->ext.free_cb = free_cb;
    ts->ext.userdata = userdata;

    // Account for external memory
    L->global->totalbytes += l;
    L->global->memcatbytes[L->activememcat] += l;

    stringtable* tb = &L->global->strt;
    int bucket = stringbucket(tb, h);
    ts->next = tb->hash[bucket]; // chain new entry
    tb->hash[bucket] = ts;

    tb->nuse++;
    if (tb->nuse > cast_to(uint32_t, tb->size) && tb->size <= INT_MAX / 2)
        luaS_resize(L, tb->size * 2); // too crowded

    return ts;
}

static bool unlinkstr(lua_State* L, TString* ts)
{
    global_State* g = L->global;

    TString** p = &g->strt.hash[stringbucket(&g->strt, ts->hash)];

    while (TString* curr = *p)
    {
        if (curr == ts)
        {
            *p = curr->next;
            return true;
        }
        else
        {
            p = &curr->next;
        }
    }

    return false;
}

void luaS_free(lua_State* L, TString* ts, lua_Page* page)
{
    if (unlinkstr(L, ts))
        L->global->strt.nuse--;
    else
        LUAU_ASSERT(ts->next == NULL); // orphaned string buffer

    if (!tsisinline(ts))
    {
        if (ts->ext.free_cb)
            ts->ext.free_cb(L, ts->ext.dataptr, ts->len, ts->ext.userdata);
        
        L->global->totalbytes -= ts->len;
        L->global->memcatbytes[ts->memcat] -= ts->len;
        
        luaM_freegco(L, ts, sizeof(TString), ts->memcat, page);
    }
    else
    {
        luaM_freegco(L, ts, sizestring(ts->len), ts->memcat, page);
    }
}

bool luaS_startswith(const char* s, size_t len, const char* needle, size_t needlelen)
{
    return needlelen <= len && memcmp(s, needle, needlelen) == 0;
}

bool luaS_endswith(const char* s, size_t len, const char* needle, size_t needlelen)
{
    return needlelen <= len && memcmp(s + len - needlelen, needle, needlelen) == 0;
}

bool luaS_contains(const char* s, size_t len, const char* needle, size_t needlelen)
{
    if (needlelen == 0)
        return true;

    if (needlelen > len)
        return false;

    // memchr finds each candidate for the first byte; memcmp checks the rest
    const char* last = s + (len - needlelen);
    for (const char* candidate = s; candidate <= last; candidate++)
    {
        candidate = (const char*)memchr(candidate, needle[0], last - candidate + 1);
        if (!candidate)
            return false;

        if (memcmp(candidate, needle, needlelen) == 0)
            return true;
    }

    return false;
}
