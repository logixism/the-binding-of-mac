/* ucrtbase's math exports, on top of the Intel and x87 routines: what they
 * return for NaN and domain errors, and the small exact functions. */
#include "isaac_libm.h"

#include <string.h>

#pragma STDC FP_CONTRACT OFF

static inline uint64_t bits(double d) { uint64_t b; memcpy(&b, &d, 8); return b; }
static inline double dbl(uint64_t b) { double d; memcpy(&d, &b, 8); return d; }
static inline uint32_t bitsf(float d) { uint32_t b; memcpy(&b, &d, 4); return b; }
static inline float flt(uint32_t b) { float d; memcpy(&d, &b, 4); return d; }
#define QUIET 0x8000000000000ull
#define IND   dbl(0xfff8000000000000ull)      /* what an invalid operation returns */
#define INDF  flt(0xffc00000u)

/* a NaN that no operand brought in is the indefinite */
#define UNARY(name, keep)                                                     \
    double isaac_crt_##name(double x) {                                       \
        double r = isaac_intel_##name(x);                                     \
        if (__builtin_expect(r != r, 0))                                      \
            return x != x ? ((keep) ? x : dbl(bits(x) | QUIET)) : IND;        \
        return r;                                                             \
    }
/* these five hand a signalling NaN back untouched */
UNARY(sin, 1)
UNARY(cos, 1)
UNARY(tan, 1)
UNARY(log, 1)
UNARY(log10, 1)
UNARY(asin, 0)
UNARY(acos, 0)
UNARY(atan, 0)
UNARY(exp, 0)

double isaac_crt_pow(double x, double y) {
    double r = isaac_intel_pow(x, y);
    if (__builtin_expect(r != r, 0) && x == x && y == y) return IND;
    return r;
}
double isaac_crt_sqrt(double x) {
    double r = __builtin_sqrt(x);
    return __builtin_expect(r != r, 0) ? (x != x ? dbl(bits(x) | QUIET) : IND) : r;
}
double isaac_crt_floor(double x) { return __builtin_floor(x); }
double isaac_crt_ceil(double x) { return __builtin_ceil(x); }

/* halves away from zero */
float isaac_crt_roundf(float x) { return __builtin_roundf(x); }

double isaac_crt_modf(double x, double *ip) {
    if (x != x) { *ip = dbl(bits(x) | QUIET); return *ip; }
    double t = __builtin_trunc(x);
    *ip = t;
    double f = __builtin_isinf(x) ? 0.0 : x - t;
    return __builtin_copysign(f, x);
}

double isaac_crt_ldexp(double x, int n) {
    uint64_t b = bits(x), s = b & 0x8000000000000000ull, a = b ^ s;
    if (a >= 0x7ff0000000000000ull) return x != x ? dbl(b | QUIET) : x;
    if (!a) return x;
    int e = (int)(a >> 52);
    uint64_t m = a & 0xfffffffffffffull;
    if (e) m |= 0x10000000000000ull;
    else { int k = __builtin_clzll(m) - 11; m <<= k; e = 1 - k; }
    int64_t t = (int64_t)e + n;
    if (t > 2046) return dbl(s | 0x7ff0000000000000ull);
    if (t > 0) return dbl(s | (uint64_t)t << 52 | (m & 0xfffffffffffffull));
    if (t < -52) return dbl(s);
    int drop = (int)(1 - t);                  /* one rounding, half to even */
    uint64_t q = m >> drop, rem = m & ((1ull << drop) - 1), half = 1ull << (drop - 1);
    if (rem > half || (rem == half && (q & 1))) ++q;
    return dbl(s | q);
}

double isaac_crt_frexp(double x, int *e) {
    uint64_t b = bits(x), a = b & 0x7fffffffffffffffull;
    if (!a) { *e = 0; return x; }
    if (a >= 0x7ff0000000000000ull) { *e = -1; return x != x ? dbl(b | QUIET) : x; }
    int k = (int)(a >> 52);
    if (!k) { int z = __builtin_clzll(a) - 11; a <<= z; k = 1 - z; }
    *e = k - 1022;
    return dbl((b & 0x8000000000000000ull) | 0x3fe0000000000000ull | (a & 0xfffffffffffffull));
}

float isaac_crt_copysignf(float a, float b) {
    return flt((bitsf(a) & 0x7fffffffu) | (bitsf(b) & 0x80000000u));
}
float isaac_crt_fminf(float a, float b) {     /* one NaN yields the other operand */
    if (a != a) return b;
    if (b != b) return a;
    return b < a || (a == b && (bitsf(b) >> 31)) ? b : a;     /* -0 is the smaller */
}
float isaac_crt_nextafterf(float a, float b) {
    if (a != a) return flt(bitsf(a) | 0x400000u);
    if (b != b) return flt(bitsf(b) | 0x400000u);
    if (a == b) return b;
    if (a == 0) return flt((bitsf(b) & 0x80000000u) | 1u);
    uint32_t u = bitsf(a);
    return flt((a < b) == (a > 0) ? u + 1 : u - 1);
}
/* _FPCLASS as fpclassify: normal -1, subnormal -2, zero 0, infinite 1, NaN 2 */
int isaac_crt_fdclass(float x) {
    uint32_t a = bitsf(x) & 0x7fffffffu;
    if (a > 0x7f800000u) return 2;
    if (a == 0x7f800000u) return 1;
    if (!a) return 0;
    return a < 0x00800000u ? -2 : -1;
}
