// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
// This code is based on Lua 5.x implementation licensed under MIT License; see lua_LICENSE.txt for details
#include "lclass.h"
#include "linteger.h"
#include "lvm.h"

#include "lstate.h"
#include "ltable.h"
#include "lfunc.h"
#include "lobject.h"
#include "lstring.h"
#include "ltag.h"
#include "lvector.h"

#include "lgc.h"
#include "lmem.h"
#include "lbytecode.h"
#include "lapi.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>


template<typename T>
struct TempBuffer
{
    lua_State* L;
    T* data;
    size_t count;

    TempBuffer()
        : L(NULL)
        , data(NULL)
        , count(0)
    {
    }

    TempBuffer(const TempBuffer&) = delete;
    TempBuffer(TempBuffer&&) = delete;

    TempBuffer& operator=(const TempBuffer&) = delete;
    TempBuffer& operator=(TempBuffer&&) = delete;

    ~TempBuffer() noexcept
    {
        if (data)
            luaM_freearray(L, data, count, T, 0);
    }

    void allocate(lua_State* L, size_t count)
    {
        LUAU_ASSERT(this->L == nullptr);
        this->L = L;
        this->data = luaM_newarray(L, count, T, 0);
        this->count = count;
    }

    T& operator[](size_t index)
    {
        LUAU_ASSERT(index < count);
        return data[index];
    }
};

void luaV_getimport(lua_State* L, LuaTable* env, TValue* k, StkId res, uint32_t id, bool propagatenil)
{
    int count = id >> 30;
    LUAU_ASSERT(count > 0);

    int id0 = int(id >> 20) & 1023;
    int id1 = int(id >> 10) & 1023;
    int id2 = int(id) & 1023;

    // after the first call to luaV_gettable, res may be invalid, and env may (sometimes) be garbage collected
    // we take care to not use env again and to restore res before every consecutive use
    ptrdiff_t resp = savestack(L, res);

    // global lookup for id0
    TValue g;
    sethvalue(L, &g, env);
    luaV_gettable(L, &g, &k[id0], res);

    // table lookup for id1
    if (count < 2)
        return;

    res = restorestack(L, resp);
    if (!propagatenil || !ttisnil(res))
        luaV_gettable(L, res, &k[id1], res);

    // table lookup for id2
    if (count < 3)
        return;

    res = restorestack(L, resp);
    if (!propagatenil || !ttisnil(res))
        luaV_gettable(L, res, &k[id2], res);
}

template<typename T>
static T read(const char* data, size_t size, size_t& offset)
{
    T result;
    memcpy(&result, data + offset, sizeof(T));
    offset += sizeof(T);

    return result;
}

static unsigned int readVarInt(const char* data, size_t size, size_t& offset)
{
    unsigned int result = 0;
    unsigned int shift = 0;

    uint8_t byte;

    do
    {
        byte = read<uint8_t>(data, size, offset);
        result |= (byte & 127) << shift;
        shift += 7;
    } while (byte & 128);

    return result;
}

static uint64_t readVarInt64(const char* data, size_t size, size_t& offset)
{
    uint64_t result = 0;
    unsigned int shift = 0;

    uint8_t byte;

    do
    {
        byte = read<uint8_t>(data, size, offset);
        result |= ((uint64_t)(byte & 127)) << shift;
        shift += 7;
    } while (byte & 128);

    return result;
}

static TString* readString(TempBuffer<TString*>& strings, const char* data, size_t size, size_t& offset)
{
    unsigned int id = readVarInt(data, size, offset);

    return id == 0 ? NULL : strings[id - 1];
}

static void resolveImportSafe(lua_State* L, LuaTable* env, TValue* k, uint32_t id)
{
    struct ResolveImport
    {
        TValue* k;
        uint32_t id;

        static void run(lua_State* L, void* ud)
        {
            ResolveImport* self = static_cast<ResolveImport*>(ud);

            // note: we call getimport with nil propagation which means that accesses to table chains like A.B.C will resolve in nil
            // this is technically not necessary but it reduces the number of exceptions when loading scripts that rely on getfenv/setfenv for global
            // injection
            // allocate a stack slot so that we can do table lookups
            luaD_checkstack(L, 1);
            setnilvalue(L->top);
            L->top++;

            luaV_getimport(L, L->gt, self->k, L->top - 1, self->id, /* propagatenil= */ true);
        }
    };

    ResolveImport ri = {k, id};
    if (L->gt->safeenv)
    {
        // luaD_pcall will make sure that if any C/Lua calls during import resolution fail, the thread state is restored back
        int oldTop = lua_gettop(L);
        int status = luaD_pcall(L, &ResolveImport::run, &ri, savestack(L, L->top), 0);
        LUAU_ASSERT(oldTop + 1 == lua_gettop(L)); // if an error occurred, luaD_pcall saves it on stack

        if (status != 0)
        {
            // replace error object with nil
            setnilvalue(L->top - 1);
        }
    }
    else
    {
        setnilvalue(L->top);
        L->top++;
    }
}

// Calls visit(uint8_t& tag) on every type tag in a proto's type info (argument, upvalue and local types),
// skipping the bytes around them.
template<typename F>
static void visitTypeTags(char* data, size_t size, F&& visit)
{
    size_t offset = 0;

    uint32_t typeSize = readVarInt(data, size, offset);
    uint32_t upvalCount = readVarInt(data, size, offset);
    uint32_t localCount = readVarInt(data, size, offset);

    if (typeSize != 0)
    {
        uint8_t* types = (uint8_t*)data + offset;

        // Skip two bytes of function type introduction
        for (uint32_t i = 2; i < typeSize; i++)
            visit(types[i]);

        offset += typeSize;
    }

    if (upvalCount != 0)
    {
        uint8_t* types = (uint8_t*)data + offset;

        for (uint32_t i = 0; i < upvalCount; i++)
            visit(types[i]);

        offset += upvalCount;
    }

    for (uint32_t i = 0; i < localCount; i++)
    {
        visit(*(uint8_t*)(data + offset));

        offset += 2;
        readVarInt(data, size, offset);
        readVarInt(data, size, offset);
    }

    LUAU_ASSERT(offset == size);
}

static void remapUserdataTypes(char* data, size_t size, uint8_t* userdataRemapping, uint32_t count)
{
    visitTypeTags(
        data,
        size,
        [&](uint8_t& tag)
        {
            // an optional userdata type (T?) is remapped too, keeping its optional bit (upstream 0.740, LuauLoadRemapOptionalUserdata)
            uint8_t optional = tag & LBC_TYPE_OPTIONAL_BIT;
            uint32_t index = uint32_t((tag & ~LBC_TYPE_OPTIONAL_BIT) - LBC_TYPE_TAGGED_USERDATA_BASE);

            if (index < count)
                tag = userdataRemapping[index] | optional;
        }
    );
}

// Luwu bytecode versioning: what a blob's header says it contains. The loader checks these, never a raw
// version number. A version number must not imply every feature below it, and legacy and Luwu bytecode each
// decide their own features.
struct BytecodeFeatures
{
    // Upstream-numbered Luau bytecode (LBC_VERSION_MIN..LBC_VERSION_MAX), rather than Luwu bytecode
    bool legacy = false;
    // Proto::flags and type information
    bool typeInfo = false;
    bool feedbackVector = false;
    bool protoSizePrefix = false;
    bool inlineCost = false;
    // Luwu try expressions: each function's protected ranges, after its inlining cost
    bool tryRanges = false;
    // The calls the compiler inlined
    bool inlineSites = false;
};

static BytecodeFeatures getLegacyFeatures(uint8_t version)
{
    BytecodeFeatures features;
    features.legacy = true;
    features.typeInfo = version >= 4;
    features.feedbackVector = version >= 11;
    features.protoSizePrefix = version >= 12;
    features.inlineCost = version >= 12;
    return features;
}

static BytecodeFeatures getLuwuFeatures(uint8_t luwuVersion)
{
    BytecodeFeatures features;
    features.typeInfo = true;
    features.feedbackVector = true;
    features.protoSizePrefix = true;
    features.inlineCost = true;
    features.tryRanges = luwuVersion == LWBC_VERSION_WIP;
    features.inlineSites = luwuVersion == LWBC_VERSION_WIP;
    return features;
}

// Luwu bytecode versioning: what upstream Luau put in the versions it numbered after LBC_VERSION_MAX, to name them when refusing them
static const char* getUpstreamVersionContents(uint8_t version)
{
    switch (version)
    {
    case 13:
        return "double-precision vector constants";
    case 14:
        return "FASTPCALL";
    case 100:
        return "upstream Luau's work-in-progress classes";
    default:
        return nullptr;
    }
}

// Luwu bytecode versioning: for a proto loaded as legacy bytecode, the first opcode or builtin id in its
// code that legacy bytecode never contained, if any
struct LegacyCodeViolation
{
    const char* what;
    int value;
};

static LegacyCodeViolation findNonLegacyCode(const Proto* p)
{
    for (const Instruction* pc = p->code; pc < p->code + p->sizecode;)
    {
        int op = LUAU_INSN_OP(*pc);

        if (op > LBC_LEGACY_LAST_OPCODE)
            return {"opcode", op};

        bool isFastcall = op == LOP_FASTCALL || op == LOP_FASTCALL1 || op == LOP_FASTCALL2 || op == LOP_FASTCALL2K || op == LOP_FASTCALL3;

        if (isFastcall && LUAU_INSN_A(*pc) > LBC_LEGACY_LAST_BUILTIN)
            return {"builtin function id", int(LUAU_INSN_A(*pc))};

        pc += Luau::getOpLength(LuauOpcode(op));
    }

    return {nullptr, 0};
}

// Luwu bytecode versioning: for a proto loaded as legacy bytecode, the first type tag in its type info that
// legacy bytecode never contained, or -1
static int findNonLegacyTypeTag(Proto* p)
{
    int found = -1;

    visitTypeTags(
        (char*)p->typeinfo,
        p->sizetypeinfo,
        [&](uint8_t& tag)
        {
            int base = tag & ~LBC_TYPE_OPTIONAL_BIT;
            bool isTaggedUserdata = base >= LBC_TYPE_TAGGED_USERDATA_BASE && base < LBC_TYPE_TAGGED_USERDATA_END;
            bool isLegacy = base <= LBC_LEGACY_LAST_TYPE || base == LBC_TYPE_ANY || isTaggedUserdata;

            if (!isLegacy && found < 0)
                found = tag;
        }
    );

    return found;
}

// Pushes "<chunk id>: <message>" and returns 1, the way loadsafe reports every error
static int pushLoadError(lua_State* L, const char* chunkname, const char* fmt, ...)
{
    char chunkbuf[LUA_IDSIZE];
    const char* chunkid = luaO_chunkid(chunkbuf, sizeof(chunkbuf), chunkname, strlen(chunkname));

    char message[256];
    va_list args;
    va_start(args, fmt);
    vsnprintf(message, sizeof(message), fmt, args);
    va_end(args);

    lua_pushfstring(L, "%s: %s", chunkid, message);
    return 1;
}

// Luwu table presizing: lists the NEWTABLE instructions of `p` that make an empty table, in code order, for
// luaH_newatsite. Fills `sites` when it isn't NULL, and returns how many there are.
// Spare array slots change the length `#` finds in a table with a nil in the middle. `{ 1, x, 3 }` and `{ ... }` start at
// the size of their list for that reason.
static int findtablesites(Proto* p, TableSite* sites)
{
    int count = 0;
    int lastsite[256]; // the last site that wrote each register, or -1
    memset(lastsite, -1, sizeof(lastsite));

    for (int pc = 0; pc < p->sizecode; pc += Luau::getOpLength(LuauOpcode(LUAU_INSN_OP(p->code[pc]))))
    {
        Instruction insn = p->code[pc];
        int reg = LUAU_INSN_A(insn);

        if (LUAU_INSN_OP(insn) == LOP_NEWTABLE)
        {
            lastsite[reg] = -1;

            // the compiler already knows how long this table gets
            if (p->code[pc + 1] != 0)
                continue;

            if (sites)
            {
                sites[count].pc = uint32_t(pc);
                sites[count].arrayhint = 0;
                sites[count].last = NULL;
            }
            lastsite[reg] = count++;
        }
        else if (LUAU_INSN_OP(insn) == LOP_SETLIST && sites && lastsite[reg] >= 0)
        {
            // `{ ... }` has no size in its NEWTABLE: SETLIST gives it one
            sites[lastsite[reg]].arrayhint = kTableSiteNeverPresized;
        }
    }
    return count;
}

static void maketablesites(lua_State* L, Proto* p)
{
    int count = findtablesites(p, NULL);
    if (count == 0)
        return;
    p->tablesites = luaM_newarray(L, count, TableSite, p->memcat);
    p->sizetablesites = count;
    findtablesites(p, p->tablesites);
}

static int loadsafe(
    lua_State* L,
    TempBuffer<TString*>& strings,
    TempBuffer<Proto*>& protos,
    const char* chunkname,
    const char* data,
    size_t size,
    int env
)
{
    size_t offset = 0;

    uint8_t version = read<uint8_t>(data, size, offset);


    // 0 means the rest of the bytecode is the error message
    if (version == 0)
    {
        char chunkbuf[LUA_IDSIZE];
        const char* chunkid = luaO_chunkid(chunkbuf, sizeof(chunkbuf), chunkname, strlen(chunkname));
        lua_pushfstring(L, "%s%.*s", chunkid, int(size - offset), data + offset);
        return 1;
    }

    // Luwu bytecode versioning: upstream reads only its own version number here; see "Luwu bytecode version history" in Bytecode.h
    BytecodeFeatures features;

    if (version == LWBC_MAGIC)
    {
        uint8_t luwuVersion = read<uint8_t>(data, size, offset);
        bool isKnownLuwuVersion = (luwuVersion >= LWBC_VERSION_MIN && luwuVersion <= LWBC_VERSION_MAX) || luwuVersion == LWBC_VERSION_WIP;

        if (!isKnownLuwuVersion)
            return pushLoadError(
                L,
                chunkname,
                "Luwu bytecode version %d is newer than this Luwu loads (versions %d..%d and %d); recompile it from source",
                luwuVersion,
                LWBC_VERSION_MIN,
                LWBC_VERSION_MAX,
                LWBC_VERSION_WIP
            );

        features = getLuwuFeatures(luwuVersion);
    }
    else if (version >= LBC_VERSION_MIN && version <= LBC_VERSION_MAX)
    {
        features = getLegacyFeatures(version);
    }
    else if (version > LBC_VERSION_MAX)
    {
        const char* contents = getUpstreamVersionContents(version);

        return pushLoadError(
            L,
            chunkname,
            "Luau bytecode version %d%s%s%s comes from a newer upstream Luau; Luwu loads Luau bytecode versions %d..%d and Luwu bytecode",
            version,
            contents ? " (" : "",
            contents ? contents : "",
            contents ? ")" : "",
            LBC_VERSION_MIN,
            LBC_VERSION_MAX
        );
    }
    else
    {
        return pushLoadError(
            L, chunkname, "bytecode version mismatch (expected [%d..%d] or Luwu bytecode, got %d)", LBC_VERSION_MIN, LBC_VERSION_MAX, version
        );
    }

    uint8_t typesversion = 0;

    if (features.typeInfo)
    {
        typesversion = read<uint8_t>(data, size, offset);

        if (typesversion < LBC_TYPE_VERSION_MIN || typesversion > LBC_TYPE_VERSION_MAX)
            return pushLoadError(
                L, chunkname, "bytecode type version mismatch (expected [%d..%d], got %d)", LBC_TYPE_VERSION_MIN, LBC_TYPE_VERSION_MAX, typesversion
            );
    }

    // env is 0 for current environment and a stack index otherwise
    LuaTable* envt = (env == 0) ? L->gt : hvalue(luaA_toobject(L, env));

    TString* source = luaS_new(L, chunkname);

    // string table
    unsigned int stringCount = readVarInt(data, size, offset);
    strings.allocate(L, stringCount);

    for (unsigned int i = 0; i < stringCount; ++i)
    {
        unsigned int length = readVarInt(data, size, offset);

        strings[i] = luaS_newlstr(L, data + offset, length);
        offset += length;
    }

    // userdata type remapping table
    // for unknown userdata types, the entry will remap to common 'userdata' type
    const uint32_t userdataTypeLimit = LBC_TYPE_TAGGED_USERDATA_END - LBC_TYPE_TAGGED_USERDATA_BASE;
    uint8_t userdataRemapping[userdataTypeLimit];

    if (typesversion == 3)
    {
        memset(userdataRemapping, LBC_TYPE_USERDATA, userdataTypeLimit);

        uint8_t index = read<uint8_t>(data, size, offset);

        while (index != 0)
        {
            TString* name = readString(strings, data, size, offset);

            if (uint32_t(index - 1) < userdataTypeLimit)
            {
                if (auto cb = L->global->ecb.gettypemapping)
                    userdataRemapping[index - 1] = cb(L, getstr(name), name->len);
            }

            index = read<uint8_t>(data, size, offset);
        }
    }

    // proto table
    unsigned int protoCount = readVarInt(data, size, offset);
    protos.allocate(L, protoCount);

    for (unsigned int i = 0; i < protoCount; ++i)
    {
        uint32_t protoSize = 0;
        if (features.protoSizePrefix)
            protoSize = readVarInt(data, size, offset);
        size_t protoStartOffset = offset;
        Proto* p = luaF_newproto(L);
        p->source = source;
        p->bytecodeid = int(i);
        p->funid = L->global->lastprotoid == 0 ? 0 : L->global->lastprotoid++;

        p->maxstacksize = read<uint8_t>(data, size, offset);
        p->numparams = read<uint8_t>(data, size, offset);
        p->nups = read<uint8_t>(data, size, offset);
        p->is_vararg = read<uint8_t>(data, size, offset);

        if (features.typeInfo)
        {
            p->flags = read<uint8_t>(data, size, offset);

            if (typesversion == 1)
            {
                uint32_t typesize = readVarInt(data, size, offset);

                if (typesize)
                {
                    uint8_t* types = (uint8_t*)data + offset;

                    LUAU_ASSERT(typesize == unsigned(2 + p->numparams));
                    LUAU_ASSERT(types[0] == LBC_TYPE_FUNCTION);
                    LUAU_ASSERT(types[1] == p->numparams);

                    // transform v1 into v2 format
                    int headersize = typesize > 127 ? 4 : 3;

                    p->typeinfo = luaM_newarray(L, headersize + typesize, uint8_t, p->memcat);
                    p->sizetypeinfo = headersize + typesize;

                    if (headersize == 4)
                    {
                        p->typeinfo[0] = (typesize & 127) | (1 << 7);
                        p->typeinfo[1] = typesize >> 7;
                        p->typeinfo[2] = 0;
                        p->typeinfo[3] = 0;
                    }
                    else
                    {
                        p->typeinfo[0] = uint8_t(typesize);
                        p->typeinfo[1] = 0;
                        p->typeinfo[2] = 0;
                    }

                    memcpy(p->typeinfo + headersize, types, typesize);
                }

                offset += typesize;
            }
            else if (typesversion == 2 || typesversion == 3)
            {
                uint32_t typesize = readVarInt(data, size, offset);

                if (typesize)
                {
                    uint8_t* types = (uint8_t*)data + offset;

                    p->typeinfo = luaM_newarray(L, typesize, uint8_t, p->memcat);
                    p->sizetypeinfo = typesize;
                    memcpy(p->typeinfo, types, typesize);
                    offset += typesize;

                    if (typesversion == 3)
                    {
                        remapUserdataTypes((char*)(uint8_t*)p->typeinfo, p->sizetypeinfo, userdataRemapping, userdataTypeLimit);
                    }
                }
            }
        }

        const int sizecode = readVarInt(data, size, offset);
        p->code = luaM_newarray(L, sizecode, Instruction, p->memcat);
        p->sizecode = sizecode;

        for (int j = 0; j < p->sizecode; ++j)
            p->code[j] = read<uint32_t>(data, size, offset);

        p->codeentry = p->code;

        maketablesites(L, p);

        if (features.legacy)
        {
            LegacyCodeViolation violation = findNonLegacyCode(p);

            if (violation.what)
                return pushLoadError(
                    L,
                    chunkname,
                    "Luau bytecode version %d uses %s %d, which Luau bytecode up to version %d doesn't have; recompile it from source",
                    version,
                    violation.what,
                    violation.value,
                    LBC_VERSION_MAX
                );

            int tag = p->typeinfo ? findNonLegacyTypeTag(p) : -1;

            if (tag >= 0)
                return pushLoadError(
                    L,
                    chunkname,
                    "Luau bytecode version %d uses type tag %d, which Luau bytecode up to version %d doesn't have; recompile it from source",
                    version,
                    tag,
                    LBC_VERSION_MAX
                );
        }

        const int sizek = readVarInt(data, size, offset);
        p->k = luaM_newarray(L, sizek, TValue, p->memcat);
        p->sizek = sizek;

        // Initialize the constants to nil to ensure they have a valid state
        // in the event that some operation in the following loop fails with
        // an exception.
        for (int j = 0; j < p->sizek; ++j)
        {
            setnilvalue(&p->k[j]);
        }

        for (int j = 0; j < p->sizek; ++j)
        {
            switch (read<uint8_t>(data, size, offset))
            {
            case LBC_CONSTANT_NIL:
                // All constants have already been pre-initialized to nil
                break;

            case LBC_CONSTANT_BOOLEAN:
            {
                uint8_t v = read<uint8_t>(data, size, offset);
                setbvalue(&p->k[j], v);
                break;
            }

            case LBC_CONSTANT_NUMBER:
            {
                double v = read<double>(data, size, offset);
                setnvalue(&p->k[j], v);
                break;
            }

            case LBC_CONSTANT_VECTOR:
            {
                float x = read<float>(data, size, offset);
                float y = read<float>(data, size, offset);
                float z = read<float>(data, size, offset);
                float w = read<float>(data, size, offset);
                (void)w;
                setvvalue(L, &p->k[j], x, y, z, w);
                break;
            }

            case LBC_CONSTANT_VECTORD:
            {
                double x = read<double>(data, size, offset);
                double y = read<double>(data, size, offset);
                double z = read<double>(data, size, offset);
                double w = read<double>(data, size, offset);
                (void)w;
                setvvalue(L, &p->k[j], x, y, z, w);
                break;
            }

            case LBC_CONSTANT_STRING:
            {
                TString* v = readString(strings, data, size, offset);
                setsvalue(L, &p->k[j], v);
                break;
            }

            case LBC_CONSTANT_IMPORT:
            {
                uint32_t iid = read<uint32_t>(data, size, offset);
                resolveImportSafe(L, envt, p->k, iid);
                setobj(L, &p->k[j], L->top - 1);
                L->top--;
                break;
            }

            case LBC_CONSTANT_TABLE:
            {
                int keys = readVarInt(data, size, offset);
                LuaTable* h = luaH_new(L, 0, keys);
                for (int i = 0; i < keys; ++i)
                {
                    int key = readVarInt(data, size, offset);
                    TValue* val = luaH_set(L, h, &p->k[key]);
                    setnvalue(val, 0.0);
                }
                sethvalue(L, &p->k[j], h);
                break;
            }

            case LBC_CONSTANT_TABLE_WITH_CONSTANTS:
            {
                uint32_t keys = readVarInt(data, size, offset);
                LuaTable* h = luaH_new(L, 0, keys);

                TempBuffer<int32_t> nilKeys;
                nilKeys.allocate(L, keys);
                size_t nilKeysSize = 0;

                for (uint32_t i = 0; i < keys; ++i)
                {
                    int32_t key = readVarInt(data, size, offset);
                    TValue* val = luaH_set(L, h, &p->k[key]);
                    int32_t constantIdx = read<int32_t>(data, size, offset);
                    if (constantIdx >= 0)
                    {
                        TValue* constant = &p->k[constantIdx];
                        if (ttisnil(constant))
                        {
                            nilKeys[nilKeysSize++] = key;
                        }
                        else
                        {
                            setobj2t(L, val, constant);
                            luaC_barriert(L, h, constant);
                            continue;
                        }
                    }
                    setnvalue(val, 0.0);
                }

                for (size_t idx = 0; idx < nilKeysSize; idx++)
                {
                    int32_t key = nilKeys[idx];
                    TValue* val = luaH_set(L, h, &p->k[key]);
                    setnilvalue(val);
                }

                sethvalue(L, &p->k[j], h);
                break;
            }

            case LBC_CONSTANT_CLOSURE:
            {
                uint32_t fid = readVarInt(data, size, offset);
                Closure* cl = luaF_newLclosure(L, protos[fid]->nups, envt, protos[fid]);
                cl->preload = (cl->nupvalues > 0);
                setclvalue(L, &p->k[j], cl);
                break;
            }

            case LBC_CONSTANT_CLASS_SHAPE:
            {
                if (features.legacy)
                    return pushLoadError(
                        L,
                        chunkname,
                        "Luau bytecode version %d contains classes, which Luwu only loads from Luwu bytecode (upstream Luau's experimental "
                        "classes are a different design); recompile it from source",
                        version
                    );

                uint32_t cnid = readVarInt(data, size, offset);
                TValue* classname = &p->k[cnid];
                LUAU_ASSERT(ttisstring(classname));
                uint32_t numProperties = readVarInt(data, size, offset);
                uint32_t numMethods = readVarInt(data, size, offset);
                uint32_t numMembers = numMethods + numProperties;
                uint32_t shapeFlags = readVarInt(data, size, offset);

                TString* initName = luaS_newlstr(L, "__init", 6);
                bool hasCustomInit = false;
                size_t peekOffset = offset;
                bool hasConstDefaults = false;
                bool hasPrimaryInit = false;

                for (uint32_t idx = 0; idx < numMembers; idx++)
                {
                    uint32_t mid = readVarInt(data, size, peekOffset);
                    uint32_t flags = readVarInt(data, size, peekOffset);
                    bool isInit = tsvalue(&p->k[mid]) == initName;
                    hasCustomInit |= isInit;
                    hasPrimaryInit |= isInit && (flags & LBC_CLASSMEMBER_PRIMARYINIT) != 0;

                    // a constant default is stored inline right after its field's flags; on a function, the same bit
                    // is LBC_CLASSMEMBER_TAKESCLASS
                    if (idx < numProperties && (flags & LBC_CLASSMEMBER_CONSTDEFAULT))
                    {
                        readVarInt(data, size, peekOffset);
                        hasConstDefaults = true;
                    }

                    // so is a field's position
                    if (idx < numProperties && (flags & LBC_CLASSMEMBER_POSITIONAL))
                        readVarInt(data, size, peekOffset);
                }

                // A class without a custom `__init` still has an `__init` member, which only exists to
                // be refused by name (luaR_sealclassshape); its slot stays nil.
                uint32_t numStaticWithInit = hasCustomInit ? numMethods : numMethods + 1;

                // The class owns its shape buffers from here on, so nothing leaks if a later allocation fails.
                LuauClass* lco = luaR_newclass(L, tsvalue(classname), numProperties, numStaticWithInit, hasConstDefaults);
                // Luwu Traits (rfcs/classes/traits.md): read by luaR_sealclassshape below
                lco->istrait = (shapeFlags & LBC_CLASSSHAPE_TRAIT) != 0;
                lco->traitspending = (shapeFlags & LBC_CLASSSHAPE_IMPLEMENTS) != 0;
                // Luwu Enums (rfcs/nested-declarations.md): read by luaR_collecttraits
                lco->isenum = (shapeFlags & LBC_CLASSSHAPE_ENUM) != 0;
                lco->issealed = (shapeFlags & LBC_CLASSSHAPE_SEALED) != 0;
                lco->isvariant = (shapeFlags & LBC_CLASSSHAPE_VARIANT) != 0;


                // A reserved `__init` goes before the members only the class value can read (luaR_isclassonly),
                // which the compiler writes last, so those stay at the end.
                uint32_t memberOffset = 0;
                bool initPlaced = hasCustomInit;
                // the index of the member the reserved `__init` was placed before, which shifts its offset and every
                // later member's by one
                uint32_t reservedInitIdx = hasCustomInit ? UINT32_MAX : numMembers;

                auto placeReservedInit = [&]()
                {
                    lco->offsettomember[memberOffset] = initName;
                    lco->memberflags[memberOffset] = 0;
                    TValue* val = luaH_setstr(L, lco->memberstooffset, initName);
                    setnvalue(val, memberOffset);
                    memberOffset++;
                    initPlaced = true;
                };

                // Members are written properties-first, so each member's runtime offset is its index here, past a
                // reserved `__init`.
                for (uint32_t idx = 0; idx < numMembers; idx++)
                {
                    uint32_t mid = readVarInt(data, size, offset);
                    TValue* memberName = &p->k[mid];
                    LUAU_ASSERT(ttisstring(memberName));
                    uint32_t flags = uint32_t(readVarInt(data, size, offset));

                    if (!initPlaced && luaR_isclassonly(flags))
                    {
                        reservedInitIdx = idx;
                        placeReservedInit();
                    }

                    // Luwu Traits (rfcs/classes/traits.md): the class's slot for its value of a trait's per-object scoped
                    // field has no name, so no read by name reaches it (LBC_NEWCLASSMEMBER_QUALIFIEDFIELD)
                    bool unnamed = idx < numProperties && (flags & LBC_CLASSMEMBER_SCOPED);

                    lco->offsettomember[memberOffset] = unnamed ? NULL : tsvalue(memberName);
                    lco->memberflags[memberOffset] = flags;

                    if (idx < numProperties && (flags & LBC_CLASSMEMBER_CONSTDEFAULT))
                    {
                        uint32_t did = readVarInt(data, size, offset);
                        LUAU_ASSERT(lco->memberdefaults && idx < numProperties);
                        // a constant field default; its own constant is written before the shape, so it's
                        // already loaded
                        setobj(L, &lco->memberdefaults[memberOffset], &p->k[did]);
                    }

                    if (idx < numProperties && (flags & LBC_CLASSMEMBER_POSITIONAL))
                    {
                        uint32_t position = readVarInt(data, size, offset);
                        LUAU_ASSERT(position < 255);
                        luaR_setmemberposition(L, lco, memberOffset, int(position) + 1);
                    }

                    // Luwu Traits (rfcs/classes/traits.md): a static member may share an object field's name, and a scoped
                    // member an unscoped one's
                    if (!unnamed)
                        luaR_mapmembername(
                            L,
                            lco->memberstooffset,
                            &lco->staticshadows,
                            &lco->scopedtooffset,
                            tsvalue(memberName),
                            memberOffset,
                            lco->memberflags,
                            numProperties
                        );
                    memberOffset++;
                }

                if (!initPlaced)
                    placeReservedInit();

                // Luwu Traits (rfcs/classes/traits.md): who may provide the trait's expected members
                if (shapeFlags & LBC_CLASSSHAPE_EXPECTTARGETS)
                {
                    lco->expecttargets = luaM_newarray(L, lco->numberofallmembers, uint8_t, lco->memcat);
                    memset(lco->expecttargets, 0, lco->numberofallmembers * sizeof(uint8_t));

                    uint32_t numTargets = readVarInt(data, size, offset);
                    for (uint32_t t = 0; t < numTargets; t++)
                    {
                        uint32_t idx = readVarInt(data, size, offset);
                        uint8_t target = read<uint8_t>(data, size, offset);
                        uint32_t memberOff = idx >= reservedInitIdx ? idx + 1 : idx;
                        LUAU_ASSERT(memberOff < lco->numberofallmembers);
                        lco->expecttargets[memberOff] = target;
                    }
                }

                // Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): the field each
                // primary constructor parameter fills
                if (shapeFlags & LBC_CLASSSHAPE_PARAMETERS)
                {
                    int numParameters = int(readVarInt(data, size, offset));
                    lco->numberofparameters = numParameters;
                    if (numParameters > 0)
                        lco->parametermembers = luaM_newarray(L, numParameters, uint32_t, lco->memcat);

                    for (int i = 0; i < numParameters; i++)
                    {
                        uint32_t idx = readVarInt(data, size, offset);
                        LUAU_ASSERT(idx < numProperties);
                        lco->parametermembers[i] = idx >= reservedInitIdx ? idx + 1 : idx;
                    }
                }

                // Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): the positions of
                // the members in static slots
                if (shapeFlags & LBC_CLASSSHAPE_STATICPOSITIONS)
                {
                    uint32_t numPositions = readVarInt(data, size, offset);
                    for (uint32_t i = 0; i < numPositions; i++)
                    {
                        uint32_t idx = readVarInt(data, size, offset);
                        uint32_t position = readVarInt(data, size, offset);
                        uint32_t memberOff = idx >= reservedInitIdx ? idx + 1 : idx;
                        LUAU_ASSERT(memberOff < lco->numberofallmembers && position < 255);
                        luaR_setmemberposition(L, lco, memberOff, int(position) + 1);
                    }
                }

                luaR_buildpositions(L, lco, hasPrimaryInit && !lco->istrait);

                // Luwu Tags (rfcs/tags.md): its field is the first property, when it has one
                if (shapeFlags & LBC_CLASSSHAPE_TAG)
                {
                    TString* field = numProperties > 0 ? lco->offsettomember[0] : NULL;
                    lco->tagid = luaY_register(L, lco->name, field, lco, /* pinned= */ false);
                    L->global->tags[lco->tagid].hidden = (shapeFlags & LBC_CLASSSHAPE_HIDDENTAG) != 0;
                }

                luaR_sealclassshape(L, lco);
                setclassvalue(L, &p->k[j], lco);
                break;
            }

            case LBC_CONSTANT_INTEGER:
            {
                uint8_t signAndMode = read<uint8_t>(data, size, offset);
                bool isNegative = signAndMode & 1;
                uint8_t mode = signAndMode >> 1;
                LUAU_ASSERT(mode <= IntegerMode_U64);
                uint64_t magnitude = readVarInt64(data, size, offset);
                int64_t val = isNegative ? (int64_t)(~magnitude + 1) : (int64_t)magnitude;
                setintegersmi(&p->k[j], val, (IntegerMode)mode);
                break;
            }

            case LBC_CONSTANT_INTEGER_HEAP:
            {
                // Luwu Integers (rfcs/integers.md): only a dynamically-sized integer can be a bigint, so the mode byte is
                // always IntegerMode_Dynamic
                if (read<uint8_t>(data, size, offset) != IntegerMode_Dynamic)
                    LUAU_ASSERT(!"A bigint constant must be dynamically-sized");

                uint32_t sid = readVarInt(data, size, offset);
                if (sid == 0 || sid > strings.count)
                    LUAU_ASSERT(!"String ID is out of bounds");

                if (!luaZ_fromdecimal(L, &p->k[j], getstr(strings.data[sid - 1]), /* interruptible= */ false))
                    LUAU_ASSERT(!"A bigint constant must be written in decimal");
                break;
            }

            case LBC_CONSTANT_TAG:
            {
                // Luwu Tags (rfcs/tags.md): loading a chunk declares its top-level tags, each load anew. In a function or
                // block, the constant is what LOP_DECLARETAG makes new tags like.
                uint32_t nameid = readVarInt(data, size, offset);
                uint32_t fieldid = readVarInt(data, size, offset);
                LUAU_ASSERT(nameid >= 1 && nameid <= strings.count && fieldid <= strings.count);

                TString* field = fieldid ? strings.data[fieldid - 1] : NULL;
                int id = luaY_register(L, strings.data[nameid - 1], field, NULL, /* pinned= */ false);
                luaY_settag(L, &p->k[j], id, NULL);
                break;
            }

            default:
                LUAU_ASSERT(!"Unexpected constant kind");
            }
        }

        for (Instruction* instruction = p->code; instruction < p->code + p->sizecode;)
        {
            int targetOp = -1;

            switch (LUAU_INSN_OP(*instruction))
            {
            case LOP_GETTABLEKS:
                targetOp = LOP_GETUDATAKS;
                break;

            case LOP_SETTABLEKS:
                targetOp = LOP_SETUDATAKS;
                break;

            case LOP_NAMECALL:
                targetOp = LOP_NAMECALLUDATA;
                break;
            }

            if (targetOp != -1)
            {
                LUAU_ASSERT(instruction[1] < uint32_t(sizek));

                // We take over the upper 16 bits of AUX - so no constants with big indices.
                if (instruction[1] < 0x10000)
                {
                    TValue* k = &p->k[instruction[1]];
                    TString* s = tsvalue(k);

                    luaS_updateatom(L, s);

                    if (s->atom >= 0)
                        *instruction = (*instruction & 0xffffff00) | targetOp;
                }
            }

            instruction += Luau::getOpLength(LuauOpcode(LUAU_INSN_OP(*instruction)));
        }

        const int sizep = readVarInt(data, size, offset);
        p->p = luaM_newarray(L, sizep, Proto*, p->memcat);
        p->sizep = sizep;

        for (int j = 0; j < p->sizep; ++j)
        {
            uint32_t fid = readVarInt(data, size, offset);
            p->p[j] = protos[fid];
        }

        p->linedefined = readVarInt(data, size, offset);
        p->debugname = readString(strings, data, size, offset);

        uint8_t lineinfo = read<uint8_t>(data, size, offset);

        if (lineinfo)
        {
            p->linegaplog2 = read<uint8_t>(data, size, offset);

            int intervals = ((p->sizecode - 1) >> p->linegaplog2) + 1;
            int absoffset = (p->sizecode + 3) & ~3;

            const int sizelineinfo = absoffset + intervals * sizeof(int);
            p->lineinfo = luaM_newarray(L, sizelineinfo, uint8_t, p->memcat);
            p->sizelineinfo = sizelineinfo;

            p->abslineinfo = (int*)(p->lineinfo + absoffset);

            uint8_t lastoffset = 0;
            for (int j = 0; j < p->sizecode; ++j)
            {
                lastoffset += read<uint8_t>(data, size, offset);
                p->lineinfo[j] = lastoffset;
            }

            int lastline = 0;
            for (int j = 0; j < intervals; ++j)
            {
                lastline += read<int32_t>(data, size, offset);
                p->abslineinfo[j] = lastline;
            }
        }

        uint8_t debuginfo = read<uint8_t>(data, size, offset);

        if (debuginfo)
        {
            const int sizelocvars = readVarInt(data, size, offset);
            p->locvars = luaM_newarray(L, sizelocvars, LocVar, p->memcat);
            p->sizelocvars = sizelocvars;

            for (int j = 0; j < p->sizelocvars; ++j)
            {
                p->locvars[j].varname = readString(strings, data, size, offset);
                p->locvars[j].startpc = readVarInt(data, size, offset);
                p->locvars[j].endpc = readVarInt(data, size, offset);
                p->locvars[j].reg = read<uint8_t>(data, size, offset);
            }

            const int sizeupvalues = readVarInt(data, size, offset);
            LUAU_ASSERT(sizeupvalues == p->nups);

            p->upvalues = luaM_newarray(L, sizeupvalues, TString*, p->memcat);
            p->sizeupvalues = sizeupvalues;

            for (int j = 0; j < p->sizeupvalues; ++j)
            {
                p->upvalues[j] = readString(strings, data, size, offset);
            }
        }

        if (features.feedbackVector)
        {
            p->feedbackvecsize = readVarInt(data, size, offset);

            if (p->feedbackvecsize > 0)
            {
                p->feedbackvec = luaM_newarray(L, p->feedbackvecsize, FeedbackVectorSlot, p->memcat);
            }
            for (uint32_t j = 0; j < p->feedbackvecsize; j++)
            {
                uint8_t slottype = read<uint8_t>(data, size, offset);
                LUAU_ASSERT(slottype == LFT_CALLTARGET);
                FeedbackVectorSlot& slot = p->feedbackvec[j];
                slot.kind = static_cast<FeedbackVectorSlotKind>(slottype);
                slot.call_target.pc = readVarInt(data, size, offset);
                slot.call_target.proto = 0;
                slot.call_target.hits = 0;
            }
        }

        if (features.inlineCost)
        {
            if ((p->flags & LPF_INLINABLE) != 0)
                p->cost = readVarInt64(data, size, offset);
        }

        if (features.tryRanges)
        {
            int sizetryranges = readVarInt(data, size, offset);

            if (sizetryranges > 0)
            {
                p->tryranges = luaM_newarray(L, sizetryranges, LuauTryRange, p->memcat);
                p->sizetryranges = sizetryranges;

                for (int j = 0; j < sizetryranges; ++j)
                {
                    LuauTryRange& range = p->tryranges[j];
                    range.startpc = readVarInt(data, size, offset);
                    range.endpc = readVarInt(data, size, offset);
                    range.handlerpc = readVarInt(data, size, offset);
                    range.target = read<uint8_t>(data, size, offset);
                    range.needserr = read<uint8_t>(data, size, offset) != 0;
                    LUAU_ASSERT(range.startpc < range.endpc && range.endpc <= range.handlerpc);
                    LUAU_ASSERT(range.handlerpc < uint32_t(p->sizecode) && range.target + 1 < p->maxstacksize);
                }
            }
        }

        if (features.inlineSites)
        {
            const uint32_t sitecount = readVarInt(data, size, offset);

            if (sitecount > 0)
            {
                p->inlinesites = luaM_newarray(L, sitecount, InlineSite, p->memcat);
                p->sizeinlinesites = sitecount;

                for (uint32_t j = 0; j < sitecount; ++j)
                {
                    const uint32_t fid = readVarInt(data, size, offset);
                    // the compiler numbers a function before the ones it's inlined into
                    LUAU_ASSERT(fid < i);

                    InlineSite& site = p->inlinesites[j];
                    site.p = protos[fid];
                    site.callline = readVarInt(data, size, offset);
                    site.parent = int(readVarInt(data, size, offset)) - 1;
                    LUAU_ASSERT(site.parent < int(j));
                }

                const uint32_t rangecount = readVarInt(data, size, offset);

                if (rangecount > 0)
                {
                    p->inlineranges = luaM_newarray(L, rangecount, InlineRange, p->memcat);
                    p->sizeinlineranges = rangecount;

                    for (uint32_t j = 0; j < rangecount; ++j)
                    {
                        InlineRange& range = p->inlineranges[j];
                        range.startpc = readVarInt(data, size, offset);
                        range.site = int(readVarInt(data, size, offset)) - 1;
                        range.originsite = -1;
                        range.originpc = range.startpc;
                        LUAU_ASSERT(range.site < int(sitecount));
                    }

                    L->global->hasinlinedcode = true;
                }
            }
        }

        if (features.protoSizePrefix)
        {
            // Potantially skipping unknown data at the end of Proto.
            offset = protoStartOffset + protoSize;
        }

        protos[i] = p;
    }

    // "main" proto is pushed to Lua stack
    uint32_t mainid = readVarInt(data, size, offset);
    Proto* main = protos[mainid];

    luaC_threadbarrier(L);

    Closure* cl = luaF_newLclosure(L, 0, envt, main);
    setclvalue(L, L->top, cl);
    incr_top(L);

    return 0;
}

int luau_load(lua_State* L, const char* chunkname, const char* data, size_t size, int env)
{
    // we will allocate a fair amount of memory so check GC before we do
    luaC_checkGC(L);

    // pause GC for the duration of deserialization - some objects we're creating aren't rooted
    const ScopedSetGCThreshold pauseGC{L->global, SIZE_MAX};
    // Upstream 0.746 (LuauLoadExplicitGcDisable): import resolution can run an __index that calls lua_gc, which ignores
    // the threshold
    const ScopedDisableGC disableGC{L->global};

    struct LoadContext
    {
        TempBuffer<TString*> strings;
        TempBuffer<Proto*> protos;
        const char* chunkname;
        const char* data;
        size_t size;
        int env;

        int result;

        static void run(lua_State* L, void* ud)
        {
            LoadContext* ctx = (LoadContext*)ud;

            ctx->result = loadsafe(L, ctx->strings, ctx->protos, ctx->chunkname, ctx->data, ctx->size, ctx->env);
        }
    } ctx = {
        {},
        {},
        chunkname,
        data,
        size,
        env,
    };

    int status = luaD_rawrunprotected(L, &LoadContext::run, &ctx);

    // load can either succeed or get an OOM error, any other errors should be handled internally
    LUAU_ASSERT(status == LUA_OK || status == LUA_ERRMEM);

    if (status == LUA_ERRMEM)
    {
        lua_pushstring(L, LUA_MEMERRMSG); // out-of-memory error message doesn't require an allocation
        return 1;
    }

    return ctx.result;
}
