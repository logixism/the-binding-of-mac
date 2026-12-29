/* The SSE2 subset Intel's libm uses, in portable vector C. Every operation is
 * IEEE-754 exact, so results do not depend on the CPU or the compiler as long
 * as contraction is off (-ffp-contract=off; the pragma below repeats it). */
#ifndef ISAAC_INTEL_SSE2_H
#define ISAAC_INTEL_SSE2_H

#include <stdint.h>
#include <string.h>
#include "isaac_libm.h"

#pragma STDC FP_CONTRACT OFF

typedef double   v2d __attribute__((vector_size(16)));
typedef uint64_t v2u __attribute__((vector_size(16)));
typedef uint32_t v4u __attribute__((vector_size(16)));
typedef uint16_t v8u __attribute__((vector_size(16)));

#define ldd(b, o)  ldd_((const uint8_t *)(b) + (o))
#define ld4(b, o)  ld4_((const uint8_t *)(b) + (o))
#define ld2(b, o)  ld2_((const uint8_t *)(b) + (o))
#define ld16(b, o) ld16_((const uint8_t *)(b) + (o))
static inline double   ldd_(const uint8_t *p)  { double v; memcpy(&v, p, 8); return v; }
static inline uint32_t ld4_(const uint8_t *p)  { uint32_t v; memcpy(&v, p, 4); return v; }
static inline uint32_t ld2_(const uint8_t *p)  { uint16_t v; memcpy(&v, p, 2); return v; }
static inline v2d      ld16_(const uint8_t *p) { v2d v; memcpy(&v, p, 16); return v; }
static inline void std_(uint8_t *b, unsigned o, double v)   { memcpy(b + o, &v, 8); }
static inline void st4(uint8_t *b, unsigned o, uint32_t v)  { memcpy(b + o, &v, 4); }

static inline v2d lowd(double d) { return (v2d){d, 0.0}; }
static inline v2d seth(v2d a, uint64_t low) { v2u v = (v2u)a; v[0] = low; return (v2d)v; }
static inline v2d insw(v2d a, int i, uint32_t w) { v8u v = (v8u)a; v[i] = (uint16_t)w; return (v2d)v; }
#define SHUF(s, a, b, c, d) ((v2d)__builtin_shufflevector((v4u)(s), (v4u)(s), a, b, c, d))

static inline v2d cvtdq2pd(v2d a) {
    v4u v = (v4u)a;
    return (v2d){(double)(int32_t)v[0], (double)(int32_t)v[1]};
}
static inline v2d cvttpd2dq(v2d a) {      /* in range at every use */
    return (v2d)(v4u){(uint32_t)(int32_t)a[0], (uint32_t)(int32_t)a[1], 0, 0};
}
static inline uint32_t movmskb(v2d a) {
    uint8_t b[16];
    uint32_t m = 0;
    memcpy(b, &a, 16);
    for (int i = 0; i < 16; ++i) m |= (uint32_t)(b[i] >> 7) << i;
    return m;
}
static inline v2d mulss(v2d a, v2d b) {
    v4u v = (v4u)a, w = (v4u)b;
    float f, g;
    uint32_t t = v[0];
    memcpy(&f, &t, 4);
    t = w[0];
    memcpy(&g, &t, 4);
    f *= g;
    memcpy(&t, &f, 4);
    v[0] = t;
    return (v2d)v;
}
static inline v2d rcpss(v2d a, v2d b) {
    v4u v = (v4u)a;
    v[0] = isaac_intel_rcpss(((v4u)b)[0]);
    return (v2d)v;
}

#endif
