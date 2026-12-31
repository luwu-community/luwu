// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
// This code is based on Lua 5.x implementation licensed under MIT License; see lua_LICENSE.txt for details
#pragma once

#include "lobject.h"
#include "lstate.h"

// string size limit
#define MAXSSIZE (1 << 30)

// string atoms are not defined by default; the storage is 16-bit integer
#define ATOM_UNDEF -32768

#define sizestring(len) (offsetof(TString, data) + len + 1)

#define luaS_new(L, s) (luaS_newlstr(L, s, strlen(s)))
#define luaS_newliteral(L, s) (luaS_newlstr(L, "" s, (sizeof(s) / sizeof(char)) - 1))

#define luaS_fix(s) l_setbit((s)->marked, FIXEDBIT)

#define luaS_updateatom(L, ts) \
    { \
        if (ts->atom == ATOM_UNDEF) \
            ts->atom = L->global->cb.useratom ? L->global->cb.useratom(L, getstr(ts), ts->len) : -1; \
    }

LUAI_FUNC unsigned int luaS_hash(const char* str, size_t len);

LUAI_FUNC void luaS_resize(lua_State* L, int newsize);
LUAI_FUNC void luaS_sethashsalt(lua_State* L, uint32_t saltmult, uint32_t saltadd);

LUAI_FUNC TString* luaS_newlstr(lua_State* L, const char* str, size_t l);
// Luwu: the most strings one luaS_newlstrbatch call takes
#define LUAS_BATCH 32

LUAI_FUNC void luaS_newlstrbatch(lua_State* L, const char* const* data, const size_t* lens, int n, TString** out);
LUAI_FUNC TString* luaS_newexternallstr(lua_State* L, const char* str, size_t l, void* userdata, lua_StringFree free_cb);
LUAI_FUNC void luaS_free(lua_State* L, TString* ts, struct lua_Page* page);

LUAI_FUNC TString* luaS_bufstart(lua_State* L, size_t size);
LUAI_FUNC TString* luaS_buffinish(lua_State* L, TString* ts);

// Luwu String Extensions (rfcs/string-extensions.md): the tests behind string.startswith, string.endswith and
// string.contains, shared by the library functions and their fastcalls. An empty needle always matches.
typedef bool (*NeedleTest)(const char* s, size_t length, const char* needle, size_t needleLength);

LUAI_FUNC bool luaS_startswith(const char* s, size_t len, const char* needle, size_t needlelen);
LUAI_FUNC bool luaS_endswith(const char* s, size_t len, const char* needle, size_t needlelen);
LUAI_FUNC bool luaS_contains(const char* s, size_t len, const char* needle, size_t needlelen);
