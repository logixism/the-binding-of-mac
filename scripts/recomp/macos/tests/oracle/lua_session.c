/* lua_session.c -- the lifted Lua DLL as a whole: one state, created and used
 * through the DLL's own exports, running real scripts. Registers and every
 * dirty page are compared after each API call, so the interpreter loop, the
 * string and table code, the collector and the setjmp error paths are all
 * checked on the data they really work on. */
#include "oracle.h"
#include "lua_syms.h"

#include <stdio.h>
#include <string.h>

uint64_t session_blocks(void);

static const struct { const char *name, *src, *want; } scripts[] = {
#include "lua_scripts.inc"
};

static int g_bad, g_calls;
static uint64_t g_blocks;
static uint32_t call(const char *what, uint32_t va, unsigned n, const uint32_t *a) {
    static char why[16384];
    uint32_t eax;
    ++g_calls;
    if (session_call(va, n, a, &eax, why, sizeof why)) {
        printf("LUA-DIFF %s (sub_%08x):%s\n", what, va, why);
        ++g_bad;
    }
    g_blocks += session_blocks();
    return eax;
}
#define CALL(fn, ...) call(#fn, VA_##fn, sizeof((uint32_t[]){__VA_ARGS__}) / 4, (uint32_t[]){__VA_ARGS__})

int lua_session(int argc, char **argv) {
    (void)argc; (void)argv;
    enum { TEXT = 0x30000000u, NAME = 0x30100000u };
    orc_budget = 400000000ull; orc_native_ticks = 6000;
    session_begin(4);
    const uint32_t L = call("luaL_newstate", VA_luaL_newstate, 0, NULL);
    if (!L || g_bad) { printf("LUA no state\n"); return 1; }
    CALL(luaL_openlibs, L);
    unsigned ran = 0, right = 0;
    for (unsigned i = 0; i < sizeof scripts / sizeof scripts[0] && g_bad < 5; ++i) {
        session_write(TEXT, scripts[i].src, (uint32_t)strlen(scripts[i].src) + 1);
        session_write(NAME, scripts[i].name, (uint32_t)strlen(scripts[i].name) + 1);
        uint32_t st = CALL(luaL_loadbufferx, L, TEXT, (uint32_t)strlen(scripts[i].src), NAME, 0);
        if (!st) st = CALL(lua_pcallk, L, 0, 1, 0, 0, 0);
        const uint32_t s = CALL(lua_tolstring, L, 0xffffffffu, 0);
        const char *got = s ? (const char *)session_mem(s, 1) : NULL;
        ++ran;
        if (got && !st && !strcmp(got, scripts[i].want)) ++right;
        else { printf("LUA-RESULT %s: status %u\n  got  %s\n  want %s\n", scripts[i].name, st, got ? got : "(none)", scripts[i].want); }
        CALL(lua_settop, L, 0xfffffffeu);
    }
    CALL(lua_gc, L, 2, 0);
    CALL(lua_close, L);
    printf("LUA scripts=%u as-expected=%u api-calls=%d blocks=%llu differing-calls=%d\n", ran, right, g_calls, g_blocks, g_bad);
    return g_bad || right != ran;
}
