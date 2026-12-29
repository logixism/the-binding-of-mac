/* models.c -- deterministic stand-ins for the DLL imports.
 *
 * One C function serves both sides: it sees the registers and the base of the
 * side's own guest memory, so whatever it does it does identically, and a
 * difference can only come from the code around the call. The common CRT calls
 * behave as they should (loops over memcpy, malloc and strlen-like results run
 * on); anything else returns a value drawn from the seed. */
#include "oracle.h"
#include "isaac_libm.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

ModelState model_state[2];
uint64_t model_seed;
int model_block_mode, model_quiet_alloc;

#define P(va) (M + (uint32_t)(va))
static uint32_t rd(uint8_t *M, uint32_t va) { uint32_t v; memcpy(&v, P(va), 4); return v; }
static void wr(uint8_t *M, uint32_t va, uint32_t v) { memcpy(P(va), &v, 4); }
#define ARG(n) rd(M, r->r[ESP] + 4u + 4u * (n))
static double argd(Regs *r, uint8_t *M, unsigned n) { double d; memcpy(&d, P(r->r[ESP] + 4u + 4u * n), 8); return d; }
static float argf(Regs *r, uint8_t *M, unsigned n) { float d; memcpy(&d, P(r->r[ESP] + 4u + 4u * n), 4); return d; }
#define MODEL(name) static Action m_##name(Regs *r, uint8_t *M)
#define RET(v) do { r->r[EAX] = (uint32_t)(v); return M_RET; } while (0)
#define RETD(v) do { r->st[0] = (v); r->fpush = 1; return M_RET; } while (0)
#define SANE(n) do { if ((n) > 0x80000u) return M_STOP; } while (0)

static uint32_t slen(uint8_t *M, uint32_t s) { return (uint32_t)strnlen((char *)P(s), 0x10000); }

/* ---- the default: a plausible result, the same on both sides ------------- */
MODEL(generic) {
    (void)M;
    uint64_t h = orc_mix(model_seed ^ (++model_state[r->side].ncalls * 0x9e3779b97f4a7c15ull));
    switch (h & 7) {
    case 0: case 1: RET(0);
    case 2: case 3: RET(1);
    case 4: RET((h >> 8) & 0xff);
    default: RET(POOL_VA + (uint32_t)((h >> 8) & 0xfff) * 0x100u);
    }
}
MODEL(zero) { (void)M; RET(0); }
MODEL(stop) { (void)r; (void)M; return M_STOP; }
MODEL(arg0) { RET(ARG(0)); }

/* ---- memory -------------------------------------------------------------- */
static uint32_t alloc(Regs *r, uint8_t *M, uint32_t n) {
    if (n > 0x1000000u) return 0;
    ModelState *s = &model_state[r->side];
    uint32_t p = s->brk + 16u;
    s->brk = (p + n + 31u) & ~15u;
    wr(M, p - 8u, n);
    return p;
}
MODEL(malloc) { RET(alloc(r, M, ARG(0))); }
MODEL(calloc) {
    uint64_t n = (uint64_t)ARG(0) * ARG(1);
    if (n > 0x100000u) RET(0);
    uint32_t p = alloc(r, M, (uint32_t)n);
    if (p) memset(P(p), 0, n);
    RET(p);
}
MODEL(realloc) {
    uint32_t old = ARG(0), n = ARG(1);
    if (!n && old) RET(0);
    uint32_t p = alloc(r, M, n);
    if (p && old) {
        uint32_t k = old >= HEAP_VA ? rd(M, old - 8u) : n;
        if (k > n) k = n;
        SANE(k);
        memmove(P(p), P(old), k);
    }
    RET(p);
}
MODEL(memcpy) { uint32_t n = ARG(2); SANE(n); memmove(P(ARG(0)), P(ARG(1)), n); RET(ARG(0)); }
MODEL(memset) { uint32_t n = ARG(2); SANE(n); memset(P(ARG(0)), (int)ARG(1), n); RET(ARG(0)); }
MODEL(memchr) {
    uint32_t n = ARG(2); if (n > 0x80000u) n = 0x80000u;
    uint8_t *p = P(ARG(0)), *q = memchr(p, (int)ARG(1), n);
    RET(q ? ARG(0) + (uint32_t)(q - p) : 0);
}

/* ---- strings ------------------------------------------------------------- */
#define S(n) ((char *)P(ARG(n)))
static uint32_t back(uint8_t *M, const char *q) { return q ? (uint32_t)((const uint8_t *)q - M) : 0; }
static int sign(int v) { return (v > 0) - (v < 0); }
MODEL(strchr) { RET(back(M, strchr(S(0), (int)ARG(1)))); }
MODEL(strrchr) { RET(back(M, strrchr(S(0), (int)ARG(1)))); }
MODEL(strstr) { RET(back(M, strstr(S(0), S(1)))); }
MODEL(strpbrk) { RET(back(M, strpbrk(S(0), S(1)))); }
MODEL(strspn) { RET(strspn(S(0), S(1))); }
MODEL(strcspn) { RET(strcspn(S(0), S(1))); }
MODEL(strcoll) { RET(sign(strcmp(S(0), S(1)))); }
MODEL(strncmp) { RET(sign(strncmp(S(0), S(1), ARG(2)))); }
MODEL(stricmp) { RET(sign(strcasecmp(S(0), S(1)))); }
MODEL(strnicmp) { RET(sign(strncasecmp(S(0), S(1), ARG(2)))); }
MODEL(strncpy) {
    uint32_t n = ARG(2), k = slen(M, ARG(1)); SANE(n);
    if (k > n) k = n;
    memmove(P(ARG(0)), P(ARG(1)), k); memset(P(ARG(0) + k), 0, n - k);
    RET(ARG(0));
}
MODEL(strncpy_s) {                                     /* dst, size, src, count */
    uint32_t cap = ARG(1), n = ARG(3), k = slen(M, ARG(2));
    if (n < k) k = n;
    if (!cap || k >= cap) return M_STOP;
    memmove(P(ARG(0)), P(ARG(2)), k); *P(ARG(0) + k) = 0;
    RET(0);
}
MODEL(strcat_s) {
    uint32_t at = slen(M, ARG(0)), k = slen(M, ARG(2));
    if (at + k >= ARG(1)) return M_STOP;
    memmove(P(ARG(0) + at), P(ARG(2)), k + 1); RET(0);
}
MODEL(strcpy_s) {
    uint32_t k = slen(M, ARG(2));
    if (k >= ARG(1)) return M_STOP;
    memmove(P(ARG(0)), P(ARG(2)), k + 1); RET(0);
}
MODEL(strdup) {
    uint32_t k = slen(M, ARG(0)) + 1, p = alloc(r, M, k);
    memcpy(P(p), P(ARG(0)), k); RET(p);
}
#define CT(f) MODEL(f) { int c = (int)ARG(0); RET((unsigned)c < 128u && f(c) != 0); }
CT(isspace) CT(isdigit) CT(isalpha) CT(isalnum) CT(ispunct) CT(isupper) CT(islower) CT(isxdigit) CT(iscntrl) CT(isgraph)
MODEL(tolower) { int c = (int)ARG(0); (void)M; RET(c >= 'A' && c <= 'Z' ? c + 32 : c); }
MODEL(toupper) { int c = (int)ARG(0); (void)M; RET(c >= 'a' && c <= 'z' ? c - 32 : c); }

/* ---- numbers ------------------------------------------------------------- */
MODEL(atoi) { RET((int32_t)strtoll(S(0), NULL, 10)); }
MODEL(atof) { RETD(strtod(S(0), NULL)); }
MODEL(strtod) {
    char *e; double d = strtod(S(0), &e);
    if (ARG(1)) wr(M, ARG(1), back(M, e));
    RETD(d);
}
MODEL(strtol) {
    char *e; unsigned b = ARG(2); long long v = strtoll(S(0), &e, b == 1 || b > 36 ? 10 : (int)b);
    if (ARG(1)) wr(M, ARG(1), back(M, e));
    RET(v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : v);
}
MODEL(strtoul) {
    char *e; unsigned b = ARG(2); unsigned long long v = strtoull(S(0), &e, b == 1 || b > 36 ? 10 : (int)b);
    if (ARG(1)) wr(M, ARG(1), back(M, e));
    RET(v > UINT32_MAX ? UINT32_MAX : v);
}
MODEL(strtoull) {
    char *e; unsigned b = ARG(2); unsigned long long v = strtoull(S(0), &e, b == 1 || b > 36 ? 10 : (int)b);
    if (ARG(1)) wr(M, ARG(1), back(M, e));
    r->r[EDX] = (uint32_t)(v >> 32);
    RET(v);
}
#define SSE1(n) MODEL(sse_##n) { (void)M; r->xmm0 = isaac_crt_##n(r->xmm0); r->xmm0_dirty = 1; return M_RET; }
SSE1(sin) SSE1(cos) SSE1(tan) SSE1(asin) SSE1(acos) SSE1(atan) SSE1(exp) SSE1(log) SSE1(log10) SSE1(sqrt)
MODEL(sse_pow) { (void)M; r->xmm0 = isaac_crt_pow(r->xmm0, r->xmm1); r->xmm0_dirty = 1; return M_RET; }
MODEL(ciatan2) { (void)M; r->st[0] = isaac_x87_atan2(r->st[1], r->st[0]); r->fpop = 2; r->fpush = 1; return M_RET; }
MODEL(cifmod) { (void)M; r->st[0] = isaac_fmod(r->st[1], r->st[0]); r->fpop = 2; r->fpush = 1; return M_RET; }
MODEL(floor) { RETD(isaac_crt_floor(argd(r, M, 0))); }
MODEL(ceil) { RETD(isaac_crt_ceil(argd(r, M, 0))); }
MODEL(roundf) { RETD(isaac_crt_roundf(argf(r, M, 0))); }
MODEL(copysignf) { RETD(isaac_crt_copysignf(argf(r, M, 0), argf(r, M, 1))); }
MODEL(fminf) { RETD(isaac_crt_fminf(argf(r, M, 0), argf(r, M, 1))); }
MODEL(nextafterf) { RETD(isaac_crt_nextafterf(argf(r, M, 0), argf(r, M, 1))); }
MODEL(ldexp) { RETD(isaac_crt_ldexp(argd(r, M, 0), (int)ARG(2))); }
MODEL(frexp) { int e; double d = isaac_crt_frexp(argd(r, M, 0), &e); wr(M, ARG(2), (uint32_t)e); RETD(d); }
MODEL(modf) { double ip, d = isaac_crt_modf(argd(r, M, 0), &ip); memcpy(P(ARG(2)), &ip, 8); RETD(d); }
MODEL(fdclass) { RET(isaac_crt_fdclass(argf(r, M, 0)) & 0xffff); }
MODEL(except1) { RETD(argd(r, M, 4)); }

/* ---- printf -------------------------------------------------------------- */
static uint32_t format(uint8_t *M, char *out, uint32_t cap, const char *f, uint32_t ap) {
    uint32_t n = 0;
    char spec[64], one[512];
    for (; *f && n < 60000; ++f) {
        if (*f != '%') { if (n < cap) out[n] = *f; ++n; continue; }
        unsigned k = 0; spec[k++] = '%'; ++f;
        int wide = 0;
        while (*f && strchr("-+ #0123456789.*", *f) && k < 40) {
            if (*f == '*') { k += (unsigned)snprintf(spec + k, 16, "%d", (int)rd(M, ap) % 200); ap += 4; ++f; }
            else spec[k++] = *f++;
        }
        for (;;) {
            if (f[0] == 'l' && f[1] == 'l') { wide = 1; f += 2; }
            else if (!strncmp(f, "I64", 3)) { wide = 1; f += 3; }
            else if (*f == 'l' || *f == 'h' || *f == 'z' || *f == 'L' || *f == 't') ++f;
            else break;
        }
        char c = *f;
        if (!c) break;
        int len;
        spec[k] = 0;
        char *w = strpbrk(spec, "123456789");                    /* keep a wild width inside `one` */
        if (w && strtol(w, NULL, 10) > 200) { strcpy(spec, "%"); k = 1; }
        if (c == '%') len = snprintf(one, sizeof one, "%%");
        else if (strchr("aAeEfFgG", c)) {
            double d; memcpy(&d, P(ap), 8); ap += 8; spec[k++] = c; spec[k] = 0;
            len = snprintf(one, sizeof one, spec, d);
        } else if (strchr("diouxXc", c)) {
            if (wide) { uint64_t v; memcpy(&v, P(ap), 8); ap += 8; spec[k++] = 'l'; spec[k++] = 'l'; spec[k++] = c; spec[k] = 0; len = snprintf(one, sizeof one, spec, v); }
            else { uint32_t v = rd(M, ap); ap += 4; spec[k++] = c; spec[k] = 0; len = snprintf(one, sizeof one, spec, v); }
        } else if (c == 'p') { len = snprintf(one, sizeof one, "%08X", rd(M, ap)); ap += 4; }
        else if (c == 's') {
            uint32_t s = rd(M, ap); ap += 4; const char *t = s ? (const char *)P(s) : "(null)";
            spec[k++] = c; spec[k] = 0;
            char *dot = strchr(spec, '.');
            uint32_t lim = dot ? (uint32_t)atoi(dot + 1) : 60000u, m = (uint32_t)strnlen(t, lim);
            int width = atoi(spec + 1), left = width < 0, pad = abs(width) > (int)m ? abs(width) - (int)m : 0;
            for (int i = 0; i < pad && !left; ++i) { if (n < cap) out[n] = ' '; ++n; }
            for (uint32_t i = 0; i < m; ++i) { if (n < cap) out[n] = t[i]; ++n; }
            for (int i = 0; i < pad && left; ++i) { if (n < cap) out[n] = ' '; ++n; }
            continue;
        } else len = snprintf(one, sizeof one, "?");
        if (len > (int)sizeof one - 1) len = sizeof one - 1;
        for (int i = 0; i < len; ++i) { if (n < cap) out[n] = one[i]; ++n; }
    }
    return n;
}
static char fmtbuf[2][65536];
static Action put(Regs *r, uint8_t *M, uint32_t buf, uint32_t cap, uint32_t fmt, uint32_t ap) {
    uint32_t n = format(M, fmtbuf[r->side], 65535, (char *)P(fmt), ap);
    if (buf && cap) {
        uint32_t k = n < cap ? n : cap - 1;
        memcpy(P(buf), fmtbuf[r->side], k); *P(buf + k) = 0;
    }
    RET(n);
}
MODEL(vsprintf) { return put(r, M, ARG(2), ARG(3), ARG(4), ARG(6)); }            /* opts(2) buf n fmt loc ap */
MODEL(vsnprintf_s) { return put(r, M, ARG(2), ARG(3), ARG(5), ARG(7)); }
MODEL(vfprintf) { return put(r, M, 0, 0, ARG(3), ARG(5)); }
MODEL(fwrite) { RET(ARG(2)); }
MODEL(iob) { RET(SCRATCH_VA + 0x400u + 32u * (ARG(0) & 3u)); }
MODEL(errno_) { (void)M; RET(SCRATCH_VA + 0x10u); }
MODEL(localeconv) { wr(M, SCRATCH_VA + 0x20u, SCRATCH_VA + 0x60u); wr(M, SCRATCH_VA + 0x60u, '.'); RET(SCRATCH_VA + 0x20u); }

/* ---- time ---------------------------------------------------------------- */
MODEL(time64) {
    uint64_t t = 1700000000ull + 7u * model_state[r->side].clock++;
    if (ARG(0)) memcpy(P(ARG(0)), &t, 8);
    r->r[EDX] = (uint32_t)(t >> 32); RET(t);
}
MODEL(clock) { (void)M; RET(1000u + 13u * model_state[r->side].clock++); }
MODEL(gmtime64) {
    int64_t t; memcpy(&t, P(ARG(0)), 8);
    if (t < 0 || t > 32535215999ll) RET(0);
    struct tm tm; time_t tt = t; gmtime_r(&tt, &tm);
    int32_t v[9] = { tm.tm_sec, tm.tm_min, tm.tm_hour, tm.tm_mday, tm.tm_mon, tm.tm_year, tm.tm_wday, tm.tm_yday, 0 };
    memcpy(P(SCRATCH_VA + 0x80u), v, 36); RET(SCRATCH_VA + 0x80u);
}
MODEL(mktime64) { (void)M; r->r[EDX] = 0; RET(1700000000u); }

MODEL(module_name) {
    static const char name[] = "C:\\isaac\\isaac-ng.exe";
    if (ARG(2) < sizeof name) return M_STOP;
    memcpy(P(ARG(1)), name, sizeof name); RET(sizeof name - 1);
}

/* ---- C++ and control flow ------------------------------------------------ */
MODEL(dynamic_cast) {
    if (!ARG(0)) RET(0);
    RET((orc_mix(model_seed + ARG(3)) & 3) ? ARG(0) : 0);
}
MODEL(setjmp3) {
    if (model_block_mode) return M_STOP;
    uint32_t e = ARG(0);
    wr(M, e, r->r[EBP]); wr(M, e + 4, r->r[EBX]); wr(M, e + 8, r->r[EDI]); wr(M, e + 12, r->r[ESI]);
    wr(M, e + 16, r->r[ESP] + 4u); wr(M, e + 20, rd(M, r->r[ESP]));
    RET(0);
}
MODEL(longjmp) {
    if (model_block_mode) return M_STOP;
    uint32_t e = ARG(0), v = ARG(1);
    r->r[EBP] = rd(M, e); r->r[EBX] = rd(M, e + 4); r->r[EDI] = rd(M, e + 8); r->r[ESI] = rd(M, e + 12);
    r->r[ESP] = rd(M, e + 16); r->eip = rd(M, e + 20); r->r[EAX] = v ? v : 1u;
    return M_JUMP;
}

static const struct { const char *name; model_fn fn; } table[] = {
    {"malloc", m_malloc}, {"calloc", m_calloc}, {"realloc", m_realloc}, {"free", m_zero},
    {"memcpy", m_memcpy}, {"memmove", m_memcpy}, {"memset", m_memset}, {"memchr", m_memchr},
    {"strchr", m_strchr}, {"strrchr", m_strrchr}, {"strstr", m_strstr}, {"strpbrk", m_strpbrk},
    {"strspn", m_strspn}, {"strcspn", m_strcspn}, {"strcoll", m_strcoll}, {"strncmp", m_strncmp},
    {"_stricmp", m_stricmp}, {"_strnicmp", m_strnicmp}, {"strncpy", m_strncpy}, {"strncpy_s", m_strncpy_s},
    {"strcat_s", m_strcat_s}, {"strcpy_s", m_strcpy_s}, {"_strdup", m_strdup},
    {"isspace", m_isspace}, {"isdigit", m_isdigit}, {"isalpha", m_isalpha}, {"isalnum", m_isalnum},
    {"ispunct", m_ispunct}, {"isupper", m_isupper}, {"islower", m_islower}, {"isxdigit", m_isxdigit},
    {"iscntrl", m_iscntrl}, {"isgraph", m_isgraph}, {"tolower", m_tolower}, {"toupper", m_toupper},
    {"atoi", m_atoi}, {"atof", m_atof}, {"strtod", m_strtod}, {"strtol", m_strtol}, {"strtoul", m_strtoul},
    {"strtoull", m_strtoull},
    {"_libm_sse2_sin_precise", m_sse_sin}, {"_libm_sse2_cos_precise", m_sse_cos}, {"_libm_sse2_tan_precise", m_sse_tan},
    {"_libm_sse2_asin_precise", m_sse_asin}, {"_libm_sse2_acos_precise", m_sse_acos}, {"_libm_sse2_atan_precise", m_sse_atan},
    {"_libm_sse2_exp_precise", m_sse_exp}, {"_libm_sse2_log_precise", m_sse_log}, {"_libm_sse2_log10_precise", m_sse_log10},
    {"_libm_sse2_sqrt_precise", m_sse_sqrt}, {"_libm_sse2_pow_precise", m_sse_pow},
    {"_CIatan2", m_ciatan2}, {"_CIfmod", m_cifmod}, {"floor", m_floor}, {"ceil", m_ceil}, {"roundf", m_roundf},
    {"copysignf", m_copysignf}, {"fminf", m_fminf}, {"nextafterf", m_nextafterf}, {"ldexp", m_ldexp},
    {"frexp", m_frexp}, {"modf", m_modf}, {"_fdclass", m_fdclass}, {"_except1", m_except1},
    {"__stdio_common_vsprintf", m_vsprintf}, {"__stdio_common_vsprintf_s", m_vsprintf},
    {"__stdio_common_vsnprintf_s", m_vsnprintf_s}, {"__stdio_common_vfprintf", m_vfprintf},
    {"fwrite", m_fwrite}, {"__acrt_iob_func", m_iob}, {"_errno", m_errno_}, {"localeconv", m_localeconv},
    {"_time64", m_time64}, {"clock", m_clock}, {"_gmtime64", m_gmtime64}, {"_localtime64", m_gmtime64},
    {"_mktime64", m_mktime64}, {"_mkgmtime64", m_mktime64},
    {"__RTDynamicCast", m_dynamic_cast}, {"_setjmp3", m_setjmp3}, {"longjmp", m_longjmp},
    {"_Mtx_lock", m_zero}, {"_Mtx_unlock", m_zero}, {"_Mtx_init_in_situ", m_zero}, {"_Mtx_destroy_in_situ", m_zero},
    {"_initialize_onexit_table", m_zero}, {"_register_onexit_function", m_zero}, {"_crt_atexit", m_zero},
    {"fflush", m_zero}, {"setvbuf", m_zero}, {"setlocale", m_zero}, {"getenv", m_zero},
    {"GetModuleFileNameA", m_module_name},
    {"??0_Lockit@std@@QAE@H@Z", m_arg0},
    /* these never return, or call back into the guest */
    {"abort", m_stop}, {"exit", m_stop}, {"_exit", m_stop}, {"terminate", m_stop}, {"_CxxThrowException", m_stop},
    {"_invalid_parameter_noinfo_noreturn", m_stop}, {"_wassert", m_stop}, {"_purecall", m_stop}, {"ExitProcess", m_stop},
    {"__std_terminate", m_stop}, {"_cexit", m_stop}, {"_c_exit", m_stop}, {"qsort", m_stop}, {"_initterm", m_stop},
    {"_initterm_e", m_stop}, {"_execute_onexit_table", m_stop}, {"_except_handler4_common", m_stop},
    {"__CxxFrameHandler3", m_stop}, {"TerminateProcess", m_stop}, {"RaiseException", m_stop},
};

void models_init(void) {
    for (unsigned i = 0; i < orc_nimports; ++i) {
        const char *n = orc_imports[i].name;
        orc_imports[i].fn = m_generic;
        if (!strncmp(n, "?_X", 3) || !strncmp(n, "?_Throw_C_error", 15)) orc_imports[i].fn = m_stop;
        for (unsigned k = 0; k < sizeof table / sizeof table[0]; ++k)
            if (!strcmp(n, table[k].name)) orc_imports[i].fn = table[k].fn;
    }
}
