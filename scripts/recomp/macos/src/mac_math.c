/* mac_math.c -- the math and number-parsing imports of the game and of its Lua
 * DLL, bit for bit as Microsoft's x86 ucrtbase.dll computes them.
 *
 * Online play keeps every player's simulation in step by running the same
 * inputs, so these must not come from the host's libm: the arithmetic lives in
 * macos/libm (see its README), and this file is only the calling conventions.
 *
 *   _libm_sse2_*_precise   argument in XMM0 (XMM1), result in XMM0
 *   _CI*                   arguments on the x87 stack, last one on top
 *   everything else        cdecl, floating results in ST0 */
#include "isaac_host.h"
#include "shim_decls.h"
#include "isaac_libm.h"

#include <stdlib.h>
#include <string.h>
#include <xlocale.h>

int isaac_x86_strtod(const char *s, unsigned width, double *out);

#define ERRNO_CELL_VA (ISAAC_TEB_VA + 0x800u)          /* host_shims_crt.c */
#define G_EDOM   33u
#define G_ERANGE 34u

/* ---------------------------------------------------- argument plumbing -- */

static double xmm(const uint8_t *z) { double d; memcpy(&d, z, 8); return d; }
static float arg_f(const CpuState *cpu, unsigned n) {
    const uint32_t b = isaac_arg(cpu, n);
    float f;
    memcpy(&f, &b, 4);
    return f;
}
static void set_st(uint8_t *st, double v) { memcpy(st, &v, 8); memset(st + 8, 0, 2); }
static void ret_d(CpuState *cpu, double v) { set_st(cpu->ST0, v); }

static void st_pop(CpuState *cpu) {
    memcpy(cpu->ST0, cpu->ST1, 10);
    memcpy(cpu->ST1, cpu->ST2, 10);
    memcpy(cpu->ST2, cpu->ST3, 10);
    memcpy(cpu->ST3, cpu->ST4, 10);
    memcpy(cpu->ST4, cpu->ST5, 10);
    memcpy(cpu->ST5, cpu->ST6, 10);
    memcpy(cpu->ST6, cpu->ST7, 10);
}

/* The CRT reports a domain or range error through errno. */
static double note_error(double r, int args_finite) {
    if (__builtin_expect(r - r != 0, 0) && args_finite)
        isaac_w32(ERRNO_CELL_VA, r != r ? G_EDOM : G_ERANGE);
    return r;
}

/* ---------------------------------------------------- _libm_sse2_* ------- */

#define SSE1(name)                                                            \
    void imp_api_ms_win_crt_math___libm_sse2_##name##_precise(                \
            CpuState *restrict cpu) {                                         \
        const double x = xmm(cpu->ZMM0);                                      \
        const double r = note_error(isaac_crt_##name(x), x - x == 0);         \
        memcpy(cpu->ZMM0, &r, 8);                                             \
    }
SSE1(sin)
SSE1(cos)
SSE1(tan)
SSE1(asin)
SSE1(acos)
SSE1(atan)
SSE1(exp)
SSE1(log)
SSE1(log10)
SSE1(sqrt)

void imp_api_ms_win_crt_math___libm_sse2_pow_precise(CpuState *restrict cpu) {
    const double x = xmm(cpu->ZMM0), y = xmm(cpu->ZMM1);
    const double r = note_error(isaac_crt_pow(x, y), x - x == 0 && y - y == 0);
    memcpy(cpu->ZMM0, &r, 8);
}

/* ---------------------------------------------------- _CI* --------------- */

void imp_api_ms_win_crt_math___CIatan2(CpuState *restrict cpu) {
    const double y = xmm(cpu->ST1), x = xmm(cpu->ST0);
    st_pop(cpu);
    ret_d(cpu, isaac_x87_atan2(y, x));
}
void imp_api_ms_win_crt_math___CIfmod(CpuState *restrict cpu) {
    const double x = xmm(cpu->ST1), y = xmm(cpu->ST0);
    st_pop(cpu);
    ret_d(cpu, note_error(isaac_fmod(x, y), x - x == 0 && y - y == 0));
}

/* ---------------------------------------------------- cdecl -------------- */

void imp_api_ms_win_crt_math__floor(CpuState *restrict cpu) { ret_d(cpu, isaac_crt_floor(isaac_arg_f64(cpu, 0))); }
void imp_api_ms_win_crt_math__ceil(CpuState *restrict cpu)  { ret_d(cpu, isaac_crt_ceil(isaac_arg_f64(cpu, 0))); }
void imp_api_ms_win_crt_math__roundf(CpuState *restrict cpu) { ret_d(cpu, isaac_crt_roundf(arg_f(cpu, 0))); }
void imp_api_ms_win_crt_math__copysignf(CpuState *restrict cpu) {
    ret_d(cpu, isaac_crt_copysignf(arg_f(cpu, 0), arg_f(cpu, 1)));
}
void imp_api_ms_win_crt_math__fminf(CpuState *restrict cpu) {
    ret_d(cpu, isaac_crt_fminf(arg_f(cpu, 0), arg_f(cpu, 1)));
}
void imp_api_ms_win_crt_math__nextafterf(CpuState *restrict cpu) {
    ret_d(cpu, isaac_crt_nextafterf(arg_f(cpu, 0), arg_f(cpu, 1)));
}
void imp_api_ms_win_crt_math__ldexp(CpuState *restrict cpu) {
    const double x = isaac_arg_f64(cpu, 0);
    ret_d(cpu, note_error(isaac_crt_ldexp(x, (int)isaac_arg(cpu, 2)), x - x == 0));
}
void imp_api_ms_win_crt_math__frexp(CpuState *restrict cpu) {
    const uint32_t out = isaac_arg(cpu, 2);
    int e = 0;
    ret_d(cpu, isaac_crt_frexp(isaac_arg_f64(cpu, 0), &e));
    if (isaac_is_guest_range(out, 4u)) isaac_w32(out, (uint32_t)e);
}
void imp_api_ms_win_crt_math__modf(CpuState *restrict cpu) {
    const uint32_t out = isaac_arg(cpu, 2);
    double ip = 0;
    ret_d(cpu, isaac_crt_modf(isaac_arg_f64(cpu, 0), &ip));
    if (isaac_is_guest_range(out, 8u)) memcpy(isaac_g(out), &ip, 8);
}
void imp_api_ms_win_crt_math___fdclass(CpuState *restrict cpu) {
    cpu->EAX = (uint32_t)isaac_crt_fdclass(arg_f(cpu, 0));
}

/* double _except1(flags, opcode, arg, result, control word): a static CRT
 * routine reports an exception. All of them are masked, so the result stands
 * and the caller's control word comes back. */
void imp_api_ms_win_crt_math___except1(CpuState *restrict cpu) {
    ret_d(cpu, isaac_arg_f64(cpu, 4));
#ifdef ISAAC_HAVE_LIFTER_STATE
    cpu->FPUControlWord = (uint16_t)isaac_arg(cpu, 6);
#endif
}

/* The handler is never called: ucrtbase would, after setting errno, but the
 * game installs the default one, which declines. */
static uint32_t g_matherr;
uint32_t isaac_crt_matherr(void) { return g_matherr; }
void imp_api_ms_win_crt_math____setusermatherr(CpuState *restrict cpu) { g_matherr = isaac_arg(cpu, 0); }

/* ---------------------------------------------------- __ftol3 ------------ */

/* The exe's x87 to integer helpers (0x00b197d0, 0x00b19850), `ret` included.
 * Without SSE4.2 flagged in __isa_available they take an 80-bit value apart in
 * memory, which the double model of the x87 stack cannot serve. */
static double ftol_enter(CpuState *restrict cpu) {
    const double d = xmm(cpu->ST0);
    st_pop(cpu);
    cpu->EIP = isaac_r32(cpu->ESP);
    cpu->ESP += 4u;
    return d;
}
void isaac_x87_ftol3_32(CpuState *restrict cpu) {
    const double d = ftol_enter(cpu);
    cpu->EAX = __builtin_fabs(d) < 0x1p31 ? (uint32_t)(int32_t)d : 0x80000000u;
}
void isaac_x87_ftol3_64(CpuState *restrict cpu) {
    const double d = ftol_enter(cpu);
    isaac_ret64(cpu, __builtin_fabs(d) < 0x1p63 ? (uint64_t)(int64_t)d : 0x8000000000000000ull);
}

/* ---------------------------------------------------- strtod ------------- */

static int c_space(unsigned char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }
static int c_digit(unsigned char c) { return c >= '0' && c <= '9'; }
static int c_alnum(unsigned char c) { return c_digit(c) || ((c | 32) >= 'a' && (c | 32) <= 'z'); }
static int hex_digit(unsigned char c) { return c_digit(c) || ((c | 32) >= 'a' && (c | 32) <= 'f'); }

/* case-insensitive match of lower-case `lit` within n characters */
static size_t match(const char *s, size_t n, const char *lit) {
    size_t i = 0;
    for (; lit[i]; ++i)
        if (i >= n || ((unsigned char)s[i] | (lit[i] >= 'a' ? 32 : 0)) != (unsigned char)lit[i]) return 0;
    return i;
}

/* A number at s, no leading blanks, reading at most `width` characters (0 = no
 * limit). Returns the characters consumed, 0 when there is none. Accepts what
 * the UCRT accepts, including nan(ind) and nan(snan), and gives its bits. */
int isaac_x86_strtod(const char *s, unsigned width, double *out) {
    const size_t n = width ? strnlen(s, width) : strlen(s);
    size_t p = 0, k;
    uint64_t sign = 0, bits;
    if (p < n && (s[p] == '+' || s[p] == '-')) sign = (uint64_t)(s[p++] == '-') << 63;

    if ((k = match(s + p, n - p, "inf"))) {
        const size_t full = match(s + p, n - p, "infinity");
        bits = sign | 0x7ff0000000000000ull;
        memcpy(out, &bits, 8);
        return (int)(p + (full ? full : k));
    }
    if ((k = match(s + p, n - p, "nan"))) {
        size_t q = p + k;
        bits = 0x7fffffffffffffffull;
        if (q < n && s[q] == '(') {
            size_t e;
            if ((e = match(s + q, n - q, "(snan)"))) bits = 0x7ff0000000000001ull;
            else if ((e = match(s + q, n - q, "(ind)"))) bits = 0xfff8000000000000ull;
            else {
                for (e = 1; q + e < n && (c_alnum((unsigned char)s[q + e]) || s[q + e] == '_'); ++e) {}
                e = q + e < n && s[q + e] == ')' ? e + 1 : 0;
            }
            q += e;
        }
        bits |= sign;
        memcpy(out, &bits, 8);
        return (int)q;
    }

    const size_t start = p;
    const int hex = p + 1 < n && s[p] == '0' && (s[p + 1] | 32) == 'x';
    int digits = 0, nonzero = 0;
    if (hex) p += 2;
    for (int dot = 0; p < n; ++p) {
        const unsigned char c = (unsigned char)s[p];
        if (c == '.' && !dot) { dot = 1; continue; }
        if (hex ? !hex_digit(c) : !c_digit(c)) break;
        ++digits;
        nonzero |= c != '0';
    }
    if (!digits) {
        if (!hex) return 0;
        bits = sign;                                    /* "0x" is the number 0 */
        memcpy(out, &bits, 8);
        return (int)start + 1;
    }
    if (p < n && (s[p] | 32) == (hex ? 'p' : 'e')) {
        size_t q = p + 1;
        if (q < n && (s[q] == '+' || s[q] == '-')) ++q;
        if (q < n && c_digit((unsigned char)s[q])) {
            while (q < n && c_digit((unsigned char)s[q])) ++q;
            p = q;
        }
    }
    /* The host converts correctly rounded, half to even, as the UCRT does; the
     * NULL locale is "C" whatever the process has set. */
    char small[128], *t = p - start < sizeof small ? small : malloc(p - start + 1);
    memcpy(t, s + start, p - start);
    t[p - start] = 0;
    double v = strtod_l(t, NULL, NULL);
    if (t != small) free(t);
    if (nonzero && (v == 0 || v - v != 0)) isaac_w32(ERRNO_CELL_VA, G_ERANGE);
    memcpy(&bits, &v, 8);
    bits |= sign;
    memcpy(out, &bits, 8);
    return (int)p;
}

static const char *guest_str(uint32_t va) { return isaac_is_guest_va(va) ? (const char *)isaac_g(va) : ""; }

static double guest_strtod(uint32_t va, uint32_t endp) {
    const char *s = guest_str(va);
    uint32_t i = 0;
    double v = 0;
    while (c_space((unsigned char)s[i])) ++i;
    const int n = isaac_x86_strtod(s + i, 0, &v);
    if (endp && isaac_is_guest_range(endp, 4u)) isaac_w32(endp, n ? va + i + (uint32_t)n : va);
    return v;
}
void imp_api_ms_win_crt_convert__atof(CpuState *restrict cpu) { ret_d(cpu, guest_strtod(isaac_arg(cpu, 0), 0)); }
void imp_api_ms_win_crt_convert__strtod(CpuState *restrict cpu) {
    ret_d(cpu, guest_strtod(isaac_arg(cpu, 0), isaac_arg(cpu, 1)));
}

/* ---------------------------------------------------- strtol family ------ */

/* `long` is 32 bits in the guest: a value past `max` (one more when negative
 * and signed) is clamped and sets ERANGE. */
static uint64_t guest_strtoi(uint32_t va, uint32_t endp, uint32_t base, uint64_t max, int is_signed) {
    const char *s = guest_str(va);
    uint32_t i = 0;
    uint64_t v = 0;
    int neg = 0, digits = 0, over = 0;
    if (base == 1 || base > 36) {
        isaac_log("[isaac][crt] strtol: base %u is invalid", base);
        isaac_w32(ERRNO_CELL_VA, 22u);                  /* EINVAL */
        return 0;
    }
    while (c_space((unsigned char)s[i])) ++i;
    if (s[i] == '+' || s[i] == '-') neg = s[i++] == '-';
    if ((base == 0 || base == 16) && s[i] == '0' && (s[i + 1] | 32) == 'x') {
        i += 2;
        base = 16;
    }
    if (!base) base = s[i] == '0' ? 8 : 10;
    for (;; ++i, ++digits) {
        const unsigned char c = (unsigned char)s[i];
        const uint32_t d = c_digit(c) ? c - '0' : c_alnum(c) ? (uint32_t)(c | 32) - 'a' + 10u : 99u;
        uint64_t t;
        if (d >= base) break;
        if (__builtin_mul_overflow(v, (uint64_t)base, &t) || __builtin_add_overflow(t, (uint64_t)d, &t)) over = 1;
        else v = t;
    }
    if (endp && isaac_is_guest_range(endp, 4u)) isaac_w32(endp, digits ? va + i : va);
    const uint64_t lim = max + (uint64_t)(is_signed && neg);
    if (over || v > lim) {
        isaac_w32(ERRNO_CELL_VA, G_ERANGE);
        return is_signed && neg ? 0u - lim : max;
    }
    return neg ? 0u - v : v;
}
void imp_api_ms_win_crt_convert__atoi(CpuState *restrict cpu) {
    cpu->EAX = (uint32_t)guest_strtoi(isaac_arg(cpu, 0), 0, 10, 0x7fffffffu, 1);
}
void imp_api_ms_win_crt_convert__strtol(CpuState *restrict cpu) {
    cpu->EAX = (uint32_t)guest_strtoi(isaac_arg(cpu, 0), isaac_arg(cpu, 1), isaac_arg(cpu, 2), 0x7fffffffu, 1);
}
void imp_api_ms_win_crt_convert__strtoul(CpuState *restrict cpu) {
    cpu->EAX = (uint32_t)guest_strtoi(isaac_arg(cpu, 0), isaac_arg(cpu, 1), isaac_arg(cpu, 2), 0xffffffffu, 0);
}
void imp_api_ms_win_crt_convert__strtoull(CpuState *restrict cpu) {
    isaac_ret64(cpu, guest_strtoi(isaac_arg(cpu, 0), isaac_arg(cpu, 1), isaac_arg(cpu, 2), ~0ull, 0));
}
