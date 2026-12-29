/* harness.c -- run a guest function twice, once as the original x86 bytes in
 * Unicorn and once as lifted arm64 code, from one starting state, and compare
 * everything either side left behind. sweep.py builds and drives it.
 *
 * MEMORY. Both sides own a 4 GiB reservation with every page closed. The first
 * access to a page faults, and the handler fills it: image pages from the PE
 * files, anything else with pseudo-random but plausible content that depends
 * only on the address and the seed. So a pointer chase never ends for want of
 * data, both sides see the same data, and the pages a case touched are known.
 * Unicorn gets its side with uc_mem_map_ptr, so its accesses take the same
 * faults.
 *
 * END OF A CASE. Execution stops where neither side can go on: the address in
 * EIP is not code (a return to the caller, a call through a made-up function
 * pointer) or the callee is an import that does not return. State is compared
 * there. Cases x86 ends with an exception, and cases that run past the budget,
 * are counted but not compared. */
#include "oracle.h"

#include <dlfcn.h>
#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unicorn/unicorn.h>
#include <unistd.h>

#define PG_BITS 14u
#define PG_SIZE (1u << PG_BITS)
#define NPAGES  (1u << (32u - PG_BITS))

#define IMG_LO 0x00400000u
#define IMG_HI 0x00db8000u              /* the game, then the Lua DLL */
#define GAME_TEXT_LO 0x00401000u
#define GAME_TEXT_HI 0x00b43000u
#define LUA_TEXT_LO  0x00d81000u
#define LUA_TEXT_HI  0x00dad000u
#define GAME_DATA_LO 0x00c29000u
#define LUA_DATA_LO  0x00db2000u
#define BSS_LO 0x00c93e00u
#define BSS_HI 0x00ccbdf4u

static int is_code(uint32_t va) {
    return (va >= GAME_TEXT_LO && va < GAME_TEXT_HI) || (va >= LUA_TEXT_LO && va < LUA_TEXT_HI);
}

static int is_rom(uint32_t va) {                         /* code, constants and the import tables */
    return (va >= IMG_LO && va < GAME_DATA_LO) || (va >= 0x00d80000u && va < LUA_DATA_LO);
}

/* ------------------------------------------------------- pseudo-random ---- */

uint64_t orc_mix(uint64_t x) {
    x += 0x9e3779b97f4a7c15ull;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
    return x ^ (x >> 31);
}
typedef struct { uint64_t s; } Rng;
static inline uint64_t rnd(Rng *g) { g->s += 0x9e3779b97f4a7c15ull; uint64_t x = g->s; x = (x ^ (x >> 32)) * 0xd6e8feb86659fd93ull; x = (x ^ (x >> 32)) * 0xd6e8feb86659fd93ull; return x ^ (x >> 32); }

static uint32_t f2b(float f) { uint32_t b; memcpy(&b, &f, 4); return b; }

static uint32_t *g_vt; static unsigned g_nvt;            /* vtable addresses in .rdata */
static uint64_t g_seed;
static int g_profile;

enum { C_PTR, C_F32, C_SMALL, C_MED, C_NEG, C_ZERO, C_RAND, C_TEXT, C_SPEC, C_BOOL, C_F64, C_N };
static const uint8_t weights[4][C_N] = {
    /*  ptr f32 small med neg zero rand text spec bool f64 */
    {   20, 15, 9,    3,  1,  7,   1,   2,   1,   4,   1 },
    {   20,  6, 8,    1,  0,  22,  0,   1,   0,   6,   0 },
    {   10, 36, 4,    2,  1,  4,   0,   0,   2,   1,   4 },
    {   14, 12, 6,    5,  6,  4,   8,   2,   5,   1,   1 },
};
static uint8_t classes[4][64];

static const uint32_t special[32] = {
    0x7fc00000, 0xffc00000, 0x7f800001, 0xffa00001, 0x7f800000, 0xff800000, 0x80000000, 0x00000001,
    0x807fffff, 0x7f7fffff, 0xff7fffff, 0x4f000000, 0x4effffff, 0xcf000000, 0xcf000001, 0x3f000000,
    0x3fc00000, 0x40200000, 0xbf000000, 0xbfc00000, 0x00800000, 0x33800000, 0x5f000000, 0xdf000000,
    0x3f7fffff, 0x3f800001, 0x4b000000, 0x4b800001, 0x7fffffff, 0xffffffff, 0x80000001, 0x4f800000,
};
static uint32_t value(int cls, uint64_t r, uint32_t prev) {
    const uint32_t v = (uint32_t)(r >> 32), w = (uint32_t)(r >> 8) & 0xffffffu;
    switch (cls) {
    case C_PTR:
        /* begin/end/capacity: a pointer after a pointer is often a little above it */
        if (prev - POOL_VA < 0x200000u && (v & 1)) return prev + ((v >> 1) & 3u) * 0x240u;
        return POOL_VA + (v & 0xfffu) * 0x100u;
    case C_F32:
        switch (w & 3) {
        case 0: return f2b((float)(int32_t)((v & 0x7ff) - 0x400));
        case 1: return f2b((float)(v & 0xffffff) / 16777216.0f);
        case 2: return f2b((float)((int32_t)v >> 12) / 256.0f);
        default: return f2b((float)(int32_t)((v & 0xff) - 0x80) / 8.0f);
        }
    case C_SMALL: return v & 15u;
    case C_MED: return v & 1023u;
    case C_NEG: return 0u - (1u + (v & 15u));
    case C_RAND: return v;
    case C_TEXT: return 0x20202020u + (v & 0x3f3f3f3fu);
    case C_SPEC: return special[v & 31u];
    case C_BOOL: return v & 0x01010101u;
    default: return 0u;
    }
}
static void gen(uint32_t va, uint32_t *out, unsigned n) {          /* va, n: whole 64-byte lines */
    for (unsigned i = 0; i < n; i += 16, va += 64) {
        Rng g = { orc_mix(g_seed * 0x2545f4914f6cdd1dull ^ (va >> 6)) };
        uint32_t prev = 0;
        for (unsigned k = 0; k < 16; ++k) {
            const uint64_t r = rnd(&g);
            const int c = classes[g_profile][r & 63];
            if (c == C_F64 && !(k & 1)) {
                double d = (double)(int32_t)(r >> 32) / 4096.0;
                memcpy(out + i + k, &d, 8); ++k; prev = 0;
                continue;
            }
            out[i + k] = prev = value(c, r, prev);
        }
        static const uint8_t vt_of_16[4] = { 12, 4, 8, 0 };
        if (!(va & 0xffu) && (g.s & 15u) < vt_of_16[g_profile] && g_nvt)              /* objects start with a vtable */
            out[i] = g_vt[orc_mix(g.s) % g_nvt];
    }
}

/* -------------------------------------------------------------- pages ---- */

enum { CLOSED, RO, RW };
static uint8_t pg_state[2][NPAGES];
static uint32_t pg_dirty[2][NPAGES], pg_ndirty[2], pg_nopen[2];
static uint32_t pg_limit = 1024;
static uint8_t *g_image;                                           /* pristine IMG_LO..IMG_HI */
static uc_engine *uc;
static volatile int g_overpages;

static int page_seeded(uint32_t pg) {
    const uint32_t va = pg << PG_BITS;
    return va < IMG_LO || va >= IMG_HI || (g_seed & 1 && va + PG_SIZE > BSS_LO && va < BSS_HI);
}
static void put32(uint8_t *page, uint32_t va, uint32_t v) { memcpy(page + (va & (PG_SIZE - 1u)), &v, 4); }
static void page_make(uint32_t pg, uint8_t *p) {
    const uint32_t va = pg << PG_BITS;
    if (va >= IMG_LO && va < IMG_HI) {
        memcpy(p, g_image + (va - IMG_LO), PG_SIZE);
        if (page_seeded(pg)) {
            const uint32_t lo = va > BSS_LO ? va : (BSS_LO + 63u) & ~63u;
            const uint32_t hi = va + PG_SIZE < BSS_HI ? va + PG_SIZE : BSS_HI & ~63u;
            if (hi > lo) gen(lo, (uint32_t *)(void *)(p + (lo - va)), (hi - lo) / 4u);
        }
        return;
    }
    gen(va, (uint32_t *)(void *)p, PG_SIZE / 4u);
    if (va == TEB_VA) {
        put32(p, TEB_VA, 0xffffffffu);                             /* end of the SEH chain */
        put32(p, TEB_VA + 4, TEB_VA); put32(p, TEB_VA + 8, 0x01800000u);
        put32(p, TEB_VA + 0x18, TEB_VA); put32(p, TEB_VA + 0x2c, 0x02002000u);
        put32(p, TEB_VA + 0x30, 0x02001000u);
        for (unsigned i = 0; i < 4; ++i) put32(p, 0x02002000u + 4u * i, 0x02003000u);
    } else if (va == (SCRATCH_VA & ~(PG_SIZE - 1u))) {
        memset(p + 0x1000, 0, 0x3000);
        put32(p, GDT_VA + 8, 0xffffu); put32(p, GDT_VA + 12, 0x00cf9b00u);         /* 0x08: flat code */
        put32(p, GDT_VA + 16, 0xffffu); put32(p, GDT_VA + 20, 0x00cf9300u);        /* 0x10: flat data */
        put32(p, GDT_VA + 24, 0xffffu | (TEB_VA & 0xffffu) << 16);                 /* 0x18: the TEB   */
        put32(p, GDT_VA + 28, ((TEB_VA >> 16) & 0xffu) | 0xcf9300u | (TEB_VA & 0xff000000u));
    }
}
/* Making a page costs far more than copying one, and a sweep keeps its seed for
 * thousands of cases that mostly touch the same pages. */
static uint8_t *pg_cache[NPAGES], *pg_pool;          /* a fixed pool: this runs in the fault handler */
static uint32_t pg_cached[2048], pg_ncached;
static uint64_t pg_cache_seed;
static void page_fill(uint32_t pg, uint8_t *p) {
    if (!page_seeded(pg)) { memcpy(p, g_image + ((pg << PG_BITS) - IMG_LO), PG_SIZE); return; }
    if (pg_cache_seed != g_seed || (!pg_cache[pg] && pg_ncached == 2048)) {
        while (pg_ncached) pg_cache[pg_cached[--pg_ncached]] = NULL;
        pg_cache_seed = g_seed;
    }
    if (!pg_cache[pg]) {
        page_make(pg, pg_cache[pg] = pg_pool + (size_t)pg_ncached * PG_SIZE);
        pg_cached[pg_ncached++] = pg;
    }
    memcpy(p, pg_cache[pg], PG_SIZE);
}
static uint8_t *host_page(int side, uint32_t pg) { return SIDE_BASE(side) + ((uint64_t)pg << PG_BITS); }
static void page_open(int side, uint32_t pg, int write) {
    uint8_t *p = host_page(side, pg);
    if (pg_state[side][pg] == CLOSED) {
        mprotect(p, PG_SIZE, PROT_READ | PROT_WRITE);
        page_fill(pg, p);
        ++pg_nopen[side];
        if (!write && !page_seeded(pg)) { mprotect(p, PG_SIZE, PROT_READ); pg_state[side][pg] = RO; return; }
    } else if (pg_state[side][pg] == RO && write) mprotect(p, PG_SIZE, PROT_READ | PROT_WRITE);
    else return;
    pg_state[side][pg] = RW;
    pg_dirty[side][pg_ndirty[side]++] = pg;
}
static void pages_reset(void) {                                    /* image pages stay open and clean */
    for (int side = 0; side < 2; ++side) {
        for (uint32_t i = 0; i < pg_ndirty[side]; ++i) {
            const uint32_t pg = pg_dirty[side][i];
            uint8_t *p = host_page(side, pg);
            if (page_seeded(pg)) { mprotect(p, PG_SIZE, PROT_NONE); pg_state[side][pg] = CLOSED; }
            else { page_fill(pg, p); mprotect(p, PG_SIZE, PROT_READ); pg_state[side][pg] = RO; }
        }
        pg_ndirty[side] = pg_nopen[side] = 0;
    }
}
static void bss_close(void) {                                      /* before .bss changes between zero and seeded */
    for (uint32_t pg = BSS_LO >> PG_BITS; pg <= BSS_HI >> PG_BITS; ++pg)
        for (int side = 0; side < 2; ++side) {
            mprotect(host_page(side, pg), PG_SIZE, PROT_NONE); pg_state[side][pg] = CLOSED;
        }
}

/* ------------------------------------------------------- how a run ends -- */

typedef enum { E_NONE, E_EXIT, E_STOP, E_BUDGET, E_PAGES, E_DIVIDE, E_TRAP, E_FAULT, E_UNLIFTED, E_ABORT, E_HANG, E_WRAP } EndKind;
static const char *const end_name[] = { "none", "exit", "import-stop", "budget", "pages", "divide-error", "trap", "fault",
                                        "unlifted", "abort", "hang", "wrap" };
typedef struct {
    EndKind kind;
    uint32_t r[8], eip;
    uint8_t xmm[8][16];
    int nst;                                                       /* live x87 registers, Unicorn only */
    double st[8];
} End;
typedef struct { uint32_t token, esp; uint64_t h; } Event;
#define MAXEV 8192
static Event g_ev[2][MAXEV];
static uint32_t g_nev[2];

uint64_t orc_budget = 40000;
unsigned orc_native_ticks = 20;                                    /* 20 ms of CPU each */

/* ------------------------------------------------------------ imports --- */

static Import *import_at(uint32_t token) {
    if (token - 0x02080000u >= 0x20000u) return NULL;
    static Import *by[0x2000];
    static int ready;
    if (!ready) { for (unsigned i = 0; i < orc_nimports; ++i) by[(orc_imports[i].token - 0x02080000u) >> 4] = &orc_imports[i]; ready = 1; }
    return token & 15u ? NULL : by[(token - 0x02080000u) >> 4];
}
static void note(const Import *im, const Regs *r) {
    const uint32_t n = g_nev[r->side]++;
    if (n >= MAXEV) return;
    uint64_t h = 0;
    for (int i = 0; i < 8; ++i) h = orc_mix(h ^ r->r[i]);
    uint32_t a[5];
    memcpy(a, SIDE_BASE(r->side) + r->r[ESP], 20);
    for (int i = 0; i < 5; ++i) h = orc_mix(h ^ a[i]);
    g_ev[r->side][n] = (Event){ im->token, r->r[ESP], h };
}

/* --------------------------------------------------------- native side --- */

extern uint32_t g_reentry_eip;
uint32_t recomp_jmp_pending, recomp_jmp_target;
void isaac_guest_call(uint32_t va, CpuState *restrict cpu);
void isaac_guest_longjmp(CpuState *restrict cpu);
int isaac_dispatch_return(uint32_t va, CpuState *restrict cpu);
int isaac_lifted_dispatch(uint32_t va, CpuState *restrict cpu);
typedef void (*fn_t)(CpuState *restrict);
int isaac_lifted_dispatch_ic(uint32_t va, CpuState *restrict cpu, uint32_t *ic_va, fn_t *ic_fn);
void recomp_run_pending(CpuState *restrict s);

static jmp_buf g_native_jmp, g_model_jmp;
static volatile int g_modelling;
static volatile int g_native;                                      /* lifted code is running */
static volatile unsigned g_ticks;
static End g_end[2];
static CpuState g_cpu;

static __attribute__((noreturn)) void native_stop(EndKind k, uint32_t eip) {
    g_native = 0;
    g_end[0].kind = k;
    g_cpu.EIP = eip;
    _longjmp(g_native_jmp, 1);
}
static void st_pop(CpuState *s) { memmove(s->ST0, s->ST1, 70); }
static void st_push(CpuState *s, double v) { memmove(s->ST1, s->ST0, 70); memcpy(s->ST0, &v, 8); memset(s->ST0 + 8, 0, 2); }
_Static_assert(sizeof(((CpuState *)0)->ST0) == 10, "ST0..ST7 are 10 bytes each, in order");

void orc_import(CpuState *restrict s, unsigned i) {
    const Import *im = &orc_imports[i];
    Regs r = { .side = 0, .eip = im->token };
    memcpy(r.r, &s->EAX, 32);
    memcpy(&r.xmm0, s->ZMM0, 8); memcpy(&r.xmm1, s->ZMM1, 8);
    memcpy(&r.st[0], s->ST0, 8); memcpy(&r.st[1], s->ST1, 8);
    note(im, &r);
    const Action a = im->fn(&r, SIDE_BASE(0));
    if (a == M_STOP) native_stop(E_STOP, im->token);
    memcpy(&s->EAX, r.r, 32);
    if (r.xmm0_dirty) memcpy(s->ZMM0, &r.xmm0, 8);
    while (r.fpop-- > 0) st_pop(s);
    if (r.fpush) st_push(s, r.st[0]);
    if (a == M_JUMP) { s->EIP = r.eip; isaac_guest_longjmp(s); }
}

/* What host_trap.c does for these, without its logging. */
static fn_t (*g_trace_lookup)(uint32_t va);
static int call_target(CpuState *restrict s, uint32_t t, uint32_t *va_slot, fn_t *fn_slot) {
    Import *im = import_at(t);
    if (im) {
        const uint32_t ret = *(uint32_t *)(SIDE_BASE(0) + s->ESP);
        if (im->lua_target) return call_target(s, im->lua_target, NULL, NULL);
        orc_import(s, (unsigned)(im - orc_imports));
        s->ESP += 4u + im->arg_bytes; s->EIP = ret;
        return 1;
    }
    if (g_trace_lookup) { fn_t f = g_trace_lookup(t); if (f) { f(s); return 1; } }
    return isaac_lifted_dispatch_ic(t, s, va_slot, fn_slot);
}
void recomp_call_indirect_ic(CpuState *restrict s, uint32_t t, uint32_t *va_slot, fn_t *fn_slot) {
    if (call_target(s, t, va_slot, fn_slot)) return;
    uint32_t at = t;                                               /* a thunk the function scan missed */
    for (int hop = 0; hop < 4 && is_code(at); ++hop) {
        const uint8_t *p = g_image + (at - IMG_LO);
        uint32_t next = at;
        int32_t d = 0;
        if (p[0] == 0x83 && p[1] == 0xc1) { d = (int8_t)p[2]; p += 3; next += 3; }
        else if (p[0] == 0x81 && p[1] == 0xc1) { memcpy(&d, p + 2, 4); p += 6; next += 6; }
        if (*p != 0xe9) break;
        int32_t rel; memcpy(&rel, p + 1, 4);
        at = next + 5u + (uint32_t)rel;
        s->ECX += (uint32_t)d;
        if (call_target(s, at, NULL, NULL)) return;
    }
    native_stop(is_code(t) ? E_UNLIFTED : E_EXIT, t);
}
void recomp_call_indirect(CpuState *restrict s, uint32_t t) { recomp_call_indirect_ic(s, t, NULL, NULL); }
void recomp_jump_indirect(CpuState *restrict s, uint32_t t) { (void)s; recomp_jmp_target = t; recomp_jmp_pending = 1u; }
void recomp_run_pending(CpuState *restrict s) {
    while (recomp_jmp_pending) { recomp_jmp_pending = 0u; recomp_call_indirect(s, recomp_jmp_target); }
}

/* what recomp_rt.c and dispatch_tbl.c expect of the host */
double emscripten_get_now(void) { return 0.0; }
void emscripten_force_exit(int st) { (void)st; abort(); }
void isaac_stub_report(void) {}
void isaac_log(const char *f, ...) { (void)f; }
void isaac_dump_regs(const struct CpuState *s, const char *tag) { (void)s; (void)tag; }

/* ------------------------------------------------------------- signals --- */

static void on_fault(int sig, siginfo_t *si, void *ctx) {
    const uint64_t a = (uint64_t)(uintptr_t)si->si_addr;
    const int side = a - A_BASE < 1ull << 32 ? 0 : a - B_BASE < 1ull << 32 ? 1 : -1;
    if (side >= 0 && sig != SIGILL) {
        const uint32_t pg = (uint32_t)a >> PG_BITS;
        const int write = (((ucontext_t *)ctx)->uc_mcontext->__es.__esr >> 6) & 1;
        if (write && is_rom((uint32_t)a)) {
            if (g_modelling) { g_modelling = 0; _longjmp(g_model_jmp, 2); }
            if (side == 0 && g_native) native_stop(E_FAULT, (uint32_t)a);
        }
        if (pg_nopen[side] >= pg_limit) {
            if (side == 0 && g_native) native_stop(E_PAGES, 0);
            if (!g_overpages) { g_overpages = 1; if (uc && side == 1) uc_emu_stop(uc); }
        }
        page_open(side, pg, write);
        return;
    }
    /* an access across the top of the address space: a fault on Windows, a wrap in Unicorn */
    if (g_modelling) { g_modelling = 0; _longjmp(g_model_jmp, 1); }
    if (g_native) native_stop(a - A_BASE - (1ull << 32) < 16 ? E_WRAP : E_FAULT, (uint32_t)a);
    signal(sig, SIG_DFL);
    raise(sig);
}
static void on_abort(int sig) {
    sigset_t none; sigemptyset(&none); sigprocmask(SIG_SETMASK, &none, NULL);   /* abort() blocks everything first */
    if (g_native) native_stop(E_ABORT, 0);
    signal(sig, SIG_DFL); raise(sig); }
static void on_tick(int sig) { (void)sig; if (g_native && ++g_ticks > orc_native_ticks) native_stop(E_HANG, 0); }

/* -------------------------------------------------------- Unicorn side --- */

#define MAXBLK (1u << 20)
static uint32_t *g_blk; static uint16_t *g_blksz;
static uint64_t g_nblk;
static uint16_t *g_cov;                                            /* shared: size of a compared block */
static int g_intno, g_ucerr;
static uint32_t g_smashed;
static uint32_t sh_ret[65536], sh_esp[65536], sh_n, sh_bad;         /* open calls, for smashed_return */
static uint32_t g_deep_va;

static void on_block(uc_engine *u, uint64_t a, uint32_t size, void *x) {
    (void)x;
    if (g_nblk < MAXBLK) { g_blk[g_nblk] = (uint32_t)a; g_blksz[g_nblk] = (uint16_t)size; }
    if (++g_nblk > orc_budget || g_overpages) uc_emu_stop(u);
}
static void on_intr(uc_engine *u, uint32_t n, void *x) { (void)x; g_intno = (int)n; uc_emu_stop(u); }
/* recomp_cpuid_record, on this side's registers and memory */
static int on_cpuid(uc_engine *u, void *x) {
    (void)x;
    uint32_t leaf, v[4] = {0};                                     /* eax ebx edx ecx */
    uc_reg_read(u, UC_X86_REG_EAX, &leaf);
    if (leaf == 0) { v[0] = 0xd; v[1] = 0x756e6547; v[2] = 0x49656e69; v[3] = 0x6c65746e; }
    else if (leaf == 1) {
        v[0] = 0x306c3; v[1] = 0x02100800; v[3] = 1u | 1u << 9 | 1u << 19 | 1u << 20 | 1u << 23;
        v[2] = 1u << 15 | 1u << 23 | 1u << 24 | 1u << 25 | 1u << 26;
    } else if (leaf == 0x80000000u) v[0] = 0x80000008u;
    else if (leaf == 0x80000001u) v[2] = 1u << 15 | 1u << 25 | 1u << 26;
    memcpy(SIDE_BASE(1) + TEB_VA + 0x4040u, v, 16);
    static const int id[4] = { UC_X86_REG_EAX, UC_X86_REG_EBX, UC_X86_REG_EDX, UC_X86_REG_ECX };
    for (int i = 0; i < 4; ++i) uc_reg_write(u, id[i], &v[i]);
    return 1;
}

static const int gpr[8] = { UC_X86_REG_EAX, UC_X86_REG_ECX, UC_X86_REG_EDX, UC_X86_REG_EBX,
                            UC_X86_REG_ESP, UC_X86_REG_EBP, UC_X86_REG_ESI, UC_X86_REG_EDI };

static double x80_to_d(const uint8_t *p) {
    uint64_t m; uint16_t se;
    memcpy(&m, p, 8); memcpy(&se, p + 8, 2);
    const uint64_t sign = (uint64_t)(se >> 15) << 63;
    const int e = se & 0x7fff;
    uint64_t b;
    if (e == 0x7fff) b = 0x7ff0000000000000ull | ((m << 1) >> 12);
    else if (!m) b = 0;
    else {
        double d = __builtin_ldexp((double)(m >> 11 << 11), e - 16383 - 63);      /* top 53 bits, exact */
        const uint64_t rest = m & 0x7ff;
        if (rest) {                                                 /* round the tail in, half to even */
            const uint64_t top = m >> 11, up = rest > 0x400 || (rest == 0x400 && (top & 1));
            d = __builtin_ldexp((double)(top + up), e - 16383 - 52);
        }
        memcpy(&b, &d, 8);
    }
    b |= sign;
    double d; memcpy(&d, &b, 8); return d;
}
static void d_to_x80(double d, uint8_t *p) {
    uint64_t b, m; uint16_t se;
    memcpy(&b, &d, 8);
    const int e = (int)(b >> 52) & 0x7ff;
    m = b & 0xfffffffffffffull; se = (uint16_t)((b >> 63) << 15);
    if (e == 0x7ff) { se |= 0x7fff; m = 1ull << 63 | m << 11; if (b << 12) m |= 1ull << 62; }
    else if (e) { se |= (uint16_t)(e - 1023 + 16383); m = 1ull << 63 | m << 11; }
    else if (m) { const int z = __builtin_clzll(m); m <<= z; se |= (uint16_t)(16383 - 1022 + 11 - z); }
    memcpy(p, &m, 8); memcpy(p + 8, &se, 2);
}
static int fp_top(uint16_t *sw, uint16_t *tag) {
    uc_reg_read(uc, UC_X86_REG_FPSW, sw); uc_reg_read(uc, UC_X86_REG_FPTAG, tag);
    return (*sw >> 11) & 7;
}
static void fp_pop(void) {
    uint16_t sw, tag; const int top = fp_top(&sw, &tag);
    tag |= (uint16_t)(3u << (2 * top)); sw = (uint16_t)((sw & ~0x3800u) | (((top + 1) & 7) << 11));
    uc_reg_write(uc, UC_X86_REG_FPSW, &sw); uc_reg_write(uc, UC_X86_REG_FPTAG, &tag);
}
static void fp_push(double v) {
    uint16_t sw, tag; int top = (fp_top(&sw, &tag) - 1) & 7;
    uint8_t x[16] = {0};
    d_to_x80(v, x);
    tag &= (uint16_t)~(3u << (2 * top)); sw = (uint16_t)((sw & ~0x3800u) | (top << 11));
    uc_reg_write(uc, UC_X86_REG_FPSW, &sw); uc_reg_write(uc, UC_X86_REG_FP0 + top, x);
    uc_reg_write(uc, UC_X86_REG_FPTAG, &tag);
}

static void uc_state(End *e) {
    for (int i = 0; i < 8; ++i) uc_reg_read(uc, gpr[i], &e->r[i]);
    for (int i = 0; i < 8; ++i) uc_reg_read(uc, UC_X86_REG_XMM0 + i, e->xmm[i]);
    uint16_t sw, tag; const int top = fp_top(&sw, &tag);
    e->nst = 0;
    for (int i = 0; i < 8; ++i) {
        const int p = (top + i) & 7;
        if (((tag >> (2 * p)) & 3) == 3) break;
        uint8_t x[16] = {0};
        uc_reg_read(uc, UC_X86_REG_FP0 + p, x);
        /* an MMX register shows as an integer mantissa without an exponent; the lifter
         * keeps it in the low half of the same slot */
        if (!x[8] && !x[9]) memcpy(&e->st[e->nst++], x, 8);
        else e->st[e->nst++] = x80_to_d(x);
    }
}

static EndKind uc_run(uint32_t pc) {
    g_nblk = 0; g_intno = -1; g_overpages = 0; g_deep_va = 0; g_smashed = 0;
    for (;;) {
        const uc_err err = uc_emu_start(uc, pc, 0xfffffff0u, 0, 0);
        uint32_t eip;
        uc_reg_read(uc, UC_X86_REG_EIP, &eip);
        g_end[1].eip = eip;
        if (g_overpages) return E_PAGES;
        if (g_nblk > orc_budget) return E_BUDGET;
        if (g_intno == 0) return E_DIVIDE;
        if (g_intno > 0 || err == UC_ERR_EXCEPTION || err == UC_ERR_INSN_INVALID) return E_TRAP;
        if (err != UC_ERR_FETCH_PROT && err != UC_ERR_FETCH_UNMAPPED && err != UC_ERR_OK) { g_ucerr = err; return E_FAULT; }
        Import *im = import_at(eip);
        if (!im) return is_code(eip) ? E_TRAP : E_EXIT;
        if (im->lua_target) { pc = im->lua_target; continue; }
        Regs r = { .side = 1, .eip = eip };
        for (int i = 0; i < 8; ++i) uc_reg_read(uc, gpr[i], &r.r[i]);
        uint8_t x0[16], x1[16];
        uc_reg_read(uc, UC_X86_REG_XMM0, x0); uc_reg_read(uc, UC_X86_REG_XMM1, x1);
        memcpy(&r.xmm0, x0, 8); memcpy(&r.xmm1, x1, 8);
        uint16_t sw, tag; const int top = fp_top(&sw, &tag);
        int live = 0;
        while (live < 8 && ((tag >> (2 * ((top + live) & 7))) & 3) != 3) ++live;
        for (int i = 0; i < 2; ++i) {
            uint8_t x[16] = {0};
            uc_reg_read(uc, UC_X86_REG_FP0 + ((top + i) & 7), x);
            r.st[i] = x80_to_d(x);
        }
        const int bad = _setjmp(g_model_jmp);                      /* an argument runs off the top, or into constants */
        if (bad) return bad == 2 ? E_FAULT : E_WRAP;
        g_modelling = 1;
        note(im, &r);
        const uint32_t esp = r.r[ESP], pushed = *(uint32_t *)(SIDE_BASE(1) + esp);
        const Action a = im->fn(&r, SIDE_BASE(1));
        const uint32_t ret = *(uint32_t *)(SIDE_BASE(1) + r.r[ESP]);
        if (sh_n && sh_esp[sh_n - 1] == esp && sh_ret[--sh_n] != pushed) g_smashed = eip;   /* through a `jmp [slot]` thunk: its ret */
        if (a == M_RET && ret != pushed) g_smashed = eip;          /* a memset or sprintf over the frame */
        g_modelling = 0;
        if (r.fpush && live > r.fpop && !g_deep_va) g_deep_va = ret;
        if (a == M_STOP) return E_STOP;
        if (r.xmm0_dirty) { memcpy(x0, &r.xmm0, 8); uc_reg_write(uc, UC_X86_REG_XMM0, x0); }
        while (r.fpop-- > 0) fp_pop();
        if (r.fpush) fp_push(r.st[0]);
        if (a == M_JUMP) pc = r.eip;
        else { pc = ret; r.r[ESP] += 4u + im->arg_bytes; }
        for (int i = 0; i < 8; ++i) uc_reg_write(uc, gpr[i], &r.r[i]);
        uc_reg_write(uc, UC_X86_REG_EIP, &pc);
        g_end[1].eip = pc;
        if (!is_code(pc)) return E_EXIT;
        if (++g_nblk > orc_budget) return E_BUDGET;
    }
}
static uc_engine *uc_open_mapped(void) {
    uc_engine *u;
    if (uc_open(UC_ARCH_X86, UC_MODE_32, &u)) { fprintf(stderr, "uc_open failed\n"); exit(2); }
    static const struct { uint32_t lo; uint64_t hi; int prot; } map[] = {
        { 0, IMG_LO, UC_PROT_READ | UC_PROT_WRITE },
        { IMG_LO, GAME_TEXT_LO, UC_PROT_READ },
        { GAME_TEXT_LO, GAME_TEXT_HI, UC_PROT_READ | UC_PROT_EXEC },
        { GAME_TEXT_HI, GAME_DATA_LO, UC_PROT_READ },
        { GAME_DATA_LO, 0x00d80000u, UC_PROT_READ | UC_PROT_WRITE },
        { 0x00d80000u, LUA_TEXT_LO, UC_PROT_READ },
        { LUA_TEXT_LO, LUA_TEXT_HI, UC_PROT_READ | UC_PROT_EXEC },
        { LUA_TEXT_HI, LUA_DATA_LO, UC_PROT_READ },
        { LUA_DATA_LO, 1ull << 32, UC_PROT_READ | UC_PROT_WRITE },
    };
    for (unsigned i = 0; i < sizeof map / sizeof map[0]; ++i)
        if (uc_mem_map_ptr(u, map[i].lo, map[i].hi - map[i].lo, (uint32_t)map[i].prot, SIDE_BASE(1) + map[i].lo)) {
            fprintf(stderr, "uc_mem_map_ptr failed\n"); exit(2);
        }
    uc_hook h;
    uc_hook_add(u, &h, UC_HOOK_BLOCK, (void *)on_block, NULL, 1, 0);
    uc_hook_add(u, &h, UC_HOOK_INTR, (void *)on_intr, NULL, 1, 0);
    uc_hook_add(u, &h, UC_HOOK_INSN, (void *)on_cpuid, NULL, 1, 0, UC_X86_INS_CPUID);
    return u;
}
static void uc_setup(void) { uc = uc_open_mapped(); }

/* -------------------------------------------------------- one start ------ */

typedef struct { uint32_t r[8]; uint8_t xmm[8][16]; uint32_t fl; } Init;
enum { F_CF = 1, F_PF = 4, F_AF = 16, F_ZF = 64, F_SF = 128, F_OF = 2048 };

static void init_state(Init *in, uint32_t va, int block) {
    Rng g = { orc_mix(g_seed * 0x5851f42d4c957f2dull ^ va) };
    static const uint8_t reg_cls[16] = { C_PTR, C_PTR, C_PTR, C_PTR, C_PTR, C_PTR, C_PTR, C_SMALL, C_SMALL, C_MED, C_ZERO, C_F32,
                                         C_BOOL, C_NEG, C_RAND, C_PTR };
    for (int i = 0; i < 8; ++i) { const uint64_t r = rnd(&g); in->r[i] = value(reg_cls[r & 15], r, 0); }
    if (rnd(&g) & 7) in->r[ECX] = POOL_VA + ((uint32_t)rnd(&g) & 0xfffu) * 0x100u;       /* usually `this` */
    in->r[ESP] = STACK_VA + ((uint32_t)rnd(&g) & 0x3ffu) * 4u;
    if (block) in->r[EBP] = in->r[ESP] + 0x40u + ((uint32_t)rnd(&g) & 0x3fu) * 0x10u;
    for (int i = 0; i < 8; ++i)
        for (int k = 0; k < 4; ++k) {
            const uint64_t r = rnd(&g);
            const int c = classes[g_profile == 1 ? 2 : g_profile][r & 63];
            const uint32_t v = value(c == C_PTR || c == C_F64 ? C_F32 : c, r, 0);
            memcpy(in->xmm[i] + 4 * k, &v, 4);
        }
    if ((rnd(&g) & 3) == 0)
        for (int i = 0; i < 8; ++i) { double d = (double)(int32_t)rnd(&g) / 65536.0; memcpy(in->xmm[i], &d, 8); }
    in->fl = (uint32_t)rnd(&g) & (F_CF | F_PF | F_AF | F_ZF | F_SF | F_OF);
    if (!block) {                                                  /* the return address and the arguments */
        uint32_t a[17] = { SENTINEL_VA };
        for (int i = 1; i < 17; ++i) {
            const uint64_t r = rnd(&g);
            const unsigned k = (unsigned)r & 15u;
            a[i] = value(k < 7 ? C_PTR : k < 10 ? C_F32 : k < 12 ? C_SMALL : k < 13 ? C_MED : k < 14 ? C_ZERO
                         : k < 15 ? C_BOOL : classes[g_profile][(r >> 8) & 63], r, 0);
        }
        for (int side = 0; side < 2; ++side) memcpy(SIDE_BASE(side) + in->r[ESP], a, sizeof a);
    }
}
static uc_context *g_fresh;                                       /* of the engine `uc` */
/* The machine every case starts on: flat segments with FS on the TEB, an empty
 * x87 at 53-bit precision, SSE defaults. Restoring all of it also clears the
 * record of an earlier exception, which would turn the next into a double fault. */
static void uc_pristine(void) {
    uint32_t mx = 0x1f80u;
    uint16_t cw = 0x27f, sw = 0, tag = 0xffff, cs = 8, ds = 16, fs = 24;
    uc_x86_mmr gdt = { .base = GDT_VA, .limit = 0x3f };
    uc_reg_write(uc, UC_X86_REG_MXCSR, &mx);
    uc_reg_write(uc, UC_X86_REG_FPCW, &cw); uc_reg_write(uc, UC_X86_REG_FPSW, &sw); uc_reg_write(uc, UC_X86_REG_FPTAG, &tag);
    uc_reg_write(uc, UC_X86_REG_GDTR, &gdt);
    uc_reg_write(uc, UC_X86_REG_CS, &cs); uc_reg_write(uc, UC_X86_REG_SS, &ds); uc_reg_write(uc, UC_X86_REG_DS, &ds);
    uc_reg_write(uc, UC_X86_REG_ES, &ds); uc_reg_write(uc, UC_X86_REG_FS, &fs);
    uc_context_alloc(uc, &g_fresh);
    uc_context_save(uc, g_fresh);
}
static void uc_load(const Init *in) {
    const uint32_t fl = 0x202u | in->fl;
    if (!g_fresh) uc_pristine();
    uc_context_restore(uc, g_fresh);
    for (int i = 0; i < 8; ++i) uc_reg_write(uc, gpr[i], &in->r[i]);
    for (int i = 0; i < 8; ++i) uc_reg_write(uc, UC_X86_REG_XMM0 + i, in->xmm[i]);
    uc_reg_write(uc, UC_X86_REG_EFLAGS, &fl);
}
static void native_load(const Init *in) {
    memset(&g_cpu, 0, sizeof g_cpu);
    memcpy(&g_cpu.EAX, in->r, 32);
    for (int i = 0; i < 8; ++i) memcpy(g_cpu.ZMM0 + 64 * i, in->xmm[i], 16);
    g_cpu.CF = !!(in->fl & F_CF); g_cpu.PF = !!(in->fl & F_PF); g_cpu.AF = !!(in->fl & F_AF);
    g_cpu.ZF = !!(in->fl & F_ZF); g_cpu.SF = !!(in->fl & F_SF); g_cpu.OF = !!(in->fl & F_OF);
    g_cpu.F1 = 1; g_cpu.IF = 1;
    g_cpu.CS = 8; g_cpu.SS = g_cpu.DS = g_cpu.ES = 16; g_cpu.FS = 24; g_cpu.FS_OFFSET = TEB_VA;
    g_cpu.FPUControlWord = 0x27f; g_cpu.MXCSR = 0x1f80;
}
static void native_state(End *e) {
    memcpy(e->r, &g_cpu.EAX, 32);
    e->eip = g_cpu.EIP;
    for (int i = 0; i < 8; ++i) memcpy(e->xmm[i], g_cpu.ZMM0 + 64 * i, 16);
    for (int i = 0; i < 8; ++i) memcpy(&e->st[i], g_cpu.ST0 + 10 * i, 8);
}
static void native_run(uint32_t va, int block) {
    g_reentry_eip = 0; recomp_jmp_pending = 0;
    g_end[0].kind = E_NONE;
    if (_setjmp(g_native_jmp) == 0) {
        g_ticks = 0;
        g_native = 1;
        if (g_trace_lookup) {
            fn_t f = g_trace_lookup(va);
            if (block) g_reentry_eip = va;
            if (f) { f(&g_cpu); if (recomp_jmp_pending) recomp_run_pending(&g_cpu); }
            else native_stop(E_UNLIFTED, va);
        } else if (block) {
            if (!isaac_dispatch_return(va, &g_cpu)) native_stop(E_UNLIFTED, va);
            if (recomp_jmp_pending) recomp_run_pending(&g_cpu);
        } else isaac_guest_call(va, &g_cpu);
        while (is_code(g_cpu.EIP)) {                               /* returned into code: carry on there */
            const uint32_t at = g_cpu.EIP;
            if (!isaac_dispatch_return(at, &g_cpu)) native_stop(E_UNLIFTED, at);
            if (recomp_jmp_pending) recomp_run_pending(&g_cpu);
        }
        g_native = 0;
        g_end[0].kind = E_EXIT;
    }
    g_native = 0;
}

/* ---------------------------------------------------------- comparing ---- */

static const char *const rname[8] = { "EAX", "ECX", "EDX", "EBX", "ESP", "EBP", "ESI", "EDI" };
#define SAY(...) do { if (n < size) n += (size_t)snprintf(out + n, size - n, __VA_ARGS__); } while (0)

static size_t diff_memory(char *out, size_t size, size_t n) {
    unsigned shown = 0, dead = 0;
    const uint32_t esp = g_end[0].kind != E_TRAP && g_end[0].r[ESP] == g_end[1].r[ESP] ? g_end[1].r[ESP] : 0;
    for (int side = 0; side < 2; ++side)
        for (uint32_t i = 0; i < pg_ndirty[side]; ++i) {
            const uint32_t pg = pg_dirty[side][i];
            if (side == 1 && pg_state[0][pg] == RW) continue;      /* compared with side 0's list */
            if (pg_state[!side][pg] == CLOSED) page_open(!side, pg, 0);
            const uint8_t *a = host_page(0, pg), *b = host_page(1, pg);
            if (!memcmp(a, b, PG_SIZE)) continue;
            for (uint32_t k = 0; k < PG_SIZE; k += 4) {
                uint32_t x, y;
                memcpy(&x, a + k, 4); memcpy(&y, b + k, 4);
                if (x == y) continue;
                const uint32_t va = (pg << PG_BITS) + k;
                /* EFLAGS in the crash context __report_gsfailure fills: AF is undefined after a logic
                 * operation, and the lifted pushfd leaves the reserved bit 1 clear */
                if ((va == 0x00ca33d0u || va == 0x00db2148u) && !((x ^ y) & ~0x12u)) continue;
                if (va < esp && esp - va < 0x100000u) {             /* what callees left below the stack pointer */
                    if (dead++ < 4) SAY(" dead@%08x=%08x/%08x", va, x, y);
                } else if (shown++ < 24) SAY(" mem@%08x=%08x/%08x", va, x, y);
            }
        }
    if (shown > 24) SAY(" mem+%u", shown - 24);
    return n;
}
/* -> differences as " name=native/x86"; empty when the runs agree */
static size_t compare(char *out, size_t size) {
    size_t n = 0;
    const End *a = &g_end[0], *b = &g_end[1];
    out[0] = 0;
    if (a->kind != b->kind) SAY(" end=%s/%s", end_name[a->kind], end_name[b->kind]);
    if (a->eip != b->eip && a->kind != E_TRAP) SAY(" EIP=%08x/%08x", a->eip, b->eip);
    const uint32_t ne = g_nev[0] < g_nev[1] ? g_nev[0] : g_nev[1];
    for (uint32_t i = 0; i < ne && i < MAXEV; ++i)
        if (g_ev[0][i].token != g_ev[1][i].token || g_ev[0][i].esp != g_ev[1][i].esp || g_ev[0][i].h != g_ev[1][i].h) {
            const Import *p = import_at(g_ev[0][i].token), *q = import_at(g_ev[1][i].token);
            SAY(" import#%u=%s/%s", i, p ? p->name : "?", q ? q->name : "?");
            break;
        }
    if (g_nev[0] != g_nev[1]) SAY(" imports=%u/%u", g_nev[0], g_nev[1]);
    if (a->kind != b->kind || a->kind == E_ABORT) return n;
    if (a->kind == E_TRAP) return diff_memory(out, size, n);      /* registers are where the lifter left them */
    for (int i = 0; i < 8; ++i) if (a->r[i] != b->r[i]) SAY(" %s=%08x/%08x", rname[i], a->r[i], b->r[i]);
    for (int i = 0; i < 8; ++i)
        if (memcmp(a->xmm[i], b->xmm[i], 16)) {
            uint32_t x[4], y[4]; memcpy(x, a->xmm[i], 16); memcpy(y, b->xmm[i], 16);
            SAY(" XMM%d=%08x.%08x.%08x.%08x/%08x.%08x.%08x.%08x", i, x[3], x[2], x[1], x[0], y[3], y[2], y[1], y[0]);
        }
    for (int i = 0; i < b->nst; ++i)
        if (memcmp(&a->st[i], &b->st[i], 8)) {
            uint64_t x, y; memcpy(&x, &a->st[i], 8); memcpy(&y, &b->st[i], 8);
            SAY(" ST%d=%016llx/%016llx", i, x, y);
        }
    return diff_memory(out, size, n);
}

typedef enum { RES_OK, RES_DIFF, RES_SKIP } Result;
static void begin(uint64_t seed) {
    g_seed = seed; g_profile = (int)((seed >> 1) & 3);
    model_seed = orc_mix(seed);
    memset(model_state, 0, sizeof model_state);
    model_state[0].brk = model_state[1].brk = HEAP_VA;
    g_nev[0] = g_nev[1] = 0;
}
/* Did the x86 run return somewhere other than behind the call? Wild stores and
 * garbage frames do that. Nested C calls cannot follow, so such a case says
 * nothing about the lifter. Runs the case again with every call and return
 * watched; -> the address of the `ret`, or 0. */
static void on_flow(uc_engine *u, uint64_t va, uint32_t size, void *x) {
    (void)x;
    static uint32_t pend;                                          /* a call or ret just before */
    static uint32_t pesp, pret;
    uint32_t esp;
    const uint8_t *p = g_image + (va - IMG_LO);
    const int ret = p[0] == 0xc3 || p[0] == 0xc2, call = p[0] == 0xe8 || (p[0] == 0xff && (p[1] & 0x38) == 0x10);
    if (!sh_n && sh_bad == 1) { pend = 0; sh_bad = 0; }
    if (!pend && !ret && !call) return;
    uc_reg_read(u, UC_X86_REG_ESP, &esp);
    if (pend == 1 && esp == pesp - 4u && sh_n < 65536) { sh_ret[sh_n] = pret; sh_esp[sh_n++] = esp; }
    pend = 0;
    if (call) { pend = 1; pesp = esp; pret = (uint32_t)va + size; }
    else if (ret && !sh_bad) {
        const uint32_t to = *(uint32_t *)(SIDE_BASE(1) + esp);
        const int skipped = sh_n && sh_esp[sh_n - 1] < esp;        /* out of a caller's frame */
        if (skipped || (sh_n && sh_esp[sh_n - 1] == esp ? sh_ret[--sh_n] != to : sh_n || is_code(to))) sh_bad = (uint32_t)va;
    }
}
static uint32_t smashed_return(const Init *in, uint32_t va) {
    static uc_engine *flow;
    static uc_context *fresh;
    uc_engine *const main_uc = uc; uc_context *const main_fresh = g_fresh;
    if (!flow) {
        uc_hook h;
        flow = uc_open_mapped();
        uc_hook_add(flow, &h, UC_HOOK_CODE, (void *)on_flow, NULL, 1, 0);
    }
    uc = flow; g_fresh = fresh;
    sh_n = 0; sh_bad = 1;
    uc_load(in);
    (void)uc_run(va);
    fresh = g_fresh; uc = main_uc; g_fresh = main_fresh;
    return g_smashed ? g_smashed : sh_bad == 1 ? 0 : sh_bad;
}

static Init g_init;
static Result run_case(uint32_t va, int block, uint64_t seed, char *out, size_t size) {
    if ((seed ^ g_seed) & 1) bss_close();
    begin(seed);
    model_block_mode = block;
    init_state(&g_init, va, block);
    uc_load(&g_init);
    g_end[1].kind = uc_run(va);
    out[0] = 0;
    if (g_end[1].kind != E_EXIT && g_end[1].kind != E_STOP && g_end[1].kind != E_TRAP) return RES_SKIP;
    uc_state(&g_end[1]);
    native_load(&g_init);
    native_run(va, block);
    native_state(&g_end[0]);
    if (g_end[0].kind == E_WRAP) { g_end[1].kind = E_WRAP; return RES_SKIP; }
    if (g_end[1].kind == E_TRAP && g_end[0].kind == E_ABORT) g_end[0].kind = E_TRAP;   /* recomp_other_swi and the like */
    if (compare(out, size)) return RES_DIFF;
    for (uint64_t i = 0; i < g_nblk && i < MAXBLK; ++i)
        if (g_blk[i] >= IMG_LO && g_blk[i] < IMG_HI) g_cov[g_blk[i] - IMG_LO] = g_blksz[i];
    return RES_OK;
}

/* ------------------------------------------------------------- set-up ---- */

static void *slurp(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(2); }
    fseek(f, 0, SEEK_END); *n = (size_t)ftell(f); rewind(f);
    void *p = malloc(*n + 1);
    if (fread(p, 1, *n, f) != *n) exit(2);
    ((char *)p)[*n] = 0;
    fclose(f);
    return p;
}
static void setup(const char *dir) {
    char path[1024]; size_t n;
    for (int side = 0; side < 2; ++side)
        if (mmap(SIDE_BASE(side), 1ull << 32, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_FIXED | MAP_NORESERVE, -1, 0) == MAP_FAILED) {
            perror("mmap"); exit(2);
        }
    snprintf(path, sizeof path, "%s/image.bin", dir);
    g_image = slurp(path, &n);
    if (n != IMG_HI - IMG_LO) { fprintf(stderr, "image.bin has the wrong size\n"); exit(2); }
    snprintf(path, sizeof path, "%s/vtables.bin", dir);
    g_vt = slurp(path, &n); g_nvt = (unsigned)(n / 4);
    for (unsigned i = 0; i < orc_nimports; ++i)
        if (orc_imports[i].slot) memcpy(g_image + (orc_imports[i].slot - IMG_LO), &orc_imports[i].token, 4);
    models_init();
    const char *patch = getenv("ORACLE_PATCH");                    /* VA:hexbyte[,...]: a wrong x86 instruction, to test the test */
    while (patch && *patch) {
        char *e; const uint32_t va = (uint32_t)strtoul(patch, &e, 16);
        g_image[va - IMG_LO] = (uint8_t)strtoul(e + 1, &e, 16);
        patch = *e == ',' ? e + 1 : NULL;
    }
    for (int p = 0; p < 4; ++p) {
        int k = 0;
        for (int c = 0; c < C_N; ++c) for (int i = 0; i < weights[p][c]; ++i) { if (k < 64) classes[p][k] = (uint8_t)c; ++k; }
        if (k != 64) { fprintf(stderr, "profile %d has %d of 64\n", p, k); exit(2); }
    }
    pg_pool = malloc((size_t)2048 * PG_SIZE);
    g_blk = malloc(MAXBLK * 4); g_blksz = malloc(MAXBLK * 2);
    g_cov = mmap(NULL, (IMG_HI - IMG_LO) * 2u, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
}
static void signals(void) {
    struct sigaction sa = { .sa_sigaction = on_fault, .sa_flags = SA_SIGINFO | SA_NODEFER };
    sigaction(SIGSEGV, &sa, NULL); sigaction(SIGBUS, &sa, NULL); sigaction(SIGILL, &sa, NULL); sigaction(SIGTRAP, &sa, NULL);
    struct sigaction ab = { .sa_handler = on_abort, .sa_flags = SA_NODEFER };
    sigaction(SIGABRT, &ab, NULL);
    struct sigaction ti = { .sa_handler = on_tick, .sa_flags = SA_NODEFER | SA_RESTART };
    sigaction(SIGVTALRM, &ti, NULL);
    struct itimerval it = { { 0, 20000 }, { 0, 20000 } };
    setitimer(ITIMER_VIRTUAL, &it, NULL);
}

/* ------------------------------------------------------------- tracing --- */

typedef struct { uint32_t addr; uint8_t size; uint64_t v; } Write;
typedef struct { uint32_t va, r[8], fl; uint64_t xmm[8][2]; int nst; double st[2]; unsigned nw; Write w[4]; } Step;
static Step *g_step; static uint32_t g_nstep, g_at;
#define MAXSTEP 400000u
struct { uint8_t CF, PF, AF, ZF, SF, OF, DF; } orc_fl;

static void on_code(uc_engine *u, uint64_t va, uint32_t size, void *x) {
    (void)size; (void)x;
    if (g_nstep && g_step[g_nstep - 1].va == (uint32_t)va) return;           /* rep: one step */
    if (g_nstep >= MAXSTEP) { uc_emu_stop(u); return; }
    Step *t = &g_step[g_nstep++];
    End e; uc_state(&e);
    t->va = (uint32_t)va; memcpy(t->r, e.r, 32); memcpy(t->xmm, e.xmm, 128); t->nst = e.nst;
    memcpy(t->st, e.st, 16); t->nw = 0;
    uc_reg_read(u, UC_X86_REG_EFLAGS, &t->fl);
}
static void on_write(uc_engine *u, uc_mem_type ty, uint64_t addr, int size, int64_t v, void *x) {
    (void)u; (void)ty; (void)x;
    if (!g_nstep) return;
    Step *t = &g_step[g_nstep - 1];
    if (t->nw < 4) t->w[t->nw++] = (Write){ (uint32_t)addr, (uint8_t)size, (uint64_t)v };
}
static void show(const Step *t, const char *who) {
    printf("  %s va=%08x fl=%s%s%s%s%s%s", who, t->va, t->fl & F_CF ? "C" : "-", t->fl & F_PF ? "P" : "-", t->fl & F_AF ? "A" : "-",
           t->fl & F_ZF ? "Z" : "-", t->fl & F_SF ? "S" : "-", t->fl & F_OF ? "O" : "-");
    for (int i = 0; i < 8; ++i) printf(" %s=%08x", rname[i], t->r[i]);
    for (int i = 0; i < 8; ++i) printf(" X%d=%016llx.%016llx", i, t->xmm[i][1], t->xmm[i][0]);
    for (int i = 0; i < t->nst && i < 2; ++i) { uint64_t b; memcpy(&b, &t->st[i], 8); printf(" ST%d=%016llx", i, b); }
    printf("\n");
}
/* called by the traced lifted code before every instruction */
void orc_va(uint32_t va, CpuState *restrict s) {
    static uint32_t last;
    if (!g_at) last = 0;
    if (va == last) return;
    last = va;
    Step t = { .va = va, .nst = 2 };
    memcpy(t.r, &s->EAX, 32);
    for (int i = 0; i < 8; ++i) memcpy(t.xmm[i], s->ZMM0 + 64 * i, 16);
    memcpy(&t.st[0], s->ST0, 8); memcpy(&t.st[1], s->ST1, 8);
    t.fl = (orc_fl.CF ? F_CF : 0) | (orc_fl.PF ? F_PF : 0) | (orc_fl.AF ? F_AF : 0) | (orc_fl.ZF ? F_ZF : 0) | (orc_fl.SF ? F_SF : 0) | (orc_fl.OF ? F_OF : 0);
    if (g_at >= g_nstep) { printf("DIVERGE past-end last=%08x\n", g_nstep ? g_step[g_nstep - 1].va : 0); show(&t, "nat"); native_stop(E_NONE, va); }
    const Step *u = &g_step[g_at];
    const char *why = NULL;
    static char buf[96];
    if (u->va != va) why = "path";
    for (int i = 0; !why && i < 8; ++i) if (u->r[i] != t.r[i]) why = rname[i];
    for (int i = 0; !why && i < 8; ++i) if (memcmp(u->xmm[i], t.xmm[i], 16)) { snprintf(buf, sizeof buf, "XMM%d", i); why = buf; }
    for (int i = 0; !why && i < u->nst && i < 2; ++i) if (memcmp(&u->st[i], &t.st[i], 8)) { snprintf(buf, sizeof buf, "ST%d", i); why = buf; }
    if (!why && g_at) {
        const Step *p = u - 1;
        for (unsigned i = 0; i < p->nw && !why; ++i) {
            if (i + 1 < p->nw && p->w[i + 1].addr == p->w[i].addr) continue;
            if (p->nw == 4) break;                                  /* a rep, or more than was kept */
            uint64_t v = 0; const uint64_t m = p->w[i].size >= 8 ? ~0ull : (1ull << (8 * p->w[i].size)) - 1;
            memcpy(&v, SIDE_BASE(0) + p->w[i].addr, p->w[i].size > 8 ? 8 : p->w[i].size);
            if ((v ^ p->w[i].v) & m) { snprintf(buf, sizeof buf, "mem@%08x:%d=%llx/%llx", p->w[i].addr, p->w[i].size, v & m, p->w[i].v & m); why = buf; }
        }
    }
    if (why) {
        const uint32_t culprit = g_at ? g_step[g_at - 1].va : 0;
        printf("DIVERGE step=%u at=%08x culprit=%08x what=%s\n", g_at, va, culprit, why);
        for (uint32_t k = g_at > 4 ? g_at - 4 : 0; k <= g_at; ++k) show(&g_step[k], "x86");
        show(&t, "nat");
        native_stop(E_NONE, va);
    }
    ++g_at;
}
static int trace(uint32_t va, int block, uint64_t seed, const char *lib) {
    g_step = malloc(sizeof(Step) * MAXSTEP);
    uc_hook h;
    uc_hook_add(uc, &h, UC_HOOK_CODE, (void *)on_code, NULL, 1, 0);
    uc_hook_add(uc, &h, UC_HOOK_MEM_WRITE, (void *)on_write, NULL, 1, 0);
    Init in;
    begin(seed); model_block_mode = block;
    init_state(&in, va, block);
    const uint32_t bad = smashed_return(&in, va);
    if (bad) printf("SMASHED the return at %08x does not go back to its caller\n", bad);
    pages_reset();
    begin(seed);
    init_state(&in, va, block);
    uc_load(&in);
    g_end[1].kind = uc_run(va);
    uc_state(&g_end[1]);
    printf("X86 end=%s eip=%08x steps=%u blocks=%llu\n", end_name[g_end[1].kind], g_end[1].eip, g_nstep, g_nblk);
    if (!lib) {                                                    /* the functions a traced build needs */
        for (uint32_t i = 0; i < g_nstep; ++i) printf("V %08x\n", g_step[i].va);
        return 0;
    }
    void *dl = dlopen(lib, RTLD_NOW);
    if (!dl) { printf("ERROR %s\n", dlerror()); return 2; }
    g_trace_lookup = (fn_t (*)(uint32_t))dlsym(dl, "orc_trace_fn");
    native_load(&in);
    native_run(va, block);
    native_state(&g_end[0]);
    static char out[8192];
    if (g_end[0].kind == E_NONE) return 0;
    printf("NATIVE end=%s eip=%08x steps=%u\n", end_name[g_end[0].kind], g_end[0].eip, g_at);
    if (compare(out, sizeof out)) printf("FINAL%s\n", out);
    else printf("AGREE\n");
    return 0;
}

/* ------------------------------------------------------------- session --- */

void session_begin(uint64_t seed) { begin(seed); pg_limit = 60000; model_block_mode = 0; model_quiet_alloc = 1; }
void session_write(uint32_t va, const void *p, uint32_t n) { for (int s = 0; s < 2; ++s) memcpy(SIDE_BASE(s) + va, p, n); }
const uint8_t *session_mem(uint32_t va, uint32_t n) { return memcmp(SIDE_BASE(0) + va, SIDE_BASE(1) + va, n) ? NULL : SIDE_BASE(1) + va; }
int session_call(uint32_t va, unsigned nargs, const uint32_t *args, uint32_t *eax, char *why, unsigned nwhy) {
    Init in; memset(&in, 0, sizeof in);
    in.r[ESP] = STACK_VA - 4u - 4u * nargs;
    uint32_t a[17] = { SENTINEL_VA };
    memcpy(a + 1, args, 4u * nargs);
    session_write(in.r[ESP], a, 4u + 4u * nargs);
    g_nev[0] = g_nev[1] = 0;
    uc_load(&in);
    g_end[1].kind = uc_run(va);
    uc_state(&g_end[1]);
    native_load(&in);
    native_run(va, 0);
    native_state(&g_end[0]);
    *eax = g_end[1].r[EAX];
    return compare(why, nwhy) != 0;
}
uint64_t session_blocks(void) { return g_nblk; }

/* ---------------------------------------------------------------- main --- */

typedef struct { uint32_t next; } Shared;

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: oracle DIR sweep|case|trace|lua ...   (see sweep.py)\n"); return 2; }
    setup(argv[1]);
    const char *mode = argv[2];
    if (!strcmp(mode, "case") || !strcmp(mode, "trace")) {         /* f|b VA SEED [LIB] */
        const int block = argv[3][0] == 'b';
        const uint32_t va = (uint32_t)strtoul(argv[4], NULL, 16);
        const uint64_t seed = strtoull(argv[5], NULL, 0);
        static char out[16384];
        uc_setup(); signals();
        if (!strcmp(mode, "trace")) return trace(va, block, seed, argc > 6 ? argv[6] : NULL);
        const Result r = run_case(va, block, seed, out, sizeof out);
        printf("%s x86=%s eip=%08x native=%s eip=%08x blocks=%llu imports=%u uc=%d%s\n", r == RES_OK ? "OK" : r == RES_DIFF ? "DIFF" : "SKIP",
               end_name[g_end[1].kind], g_end[1].eip, end_name[g_end[0].kind], g_end[0].eip, g_nblk, g_nev[1], g_ucerr, out);
        return r == RES_DIFF;
    }
    if (!strcmp(mode, "judge")) {                                  /* FILE of "f|b VA SEED": what are these cases? */
        FILE *f = fopen(argv[3], "r"); char k; uint32_t va; unsigned long long seed;
        static char out[16384];
        if (!f) { perror(argv[3]); return 2; }
        uc_setup(); signals();
        while (fscanf(f, " %c %x %llu", &k, &va, &seed) == 3) {
            const Result r = run_case(va, k == 'b', seed, out, sizeof out);
            uint32_t bad = 0;
            if (r == RES_DIFF) {
                pages_reset(); begin(seed);
                init_state(&g_init, va, k == 'b');
                bad = smashed_return(&g_init, va);
            }
            printf("%c %c %08x %llu%s\n", r == RES_OK ? 'O' : r == RES_SKIP ? 'S' : bad ? 'H' : 'D', k, va, seed, r == RES_DIFF ? out : "");
            fflush(stdout);
            pages_reset();
        }
        fclose(f);
        return 0;
    }
    if (!strcmp(mode, "lua")) { uc_setup(); signals(); return lua_session(argc - 3, argv + 3); }

    /* sweep STARTS SHARD NSHARDS SEED0 NSEEDS OUT COV: one line per case, by its first letter
     * O matched, D differs, S not comparable, U both sides jumped to an address with no lifted code,
     * H the x86 run smashed a return address, C the oracle itself died */
    FILE *f = fopen(argv[3], "r");
    if (!f) { perror(argv[3]); return 2; }
    const unsigned shard = (unsigned)atoi(argv[4]), nshard = (unsigned)atoi(argv[5]);
    const uint64_t seed0 = strtoull(argv[6], NULL, 0); const unsigned nseeds = (unsigned)atoi(argv[7]);
    uint32_t *vas = malloc(4u << 20), nva = 0, k = 0; char *kinds = malloc(1u << 20); char kc; uint32_t v;
    while (fscanf(f, " %c %x", &kc, &v) == 2) if (k++ % nshard == shard && nva < 1u << 20) { kinds[nva] = kc; vas[nva++] = v; }
    fclose(f);
    Shared *sh = mmap(NULL, 16384, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
    int fd = open(argv[8], O_WRONLY | O_CREAT | O_TRUNC | O_APPEND, 0644);
    while (sh->next < nva * nseeds) {
        const pid_t pid = fork();
        if (pid == 0) {
            FILE *o = fdopen(fd, "w");
            char err[1024]; snprintf(err, sizeof err, "%s.err", argv[8]);
            const int ef = open(err, O_RDWR | O_CREAT | O_TRUNC, 0644); dup2(ef, 2);
            uc_setup(); signals();
            static char out[16384];
            while (sh->next < nva * nseeds) {
                const uint32_t i = sh->next % nva; const uint64_t seed = seed0 + sh->next / nva;
                const int block = kinds[i] == 'b';
                lseek(2, 0, SEEK_SET);
                const Result r = run_case(vas[i], block, seed, out, sizeof out);
                const EndKind nat = g_end[0].kind, x86 = g_end[1].kind; const uint32_t nat_eip = g_end[0].eip;
                if (r == RES_DIFF) {
                    char msg[200] = "";
                    if (nat == E_ABORT) {
                        const ssize_t got = pread(ef, msg, sizeof msg - 1, 0);
                        msg[got > 0 ? got : 0] = 0;
                        for (char *c = msg; *c; ++c) if (*c == '\n') { *c = 0; break; }
                    }
                    uint32_t bad = 0;
                    if (nat == E_UNLIFTED) {                        /* the x86 went there as well? */
                        for (uint64_t k = 0; k < g_nblk && k < MAXBLK && !bad; ++k) bad = g_blk[k] == nat_eip;
                    }
                    if (bad) fprintf(o, "U %c %08x %llu %08x\n", kinds[i], vas[i], seed, nat_eip);
                    else {
                        pages_reset(); begin(seed);
                        init_state(&g_init, vas[i], block);
                        bad = smashed_return(&g_init, vas[i]);
                        fprintf(o, "%c %c %08x %llu%s%s%s\n", bad ? 'H' : 'D', kinds[i], vas[i], seed, out, *msg ? " msg=" : "", msg);
                    }
                } else if (r == RES_OK) fprintf(o, "O %c %08x %llu %s\n", kinds[i], vas[i], g_nblk, end_name[x86]);
                else fprintf(o, "S %c %08x %s %08x\n", kinds[i], vas[i], end_name[x86], g_end[1].eip);
                if (g_deep_va) fprintf(o, "X %08x\n", g_deep_va);
                pages_reset();
                fflush(o);
                ++sh->next;
            }
            fflush(o);
            _exit(0);
        }
        int st;
        waitpid(pid, &st, 0);
        if (WIFEXITED(st) && WEXITSTATUS(st) == 0) break;
        char line[96];
        const uint32_t i = sh->next % nva;
        const int len = snprintf(line, sizeof line, "C %c %08x %llu %s%d\n", kinds[i], vas[i], seed0 + sh->next / nva,
                                 WIFSIGNALED(st) ? "signal-" : "exit-", WIFSIGNALED(st) ? WTERMSIG(st) : WEXITSTATUS(st));
        (void)!write(fd, line, (size_t)len);
        ++sh->next;
    }
    f = fopen(argv[9], "w");
    for (uint32_t i = 0; i < IMG_HI - IMG_LO; ++i) if (g_cov[i]) fprintf(f, "%x %u\n", IMG_LO + i, g_cov[i]);
    fclose(f);
    return 0;
}
