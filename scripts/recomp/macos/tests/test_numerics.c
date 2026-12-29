/* Test doubles around mac_math.c, mac_printf.c and libm for
 * test_numerics_crt.py: guest memory, the allocator it does not need, a log. */
#include "isaac_host.h"
#include "isaac_libm.h"
#include "mac_printf.h"
#include "shim_decls.h"

void imp_api_ms_win_crt_convert__strtod(CpuState *restrict cpu);        /* Lua only */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

void isaac_x87_ftol3_32(CpuState *restrict cpu);
void isaac_x87_ftol3_64(CpuState *restrict cpu);

void isaac_log(const char *fmt, ...) { (void)fmt; }

#define AREA_VA 0x10000000u
int t_init(void) {
    return mmap(isaac_g(AREA_VA), 0x100000, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE | MAP_FIXED, -1, 0) != MAP_FAILED
        && mmap(isaac_g(ISAAC_TEB_VA), 0x10000, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE | MAP_FIXED, -1, 0) != MAP_FAILED;
}
void *t_area(void) { return isaac_g(AREA_VA); }
uint32_t t_errno(void) { uint32_t e = isaac_r32(ISAAC_TEB_VA + 0x800u); isaac_w32(ISAAC_TEB_VA + 0x800u, 0); return e; }

int t_vsprintf(unsigned options, uint32_t n, int null) {
    return isaac_guest_vsprintf(options, null ? 0 : AREA_VA, n, AREA_VA + 0x8000u, AREA_VA + 0x9000u, 0);
}
int t_vsnprintf_s(uint32_t n, uint32_t count) {
    return isaac_guest_vsnprintf_s(0x24, AREA_VA, n, count, AREA_VA + 0x8000u, AREA_VA + 0x9000u, 0);
}

/* a cdecl shim called with up to four stack words */
static CpuState call(isaac_shim_fn fn, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    CpuState s;
    memset(&s, 0, sizeof s);
    s.ESP = AREA_VA + 0xff000u;
    const uint32_t w[5] = {0, a, b, c, d};
    memcpy(isaac_g(s.ESP), w, sizeof w);
    fn(&s);
    return s;
}
uint64_t t_strtod(uint32_t *end) {
    const CpuState s = call(imp_api_ms_win_crt_convert__strtod, AREA_VA, AREA_VA + 0x9000u, 0, 0);
    uint64_t b;
    memcpy(&b, s.ST0, 8);
    *end = isaac_r32(AREA_VA + 0x9000u) - AREA_VA;
    return b;
}
uint64_t t_strtoi(int which, uint32_t base, uint32_t *end) {
    static const isaac_shim_fn fn[] = { imp_api_ms_win_crt_convert__strtol, imp_api_ms_win_crt_convert__strtoul,
                                        imp_api_ms_win_crt_convert__strtoull };
    const CpuState s = call(fn[which], AREA_VA, AREA_VA + 0x9000u, base, 0);
    *end = isaac_r32(AREA_VA + 0x9000u) - AREA_VA;
    return which == 2 ? (uint64_t)s.EDX << 32 | s.EAX : s.EAX;
}

/* register conventions: XMM0/XMM1 for _libm_sse2_*, ST1/ST0 for _CI* */
double t_sse2_pow(double x, double y) {
    CpuState s;
    memset(&s, 0, sizeof s);
    memcpy(s.ZMM0, &x, 8);
    memcpy(s.ZMM1, &y, 8);
    imp_api_ms_win_crt_math___libm_sse2_pow_precise(&s);
    memcpy(&x, s.ZMM0, 8);
    return x;
}
double t_ci(int atan2, double first, double second, double below) {
    CpuState s;
    double r, left;
    memset(&s, 0, sizeof s);
    memcpy(s.ST0, &second, 8);
    memcpy(s.ST1, &first, 8);
    memcpy(s.ST2, &below, 8);
    (atan2 ? imp_api_ms_win_crt_math___CIatan2 : imp_api_ms_win_crt_math___CIfmod)(&s);
    memcpy(&r, s.ST0, 8);
    memcpy(&left, s.ST1, 8);
    return left == below ? r : __builtin_nan("");
}
int64_t t_ftol(int wide, double v, uint32_t *esp) {
    CpuState s;
    memset(&s, 0, sizeof s);
    s.ESP = AREA_VA + 0xff000u;
    isaac_w32(s.ESP, 0x1234u);
    memcpy(s.ST0, &v, 8);
    (wide ? isaac_x87_ftol3_64 : isaac_x87_ftol3_32)(&s);
    *esp = s.EIP == 0x1234u ? s.ESP - (AREA_VA + 0xff000u) : 0;
    return wide ? (int64_t)((uint64_t)s.EDX << 32 | s.EAX) : (int32_t)s.EAX;
}

#define V1(n) void v_##n(const double *a, const double *b, double *o, size_t k) { (void)b; for (size_t i = 0; i < k; i++) o[i] = isaac_crt_##n(a[i]); }
#define V2(n, f) void v_##n(const double *a, const double *b, double *o, size_t k) { for (size_t i = 0; i < k; i++) o[i] = f(a[i], b[i]); }
V1(sin) V1(cos) V1(tan) V1(asin) V1(acos) V1(atan) V1(exp) V1(log) V1(log10) V1(sqrt) V1(floor) V1(ceil)
V2(pow, isaac_crt_pow) V2(atan2, isaac_x87_atan2) V2(fmod, isaac_fmod)
#define F2(n, e) void v_##n(const float *a, const float *b, float *o, size_t k) { (void)b; for (size_t i = 0; i < k; i++) o[i] = e; }
F2(roundf, isaac_crt_roundf(a[i])) F2(copysignf, isaac_crt_copysignf(a[i], b[i]))
F2(fminf, isaac_crt_fminf(a[i], b[i])) F2(nextafterf, isaac_crt_nextafterf(a[i], b[i]))
